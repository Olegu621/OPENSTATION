package com.openstation.mobile

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.system.Os
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast
import okhttp3.Call
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import okhttp3.OkHttpClient
import okhttp3.Request
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.security.MessageDigest
import java.util.Locale
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

/**
 * Self-updater for OpenStationMobile.
 * Checks GitHub Releases API for a newer OpenStationMobile-X.Y.Z.apk asset,
 * verifies SHA-256 (when provided by GitHub digest) + package identity, and
 * launches the Android package installer via [MobileUpdateProvider].
 */
object MobileUpdater {

    const val REQUEST_UNKNOWN_APP_SOURCES = 1090
    private const val RELEASES_URL = "https://api.github.com/repos/Olegu621/OPENSTATION/releases"
    private const val PAGE_SIZE = 30
    private const val MAX_PAGES = 4
    private const val PREFS_NAME = "openstation_mobile_updater"
    private const val KEY_SKIPPED_VERSION = "skipped_version"
    private const val KEY_LAST_CHECK_MS = "last_check_ms"
    private const val MIN_CHECK_INTERVAL_MS = 6L * 60L * 60L * 1000L
    private const val MIN_APK_BYTES = 100_000L
    private const val MAX_APK_BYTES = 64L * 1024L * 1024L

    private val MOBILE_APK_RE = Regex("^OpenStationMobile-([0-9]+\\.[0-9]+\\.[0-9]+)\\.apk$", RegexOption.IGNORE_CASE)

    data class UpdateInfo(
        val version: String,
        val assetName: String,
        val downloadUrl: String,
        val sizeBytes: Long,
        val sha256Hex: String?,
        val releaseTag: String,
        val notes: String,
    )

    private val httpClient: OkHttpClient by lazy {
        OkHttpClient.Builder()
            .connectTimeout(8, TimeUnit.SECONDS)
            .readTimeout(25, TimeUnit.SECONDS)
            .followRedirects(true)
            .build()
    }

    private val mainHandler = Handler(Looper.getMainLooper())
    private val checking = AtomicBoolean(false)
    private var checkedThisProcess = false
    private var activeDialog: AlertDialog? = null
    private var activeDownloadCall: Call? = null // owned only by the main thread
    private var pendingInstallVersion: String? = null

    fun parseSemver(raw: String): IntArray? {
        val clean = raw.trim().removePrefix("v").removePrefix("V").substringBefore("-").substringBefore("+")
        val parts = clean.split(".")
        if (parts.size > 3) return null
        val out = IntArray(3)
        for (i in 0 until 3) {
            val p = parts.getOrNull(i) ?: "0"
            val n = p.toIntOrNull() ?: return null
            if (n < 0) return null
            out[i] = n
        }
        return out
    }

    fun isNewerVersion(candidate: String, current: String): Boolean {
        val a = parseSemver(candidate) ?: return false
        val b = parseSemver(current) ?: return false
        for (i in 0 until 3) {
            if (a[i] != b[i]) return a[i] > b[i]
        }
        return false
    }

    fun parseSha256Digest(raw: String?): String? {
        if (raw.isNullOrBlank()) return null
        val hex = raw.trim().lowercase(Locale.US).removePrefix("sha256:")
        return if (hex.length == 64 && hex.all { it in '0'..'9' || it in 'a'..'f' }) hex else null
    }

    fun findMobileApkAsset(releaseJson: JSONObject, currentVersion: String): UpdateInfo? {
        if (releaseJson.optBoolean("draft") || releaseJson.optBoolean("prerelease")) return null
        val assets = releaseJson.optJSONArray("assets") ?: return null
        val tag = releaseJson.optString("tag_name", "").trim()
        val notesRaw = releaseJson.optString("body", "").trim()
        var best: UpdateInfo? = null
        for (i in 0 until assets.length()) {
            val obj = assets.optJSONObject(i) ?: continue
            val name = obj.optString("name", "").trim()
            val match = MOBILE_APK_RE.matchEntire(name) ?: continue
            val ver = match.groupValues[1]
            val url = obj.optString("browser_download_url", "").trim()
            val size = obj.optLong("size", 0L)
            val parsed = url.toHttpUrlOrNull() ?: continue
            if (!parsed.isHttps || parsed.host != "github.com" ||
                !parsed.encodedPath.startsWith("/Olegu621/OPENSTATION/releases/download/", ignoreCase = true) ||
                parsed.pathSegments.last() != name || size !in MIN_APK_BYTES..MAX_APK_BYTES
            ) continue
            if (obj.optString("state", "uploaded") != "uploaded") continue
            val digest = if (obj.isNull("digest")) null else obj.optString("digest")
            val sha256 = parseSha256Digest(digest)
            if (digest != null && sha256 == null) continue
            if (!isNewerVersion(ver, currentVersion)) continue
            if (best == null || isNewerVersion(ver, best.version)) {
                best = UpdateInfo(
                    version = ver,
                    assetName = name,
                    downloadUrl = url,
                    sizeBytes = size,
                    sha256Hex = sha256,
                    releaseTag = tag,
                    notes = summarizeNotes(notesRaw),
                )
            }
        }
        return best
    }

