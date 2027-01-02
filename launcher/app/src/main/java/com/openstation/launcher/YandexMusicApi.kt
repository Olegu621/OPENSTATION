package com.openstation.launcher

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.util.Base64
import android.util.Log
import android.util.LruCache
import org.json.JSONArray
import org.json.JSONObject
import org.json.JSONTokener
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.security.MessageDigest
import java.time.Instant
import java.time.ZoneOffset
import java.time.format.DateTimeFormatter
import java.util.Locale
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

class YandexMusicApi(private val context: Context) {
    @Volatile internal var fk: FkCensorManager? = null

    private fun parseMusicTrack(obj: JSONObject, batchId: String = "", likedOverride: Boolean? = null): YmTrack? {
        val tr = YmTrack.fromApiJson(obj, batchId, likedOverride) ?: return null
        val library = fk?.library ?: return tr
        library.remember(tr)
        return library.recover(tr)
    }

    internal fun fetchMetadata(ids: List<String>): List<YmTrack> = rawMetadata(ids, null, false)

    companion object {
        private const val TAG = "YandexMusicApi"
        private const val API_BASE = "https://api.music.yandex.net"
        private const val CLIENT_HEADER = "YandexMusicDesktopAppWindows/5.86.0"
        private const val USER_AGENT =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 " +
                "(KHTML, like Gecko) YandexMusic/5.86.0 Chrome/126.0.0.0 Electron/31.0.0 Safari/537.36"
        private const val FILE_INFO_SECRET = "kzqU4XhfCaY6B6JTHODeq5"
        private const val DOWNLOAD_INFO_SALT = "XGRlBW9FXlekgbPrRHuSiA"
        private const val VIBE_FROM = "web-home-rup_main-radio-personal"
        const val OAUTH_CLIENT_ID = "97fe03033fa34407ac9bcf91d5afed5b"
        const val OAUTH_DEVICE_CLIENT_ID = "23cabbbdc6cd418abb4b39c32c41195d"
        const val OAUTH_DEVICE_CLIENT_SECRET = "53bc75238f0c4d08a118e51fe9203300"
        const val OAUTH_REDIRECT_PREFIX = "music-application://desktop/oauth"
        const val OAUTH_AUTHORIZE_URL =
            "https://oauth.yandex.ru/authorize?response_type=token&display=popup" +
                "&scope=music%3Acontent&scope=music%3Aread&scope=music%3Awrite" +
                "&client_id=$OAUTH_CLIENT_ID" +
                "&redirect_uri=music-application%3A%2F%2Fdesktop%2Foauth" +
                "&origin=music_desktop&language=ru"

        private val PREFS_NAME = "ym_mod"
        private const val KEY_OAUTH_TOKEN = "oauth_token"
        private const val KEY_UID = "account_uid"
        private const val KEY_LOGIN = "account_login"
        private const val KEY_NAME = "account_name"
        private const val KEY_PLUS = "account_plus"
        private const val KEY_QUALITY = "ym_quality"
        internal const val QUALITY_NORMAL = "normal"
        internal val STANDARD_CODECS = listOf("mp3", "aac", "aac-mp4", "he-aac")

        internal fun normalizeAudioQuality(@Suppress("UNUSED_PARAMETER") raw: String?): String = QUALITY_NORMAL

        internal fun codecsForAudioQuality(@Suppress("UNUSED_PARAMETER") quality: String? = null): List<String> = STANDARD_CODECS

        internal inline fun migrateQualityPreference(stored: String?, writeNormal: (String) -> Unit): String {
            if (stored != null && stored != QUALITY_NORMAL) {
                writeNormal(QUALITY_NORMAL)
            }
            return QUALITY_NORMAL
        }

        private val coverCache = object : LruCache<String, Bitmap>(8 * 1024) {
            override fun sizeOf(key: String, value: Bitmap): Int = (value.allocationByteCount / 1024).coerceAtLeast(1)
        }

        fun clearCoverCache() {
            coverCache.evictAll()
        }

        fun normalizeOAuthToken(raw: String?): String {
            var s = (raw ?: "").trim().trim('"', '\'')
            if (s.isEmpty()) return ""
            if (s.contains("access_token=")) {
                val fragOrQuery = s.substringAfter("access_token=")
                s = fragOrQuery.substringBefore("&").substringBefore("#").trim()
            }
            if (s.lowercase(Locale.US).startsWith("oauth ")) {
                s = s.substring(6).trim()
            } else if (s.lowercase(Locale.US).startsWith("bearer ")) {
                s = s.substring(7).trim()
            }
            return s
        }

        private fun extractFlatJsonString(raw: String, key: String): String {
            val pat = Regex("\"" + Regex.escape(key) + "\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*)\"")
            val m = pat.find(raw) ?: return ""
            return m.groupValues[1]
                .replace("\\/", "/")
                .replace("\\\"", "\"")
                .replace("\\\\", "\\")
                .trim()
        }

        private fun extractFlatJsonInt(raw: String, key: String, def: Int): Int {
            val pat = Regex("\"" + Regex.escape(key) + "\"\\s*:\\s*(-?\\d+)")
            return pat.find(raw)?.groupValues?.getOrNull(1)?.toIntOrNull() ?: def
        }

        internal fun parseDeviceCodeJson(raw: String): DeviceCodeSession? {
            if (raw.isBlank() || !raw.trimStart().startsWith("{")) return null
            val dev = extractFlatJsonString(raw, "device_code")
            val user = extractFlatJsonString(raw, "user_code")
            val url = extractFlatJsonString(raw, "verification_url").ifEmpty { "https://ya.ru/device" }
            if (dev.isEmpty() || user.isEmpty()) return null
            val interval = extractFlatJsonInt(raw, "interval", 5).coerceIn(2, 30)
            val expires = extractFlatJsonInt(raw, "expires_in", 300).coerceIn(30, 1800)
            return DeviceCodeSession(dev, user, url, interval, expires)
        }

        internal fun classifyDeviceTokenResponse(httpCode: Int, rawBody: String): DevicePollResult {
            val tok = normalizeOAuthToken(extractFlatJsonString(rawBody, "access_token"))
            if (httpCode in 200..299 && tok.isNotEmpty()) {
                return DevicePollResult.Authorized(tok)
            }
            val err = extractFlatJsonString(rawBody, "error").lowercase(Locale.US)
            val desc = extractFlatJsonString(rawBody, "error_description")
            return when (err) {
                "authorization_pending" -> DevicePollResult.Pending
                "slow_down" -> DevicePollResult.SlowDown
                "expired_token" -> DevicePollResult.Expired("Срок действия кода истёк")
                "access_denied" -> DevicePollResult.Error("Вход отклонён пользователем")
                "invalid_request", "invalid_client" -> DevicePollResult.Error(desc.ifEmpty { "Ошибка OAuth ($err)" })
                else -> {
                    if (httpCode in 200..299) DevicePollResult.Pending
                    else DevicePollResult.Error(desc.ifEmpty { "HTTP $httpCode${if (err.isNotEmpty()) " ($err)" else ""}" })
                }
            }
        }
    }

    data class DeviceCodeSession(
        val deviceCode: String,
        val userCode: String,
        val verificationUrl: String,
        val intervalSec: Int,
        val expiresInSec: Int
    )

    sealed class DevicePollResult {
        object Pending : DevicePollResult()
        object SlowDown : DevicePollResult()
        data class Expired(val message: String) : DevicePollResult()
        data class Error(val message: String) : DevicePollResult()
        data class Authorized(val accessToken: String) : DevicePollResult()
    }