    // Firmware releases frequently omit the phone APK. Search stable releases, comparing
    // the versions in APK names rather than the (unrelated) Max firmware tags.
    internal fun findUpdate(currentVersion: String, loadPage: (Int) -> JSONArray): UpdateInfo? {
        var best: UpdateInfo? = null
        for (page in 1..MAX_PAGES) {
            val releases = loadPage(page)
            for (i in 0 until releases.length()) {
                val release = releases.optJSONObject(i) ?: continue
                val candidate = findMobileApkAsset(release, "0.0.0") ?: continue
                if (best == null || isNewerVersion(candidate.version, best.version)) best = candidate
            }
            if (releases.length() < PAGE_SIZE) break
        }
        // A missing catalogue is not evidence that the installed app is up to date.
        val latest = best ?: error("No mobile APK in recent stable releases")
        return latest.takeIf { isNewerVersion(it.version, currentVersion) }
    }

    private fun loadReleases(page: Int): JSONArray {
        val req = Request.Builder()
            .url("$RELEASES_URL?per_page=$PAGE_SIZE&page=$page")
            .header("Accept", "application/vnd.github+json")
            .header("User-Agent", "OpenStationMobile/${BuildConfig.VERSION_NAME}")
            .build()
        return httpClient.newCall(req).execute().use { resp ->
            check(resp.isSuccessful) { "HTTP ${resp.code}" }
            JSONArray(resp.body?.string().orEmpty())
        }
    }

    internal fun summarizeNotes(raw: String): String {
        if (raw.isBlank()) return ""
        val cleaned = raw.lines()
            .map { it.trim() }
            .filter { it.isNotEmpty() && !it.startsWith("<!--") && !it.startsWith("![") }
            .take(10)
            .joinToString("\n") { it.removePrefix("### ").removePrefix("## ").removePrefix("# ") }
        return if (cleaned.length > 520) cleaned.take(517) + "…" else cleaned
    }

    fun checkForUpdate(activity: Activity, manual: Boolean) {
        if (activeDownloadCall != null || pendingInstallVersion != null) return
        cleanupStaleApk(activity)
        val prefs = activity.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        val now = System.currentTimeMillis()
        if (!manual) {
            if (checkedThisProcess) return
            val lastMs = prefs.getLong(KEY_LAST_CHECK_MS, 0L)
            if (lastMs > 0L && now - lastMs in 0L until MIN_CHECK_INTERVAL_MS) return
            checkedThisProcess = true
        }
        if (!checking.compareAndSet(false, true)) {
            if (manual) {
                Toast.makeText(activity, R.string.update_checking, Toast.LENGTH_SHORT).show()
            }
            return
        }
        if (manual) {
            Toast.makeText(activity, R.string.update_checking, Toast.LENGTH_SHORT).show()
        }
        thread(name = "MobileUpdateCheck", isDaemon = true) {
            try {
                val info = findUpdate(BuildConfig.VERSION_NAME, ::loadReleases)
                prefs.edit().putLong(KEY_LAST_CHECK_MS, System.currentTimeMillis()).apply()
                if (info == null) {
                    if (manual) postToast(activity, activity.getString(R.string.update_up_to_date, BuildConfig.VERSION_NAME))
                    return@thread
                }
                if (!manual && info.version == prefs.getString(KEY_SKIPPED_VERSION, "")) return@thread
                mainHandler.post {
                    if (activity.isFinishing || activity.isDestroyed || activeDownloadCall != null || pendingInstallVersion != null) return@post
                    showUpdateDialog(activity, info)
                }
            } catch (_: Throwable) {
                if (manual) postToast(activity, activity.getString(R.string.update_check_failed))
            } finally {
                checking.set(false)
            }
        }
    }