    fun requestDeviceCode(): Result<DeviceCodeSession> {
        return try {
            val body = "client_id=" + URLEncoder.encode(OAUTH_DEVICE_CLIENT_ID, "UTF-8") +
                "&scope=" + URLEncoder.encode("music:content music:read music:write", "UTF-8")
            val conn = (URL("https://oauth.yandex.ru/device/code").openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                connectTimeout = 10_000
                readTimeout = 12_000
                doOutput = true
                setRequestProperty("Content-Type", "application/x-www-form-urlencoded; charset=UTF-8")
                setRequestProperty("Accept", "application/json")
            }
            try {
                conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
                val code = conn.responseCode
                val stream = if (code < 400) conn.inputStream else conn.errorStream
                val raw = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() } ?: ""
                val parsed = parseDeviceCodeJson(raw)
                if (code in 200..299 && parsed != null) {
                    Result.success(parsed)
                } else {
                    Result.failure(IOException("HTTP $code: $raw"))
                }
            } finally {
                conn.disconnect()
            }
        } catch (t: Throwable) {
            Result.failure(t)
        }
    }

    fun pollDeviceToken(deviceCode: String): DevicePollResult {
        return try {
            val body = "grant_type=device_code" +
                "&code=" + URLEncoder.encode(deviceCode, "UTF-8") +
                "&client_id=" + URLEncoder.encode(OAUTH_DEVICE_CLIENT_ID, "UTF-8") +
                "&client_secret=" + URLEncoder.encode(OAUTH_DEVICE_CLIENT_SECRET, "UTF-8")
            val conn = (URL("https://oauth.yandex.ru/token").openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                connectTimeout = 8_000
                readTimeout = 10_000
                doOutput = true
                setRequestProperty("Content-Type", "application/x-www-form-urlencoded; charset=UTF-8")
                setRequestProperty("Accept", "application/json")
            }
            try {
                conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
                val code = conn.responseCode
                val stream = if (code < 400) conn.inputStream else conn.errorStream
                val raw = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() } ?: ""
                classifyDeviceTokenResponse(code, raw)
            } finally {
                conn.disconnect()
            }
        } catch (t: Throwable) {
            DevicePollResult.Error(t.message ?: "Ошибка сети")
        }
    }

    private val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    init {
        migrateLegacyTokensIfNeeded()
        getPreferredQuality()
    }

    private fun migrateLegacyTokensIfNeeded() {
        val cur = getToken()
        if (cur.isNotEmpty()) return

        val pending = normalizeOAuthToken(prefs.getString("pending_oauth_token", null))
        if (pending.isNotEmpty()) {
            prefs.edit().putString(KEY_OAUTH_TOKEN, pending).remove("pending_oauth_token").apply()
            Log.i(TAG, "Migrated pending OAuth token")
            return
        }

        // Scan Chromium LevelDB off the main thread once if user had previously signed into the old WebView UI
        val ldbDir = File(context.applicationInfo.dataDir, "app_webview/Local Storage/leveldb")
        if (!ldbDir.isDirectory) return
        Thread({
            try {
                if (getToken().isNotEmpty()) return@Thread
                val files = ldbDir.listFiles { _, name -> name.endsWith(".log") || name.endsWith(".ldb") }
                val tokRegex = Regex("""y0_[A-Za-z0-9_-]{18,}""")
                if (files != null) {
                    for (f in files) {
                        if (f.length() > 2 * 1024 * 1024L) continue
                        val raw = f.readBytes()
                        val ascii = String(raw, Charsets.ISO_8859_1)
                        val idx = ascii.indexOf("oauth")
                        if (idx >= 0) {
                            val sub = ascii.substring(idx, minOf(ascii.length, idx + 4096))
                            val m = tokRegex.find(sub)
                            if (m != null) {
                                saveToken(m.value)
                                Log.i(TAG, "Imported OAuth token from Chromium LevelDB")
                                return@Thread
                            }
                        }
                    }
                }
            } catch (t: Throwable) {
                Log.w(TAG, "LevelDB OAuth scan skipped: ${t.message}")
            }
        }, "ym-legacy-token-scan").apply { isDaemon = true }.start()
    }

    fun getToken(): String = normalizeOAuthToken(prefs.getString(KEY_OAUTH_TOKEN, ""))

    fun hasToken(): Boolean = getToken().isNotEmpty()

    fun saveToken(rawToken: String) {
        val tok = normalizeOAuthToken(rawToken)
        if (tok.isNotEmpty()) {
            prefs.edit().putString(KEY_OAUTH_TOKEN, tok).apply()
        }
    }

    fun clearAuth() = synchronized(prefs) {
        prefs.edit()
            .remove(KEY_OAUTH_TOKEN)
            .remove("pending_oauth_token")
            .remove(KEY_UID)
            .remove(KEY_LOGIN)
            .remove(KEY_NAME)
            .remove(KEY_PLUS)
            .apply()
    }

    fun getPreferredQuality(): String =
        migrateQualityPreference(prefs.getString(KEY_QUALITY, null)) { normalized ->
            prefs.edit().putString(KEY_QUALITY, normalized).apply()
        }

    fun setPreferredQuality(q: String) {
        prefs.edit().putString(KEY_QUALITY, normalizeAudioQuality(q)).apply()
    }

    fun getCachedAccount(): YmAccount {
        val tok = getToken()
        val uid = prefs.getString(KEY_UID, "") ?: ""
        val login = prefs.getString(KEY_LOGIN, "") ?: ""
        val name = prefs.getString(KEY_NAME, "") ?: ""
        val plus = prefs.getBoolean(KEY_PLUS, false)
        return YmAccount(
            loggedIn = tok.isNotEmpty() && uid.isNotEmpty(),
            uid = uid,
            login = login,
            fullName = name,
            hasPlus = plus
        )
    }

    private fun saveAccount(acct: YmAccount, token: String) {
        prefs.edit()
            .putString(KEY_OAUTH_TOKEN, token)
            .putString(KEY_UID, acct.uid)
            .putString(KEY_LOGIN, acct.login)
            .putString(KEY_NAME, acct.fullName)
            .putBoolean(KEY_PLUS, acct.hasPlus)
            .apply()
    }

    data class ApiResult(val code: Int, val body: String)

    fun request(
        pathOrUrl: String,
        method: String = "GET",
        jsonBody: String? = null,
        includeAuth: Boolean = true,
        connectTimeoutMs: Int = 10_000,
        readTimeoutMs: Int = 15_000,
        accountCheckToken: String? = null
    ): ApiResult {
        require(accountCheckToken == null || pathOrUrl == "/account/about")
        val fullUrl = if (pathOrUrl.startsWith("http://") || pathOrUrl.startsWith("https://")) {
            pathOrUrl
        } else {
            val clean = if (pathOrUrl.startsWith("/")) pathOrUrl else "/$pathOrUrl"
            "$API_BASE$clean"
        }
        val conn = (URL(fullUrl).openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = connectTimeoutMs
            readTimeout = readTimeoutMs
            instanceFollowRedirects = true
            setRequestProperty("User-Agent", USER_AGENT)
            setRequestProperty("Accept", "application/json")
            setRequestProperty("X-Yandex-Music-Client", CLIENT_HEADER)
            setRequestProperty("X-Yandex-Music-Frontend", "new")
            setRequestProperty("X-Yandex-Music-Without-Invocation-Info", "1")
            if (includeAuth) {
                val tok = accountCheckToken ?: getToken()
                if (tok.isNotEmpty()) {
                    setRequestProperty("Authorization", "OAuth $tok")
                }
            }
            if (jsonBody != null) {
                doOutput = true
                setRequestProperty("Content-Type", "application/json; charset=utf-8")
            }
        }
        try {
            if (jsonBody != null) {
                conn.outputStream.use { it.write(jsonBody.toByteArray(Charsets.UTF_8)) }
            }
            val code = conn.responseCode
            val stream = if (code < 400) conn.inputStream else conn.errorStream
            val text = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() } ?: ""
            return ApiResult(code, text)
        } finally {
            conn.disconnect()
        }
    }

    private fun unwrapObject(raw: String): JSONObject? {
        if (raw.isBlank()) return null
        val parsed = try { JSONTokener(raw).nextValue() } catch (_: Throwable) { null }
        val obj = parsed as? JSONObject ?: return null
        if (obj.has("result") && obj.has("invocationInfo")) {
            return obj.optJSONObject("result") ?: obj
        }
        return obj
    }

    private fun unwrapArray(raw: String): JSONArray? {
        if (raw.isBlank()) return null
        val parsed = try { JSONTokener(raw).nextValue() } catch (_: Throwable) { null }
        if (parsed is JSONArray) return parsed
        if (parsed is JSONObject && parsed.has("result")) {
            return parsed.optJSONArray("result")
        }
        return null
    }

    class AuthException(val statusCode: Int, message: String) : Exception(message)

    // Probe only the token: do not replace cached account details during a concurrent sign-in.
    fun isTokenRejected(): Boolean {
        if (!hasToken()) return true
        val result = request("/account/about", "GET")
        if (result.code == 401 || result.code == 403) return true
        if (result.code !in 200..299) throw Exception("Account check failed: HTTP ${result.code}")
        return false
    }

    fun refreshAccount(candidate: String? = null): YmAccount {
        // Validate new credentials before replacing the working token and its associated profile.
        val before = getToken()
        val token = candidate ?: before
        if (token.isEmpty()) return YmAccount(loggedIn = false)
        val r = request("/account/about", accountCheckToken = token)
        val acct = YandexAccountSync.verifiedAccount(r.code, r.body)
        synchronized(prefs) {
            // An older request may have finished after a separate login or logout.
            if (getToken() != before) return getCachedAccount()
            saveAccount(acct, token)
        }
        return acct
    }

    fun startMyWave(seeds: List<String>, queue: List<String> = emptyList()): YmRotorBatch {
        if (!hasToken()) throw AuthException(401, "Требуется вход в Яндекс Музыку")
        val finalSeeds = if (seeds.isEmpty()) listOf("user:onyourwave") else seeds
        val body = JSONObject()
            .put("seeds", JSONArray(finalSeeds))
            .put("queue", JSONArray(queue))
            .put("includeTracksInResponse", true)
            .put("includeWaveModel", true)
            .put("allowExplicit", true)
            .put("interactive", true)
            .toString()
        val r = request("/rotor/session/new", "POST", body)
        if (r.code == 401 || r.code == 403) {
            throw AuthException(r.code, "Требуется авторизация Яндекс Музыки (HTTP ${r.code})")
        }
        if (r.code in setOf(400, 404, 422) && finalSeeds.singleOrNull()?.startsWith("track:") == true) {
            throw SearchTrackWave.UnavailableSeed(r.code)
        }
        if (r.code !in 200..299) {
            throw Exception("Ошибка /rotor/session/new: HTTP ${r.code}")
        }
        val obj = unwrapObject(r.body) ?: throw Exception("Некорректный ответ /rotor/session/new")
        val sid = obj.optString("radioSessionId", "")
        if (sid.isBlank()) throw Exception("Отсутствует radioSessionId")
        val batchId = obj.optString("batchId", "")
        val seq = obj.optJSONArray("sequence")
        val tracks = parseSequenceTracks(seq, batchId)
        val promoBan = seq != null && seq.length() > 0 && tracks.isEmpty()
        return YmRotorBatch(sid, batchId, tracks, promoBan)
    }

    fun nextWaveTracks(
        sessionId: String,
        queue: List<String>,
        feedbacks: List<JSONObject> = emptyList()
    ): YmRotorBatch {
        val body = JSONObject()
            .put("queue", JSONArray(queue))
            .apply {
                if (feedbacks.isNotEmpty()) {
                    put("feedbacks", JSONArray(feedbacks))
                }
            }
            .toString()
        val r = request("/rotor/session/$sessionId/tracks", "POST", body)
        if (r.code == 401 || r.code == 403) {
            throw AuthException(r.code, "Сессия истекла (HTTP ${r.code})")
        }
        if (r.code !in 200..299) {
            throw Exception("Ошибка /rotor/session/tracks: HTTP ${r.code}")
        }
        val obj = unwrapObject(r.body) ?: throw Exception("Пустой ответ /rotor/session/tracks")
        val batchId = obj.optString("batchId", "")
        val seq = obj.optJSONArray("sequence")
        val tracks = parseSequenceTracks(seq, batchId)
        val promoBan = seq != null && seq.length() > 0 && tracks.isEmpty()
        return YmRotorBatch(sessionId, batchId, tracks, promoBan)
    }

    private fun parseSequenceTracks(seq: JSONArray?, batchId: String): List<YmTrack> {
        val out = ArrayList<YmTrack>()
        if (seq == null) return out
        for (i in 0 until seq.length()) {
            val item = seq.optJSONObject(i) ?: continue
            val tObj = item.optJSONObject("track") ?: item
            val liked = if (item.has("liked")) item.optBoolean("liked", false) else tObj.optBoolean("liked", false)
            val tr = parseMusicTrack(tObj, batchId = batchId, likedOverride = liked) ?: continue
            if (tr.title.equals("Промокод Upgrade", ignoreCase = true)) continue
            if (!tr.available) continue
            out.add(tr)
        }
        return out
    }

    fun buildFeedbackPayload(
        type: String,
        batchId: String?,
        trackKey: String?,
        playedSec: Double? = null,
        totalSec: Double? = null
    ): JSONObject {
        val ts = DateTimeFormatter.ISO_INSTANT.format(Instant.now().atOffset(ZoneOffset.UTC))
        val ev = JSONObject()
            .put("type", type)
            .put("timestamp", ts)
        if (type == "radioStarted") {
            ev.put("from", VIBE_FROM)
        } else {
            if (!trackKey.isNullOrBlank()) ev.put("trackId", trackKey)
            if (playedSec != null) ev.put("totalPlayedSeconds", ((playedSec * 1000.0).toLong() / 1000.0))
            if (totalSec != null && totalSec > 0.0) ev.put("trackLengthSeconds", ((totalSec * 1000.0).toLong() / 1000.0))
        }
        return JSONObject().apply {
            if (!batchId.isNullOrBlank() && type != "radioStarted") put("batchId", batchId)
            put("event", ev)
            put("from", VIBE_FROM)
        }
    }

    fun sendFeedback(sessionId: String, payload: JSONObject) {
        try {
            request("/rotor/session/$sessionId/feedback/", "POST", payload.toString())
        } catch (t: Throwable) {
            Log.d(TAG, "Rotor feedback failed (${t.message})")
        }
    }

    private fun extractIdAny(obj: JSONObject?): String {
        if (obj == null) return ""
        val s = obj.optString("id", "")
        if (s.isNotBlank()) return s
        val l = obj.optLong("id", 0L)
        return if (l > 0L) l.toString() else ""
    }

    private fun extractArtistsLine(obj: JSONObject?): String {
        val arr = obj?.optJSONArray("artists") ?: return ""
        val names = ArrayList<String>()
        for (i in 0 until arr.length()) {
            val nm = arr.optJSONObject(i)?.optString("name", "")?.trim().orEmpty()
            if (nm.isNotEmpty()) names.add(nm)
        }
        return names.joinToString(", ")
    }

    private fun albumMetaTuple(aObj: JSONObject?): Triple<String, String, String> {
        if (aObj == null) return Triple("", "", "")
        val typ = aObj.optString("type", "").trim()
        val metaType = aObj.optString("metaType", "").trim()
        val genre = aObj.optString("genre", "").trim()
        return Triple(typ, metaType, genre)
    }

    internal data class TvAlbumInfo(val id:String,val title:String,val image:String)
    internal data class ArtistPage(
        val tracks:List<YmTrack>,val albums:List<TvAlbumInfo>,val hasMore:Boolean,
        val albumHeading:String="Альбомы",val portrait:String=""
    )

    internal fun resolveArtistId(name:String):String? {
        val result=searchCatalogForAgent(name,"artist",15)
        if(!result.optBoolean("ok"))throw IOException("Artist lookup failed")
        val artists=result.optJSONArray("artists") ?: return null
        return (0 until artists.length()).mapNotNull{artists.optJSONObject(it)}
            .filter{it.optString("name").trim().equals(name,true)}
            .map{it.optString("id")}.filter{it.toLongOrNull()!=null}.distinct().singleOrNull()
    }

    internal fun artistPage(id:String,section:String,page:Int=0):ArtistPage {
        require(id.matches(Regex("[0-9]+")) && page>=0)
        fun fetch(path:String):JSONObject {
            val r=request("/artists/"+id+"/"+path)
            if(r.code !in 200..299)throw IOException("Artist HTTP "+r.code)
            return unwrapObject(r.body) ?: throw IOException("Artist data unavailable")
        }
        fun tracks(arr:JSONArray?)=List(arr?.length() ?: 0){i->
            arr?.optJSONObject(i)?.let{parseMusicTrack(it)}
        }.filterNotNull().filter{it.available}.distinctBy{it.id}
        fun albums(arr:JSONArray?)=List(arr?.length() ?: 0){i->
            arr?.optJSONObject(i)?.let{a->
                TvAlbumInfo(a.optString("id"),a.optString("title"),extractAnyCoverUrl(a,300))
            }
        }.filterNotNull().filter{it.id.isNotBlank()}.distinctBy{it.id}
        if(section=="overview"){
            val info=runCatching{fetch("brief-info")}.getOrNull()
            val top=tracks(info?.optJSONArray("popularTracks"))
            val releases=albums(info?.optJSONArray("popularAlbums"))
            val songs=top.ifEmpty{runCatching{artistPage(id,"tracks").tracks}.getOrDefault(emptyList())}
            val fromTracks=songs.filter{it.albumId.isNotBlank() && it.album.isNotBlank()}
                .distinctBy{it.albumId}.map{TvAlbumInfo(it.albumId,it.album,it.coverUri)}
            val discs=releases.ifEmpty{fromTracks}.ifEmpty{
                runCatching{artistPage(id,"albums").albums}.getOrDefault(emptyList())
            }
            if(songs.isEmpty() && discs.isEmpty())throw IOException("Empty artist")
            return ArtistPage(songs,discs,false,when{
                releases.isNotEmpty()->"Популярные альбомы"
                fromTracks.isNotEmpty()->"Альбомы популярных треков"
                else->"Альбомы"
            },info?.optJSONObject("artist")?.let{extractAnyCoverUrl(it,300)}.orEmpty())
        }
        val isTracks=section=="tracks"
        val size=if(isTracks)40 else 12
        val data=fetch((if(isTracks)"tracks" else "direct-albums")+"?page="+page+"&pageSize="+size)
        val arr=data.optJSONArray(section) ?: throw IOException("Missing artist section")
        val total=data.optJSONObject("pager")?.optInt("total",-1) ?: -1
        val more=if(total>=0)(page+1)*size<total else arr.length()>=size
        return ArtistPage(if(isTracks)tracks(arr) else emptyList(),
            if(isTracks)emptyList() else albums(arr),more)
    }

    internal fun tvAlbum(id: String): List<YmTrack> {
        require(id.matches(Regex("[0-9]+")))
        return fetchAlbumWithTracksFull(id).second.map { it.first }
    }

    private fun fetchAlbumWithTracksFull(albumId: String): Pair<JSONObject?, List<Pair<YmTrack, String>>> {
        if (albumId.isBlank()) return null to emptyList()
        val r = request("/albums/$albumId/with-tracks", "GET")
        if (r.code == 401 || r.code == 403) throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
        if (r.code !in 200..299) return null to emptyList()
        val obj = unwrapObject(r.body) ?: return null to emptyList()
        val volumes = obj.optJSONArray("volumes") ?: JSONArray()
        val library = fk?.library
        val fallbackAlbumTitle = obj.optString("title", "").trim()
        val fallbackArtists = extractArtistsLine(obj)
        val out = ArrayList<Pair<YmTrack, String>>()
        val seen = HashSet<String>()
        for (v in 0 until volumes.length()) {
            val disc = volumes.optJSONArray(v) ?: continue
            for (t in 0 until disc.length()) {
                val raw = disc.optJSONObject(t) ?: continue
                var tr = YmTrack.fromApiJson(raw) ?: continue
                if (tr.title.equals("Промокод Upgrade", ignoreCase = true)) continue
                if (tr.album.isBlank() && fallbackAlbumTitle.isNotEmpty()) {
                    tr = tr.copy(album = fallbackAlbumTitle, albumId = tr.albumId.ifBlank { albumId })
                }
                if ((tr.artists.isBlank() || tr.artists == "Неизвестный исполнитель") && fallbackArtists.isNotEmpty()) {
                    tr = tr.copy(artists = fallbackArtists)
                }
                if (seen.add(tr.id)) {
                    out.add(tr to raw.optString("pubDate", ""))
                }
            }
        }
        if (library == null) return obj to out.filter { it.first.available }
        val absent = library.albums[albumId].orEmpty().filter {
            it !in seen && library.needsMetadata(it)
        }
        val supplemental = absent.take(300).chunked(60).flatMap {
            runCatching { fetchMetadata(it) }.getOrDefault(emptyList())
        }
        val dates = out.associate { it.first.id to it.second }
        val tracks = library.merge(albumId, out.map { it.first } + supplemental, fallbackAlbumTitle,
            fallbackArtists, obj.optString("coverUri"))
        return obj to tracks.map { it to dates[it.id].orEmpty() }
    }

    private fun fetchPlaylistTracks(uid: String, kind: String, addTrack: (JSONObject?) -> Unit) {
        if (uid.isBlank() || kind.isBlank()) return
        try {
            val r = request("/users/$uid/playlists/$kind", "GET")
            if (r.code !in 200..299) return
            val obj = unwrapObject(r.body) ?: return
            val arr = obj.optJSONArray("tracks") ?: return
            for (i in 0 until arr.length()) {
                val item = arr.optJSONObject(i) ?: continue
                addTrack(item.optJSONObject("track") ?: item)
            }
        } catch (t: Throwable) {
            Log.w(TAG, "fetchPlaylistTracks($uid/$kind) failed: ${t.message}")
        }
    }

    private fun fetchArtistTracks(artistId: String, limit: Int, addTrack: (JSONObject?) -> Unit) {
        if (artistId.isBlank()) return
        try {
            val r = request("/artists/$artistId/tracks?page=0&pageSize=$limit", "GET")
            if (r.code !in 200..299) return
            val obj = unwrapObject(r.body) ?: return
            val arr = obj.optJSONArray("tracks") ?: return
            for (i in 0 until arr.length()) {
                addTrack(arr.optJSONObject(i))
            }
        } catch (t: Throwable) {
            Log.w(TAG, "fetchArtistTracks($artistId) failed: ${t.message}")
        }
    }

    /** Select one children's collection; never append unrelated tracks from mixed search. */
    fun kidsPlaylist(): Pair<String, List<YmTrack>> {
        val query = URLEncoder.encode("детская музыка", "UTF-8")
        val response = request("/search?text=$query&type=playlist&page=0&pageSize=20", "GET")
        if (response.code == 401 || response.code == 403)
            throw AuthException(response.code, "Требуется вход в Яндекс Музыку")
        if (response.code !in 200..299) throw Exception("Яндекс Музыка ответила HTTP " + response.code)
        val results = unwrapObject(response.body)?.optJSONObject("playlists")?.optJSONArray("results")
            ?: throw Exception("Яндекс Музыка не вернула детские подборки")
        val candidates = (0 until results.length()).mapNotNull { i ->
            val playlist = results.optJSONObject(i) ?: return@mapNotNull null
            val owner = playlist.optJSONObject("owner")
            val uid = owner?.optLong("uid", 0L)?.takeIf { it > 0 } ?: playlist.optLong("uid", 0L)
            val kind = playlist.optLong("kind", 0L)
            if (uid <= 0 || kind <= 0 || playlist.optBoolean("explicit")) return@mapNotNull null
            val title = playlist.optString("title").trim()
            val score = YandexMusicSearchPolicy.kidsPlaylistScore(title, owner?.optString("login") == "yamusic")
            if (score == 0) null else score to YmPlaylistInfo(uid.toString(), kind.toString(), title, 0)
        }.sortedByDescending { it.first }
        for ((_, playlist) in candidates.take(2)) {
            val tracks = linkedMapOf<String, YmTrack>()
            fetchPlaylistTracks(playlist.uid, playlist.kind) { item ->
                if (item == null || item.optBoolean("explicit") ||
                    item.optString("contentWarning").equals("explicit", ignoreCase = true)) return@fetchPlaylistTracks
                val track = YmTrack.fromApiJson(item) ?: return@fetchPlaylistTracks
                if (track.available) tracks.putIfAbsent(track.id, track)
            }
            if (tracks.isNotEmpty()) return playlist.title to tracks.values.toList()
        }
        throw Exception("Не удалось загрузить детскую подборку Яндекс Музыки")
    }

    fun searchTracks(
        query: String,
        limit: Int = 30,
        trackTitle: String = "",
        artist: String = "",
        forPlayback: Boolean = false
    ): List<YmTrack> {
        val rawQ = YandexMusicSearchPolicy.buildStructuredQuery(query, trackTitle, artist)
        if (rawQ.isEmpty()) return emptyList()
        val lowRaw = rawQ.lowercase()
        val wantsAlbum = lowRaw.contains("альбом") || lowRaw.contains("album")
        val wantsPlaylist = lowRaw.contains("плейлист") || lowRaw.contains("playlist") || lowRaw.contains("подборк")
        // "включи подкаст Куджи": play the podcast itself (newest episode first), not songs about it.
        // Whole words only: "выпускной" is a song, not an episode.
        val wantsPodcast = lowRaw.split(Regex("""[^\p{L}\p{N}]+""")).any {
            it.startsWith("подкаст") || it.startsWith("podcast") || it == "выпуск" || it == "выпуска" || it == "эпизод"
        }
        val wantsSpoken = YandexMusicSearchPolicy.wantsSpokenContent(rawQ)
        val wantsNewestFirst = YandexMusicSearchPolicy.wantsPodcastNewestFirst(rawQ)
        val wantsMyPlaylist = Regex("""\b(мой|моего|мою|мои|моих|свой|своего|свои)\s+плейлист""").containsMatchIn(lowRaw)
        val namedRecording = forPlayback && trackTitle.isNotBlank() && artist.isNotBlank()
        val explicitTrackHint = trackTitle.isNotBlank() ||
            Regex("""\b(трек|песню|песня|песни|композицию|композиция|сингл)\b""").containsMatchIn(lowRaw)

        val noiseWords = setOf(
            "включи", "поставь", "запусти", "найди", "сыграй", "играй", "слушать",
            "трек", "песню", "песня", "песни", "композицию", "композиция", "музыку", "музыка",
            "альбом", "album", "плейлист", "playlist", "подборку", "подборка", "группу", "группы", "исполнителя",
            "подкаст", "подкаста", "подкасты", "podcast", "выпуск", "выпуска", "эпизод"
        )
        val myPlaylistNoise = setOf("мой", "моего", "мою", "мои", "моих", "свой", "своего", "свои",
            "плейлиста", "плейлисты", "плейлистов")
        val podcastNoise = setOf("последний", "последнего", "свежий", "свежего", "новый", "нового")
        val cleanedTokens = rawQ
            .replace(Regex("""[«»"'.,!?()\[\]—–\-]"""), " ")
            .split(Regex("""\s+"""))
            .filter {
                it.isNotBlank() && it.lowercase() !in noiseWords &&
                    !(wantsPodcast && it.lowercase() in podcastNoise) &&
                    !(wantsMyPlaylist && it.lowercase() in myPlaylistNoise)
            }

        val cleanQ = if (cleanedTokens.isNotEmpty()) cleanedTokens.joinToString(" ") else rawQ
        val encQ = URLEncoder.encode(cleanQ, "UTF-8")

        val out = ArrayList<YmTrack>()
        val candidates = ArrayList<RankedTrackCandidate>()
        val bestTracks = ArrayList<YmTrack>()
        val seenIds = HashSet<String>()

        fun addTrack(tObj: JSONObject?, isBestTrack: Boolean = false, isUgc: Boolean = false, forcedType: String = "") {
            if (tObj == null) return
            val tr = parseMusicTrack(tObj) ?: return
            if (!tr.available || tr.title.equals("Промокод Upgrade", ignoreCase = true)) return
            val likesCount = tObj.optInt("likesCount", 0)
            val contentType = forcedType.ifBlank { tObj.optString("type", "") }
            val firstAlb = tObj.optJSONArray("albums")?.optJSONObject(0)
            val genre = firstAlb?.optString("genre", "").orEmpty().ifBlank {
                firstAlb?.optString("metaType", "").orEmpty().ifBlank {
                    firstAlb?.optString("type", "").orEmpty()
                }
            }
            if (isBestTrack && bestTracks.none { it.id == tr.id }) bestTracks.add(tr)
            if (seenIds.add(tr.id)) {
                out.add(tr)
                candidates.add(
                    RankedTrackCandidate(
                        track = tr,
                        isBestTrack = isBestTrack,
                        isUgc = isUgc,
                        likesCount = likesCount,
                        originalIndex = candidates.size,
                        contentType = contentType,
                        genre = genre
                    )
                )
            }
        }

        fun extractId(obj: JSONObject?): String = extractIdAny(obj)

        data class CollectionHit(
            val id: String,
            val title: String,
            val type: String,
            val metaType: String,
            val genre: String,
            val isBest: Boolean
        )

        var firstAlbumHit: CollectionHit? = null
        var firstPodcastHit: CollectionHit? = null
        var firstPlaylistUid = ""
        var firstPlaylistKind = ""
        var firstPlaylistTitle = ""
        var firstPlaylistIsBest = false
        var firstArtistId = ""
        var firstArtistName = ""
        var bestEntityType = ""

        fun recordAlbumHit(aObj: JSONObject?, isBest: Boolean, isPodcastEntity: Boolean) {
            if (aObj == null) return
            val id = extractId(aObj)
            if (id.isEmpty()) return
            val title = aObj.optString("title", "").trim()
            val (typ, metaType, genre) = albumMetaTuple(aObj)
            val hit = CollectionHit(
                id = id,
                title = title,
                type = if (isPodcastEntity && typ.isBlank()) "podcast" else typ,
                metaType = metaType,
                genre = genre,
                isBest = isBest
            )
            val spoken = isPodcastEntity || YandexMusicSearchPolicy.isSpokenMeta(hit.type, hit.metaType, hit.genre)
            if (spoken) {
                val cur = firstPodcastHit
                if (cur == null || (isBest && !cur.isBest) ||
                    YandexMusicSearchPolicy.titleMatchRatio(cleanQ, hit.title) >
                    YandexMusicSearchPolicy.titleMatchRatio(cleanQ, cur.title) + 0.15
                ) {
                    firstPodcastHit = hit
                }
            }
            val curAlb = firstAlbumHit
            if (curAlb == null || (isBest && !curAlb.isBest)) {
                firstAlbumHit = hit
            }
        }

        fun inspectItem(rawItem: JSONObject, isBest: Boolean) {
            val rawTyp = rawItem.optString("type", "")
            val container = if (rawTyp.startsWith("best_result_")) {
                rawItem.optJSONObject(rawTyp) ?: rawItem
            } else {
                rawItem
            }
            val typ = rawTyp.removePrefix("best_result_")
            if (isBest && bestEntityType.isEmpty() && typ.isNotEmpty() && typ != "wave") {
                bestEntityType = typ
            }
            when (typ) {
                "track" -> addTrack(container.optJSONObject("track") ?: container, isBestTrack = isBest, isUgc = false)
                "ugc_track" -> addTrack(container.optJSONObject("track") ?: container, isBestTrack = isBest, isUgc = true)
                "album" -> recordAlbumHit(container.optJSONObject("album") ?: container, isBest = isBest, isPodcastEntity = false)
                "playlist" -> {
                    val pObj = container.optJSONObject("playlist") ?: container
                    val owner = pObj.optJSONObject("owner")
                    val uid = owner?.optString("uid", "")?.ifBlank {
                        owner.optLong("uid", 0L).let { if (it > 0L) it.toString() else "" }
                    } ?: pObj.optString("uid", "")
                    val kind = pObj.optString("kind", "").ifBlank {
                        pObj.optLong("kind", 0L).let { if (it > 0L) it.toString() else "" }
                    }
                    if (uid.isNotEmpty() && kind.isNotEmpty() && (isBest || firstPlaylistUid.isEmpty())) {
                        firstPlaylistUid = uid
                        firstPlaylistKind = kind
                        firstPlaylistTitle = pObj.optString("title", "").trim()
                        firstPlaylistIsBest = isBest
                    }
                }
                "podcast", "audiobook" -> {
                    val aObj = container.optJSONObject("album")
                        ?: container.optJSONObject("podcast")
                        ?: container.optJSONObject("audiobook")
                        ?: container
                    recordAlbumHit(aObj, isBest = isBest, isPodcastEntity = true)
                }
                "podcast_episode" -> addTrack(
                    container.optJSONObject("track") ?: container,
                    isBestTrack = isBest,
                    forcedType = "podcast-episode"
                )
                "artist" -> {
                    val arObj = container.optJSONObject("artist") ?: container
                    val id = extractId(arObj)
                    val name = arObj.optString("name", "").trim()
                    if (id.isNotEmpty() && (isBest || firstArtistId.isEmpty())) {
                        firstArtistId = id
                        if (name.isNotEmpty()) firstArtistName = name
                    }
                }
                else -> {
                    if (container.has("track")) addTrack(container.optJSONObject("track"), isBestTrack = isBest)
                }
            }
        }

        // "Мой плейлист X": the account's own playlist whose title best matches the rest of the query.
        if (wantsMyPlaylist && hasToken()) {
            try {
                var acct = getCachedAccount()
                if (!acct.loggedIn) acct = refreshAccount()
                val mine = getUserPlaylists(acct.uid)
                val q = cleanedTokens.joinToString(" ").lowercase().trim()
                val pick = when {
                    mine.isEmpty() -> null
                    q.isEmpty() -> mine.first()
                    else -> mine.maxByOrNull { pl ->
                        val t = pl.title.lowercase()
                        when {
                            t == q -> 1000
                            t.contains(q) || q.contains(t) -> 500 + minOf(t.length, q.length)
                            else -> q.split(" ").count { it.length >= 2 && t.contains(it) } * 10
                        }
                    }?.takeIf { pl ->
                        val t = pl.title.lowercase()
                        t == q || t.contains(q) || q.contains(t) || q.split(" ").any { it.length >= 2 && t.contains(it) }
                    }
                }
                if (pick != null) {
                    val tracks = getPlaylistTracks(pick.uid, pick.kind)
                    if (tracks.isNotEmpty()) return tracks
                }
            } catch (ae: AuthException) {
                throw ae
            } catch (t: Throwable) {
                Log.w(TAG, "my playlist lookup failed: ${t.message}")
            }
        }

        // Primary: instant mixed search across ALL entity types including podcasts, audiobooks & fairy tales
        try {
            val types = if (wantsPodcast) {
                "podcast,podcast_episode,album"
            } else {
                "track,ugc_track,album,playlist,artist,podcast,podcast_episode"
            }
            val url = "/search/instant/mixed?text=$encQ&type=$types" +
                "&withLikesCount=true&page=0&pageSize=$limit&withBestResults=true"
            val r = request(url, "GET")
            if (r.code == 401 || r.code == 403) {
                throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
            }
            if (r.code in 200..299) {
                val obj = unwrapObject(r.body)
                if (obj != null) {
                    val best = obj.optJSONArray("bestResults")
                    if (best != null) {
                        for (i in 0 until best.length()) {
                            best.optJSONObject(i)?.let { inspectItem(it, isBest = true) }
                        }
                    }
                    val res = obj.optJSONArray("results")
                    if (res != null) {
                        for (i in 0 until res.length()) {
                            res.optJSONObject(i)?.let { inspectItem(it, isBest = false) }
                        }
                    }
                }
            }
        } catch (ae: AuthException) {
            throw ae
        } catch (t: Throwable) {
            Log.w(TAG, "search/instant/mixed failed: ${t.message}")
        }

        // Classic /search?type=all surfaces fairy tales, audiobooks & podcasts in `best`, `podcasts`,
        // `podcast_episodes` and `albums` when instant/mixed misses them.
        val hasSpokenTrack = candidates.any {
            YandexMusicSearchPolicy.isSpokenMeta(it.contentType, "", it.genre)
        }
        val matchRecording = forPlayback && !wantsAlbum && !wantsPlaylist &&
            (!wantsSpoken || namedRecording) && !wantsPodcast
        val needClassicAll = out.size < 3 ||
            (matchRecording && YandexMusicSearchPolicy.songMatch(rawQ, trackTitle, artist, out) < 0) ||
            ((wantsSpoken || wantsPodcast) && firstPodcastHit == null && !hasSpokenTrack)
        if (needClassicAll) {
            try {
                val url = "/search?text=$encQ&type=all&page=0&pageSize=$limit"
                val r = request(url, "GET")
                if (r.code == 401 || r.code == 403) {
                    throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
                }
                if (r.code in 200..299) {
                    val obj = unwrapObject(r.body)
                    val bestObj = obj?.optJSONObject("best")
                    if (bestObj != null) {
                        val bType = bestObj.optString("type", "")
                        val bRes = bestObj.optJSONObject("result")
                        if (bRes != null) {
                            if (bestEntityType.isEmpty() && bType.isNotEmpty()) bestEntityType = bType
                            when (bType) {
                                "podcast", "audiobook" -> recordAlbumHit(bRes, isBest = true, isPodcastEntity = true)
                                "album" -> recordAlbumHit(bRes, isBest = true, isPodcastEntity = false)
                                "podcast_episode" -> addTrack(bRes, isBestTrack = true, forcedType = "podcast-episode")
                                "track" -> addTrack(bRes, isBestTrack = true)
                                "playlist" -> {
                                    val uid = bRes.optJSONObject("owner")?.optString("uid", "") ?: ""
                                    val kind = bRes.optString("kind", "").ifBlank {
                                        bRes.optLong("kind", 0L).let { if (it > 0L) it.toString() else "" }
                                    }
                                    if (uid.isNotEmpty() && kind.isNotEmpty() && firstPlaylistUid.isEmpty()) {
                                        firstPlaylistUid = uid
                                        firstPlaylistKind = kind
                                    }
                                }
                            }
                        }
                    }
                    val podcasts = obj?.optJSONObject("podcasts")?.optJSONArray("results")
                    if (podcasts != null) {
                        for (i in 0 until minOf(podcasts.length(), 5)) {
                            recordAlbumHit(podcasts.optJSONObject(i), isBest = false, isPodcastEntity = true)
                        }
                    }
                    val episodes = obj?.optJSONObject("podcast_episodes")?.optJSONArray("results")
                    if (episodes != null) {
                        for (i in 0 until episodes.length()) {
                            addTrack(episodes.optJSONObject(i), forcedType = "podcast-episode")
                        }
                    }
                    val albums = obj?.optJSONObject("albums")?.optJSONArray("results")
                    if (albums != null) {
                        for (i in 0 until minOf(albums.length(), 5)) {
                            recordAlbumHit(albums.optJSONObject(i), isBest = false, isPodcastEntity = false)
                        }
                    }
                    val playlists = obj?.optJSONObject("playlists")?.optJSONArray("results")
                    if (playlists != null && playlists.length() > 0 && firstPlaylistUid.isEmpty()) {
                        val pObj = playlists.optJSONObject(0)
                        val uid = pObj?.optJSONObject("owner")?.optString("uid", "") ?: ""
                        val kind = pObj?.optString("kind", "").orEmpty().ifBlank {
                            pObj?.optLong("kind", 0L)?.let { if (it > 0L) it.toString() else "" } ?: ""
                        }
                        if (uid.isNotEmpty() && kind.isNotEmpty()) {
                            firstPlaylistUid = uid
                            firstPlaylistKind = kind
                        }
                    }
                    val tracks = obj?.optJSONObject("tracks")?.optJSONArray("results")
                    if (tracks != null) {
                        for (i in 0 until tracks.length()) {
                            addTrack(tracks.optJSONObject(i))
                        }
                    }
                }
            } catch (ae: AuthException) {
                throw ae
            } catch (t: Throwable) {
                Log.w(TAG, "classic /search failed: ${t.message}")
            }
        }

        if (bestTracks.isNotEmpty()) {
            val merged = ArrayList<YmTrack>(out.size)
            val mergedIds = HashSet<String>()
            for (tr in bestTracks) if (mergedIds.add(tr.id)) merged.add(tr)
            for (tr in out) if (mergedIds.add(tr.id)) merged.add(tr)
            out.clear()
            out.addAll(merged)
            seenIds.clear()
            seenIds.addAll(mergedIds)
        }

        val normCleanQ = cleanQ.lowercase().replace(Regex("""\s+"""), " ").trim()
        val normArtistName = firstArtistName.lowercase().replace(Regex("""\s+"""), " ").trim()
        val isPureArtistQuery = !explicitTrackHint && !wantsSpoken &&
            normArtistName.isNotEmpty() && normCleanQ == normArtistName

        // Podcasts, audiobooks & fairy-tale collections (e.g. "Машкины страшилки"):
        // expand the matching spoken collection instead of playing an unrelated rap/music track!
        val topCand = candidates.firstOrNull()
        val preferredSpokenCol = firstPodcastHit ?: firstAlbumHit?.takeIf {
            YandexMusicSearchPolicy.isSpokenMeta(it.type, it.metaType, it.genre) ||
                YandexMusicSearchPolicy.wantsSpokenContent(it.title)
        }
        val expandSpokenCol = preferredSpokenCol != null && (
            wantsPodcast ||
                YandexMusicSearchPolicy.shouldPreferCollection(
                    query = cleanQ,
                    collectionTitle = preferredSpokenCol.title,
                    collectionType = preferredSpokenCol.type,
                    collectionMetaType = preferredSpokenCol.metaType,
                    collectionGenre = preferredSpokenCol.genre,
                    isBest = preferredSpokenCol.isBest,
                    topTrackTitle = topCand?.track?.title ?: "",
                    topTrackContentType = topCand?.contentType ?: "",
                    topTrackGenre = topCand?.genre ?: "",
                    explicitTrackHint = explicitTrackHint
                )
            )
        if (expandSpokenCol && preferredSpokenCol != null) {
            val (_, episodes) = try {
                fetchAlbumWithTracksFull(preferredSpokenCol.id)
            } catch (ae: AuthException) {
                throw ae
            } catch (t: Throwable) {
                Log.w(TAG, "fetchAlbumWithTracksFull(${preferredSpokenCol.id}) failed: ${t.message}")
                null to emptyList()
            }
            if (episodes.isNotEmpty()) {
                val ordered = if (wantsNewestFirst && episodes.any { it.second.isNotEmpty() }) {
                    episodes.sortedByDescending { it.second }
                } else {
                    episodes
                }
                return ordered.map { it.first }
            }
        }
        if (wantsPodcast && out.isNotEmpty()) return out

        val firstAlbumId = firstAlbumHit?.id ?: ""
        // Expand best album / playlist / artist when explicitly requested, when Yandex marks it best
        // with a strong match, or as fallback when no tracks matched.
        val allowBestCollectionOverride = wantsAlbum || wantsPlaylist || out.isEmpty() ||
            (firstAlbumHit != null && YandexMusicSearchPolicy.shouldPreferCollection(
                query = cleanQ,
                collectionTitle = firstAlbumHit!!.title,
                collectionType = firstAlbumHit!!.type,
                collectionMetaType = firstAlbumHit!!.metaType,
                collectionGenre = firstAlbumHit!!.genre,
                isBest = firstAlbumHit!!.isBest,
                topTrackTitle = topCand?.track?.title ?: "",
                topTrackContentType = topCand?.contentType ?: "",
                topTrackGenre = topCand?.genre ?: "",
                explicitTrackHint = explicitTrackHint
            )) ||
            (firstPlaylistUid.isNotEmpty() && firstPlaylistTitle.isNotEmpty() &&
                YandexMusicSearchPolicy.shouldPreferCollection(
                    query = cleanQ,
                    collectionTitle = firstPlaylistTitle,
                    isBest = firstPlaylistIsBest || bestEntityType == "playlist",
                    topTrackTitle = topCand?.track?.title ?: "",
                    topTrackContentType = topCand?.contentType ?: "",
                    topTrackGenre = topCand?.genre ?: "",
                    explicitTrackHint = explicitTrackHint
                ))
        if ((wantsAlbum || (allowBestCollectionOverride && (bestEntityType == "album" || firstAlbumHit?.isBest == true))) &&
            firstAlbumId.isNotEmpty() && !explicitTrackHint
        ) {
            val albumTracks = runCatching { fetchAlbumWithTracksFull(firstAlbumId).second.map { it.first } }
                .getOrDefault(emptyList())
            if (albumTracks.isNotEmpty()) {
                if (wantsAlbum) return albumTracks
                val merged = ArrayList<YmTrack>(albumTracks.size + out.size)
                val mergedIds = HashSet<String>()
                for (tr in albumTracks) if (mergedIds.add(tr.id)) merged.add(tr)
                for (tr in out) if (mergedIds.add(tr.id)) merged.add(tr)
                out.clear()
                out.addAll(merged)
                seenIds.clear()
                seenIds.addAll(mergedIds)
            }
        } else if ((wantsPlaylist || (allowBestCollectionOverride && bestEntityType == "playlist")) && firstPlaylistUid.isNotEmpty() && !explicitTrackHint) {
            val plTracks = ArrayList<YmTrack>()
            val plSeen = HashSet<String>()
            fetchPlaylistTracks(firstPlaylistUid, firstPlaylistKind) { tObj ->
                val tr = parseMusicTrack(tObj ?: return@fetchPlaylistTracks) ?: return@fetchPlaylistTracks
                if (tr.available && plSeen.add(tr.id)) plTracks.add(tr)
            }
            if (plTracks.isNotEmpty()) {
                return plTracks
            }
        } else if (firstArtistId.isNotEmpty() && !explicitTrackHint && !wantsAlbum && !wantsPlaylist &&
            (isPureArtistQuery || (!forPlayback && bestEntityType == "artist" && out.isEmpty()))
        ) {
            val artistTracks = ArrayList<YmTrack>()
            val artistSeen = HashSet<String>()
            fetchArtistTracks(firstArtistId, limit) { tObj ->
                val tr = parseMusicTrack(tObj ?: return@fetchArtistTracks) ?: return@fetchArtistTracks
                if (tr.available && artistSeen.add(tr.id)) artistTracks.add(tr)
            }
            val sameArtistFromSearch = if (normArtistName.isNotEmpty()) {
                out.filter { it.artists.lowercase().contains(normArtistName) }
            } else {
                emptyList()
            }
            if (artistTracks.isNotEmpty() || sameArtistFromSearch.isNotEmpty()) {
                val merged = ArrayList<YmTrack>(artistTracks.size + sameArtistFromSearch.size)
                val mergedIds = HashSet<String>()
                for (tr in artistTracks) if (mergedIds.add(tr.id)) merged.add(tr)
                for (tr in sameArtistFromSearch) if (mergedIds.add(tr.id)) merged.add(tr)
                out.clear()
                out.addAll(merged)
                seenIds.clear()
                seenIds.addAll(mergedIds)
            }
        }

        if (!wantsAlbum && !wantsPlaylist && !wantsSpoken && !isPureArtistQuery) {
            val restored = fk?.library?.search(cleanQ).orEmpty()
            for (tr in restored) if (seenIds.add(tr.id)) out.add(tr)
        }
        if (!wantsAlbum && !wantsPlaylist && !isPureArtistQuery && out.size > 1) {
            val byId = candidates.associateBy { it.track.id }
            val toRank = out.mapIndexed { idx, tr ->
                byId[tr.id]?.copy(originalIndex = idx)
                    ?: RankedTrackCandidate(track = tr, originalIndex = idx)
            }
            val ranked = YandexMusicSearchPolicy.rankCandidates(
                toRank,
                rawQuery = rawQ,
                hintTitle = trackTitle,
                hintArtist = artist
            )
            out.clear()
            val lib = fk?.library
            out.addAll(ranked.sortedByDescending { it.restored && lib?.exact(it, cleanQ) == true })
        }

        if (matchRecording && !isPureArtistQuery) {
            return YandexMusicSearchPolicy.chooseRecording(rawQ, trackTitle, artist, out)
        }
        return out
    }

    /**
     * Structured multi-category catalog search for the Yandex Music specialist agent.
     * Returns compact JSON across tracks, podcasts, podcast episodes, audiobooks/albums, playlists, and artists
     * with exact IDs, content types, metaTypes, genres, durations, and likesCount.
     */
    fun searchCatalogForAgent(query: String, type: String = "all", limit: Int = 8, tvImages: Boolean = false): JSONObject {
        val cleanQ = query.trim()
        if (cleanQ.isEmpty()) {
            return JSONObject().put("ok", false).put("error", "Пустой поисковый запрос")
        }
        val cappedLimit = limit.coerceIn(3, 15)
        val normType = when (type.trim().lowercase()) {
            "track", "tracks" -> "track"
            "album", "albums" -> "album"
            "podcast", "podcasts", "audiobook" -> "podcast"
            "podcast_episode", "episode", "episodes" -> "podcast_episode"
            "playlist", "playlists" -> "playlist"
            "artist", "artists" -> "artist"
            else -> "all"
        }
        val encQ = URLEncoder.encode(cleanQ, "UTF-8")

        val podcastsOut = LinkedHashMap<String, JSONObject>()
        val episodesOut = LinkedHashMap<String, JSONObject>()
        val albumsOut = LinkedHashMap<String, JSONObject>()
        val tracksOut = LinkedHashMap<String, JSONObject>()
        val playlistsOut = LinkedHashMap<String, JSONObject>()
        val artistsOut = LinkedHashMap<String, JSONObject>()
        var bestOut: JSONObject? = null

        fun summarizeAlbum(aObj: JSONObject, forcedKind: String = ""): JSONObject? {
            val id = extractIdAny(aObj)
            if (id.isEmpty()) return null
            val (typ, metaType, genre) = albumMetaTuple(aObj)
            val o = JSONObject()
                .put("id", id)
                .put("title", aObj.optString("title", "").take(120))
                .put("artist", extractArtistsLine(aObj).take(90))
                .put("trackCount", aObj.optInt("trackCount", 0))
                .apply { if (tvImages) put("art", extractAnyCoverUrl(aObj, 300)) }
            if (forcedKind.isNotEmpty()) o.put("kind", forcedKind)
            if (typ.isNotEmpty()) o.put("type", typ)
            if (metaType.isNotEmpty()) o.put("metaType", metaType)
            if (genre.isNotEmpty()) o.put("genre", genre)
            val year = aObj.optInt("year", 0)
            if (year > 0) o.put("year", year)
            val desc = aObj.optString("shortDescription", "").ifBlank { aObj.optString("description", "") }.trim()
            if (desc.isNotEmpty()) o.put("description", desc.take(140))
            return o
        }

        fun summarizeTrack(tObj: JSONObject, isUgc: Boolean = false, forcedType: String = ""): JSONObject? {
            val tr = parseMusicTrack(tObj) ?: return null
            if (!tr.available || tr.title.equals("Промокод Upgrade", ignoreCase = true)) return null
            val firstAlb = tObj.optJSONArray("albums")?.optJSONObject(0)
            val (albType, albMeta, genre) = albumMetaTuple(firstAlb)
            val tType = forcedType.ifBlank { tObj.optString("type", "") }
            val o = JSONObject()
                .put("id", tr.id)
                .put("title", tr.displayTitle.take(120))
                .put("restored", tr.restored)
                .put("artist", tr.artists.take(90))
                .apply { if (tvImages) put("art", extractAnyCoverUrl(tObj, 300) .ifBlank { tr.coverUri }) }
                .put("durationSec", (tr.durationMs / 1000L).coerceAtLeast(0L))
            if (tr.album.isNotEmpty()) o.put("album", tr.album.take(90))
            if (tr.albumId.isNotEmpty()) o.put("albumId", tr.albumId)
            if (tType.isNotEmpty()) o.put("type", tType)
            val effectiveMeta = albMeta.ifBlank { albType }
            if (effectiveMeta.isNotEmpty()) o.put("metaType", effectiveMeta)
            if (genre.isNotEmpty()) o.put("genre", genre)
            val likes = tObj.optInt("likesCount", 0)
            if (likes > 0) o.put("likes", likes)
            if (isUgc) o.put("isUgc", true)
            val pub = tObj.optString("pubDate", "").take(19)
            if (pub.isNotEmpty()) o.put("pubDate", pub)
            return o
        }

        fun summarizePlaylist(pObj: JSONObject): JSONObject? {
            val owner = pObj.optJSONObject("owner")
            val uid = owner?.optString("uid", "")?.ifBlank {
                owner.optLong("uid", 0L).let { if (it > 0L) it.toString() else "" }
            } ?: pObj.optString("uid", "")
            val kind = pObj.optString("kind", "").ifBlank {
                pObj.optLong("kind", 0L).let { if (it > 0L) it.toString() else "" }
            }
            if (uid.isEmpty() || kind.isEmpty()) return null
            return JSONObject()
                .put("uid", uid)
                .put("kind", kind)
                .put("title", pObj.optString("title", "").take(120))
                .put("owner", owner?.optString("name", "").orEmpty().ifBlank { owner?.optString("login", "").orEmpty() }.take(60))
                .apply { if (tvImages) put("art", extractAnyCoverUrl(pObj, 300)) }
                .put("trackCount", pObj.optInt("trackCount", 0))
        }

        fun summarizeArtist(arObj: JSONObject): JSONObject? {
            val id = extractIdAny(arObj)
            if (id.isEmpty()) return null
            val o = JSONObject()
                .put("id", id)
                .put("name", arObj.optString("name", "").take(90))
                .apply { if (tvImages) put("art", extractAnyCoverUrl(arObj, 300)) }
            val genres = arObj.optJSONArray("genres")
            if (genres != null && genres.length() > 0) {
                val ga = JSONArray()
                for (i in 0 until minOf(genres.length(), 4)) ga.put(genres.optString(i, ""))
                o.put("genres", ga)
            }
            return o
        }

        fun ingestAlbum(aObj: JSONObject?, isPodcast: Boolean) {
            if (aObj == null) return
            val sum = summarizeAlbum(aObj, if (isPodcast) "podcast" else "") ?: return
            val id = sum.optString("id")
            val spoken = isPodcast || YandexMusicSearchPolicy.isSpokenMeta(
                sum.optString("type"), sum.optString("metaType"), sum.optString("genre")
            )
            if (spoken) {
                if (podcastsOut.size < cappedLimit) podcastsOut.putIfAbsent(id, sum)
            } else {
                if (albumsOut.size < cappedLimit) albumsOut.putIfAbsent(id, sum)
            }
        }

        fun ingestTrack(tObj: JSONObject?, isUgc: Boolean = false, isEpisode: Boolean = false) {
            if (tObj == null) return
            val sum = summarizeTrack(tObj, isUgc, if (isEpisode) "podcast-episode" else "") ?: return
            val id = sum.optString("id")
            val ep = isEpisode || YandexMusicSearchPolicy.isSpokenMeta(sum.optString("type"), "", "")
            if (ep) {
                if (episodesOut.size < cappedLimit) episodesOut.putIfAbsent(id, sum)
            } else {
                val existing = tracksOut[id]
                if (existing == null) {
                    if (tracksOut.size < cappedLimit) tracksOut[id] = sum
                } else if (sum.optInt("likes", 0) > existing.optInt("likes", 0)) {
                    existing.put("likes", sum.optInt("likes", 0))
                }
            }
        }

        // 1) Classic /search?type=... (canonical Yandex Music catalog including podcasts, episodes, audiobooks, fairy tales)
        val rClassic = request("/search?text=$encQ&type=$normType&page=0&pageSize=$cappedLimit", "GET")
        if (rClassic.code == 401 || rClassic.code == 403) {
            throw AuthException(rClassic.code, "Требуется вход в Яндекс Музыку")
        }
        if (rClassic.code in 200..299) {
            val obj = unwrapObject(rClassic.body)
            val bestObj = obj?.optJSONObject("best")
            if (bestObj != null) {
                val bType = bestObj.optString("type", "")
                val bRes = bestObj.optJSONObject("result")
                if (bRes != null) {
                    bestOut = when (bType) {
                        "podcast", "audiobook" -> summarizeAlbum(bRes, bType)
                        "album" -> summarizeAlbum(bRes, "album")
                        "podcast_episode" -> summarizeTrack(bRes, forcedType = "podcast-episode")?.put("kind", "podcast_episode")
                        "track" -> summarizeTrack(bRes)?.put("kind", "track")
                        "playlist" -> summarizePlaylist(bRes)?.put("kind", "playlist")
                        "artist" -> summarizeArtist(bRes)?.put("kind", "artist")
                        else -> null
                    }
                    when (bType) {
                        "podcast", "audiobook" -> ingestAlbum(bRes, isPodcast = true)
                        "album" -> ingestAlbum(bRes, isPodcast = false)
                        "podcast_episode" -> ingestTrack(bRes, isEpisode = true)
                        "track" -> ingestTrack(bRes)
                    }
                }
            }
            obj?.optJSONObject("podcasts")?.optJSONArray("results")?.let { arr ->
                for (i in 0 until arr.length()) ingestAlbum(arr.optJSONObject(i), isPodcast = true)
            }
            obj?.optJSONObject("podcast_episodes")?.optJSONArray("results")?.let { arr ->
                for (i in 0 until arr.length()) ingestTrack(arr.optJSONObject(i), isEpisode = true)
            }
            obj?.optJSONObject("albums")?.optJSONArray("results")?.let { arr ->
                for (i in 0 until arr.length()) ingestAlbum(arr.optJSONObject(i), isPodcast = false)
            }
            obj?.optJSONObject("tracks")?.optJSONArray("results")?.let { arr ->
                for (i in 0 until arr.length()) ingestTrack(arr.optJSONObject(i))
            }
            obj?.optJSONObject("playlists")?.optJSONArray("results")?.let { arr ->
                for (i in 0 until arr.length()) {
                    val p = arr.optJSONObject(i)?.let { summarizePlaylist(it) } ?: continue
                    val key = "${p.optString("uid")}:${p.optString("kind")}"
                    if (playlistsOut.size < cappedLimit) playlistsOut.putIfAbsent(key, p)
                }
            }
            obj?.optJSONObject("artists")?.optJSONArray("results")?.let { arr ->
                for (i in 0 until arr.length()) {
                    val ar = arr.optJSONObject(i)?.let { summarizeArtist(it) } ?: continue
                    if (artistsOut.size < cappedLimit) artistsOut.putIfAbsent(ar.optString("id"), ar)
                }
            }
        }

        // 2) Enrich with instant/mixed when type=="all" for likesCount, UGC flags, and instant bestResults
        if (normType == "all") {
            try {
                val url = "/search/instant/mixed?text=$encQ&type=track,ugc_track,album,playlist,artist,podcast,podcast_episode" +
                    "&withLikesCount=true&page=0&pageSize=$cappedLimit&withBestResults=true"
                val rMix = request(url, "GET")
                if (rMix.code in 200..299) {
                    val obj = unwrapObject(rMix.body)
                    fun walkArr(arr: JSONArray?, isBest: Boolean) {
                        if (arr == null) return
                        for (i in 0 until arr.length()) {
                            val item = arr.optJSONObject(i) ?: continue
                            val rawTyp = item.optString("type", "")
                            val cont = if (rawTyp.startsWith("best_result_")) item.optJSONObject(rawTyp) ?: item else item
                            val typ = rawTyp.removePrefix("best_result_")
                            when (typ) {
                                "track" -> {
                                    val tObj = cont.optJSONObject("track") ?: cont
                                    ingestTrack(tObj, isUgc = false)
                                    if (isBest && bestOut == null) bestOut = summarizeTrack(tObj)?.put("kind", "track")
                                }
                                "ugc_track" -> ingestTrack(cont.optJSONObject("track") ?: cont, isUgc = true)
                                "podcast", "audiobook" -> {
                                    val aObj = cont.optJSONObject("album") ?: cont.optJSONObject("podcast") ?: cont
                                    ingestAlbum(aObj, isPodcast = true)
                                    if (isBest && bestOut == null) bestOut = summarizeAlbum(aObj, typ)
                                }
                                "podcast_episode" -> {
                                    val eObj = cont.optJSONObject("track") ?: cont
                                    ingestTrack(eObj, isEpisode = true)
                                    if (isBest && bestOut == null) bestOut = summarizeTrack(eObj, forcedType = "podcast-episode")?.put("kind", "podcast_episode")
                                }
                                "album" -> {
                                    val aObj = cont.optJSONObject("album") ?: cont
                                    ingestAlbum(aObj, isPodcast = false)
                                    if (isBest && bestOut == null) bestOut = summarizeAlbum(aObj, "album")
                                }
                                "playlist" -> {
                                    val pObj = cont.optJSONObject("playlist") ?: cont
                                    summarizePlaylist(pObj)?.let { p ->
                                        val key = "${p.optString("uid")}:${p.optString("kind")}"
                                        if (playlistsOut.size < cappedLimit) playlistsOut.putIfAbsent(key, p)
                                        if (isBest && bestOut == null) bestOut = JSONObject(p.toString()).put("kind", "playlist")
                                    }
                                }
                                "artist" -> {
                                    val arObj = cont.optJSONObject("artist") ?: cont
                                    summarizeArtist(arObj)?.let { ar ->
                                        if (artistsOut.size < cappedLimit) artistsOut.putIfAbsent(ar.optString("id"), ar)
                                        if (isBest && bestOut == null) bestOut = JSONObject(ar.toString()).put("kind", "artist")
                                    }
                                }
                            }
                        }
                    }
                    walkArr(obj?.optJSONArray("bestResults"), isBest = true)
                    walkArr(obj?.optJSONArray("results"), isBest = false)
                }
            } catch (t: Throwable) {
                Log.w(TAG, "searchCatalogForAgent instant/mixed enrich failed: ${t.message}")
            }
        }

        if (normType == "track" || normType == "all") {
            val matches = fk?.library?.search(cleanQ).orEmpty()
            if (matches.isNotEmpty()) {
                val summaries = matches.map { tr ->
                    JSONObject().put("id", tr.id).put("title", tr.displayTitle).put("restored", true)
                        .put("artist", tr.artists).put("albumId", tr.albumId).put("album", tr.album)
                        .put("durationSec", tr.durationMs / 1000).put("type", "track")
                }
                val exact = matches.indexOfFirst { fk?.library?.exact(it, cleanQ) == true }
                if (exact >= 0) bestOut = summaries[exact].put("kind", "track")
                val rows = tracksOut.values.toList()
                tracksOut.clear()
                for (item in (if (exact >= 0) summaries + rows else rows + summaries)) {
                    if (tracksOut.size < cappedLimit) tracksOut.putIfAbsent(item.getString("id"), item)
                }
            }
        }
        if ((normType == "track" || normType == "all") && tracksOut.size > 1) {
            val rawRows = tracksOut.values.toList()
            val cands = rawRows.mapIndexed { idx, row ->
                val tr = YmTrack(
                    id = row.optString("id"),
                    realId = row.optString("id"),
                    title = row.optString("title"),
                    artists = row.optString("artist"),
                    album = row.optString("album"),
                    albumId = row.optString("albumId"),
                    durationMs = row.optLong("durationSec", 0L) * 1000L,
                    coverUri = ""
                )
                RankedTrackCandidate(
                    track = tr,
                    isBestTrack = bestOut?.optString("id") == tr.id,
                    isUgc = row.optBoolean("isUgc", false),
                    likesCount = row.optInt("likes", 0),
                    originalIndex = idx,
                    contentType = row.optString("type", ""),
                    genre = row.optString("genre", "")
                )
            }
            val rankedIds = YandexMusicSearchPolicy.rankCandidates(cands, rawQuery = cleanQ).map { it.id }
            val byId = rawRows.associateBy { it.optString("id") }
            tracksOut.clear()
            for (rid in rankedIds) {
                byId[rid]?.let { tracksOut[rid] = it }
            }
        }
        val out = JSONObject()
            .put("ok", true)
            .put("query", cleanQ)
            .put("type", normType)
            .put("hasAuth", hasToken())
        if (bestOut != null) out.put("best", bestOut)
        if (podcastsOut.isNotEmpty()) out.put("podcasts", JSONArray(podcastsOut.values.toList()))
        if (episodesOut.isNotEmpty()) out.put("podcastEpisodes", JSONArray(episodesOut.values.toList()))
        if (albumsOut.isNotEmpty()) out.put("albums", JSONArray(albumsOut.values.toList()))
        if (tracksOut.isNotEmpty()) out.put("tracks", JSONArray(tracksOut.values.toList()))
        if (playlistsOut.isNotEmpty()) out.put("playlists", JSONArray(playlistsOut.values.toList()))
        if (artistsOut.isNotEmpty()) out.put("artists", JSONArray(artistsOut.values.toList()))
        return out
    }

    /**
     * Inspects tracks/episodes of a specific album, podcast, audiobook, playlist, artist, user's playlists, or liked tracks.
     */
    fun getCollectionForAgent(kind: String, id: String = "", uid: String = "", limit: Int = 30): JSONObject {
        val normKind = kind.trim().lowercase()
        val capped = limit.coerceIn(1, 50)
        return when (normKind) {
            "album", "podcast", "audiobook" -> {
                if (id.isBlank()) return JSONObject().put("ok", false).put("error", "Укажите id альбома/подкаста")
                val (aObj, items) = fetchAlbumWithTracksFull(id.trim())
                if (aObj == null && items.isEmpty()) {
                    return JSONObject().put("ok", false).put("error", "Коллекция id=$id не найдена")
                }
                val (typ, metaType, genre) = albumMetaTuple(aObj)
                val arr = JSONArray()
                for ((idx, pair) in items.take(capped).withIndex()) {
                    val (tr, pubDate) = pair
                    val it = JSONObject()
                        .put("index", idx)
                        .put("id", tr.id)
                        .put("title", tr.displayTitle.take(120))
                        .put("restored", tr.restored)
                        .put("artist", tr.artists.take(80))
                        .put("durationSec", (tr.durationMs / 1000L).coerceAtLeast(0L))
                    if (pubDate.isNotEmpty()) it.put("pubDate", pubDate.take(19))
                    arr.put(it)
                }
                JSONObject()
                    .put("ok", true)
                    .put("kind", normKind)
                    .put("id", id.trim())
                    .put("title", aObj?.optString("title", "").orEmpty().take(120))
                    .put("artist", extractArtistsLine(aObj).take(90))
                    .put("type", typ)
                    .put("metaType", metaType)
                    .put("genre", genre)
                    .put("totalCount", items.size)
                    .put("items", arr)
            }
            "playlist" -> {
                val (pUid, pKind) = if (uid.isBlank() && id.contains(":")) {
                    id.substringBefore(":") to id.substringAfter(":")
                } else {
                    uid.trim() to id.trim()
                }
                if (pUid.isBlank() || pKind.isBlank()) {
                    return JSONObject().put("ok", false).put("error", "Укажите uid и kind (id) плейлиста")
                }
                val tracks = getPlaylistTracks(pUid, pKind)
                val arr = JSONArray()
                for ((idx, tr) in tracks.take(capped).withIndex()) {
                    arr.put(
                        JSONObject()
                            .put("index", idx)
                            .put("id", tr.id)
                            .put("title", tr.displayTitle.take(120))
                            .put("restored", tr.restored)
                            .put("artist", tr.artists.take(80))
                            .put("durationSec", (tr.durationMs / 1000L).coerceAtLeast(0L))
                    )
                }
                JSONObject()
                    .put("ok", true)
                    .put("kind", "playlist")
                    .put("uid", pUid)
                    .put("id", pKind)
                    .put("totalCount", tracks.size)
                    .put("items", arr)
            }
            "artist" -> {
                if (id.isBlank()) return JSONObject().put("ok", false).put("error", "Укажите id исполнителя")
                val tracks = ArrayList<YmTrack>()
                val seen = HashSet<String>()
                fetchArtistTracks(id.trim(), capped) { tObj ->
                    val tr = parseMusicTrack(tObj ?: return@fetchArtistTracks) ?: return@fetchArtistTracks
                    if (tr.available && seen.add(tr.id)) tracks.add(tr)
                }
                val arr = JSONArray()
                for ((idx, tr) in tracks.withIndex()) {
                    arr.put(
                        JSONObject()
                            .put("index", idx)
                            .put("id", tr.id)
                            .put("title", tr.displayTitle.take(120))
                            .put("restored", tr.restored)
                            .put("artist", tr.artists.take(80))
                            .put("album", tr.album.take(80))
                            .put("durationSec", (tr.durationMs / 1000L).coerceAtLeast(0L))
                    )
                }
                JSONObject()
                    .put("ok", true)
                    .put("kind", "artist")
                    .put("id", id.trim())
                    .put("totalCount", tracks.size)
                    .put("items", arr)
            }
            "my_playlists" -> {
                if (!hasToken()) throw AuthException(401, "Требуется вход в Яндекс Музыку")
                var acct = getCachedAccount()
                if (!acct.loggedIn) acct = refreshAccount()
                val mine = getUserPlaylists(acct.uid)
                val arr = JSONArray()
                for (p in mine.take(capped)) {
                    val o = JSONObject()
                        .put("uid", p.uid)
                        .put("kind", p.kind)
                        .put("title", p.title.take(120))
                        .put("trackCount", p.trackCount)
                    if (p.coverUrl.isNotEmpty()) o.put("coverUrl", p.coverUrl)
                    arr.put(o)
                }
                JSONObject()
                    .put("ok", true)
                    .put("kind", "my_playlists")
                    .put("totalCount", mine.size)
                    .put("playlists", arr)
            }
            "liked" -> {
                if (!hasToken()) throw AuthException(401, "Требуется вход в Яндекс Музыку")
                var acct = getCachedAccount()
                if (!acct.loggedIn) acct = refreshAccount()
                val tracks = getLikedTracks(acct.uid, capped)
                val arr = JSONArray()
                for ((idx, tr) in tracks.withIndex()) {
                    val o = JSONObject()
                        .put("index", idx)
                        .put("id", tr.id)
                        .put("title", tr.displayTitle.take(120))
                        .put("restored", tr.restored)
                        .put("artist", tr.artists.take(80))
                        .put("durationSec", (tr.durationMs / 1000L).coerceAtLeast(0L))
                    val c = tr.coverUrl(200)
                    if (c.isNotEmpty()) o.put("coverUrl", c)
                    arr.put(o)
                }
                JSONObject()
                    .put("ok", true)
                    .put("kind", "liked")
                    .put("totalCount", tracks.size)
                    .put("items", arr)
            }
            "my_artists" -> {
                if (!hasToken()) throw AuthException(401, "Требуется вход в Яндекс Музыку")
                var acct = getCachedAccount()
                if (!acct.loggedIn) acct = refreshAccount()
                val r = request("/users/${acct.uid}/likes/artists", "GET")
                if (r.code == 401 || r.code == 403) throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
                if (r.code !in 200..299) throw Exception("Яндекс Музыка ответила HTTP ${r.code}")
                val rawArr = unwrapArray(r.body) ?: JSONArray()
                val arr = JSONArray()
                for (i in 0 until minOf(rawArr.length(), capped)) {
                    val item = rawArr.optJSONObject(i) ?: continue
                    val arObj = item.optJSONObject("artist") ?: item
                    val aid = extractIdAny(arObj)
                    val name = arObj.optString("name", "").trim()
                    if (aid.isEmpty() || name.isEmpty()) continue
                    val o = JSONObject()
                        .put("id", aid)
                        .put("name", name.take(90))
                    val cover = extractAnyCoverUrl(arObj, 200)
                    if (cover.isNotEmpty()) o.put("coverUrl", cover)
                    arr.put(o)
                }
                JSONObject()
                    .put("ok", true)
                    .put("kind", "my_artists")
                    .put("totalCount", rawArr.length())
                    .put("artists", arr)
            }
            "my_albums" -> {
                if (!hasToken()) throw AuthException(401, "Требуется вход в Яндекс Музыку")
                var acct = getCachedAccount()
                if (!acct.loggedIn) acct = refreshAccount()
                val r = request("/users/${acct.uid}/likes/albums", "GET")
                if (r.code == 401 || r.code == 403) throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
                if (r.code !in 200..299) throw Exception("Яндекс Музыка ответила HTTP ${r.code}")
                val rawArr = unwrapArray(r.body) ?: JSONArray()
                val ids = ArrayList<String>()
                val inlineObjs = LinkedHashMap<String, JSONObject>()
                for (i in 0 until minOf(rawArr.length(), capped)) {
                    val item = rawArr.optJSONObject(i)
                    if (item != null) {
                        val alb = item.optJSONObject("album")
                        val aid = extractIdAny(alb ?: item)
                        if (aid.isNotEmpty()) {
                            ids.add(aid)
                            if (alb != null && alb.optString("title", "").isNotBlank()) {
                                inlineObjs[aid] = alb
                            } else if (item.optString("title", "").isNotBlank()) {
                                inlineObjs[aid] = item
                            }
                        }
                    } else {
                        val aid = rawArr.optString(i, "").trim()
                        if (aid.isNotEmpty()) ids.add(aid)
                    }
                }
                val fetchedById = LinkedHashMap<String, JSONObject>()
                val missing = ids.filter { !inlineObjs.containsKey(it) }
                if (missing.isNotEmpty()) {
                    try {
                        val joined = URLEncoder.encode(missing.joinToString(","), "UTF-8")
                        val ra = request("/albums?albumIds=$joined", "GET")
                        if (ra.code in 200..299) {
                            val aa = unwrapArray(ra.body)
                            if (aa != null) {
                                for (i in 0 until aa.length()) {
                                    val ao = aa.optJSONObject(i) ?: continue
                                    val aid = extractIdAny(ao)
                                    if (aid.isNotEmpty()) fetchedById[aid] = ao
                                }
                            }
                        }
                    } catch (t: Throwable) {
                        Log.w(TAG, "likes/albums meta fetch failed: ${t.message}")
                    }
                }
                val arr = JSONArray()
                for (aid in ids) {
                    val ao = inlineObjs[aid] ?: fetchedById[aid] ?: continue
                    val title = ao.optString("title", "").trim()
                    if (title.isEmpty()) continue
                    val o = JSONObject()
                        .put("id", aid)
                        .put("title", title.take(120))
                        .put("artist", extractArtistsLine(ao).take(90))
                        .put("trackCount", ao.optInt("trackCount", 0))
                    val year = ao.optInt("year", 0)
                    if (year > 0) o.put("year", year)
                    val cover = extractAnyCoverUrl(ao, 200)
                    if (cover.isNotEmpty()) o.put("coverUrl", cover)
                    arr.put(o)
                }
                JSONObject()
                    .put("ok", true)
                    .put("kind", "my_albums")
                    .put("totalCount", rawArr.length())
                    .put("albums", arr)
            }
            else -> JSONObject().put("ok", false).put("error", "Неизвестный kind: $kind")
        }
    }

    /**
     * Resolves an exact Yandex Music entity into a concrete playable queue + default label.
     */
    fun loadTracksForExactPlay(
        kind: String,
        id: String = "",
        uid: String = "",
        trackIds: List<String> = emptyList(),
        newestFirst: Boolean = false
    ): Pair<String, List<YmTrack>> {
        return when (kind.trim().lowercase()) {
            "track", "podcast_episode" -> {
                val ids = LinkedHashSet<String>()
                if (id.isNotBlank()) ids.add(id.trim())
                for (tid in trackIds) {
                    val clean = tid.trim()
                    if (clean.isNotEmpty()) ids.add(clean)
                }
                if (ids.isEmpty()) throw Exception("Не указан id трека")
                val meta = getTracksMeta(ids.toList(), strict = true).filter { it.available }
                if (meta.isEmpty()) throw Exception("Трек id=$id недоступен")
                val byId = meta.associateBy { it.id }
                val ordered = ids.mapNotNull { byId[it] }.ifEmpty { meta }
                val label = ordered.first().let { "${it.artists} — ${it.title}" }
                label to ordered
            }
            "album", "podcast", "audiobook" -> {
                if (id.isBlank()) throw Exception("Не указан id альбома/подкаста")
                val (aObj, items) = fetchAlbumWithTracksFull(id.trim())
                if (items.isEmpty()) throw Exception("В коллекции id=$id нет доступных выпусков/треков")
                val ordered = if (newestFirst && items.any { it.second.isNotEmpty() }) {
                    items.sortedByDescending { it.second }.map { it.first }
                } else {
                    items.map { it.first }
                }
                val title = aObj?.optString("title", "").orEmpty().trim().ifEmpty { ordered.first().album.ifEmpty { "Яндекс Музыка" } }
                title to ordered
            }
            "playlist_of_the_day", "playlist-of-the-day", "playlistoftheday" -> {
                val feed = request("/feed", "GET")
                if (feed.code !in 200..299) throw Exception("Не удалось загрузить ленту Яндекс Музыки (HTTP ${feed.code})")
                val root = JSONObject(feed.body)
                val res = root.optJSONObject("result") ?: root
                val gen = res.optJSONArray("generatedPlaylists") ?: JSONArray()
                var pUid = ""
                var pKind = ""
                var pTitle = "Плейлист дня"
                for (i in 0 until gen.length()) {
                    val item = gen.optJSONObject(i) ?: continue
                    val type = item.optString("type", "")
                    val data = item.optJSONObject("data") ?: continue
                    if (type == "playlistOfTheDay") {
                        pUid = data.optString("uid", "").ifBlank { data.optJSONObject("owner")?.optString("uid", "").orEmpty() }
                        pKind = data.optString("kind", "")
                        pTitle = data.optString("title", "").trim().ifEmpty { "Плейлист дня" }
                        break
                    }
                }
                if (pUid.isBlank() || pKind.isBlank()) throw Exception("Плейлист дня не найден в вашем аккаунте Яндекс Музыки")
                val tracks = getPlaylistTracks(pUid, pKind)
                if (tracks.isEmpty()) throw Exception("Плейлист дня пуст или недоступен")
                pTitle to tracks
            }
            "playlist" -> {
                val (pUid, pKind) = if (uid.isBlank() && id.contains(":")) {
                    id.substringBefore(":") to id.substringAfter(":")
                } else {
                    uid.trim() to id.trim()
                }
                if (pUid.isBlank() || pKind.isBlank()) throw Exception("Не указаны uid и kind плейлиста")
                val tracks = getPlaylistTracks(pUid, pKind)
                if (tracks.isEmpty()) throw Exception("Плейлист пуст или недоступен")
                "Плейлист" to tracks
            }
            "artist" -> {
                if (id.isBlank()) throw Exception("Не указан id исполнителя")
                val tracks = ArrayList<YmTrack>()
                val seen = HashSet<String>()
                fetchArtistTracks(id.trim(), 30) { tObj ->
                    val tr = parseMusicTrack(tObj ?: return@fetchArtistTracks) ?: return@fetchArtistTracks
                    if (tr.available && seen.add(tr.id)) tracks.add(tr)
                }
                if (tracks.isEmpty()) throw Exception("У исполнителя id=$id нет доступных треков")
                tracks.first().artists to tracks
            }
            else -> throw Exception("Неподдерживаемый kind: $kind")
        }
    }

    fun getChartTracks(): Pair<String, List<YmTrack>> {
        val r = request("/landing3/chart", "GET")
        if (r.code !in 200..299) throw Exception("Ошибка загрузки чарта: HTTP ${r.code}")
        val obj = unwrapObject(r.body) ?: throw Exception("Пустой ответ чарта")
        val chart = obj.optJSONObject("chart") ?: obj
        val title = chart.optString("title", "Топ Чарт Яндекс Музыки")
        val arr = chart.optJSONArray("tracks")
        val out = ArrayList<YmTrack>()
        if (arr != null) {
            for (i in 0 until arr.length()) {
                val item = arr.optJSONObject(i) ?: continue
                val tObj = item.optJSONObject("track") ?: item
                parseMusicTrack(tObj)?.let { if (it.available) out.add(it) }
            }
        }
        return title to out
    }

    data class LikedCollection(val tracks: List<YmTrack>, val total: Int?)

    private fun formatCoverUrl(raw: String?, sizePx: Int = 200): String {
        val s = raw?.trim().orEmpty()
        if (s.isEmpty()) return ""
        val withScheme = when {
            s.startsWith("http://") || s.startsWith("https://") -> s
            s.startsWith("//") -> "https:$s"
            else -> "https://$s"
        }
        return withScheme.replace("%%", "${sizePx}x${sizePx}")
    }

    private fun extractAnyCoverUrl(obj: JSONObject, sizePx: Int = 200): String {
        val direct = obj.optString("coverUri", "").trim()
        if (direct.isNotEmpty()) return formatCoverUrl(direct, sizePx)
        val cover = obj.optJSONObject("cover")
        if (cover != null) {
            val u = cover.optString("uri", "").trim()
            if (u.isNotEmpty()) return formatCoverUrl(u, sizePx)
            val items = cover.optJSONArray("itemsUri")
            if (items != null && items.length() > 0) {
                val first = items.optString(0, "").trim()
                if (first.isNotEmpty()) return formatCoverUrl(first, sizePx)
            }
        }
        val og = obj.optString("ogImage", "").trim()
        if (og.isNotEmpty()) return formatCoverUrl(og, sizePx)
        return ""
    }

    data class YmPlaylistInfo(
        val uid: String,
        val kind: String,
        val title: String,
        val trackCount: Int,
        val coverUrl: String = ""
    )

    /** The account's own playlists (newest first, as the service returns them). */
    fun getUserPlaylists(uid: String): List<YmPlaylistInfo> {
        if (uid.isBlank() || !hasToken()) return emptyList()
        val r = request("/users/$uid/playlists/list", "GET")
        if (r.code == 401 || r.code == 403) throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
        if (r.code !in 200..299) throw Exception("Яндекс Музыка ответила HTTP ${r.code}")
        val arr = unwrapArray(r.body) ?: return emptyList()
        val out = ArrayList<YmPlaylistInfo>(arr.length())
        for (i in 0 until arr.length()) {
            val p = arr.optJSONObject(i) ?: continue
            val owner = p.optJSONObject("owner")
            val pUid = owner?.optString("uid", "")?.ifBlank {
                owner.optLong("uid", 0L).let { if (it > 0L) it.toString() else "" }
            }?.ifBlank { uid } ?: uid
            val kind = p.optString("kind", "").ifBlank {
                p.optLong("kind", 0L).let { if (it > 0L) it.toString() else "" }
            }
            val title = p.optString("title", "").trim()
            if (kind.isNotEmpty() && title.isNotEmpty()) {
                out.add(YmPlaylistInfo(pUid, kind, title, p.optInt("trackCount", 0), extractAnyCoverUrl(p, 200)))
            }
        }
        return out
    }

    fun getPlaylistTracks(uid: String, kind: String): List<YmTrack> {
        val out = ArrayList<YmTrack>()
        val seen = HashSet<String>()
        fetchPlaylistTracks(uid, kind) { tObj ->
            val tr = parseMusicTrack(tObj ?: return@fetchPlaylistTracks) ?: return@fetchPlaylistTracks
            if (tr.available && seen.add(tr.id)) out.add(tr)
        }
        return out
    }

    fun getLikedCollection(uid: String): LikedCollection {
        if (uid.isBlank() || !hasToken()) return LikedCollection(emptyList(), null)
        try {
            val r = request("/users/$uid/likes/tracks", "GET")
            if (r.code == 401 || r.code == 403) throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
            if (r.code in 200..299) {
                val obj = unwrapObject(r.body)
                val library = obj?.optJSONObject("library") ?: obj
                val array = library?.optJSONArray("tracks")
                if (array != null) {
                    val ids = ArrayList<String>(array.length())
                    for (i in 0 until array.length()) {
                        val item = array.optJSONObject(i) ?: continue
                        val id = item.optString("id", "").ifBlank {
                            item.optLong("id", 0L).let { if (it > 0L) it.toString() else "" }
                        }
                        if (id.isNotEmpty()) ids.add(id)
                    }
                    val tracks = TrackBatchLoader.load(ids, 100,
                        { batch -> getTracksMeta(batch, likedOverride = true, strict = true) },
                        { track -> track.id }).filter { it.available }
                    return LikedCollection(tracks, array.length())
                }
            }
        } catch (ae: AuthException) {
            throw ae
        } catch (t: Throwable) {
            Log.w(TAG, "Unable to load full liked library: ${t.message}")
        }
        // If the full library endpoint is unavailable, preserve the existing
        // first-page fallback without claiming that its size is the total.
        return LikedCollection(getLikedTracks(uid, limit = 80), null)
    }

    fun getLikedTracks(uid: String, limit: Int = 80): List<YmTrack> {
        if (uid.isBlank() || !hasToken()) return emptyList()
        val out = ArrayList<YmTrack>()

        // Liked tracks playlist is built-in playlist kind=3
        try {
            val r = request("/users/$uid/playlists/3?richTracks=true&page=0&pageSize=$limit", "GET")
            if (r.code in 200..299) {
                val obj = unwrapObject(r.body)
                val arr = obj?.optJSONArray("tracks")
                if (arr != null) {
                    for (i in 0 until arr.length()) {
                        val item = arr.optJSONObject(i) ?: continue
                        val tObj = item.optJSONObject("track") ?: item
                        parseMusicTrack(tObj, likedOverride = true)?.let {
                            if (it.available) out.add(it)
                        }
                    }
                }
            }
        } catch (t: Throwable) {
            Log.w(TAG, "playlists/3 failed: ${t.message}")
        }

        if (out.isEmpty()) {
            try {
                val r = request("/users/$uid/likes/tracks", "GET")
                if (r.code in 200..299) {
                    val obj = unwrapObject(r.body)
                    val lib = obj?.optJSONObject("library") ?: obj
                    val arr = lib?.optJSONArray("tracks")
                    if (arr != null && arr.length() > 0) {
                        val ids = ArrayList<String>()
                        for (i in 0 until minOf(arr.length(), limit)) {
                            val item = arr.optJSONObject(i) ?: continue
                            val id = item.optString("id", "").ifBlank {
                                item.optLong("id", 0L).let { if (it > 0L) it.toString() else "" }
                            }
                            if (id.isNotEmpty()) ids.add(id)
                        }
                        if (ids.isNotEmpty()) {
                            return getTracksMeta(ids, likedOverride = true).filter { it.available }
                        }
                    }
                }
            } catch (t: Throwable) {
                Log.w(TAG, "likes/tracks fallback failed: ${t.message}")
            }
        }
        return out
    }

    fun getTracksMeta(trackIds: List<String>, likedOverride: Boolean? = null, strict: Boolean = false): List<YmTrack> {
        val library = fk?.library ?: return rawMetadata(trackIds, likedOverride, strict)
        val ids = trackIds.map { it.substringBefore(':') }
        val raw = rawMetadata(trackIds.filterNot { library.isSynthetic(it.substringBefore(':')) }, likedOverride, strict)
        val found = raw.associateBy { it.id }
        val result = ids.mapNotNull { id ->
            found[id]?.let { library.remember(it); library.recover(it) }
                ?: library.missing(id)?.copy(liked = likedOverride == true)
        }
        return result.ifEmpty { raw.map(library::recover) }
    }

    private fun rawMetadata(trackIds: List<String>, likedOverride: Boolean?, strict: Boolean): List<YmTrack> {
        if (trackIds.isEmpty()) return emptyList()
        val joined = URLEncoder.encode(trackIds.joinToString(","), "UTF-8")
        val r = request("/tracks?trackIds=$joined&removeDuplicates=false&withProgress=true", "GET")
        if (strict && (r.code == 401 || r.code == 403)) throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
        if (r.code !in 200..299) {
            if (strict) throw IOException("Не удалось загрузить треки (HTTP ${r.code})")
            return emptyList()
        }
        val arr = unwrapArray(r.body) ?: if (strict) throw IOException("Некорректный ответ со списком треков") else return emptyList()
        val out = ArrayList<YmTrack>()
        for (i in 0 until arr.length()) {
            val obj = arr.optJSONObject(i) ?: continue
            YmTrack.fromApiJson(obj, likedOverride = likedOverride)?.let { out.add(it) }
        }
        return out
    }

    fun setTrackLiked(uid: String, trackId: String, liked: Boolean): Boolean {
        if (uid.isBlank() || trackId.isBlank() || !hasToken()) return false
        val path = if (liked) {
            "/users/$uid/likes/tracks/add?track-id=${URLEncoder.encode(trackId, "UTF-8")}"
        } else {
            "/users/$uid/likes/tracks/${URLEncoder.encode(trackId, "UTF-8")}/remove"
        }
        val r = request(path, "POST", "")
        return r.code in 200..299
    }

    fun dislikeTrack(uid: String, trackId: String): Boolean {
        if (uid.isBlank() || trackId.isBlank() || !hasToken()) return false
        val r = request("/users/$uid/dislikes/tracks/add?track-id=${URLEncoder.encode(trackId, "UTF-8")}", "POST", "")
        return r.code in 200..299
    }

    fun resolveStream(trackId: String, forceNormalQuality: Boolean = false): YmStreamInfo {
        val t0 = android.os.SystemClock.elapsedRealtime()
        val qualityParam = getPreferredQuality()
        val codecs = codecsForAudioQuality(qualityParam)

        // On retry (forceNormalQuality=true), jump straight to classic download-info MP3
        // instead of repeating identical get-file-info calls that just failed or timed out.
        if (hasToken() && !forceNormalQuality) {
            // 1) Try get-file-info RAW first (direct HTTPS stream, lowest overhead)
            tryFetchFileInfo(trackId, qualityParam, codecs, "raw", maxAttempts = 2)?.let {
                Log.i(TAG, "resolveStream($trackId) raw in ${android.os.SystemClock.elapsedRealtime() - t0}ms (${it.codec})")
                return it
            }
            // 2) Fallback to get-file-info ENCRAW (AES-128-CTR decrypted via loopback proxy)
            tryFetchFileInfo(
                trackId,
                qualityParam,
                codecs,
                "encraw",
                maxAttempts = 2
            )?.let {
                Log.i(TAG, "resolveStream($trackId) encraw in ${android.os.SystemClock.elapsedRealtime() - t0}ms (${it.codec})")
                return it
            }
        }

        // 3) Fallback: classic /tracks/{id}/download-info
        return resolveClassicDownloadInfo(trackId).also {
            Log.i(TAG, "resolveStream($trackId) classic in ${android.os.SystemClock.elapsedRealtime() - t0}ms (${it.codec})")
        }
    }

    private fun hmacSha256TruncB64(data: String): String {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(FILE_INFO_SECRET.toByteArray(Charsets.UTF_8), "HmacSHA256"))
        val digest = mac.doFinal(data.toByteArray(Charsets.UTF_8))
        val b64 = Base64.encodeToString(digest, Base64.NO_WRAP)
        return if (b64.isNotEmpty()) b64.dropLast(1) else ""
    }

    private fun tryFetchFileInfo(
        trackId: String,
        quality: String,
        codecs: List<String>,
        transport: String,
        maxAttempts: Int
    ): YmStreamInfo? {
        val cleanId = trackId.substringBefore(":")
        val codecsJoined = codecs.joinToString("")
        val codecsCsv = URLEncoder.encode(codecs.joinToString(","), "UTF-8")

        for (attempt in 0 until maxAttempts) {
            try {
                val ts = System.currentTimeMillis() / 1000L
                val signData = "$ts$cleanId$quality$codecsJoined$transport"
                val sign = URLEncoder.encode(hmacSha256TruncB64(signData), "UTF-8")
                val path = "/get-file-info?ts=$ts&trackId=${URLEncoder.encode(cleanId, "UTF-8")}" +
                    "&quality=$quality&codecs=$codecsCsv&transports=$transport&sign=$sign"
                val r = request(path, "GET", connectTimeoutMs = 4_000, readTimeoutMs = 6_000)
                if (r.code == 401 || r.code == 403) {
                    throw AuthException(r.code, "Ошибка авторизации потока (HTTP ${r.code})")
                }
                if (r.code !in 200..299) {
                    Log.w(TAG, "get-file-info ($transport) HTTP ${r.code}: ${r.body.take(200)}")
                    return null
                }
                val root = unwrapObject(r.body) ?: return null
                val di = root.optJSONObject("downloadInfo") ?: root
                if (di.has("error")) {
                    Log.w(TAG, "downloadInfo error ($transport): ${di.optString("error")}")
                    return null
                }
                val retId = di.optString("trackId", "").ifBlank {
                    di.optLong("trackId", 0L).let { if (it > 0L) it.toString() else "" }
                }
                if (retId.isNotEmpty() && retId != cleanId) {
                    Log.w(TAG, "get-file-info ad-track mismatch ($retId != $cleanId), attempt=${attempt + 1}")
                    Thread.sleep(140)
                    continue
                }
                var url = di.optString("url", "")
                if (url.isBlank()) {
                    val urls = di.optJSONArray("urls")
                    if (urls != null && urls.length() > 0) url = urls.optString(0, "")
                }
                if (url.isBlank()) return null
                val retTransport = di.optString("transport", transport).lowercase()
                val keyHex = di.optString("key", "")
                val codec = di.optString("codec", "mp3")
                val bitrate = di.optInt("bitrate", 0)
                return YmStreamInfo(
                    url = url,
                    transport = retTransport,
                    codec = codec,
                    bitrate = bitrate,
                    keyHex = keyHex,
                    isPreview = false,
                    resolvedTrackId = retId
                )
            } catch (ae: AuthException) {
                throw ae
            } catch (t: Throwable) {
                Log.w(TAG, "get-file-info ($transport) failed: ${t.message}")
                return null
            }
        }
        return null
    }

    private fun resolveClassicDownloadInfo(trackId: String): YmStreamInfo {
        val cleanId = trackId.substringBefore(":")
        val r = request("/tracks/$cleanId/download-info", "GET", connectTimeoutMs = 4_000, readTimeoutMs = 6_000)
        if (r.code == 401 || r.code == 403) {
            throw AuthException(r.code, "Требуется авторизация для прослушивания (HTTP ${r.code})")
        }
        if (r.code !in 200..299) {
            throw Exception("Не удалось получить поток трека (HTTP ${r.code})")
        }
        val arr = unwrapArray(r.body) ?: throw Exception("Пустой список download-info")
        var bestObj: JSONObject? = null
        var bestScore = -1
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val codec = o.optString("codec", "").lowercase()
            val bitrate = o.optInt("bitrateInKbps", 0)
            val preview = o.optBoolean("preview", false)
            var score = bitrate
            if (!preview) score += 10000
            if (codec == "mp3") score += 500
            if (score > bestScore) {
                bestScore = score
                bestObj = o
            }
        }
        val sel = bestObj ?: throw Exception("Нет доступных аудиопотоков")
        val diUrl = sel.optString("downloadInfoUrl", "")
        if (diUrl.isBlank()) throw Exception("Отсутствует downloadInfoUrl")
        val codec = sel.optString("codec", "mp3")
        val bitrate = sel.optInt("bitrateInKbps", 0)
        val isPreview = sel.optBoolean("preview", false)

        val xmlConn = (URL(diUrl).openConnection() as HttpURLConnection).apply {
            connectTimeout = 4_000
            readTimeout = 6_000
            setRequestProperty("User-Agent", USER_AGENT)
        }
        val xml = try {
            xmlConn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
        } finally {
            xmlConn.disconnect()
        }

        fun tag(name: String): String {
            val m = Regex("<$name>([^<]+)</$name>").find(xml)
            return m?.groupValues?.get(1)?.trim() ?: ""
        }
        val host = tag("host")
        val path = tag("path")
        val ts = tag("ts")
        val s = tag("s")
        if (host.isBlank() || path.isBlank() || ts.isBlank() || s.isBlank()) {
            throw Exception("Некорректный XML download-info")
        }
        val cleanPath = if (path.startsWith("/")) path.substring(1) else path
        val md5In = DOWNLOAD_INFO_SALT + cleanPath + s
        val md5Bytes = MessageDigest.getInstance("MD5").digest(md5In.toByteArray(Charsets.UTF_8))
        val sign = md5Bytes.joinToString("") { "%02x".format(it) }
        val finalUrl = "https://$host/get-mp3/$sign/$ts$path"
        return YmStreamInfo(
            url = finalUrl,
            transport = "raw",
            codec = codec,
            bitrate = bitrate,
            keyHex = "",
            isPreview = isPreview,
            resolvedTrackId = cleanId
        )
    }

    fun loadCoverBitmap(coverUri: String, sizePx: Int = 300): Bitmap? {
        val raw = coverUri.trim()
        if (raw.isEmpty()) return null
        val withScheme = when {
            raw.startsWith("http://") || raw.startsWith("https://") -> raw
            raw.startsWith("//") -> "https:$raw"
            else -> "https://$raw"
        }
        val full = withScheme.replace("%%", "${sizePx}x${sizePx}")
        if (full.isBlank() || !full.contains("/")) return null
        coverCache.get(full)?.takeIf { !it.isRecycled }?.let { return it }
        return try {
            val conn = (URL(full).openConnection() as HttpURLConnection).apply {
                connectTimeout = 6_000
                readTimeout = 8_000
                setRequestProperty("User-Agent", "Mozilla/5.0")
            }
            val maxDim = sizePx.coerceIn(128, 512)
            val bmp = try {
                val rawBytes = conn.inputStream.use { ins ->
                    val baos = java.io.ByteArrayOutputStream()
                    val buf = ByteArray(8192)
                    var total = 0
                    while (true) {
                        val n = ins.read(buf)
                        if (n <= 0) break
                        total += n
                        if (total > 2 * 1024 * 1024) return null
                        baos.write(buf, 0, n)
                    }
                    baos.toByteArray()
                }
                val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                BitmapFactory.decodeByteArray(rawBytes, 0, rawBytes.size, bounds)
                var sample = 1
                while (bounds.outWidth / (sample * 2) >= maxDim && bounds.outHeight / (sample * 2) >= maxDim) {
                    sample *= 2
                }
                val opts = BitmapFactory.Options().apply {
                    inSampleSize = sample
                    inPreferredConfig = Bitmap.Config.RGB_565
                }
                BitmapFactory.decodeByteArray(rawBytes, 0, rawBytes.size, opts)
            } finally {
                conn.disconnect()
            }
            if (bmp != null) coverCache.put(full, bmp)
            bmp
        } catch (_: Throwable) {
            null
        }
    }
}