    private fun showUpdateDialog(activity: Activity, info: UpdateInfo) {
        dismissDialogs()
        val sizeMb = String.format(Locale.US, "%.1f МБ", info.sizeBytes / (1024.0 * 1024.0))
        val msg = buildString {
            append(activity.getString(R.string.update_available_body, info.version, BuildConfig.VERSION_NAME, sizeMb))
            if (info.notes.isNotBlank()) {
                append("\n\n")
                append(info.notes)
            }
        }
        val dialog = AlertDialog.Builder(activity)
            .setTitle(activity.getString(R.string.update_available_title, info.version))
            .setMessage(msg)
            .setPositiveButton(R.string.update_download_install) { _, _ ->
                startDownloadAndInstall(activity, info)
            }
            .setNegativeButton(R.string.update_later, null)
            .setNeutralButton(R.string.update_skip) { _, _ ->
                activity.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
                    .edit()
                    .putString(KEY_SKIPPED_VERSION, info.version)
                    .apply()
            }
            .create()
        showDialog(activity, dialog)
    }

    private fun startDownloadAndInstall(activity: Activity, info: UpdateInfo) {
        dismissDialogs()
        val pad = (activity.resources.displayMetrics.density * 20).toInt()
        val container = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad / 2, pad, pad / 2)
        }
        val statusView = TextView(activity).apply {
            text = activity.getString(R.string.update_downloading, 0)
            textSize = 14f
        }
        val bar = ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal).apply {
            isIndeterminate = false
            max = 100
            progress = 0
            setPadding(0, pad / 2, 0, 0)
        }
        container.addView(statusView)
        container.addView(bar)

        val req = Request.Builder()
            .url(info.downloadUrl)
            .header("User-Agent", "OpenStationMobile/${BuildConfig.VERSION_NAME}")
            .build()
        val call = httpClient.newCall(req)
        activeDownloadCall = call
        val progressDialog = AlertDialog.Builder(activity)
            .setTitle(activity.getString(R.string.update_downloading_title, info.version))
            .setView(container)
            .setCancelable(false)
            .setNegativeButton(R.string.cancel) { _, _ ->
                call.cancel()
            }
            .create()
        showDialog(activity, progressDialog)

        thread(name = "MobileUpdateDownload", isDaemon = true) {
            val target = MobileUpdateProvider.apkFile(activity.cacheDir)
            var temp: File? = null
            try {
                target.parentFile?.mkdirs()
                val part = File.createTempFile("update-", ".apk", target.parentFile)
                temp = part
                val md = MessageDigest.getInstance("SHA-256")
                var totalRead = 0L
                var lastUiMs = 0L

                call.execute().use { resp ->
                    if (!resp.isSuccessful) throw IllegalStateException("HTTP ${resp.code}")
                    val body = resp.body ?: throw IllegalStateException("Empty response")
                    val expectedLen = if (body.contentLength() > 0L) body.contentLength() else info.sizeBytes
                    body.byteStream().use { input ->
                        FileOutputStream(part).use { out ->
                            val buf = ByteArray(16 * 1024)
                            while (!call.isCanceled()) {
                                val n = input.read(buf)
                                if (n < 0) break
                                out.write(buf, 0, n)
                                md.update(buf, 0, n)
                                totalRead += n
                                if (totalRead > MAX_APK_BYTES) {
                                    throw IllegalStateException("APK exceeds size limit")
                                }
                                val now = System.currentTimeMillis()
                                if (now - lastUiMs >= 120L) {
                                    lastUiMs = now
                                    val pct = if (expectedLen > 0L) ((totalRead * 100L) / expectedLen).toInt().coerceIn(0, 99) else 0
                                    mainHandler.post {
                                        if (activity.isFinishing || activity.isDestroyed) return@post
                                        bar.progress = pct
                                        statusView.text = activity.getString(R.string.update_downloading, pct)
                                    }
                                }
                            }
                        }
                    }
                }
                if (call.isCanceled()) return@thread
                if (totalRead < MIN_APK_BYTES) {
                    throw IllegalStateException("Downloaded file too small")
                }
                if (info.sizeBytes > 0L && totalRead != info.sizeBytes) {
                    throw IllegalStateException("Size mismatch")
                }
                if (info.sha256Hex != null) {
                    val actualHex = md.digest().joinToString("") { "%02x".format(it) }
                    if (!actualHex.equals(info.sha256Hex, ignoreCase = true)) {
                        throw IllegalStateException("SHA-256 mismatch")
                    }
                }
                if (!verifyApkIdentity(activity, part, info.version)) {
                    throw IllegalStateException("Invalid APK package")
                }
                if (call.isCanceled()) return@thread
                // Same-directory atomic replacement. Never expose a partially copied APK.
                Os.rename(part.absolutePath, target.absolutePath)
                mainHandler.post {
                    if (call.isCanceled() || activeDownloadCall !== call || activity.isFinishing || activity.isDestroyed) return@post
                    activeDownloadCall = null
                    progressDialog.dismiss()
                    installDownloadedApk(activity, info.version)
                }
            } catch (t: Throwable) {
                if (!call.isCanceled()) {
                    mainHandler.post {
                        if (call.isCanceled() || activeDownloadCall !== call || activity.isFinishing || activity.isDestroyed) return@post
                        progressDialog.dismiss()
                        Toast.makeText(
                            activity,
                            activity.getString(R.string.update_download_failed, t.message ?: ""),
                            Toast.LENGTH_LONG,
                        ).show()
                    }
                }
            } finally {
                temp?.delete()
                mainHandler.post { if (activeDownloadCall === call) activeDownloadCall = null }
            }
        }
    }

    @Suppress("DEPRECATION")
    private fun verifyApkIdentity(context: Context, apkFile: File, expectedVersion: String): Boolean {
        return try {
            val info = context.packageManager.getPackageArchiveInfo(apkFile.absolutePath, PackageManager.GET_ACTIVITIES)
            info != null && info.packageName == context.packageName && info.versionName == expectedVersion &&
                info.versionCode > BuildConfig.VERSION_CODE
        } catch (_: Throwable) {
            false
        }
    }

    private fun installDownloadedApk(activity: Activity, version: String) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O &&
            !activity.packageManager.canRequestPackageInstalls()
        ) {
            val dlg = AlertDialog.Builder(activity)
                .setTitle(R.string.update_perm_title)
                .setMessage(R.string.update_perm_body)
                .setPositiveButton(R.string.update_open_settings) { _, _ ->
                    try {
                        val i = Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES).apply {
                            data = Uri.parse("package:${activity.packageName}")
                        }
                        pendingInstallVersion = version
                        activity.startActivityForResult(i, REQUEST_UNKNOWN_APP_SOURCES)
                    } catch (_: Throwable) {
                        pendingInstallVersion = null
                        Toast.makeText(activity, R.string.update_install_failed, Toast.LENGTH_LONG).show()
                    }
                }
                .setNegativeButton(R.string.cancel) { _, _ ->
                    pendingInstallVersion = null
                }
                .create()
            showDialog(activity, dlg)
            return
        }
        launchInstallerIntent(activity)
    }

    fun onInstallPermissionResult(activity: Activity) {
        val ver = pendingInstallVersion ?: return
        pendingInstallVersion = null
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O ||
            activity.packageManager.canRequestPackageInstalls()
        ) {
            val file = MobileUpdateProvider.apkFile(activity.cacheDir)
            if (file.isFile && verifyApkIdentity(activity, file, ver)) {
                launchInstallerIntent(activity)
            } else {
                Toast.makeText(activity, activity.getString(R.string.update_download_failed, ver), Toast.LENGTH_SHORT).show()
            }
        } else {
            Toast.makeText(activity, R.string.update_perm_denied, Toast.LENGTH_LONG).show()
        }
    }

    private fun launchInstallerIntent(activity: Activity) {
        try {
            val uri = MobileUpdateProvider.apkUri(activity.packageName)
            val intent = Intent(Intent.ACTION_VIEW).apply {
                setDataAndType(uri, "application/vnd.android.package-archive")
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
            }
            activity.startActivity(intent)
        } catch (_: Throwable) {
            Toast.makeText(activity, R.string.update_install_failed, Toast.LENGTH_LONG).show()
        }
    }

    private fun cleanupStaleApk(context: Context) {
        try {
            val file = MobileUpdateProvider.apkFile(context.cacheDir)
            if (!file.isFile) return
            val ver = pendingInstallVersion
            if (ver != null) return
            @Suppress("DEPRECATION")
            val info = context.packageManager.getPackageArchiveInfo(file.absolutePath, 0)
            val apkVer = info?.versionName.orEmpty()
            if (apkVer.isEmpty() || !isNewerVersion(apkVer, BuildConfig.VERSION_NAME)) {
                file.delete()
            }
        } catch (_: Throwable) {}
    }

    private fun showDialog(activity: Activity, dialog: AlertDialog) {
        dialog.setOwnerActivity(activity)
        dialog.setOnDismissListener { if (activeDialog === dialog) activeDialog = null }
        activeDialog = dialog
        dialog.show()
    }

    fun dismissDialogs(owner: Activity? = null) {
        if (owner != null && activeDialog?.ownerActivity !== owner) return
        activeDownloadCall?.cancel()
        activeDownloadCall = null
        try {
            activeDialog?.dismiss()
        } catch (_: Throwable) {}
        activeDialog = null
    }

    private fun postToast(activity: Activity, text: String) {
        mainHandler.post {
            if (!activity.isFinishing && !activity.isDestroyed) {
                Toast.makeText(activity, text, Toast.LENGTH_SHORT).show()
            }
        }
    }
}
