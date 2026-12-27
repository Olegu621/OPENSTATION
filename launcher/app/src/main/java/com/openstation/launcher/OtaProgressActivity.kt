package com.openstation.launcher

import android.animation.ObjectAnimator
import android.app.Activity
import android.content.Intent
import android.graphics.Typeface
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.WindowManager
import android.view.animation.DecelerateInterpolator
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import kotlin.concurrent.thread

/** Full-screen OTA status; the daemon remains responsible for the installation. */
class OtaProgressActivity : Activity() {
    private val handler = Handler(Looper.getMainLooper())
    private lateinit var title: TextView
    private lateinit var details: TextView
    private lateinit var percent: TextView
    private lateinit var progress: ProgressBar
    private var progressAnim: ObjectAnimator? = null
    private var lastProgress = -1
    private var seenUpdate = false
    private var seenRestarting = false
    private var targetVersion = ""
    private var allowBackClose = false
    private var pollActive = false
    private var closed = false
    private fun dp(n: Int) = (n * resources.displayMetrics.density + 0.5f).toInt()
    private fun text(value: String, size: Float, color: Int, bold: Boolean = false) = TextView(this).apply {
        text = value; textSize = size; setTextColor(color); gravity = Gravity.CENTER
        if (bold) setTypeface(typeface, Typeface.BOLD)
    }
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        targetVersion = OtaUiGuard.normalizeVersion(intent?.getStringExtra("targetVersion"))
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL; gravity = Gravity.CENTER
            setPadding(dp(100), dp(28), dp(100), dp(28))
            setBackgroundColor(UiTokens.BACKGROUND)
        }
        root.addView(text("OpenStation", 14f, UiTokens.ACCENT, true))
        title = text("Готовим обновление", 34f, UiTokens.TEXT_PRIMARY, true)
        root.addView(title, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(18) })
        details = text("Пожалуйста, не отключайте питание", 17f, UiTokens.TEXT_SECONDARY)
        root.addView(details, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(12) })
        percent = text("0%", 28f, UiTokens.TEXT_PRIMARY, true)
        root.addView(percent, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(30); bottomMargin = dp(12) })
        progress = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 1000
            progressTintList = android.content.res.ColorStateList.valueOf(UiTokens.BRAND)
            progressBackgroundTintList = android.content.res.ColorStateList.valueOf(UiTokens.BORDER)
        }
        root.addView(progress, LinearLayout.LayoutParams(-1, dp(12)))
        root.addView(text("После установки станция перезагрузится", 14f, UiTokens.TEXT_MUTED), LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(26) })
        setContentView(root)
        root.alpha = 0f; root.animate().alpha(1f).setDuration(420).setInterpolator(DecelerateInterpolator()).start()
        startPolling()
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        if (intent != null) {
            setIntent(intent)
            val newTarget = OtaUiGuard.normalizeVersion(intent.getStringExtra("targetVersion"))
            if (newTarget.isNotEmpty() && newTarget != targetVersion) {
                targetVersion = newTarget
                seenUpdate = false
                seenRestarting = false
                lastProgress = -1
                allowBackClose = false
            }
        }
        if (!pollActive && !closed && !isFinishing && !isDestroyed) {
            allowBackClose = false
            startPolling()
        }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK || keyCode == KeyEvent.KEYCODE_ESCAPE) {
            if ((event?.repeatCount ?: 0) > 0) return true
            if (seenUpdate && !allowBackClose) return true
            finish()
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        if (seenUpdate && !allowBackClose) return
        super.onBackPressed()
    }

    private fun startPolling() {
        pollActive = true
        poll()
    }

    private fun poll() {
        if (closed || isFinishing || isDestroyed) {
            pollActive = false
            return
        }
        thread(name = "ota-progress", isDaemon = true) {
            val data = try {
                val conn = URL("http://127.0.0.1:8080/api/ota/status").openConnection() as HttpURLConnection
                try { conn.connectTimeout = 2000; conn.readTimeout = 2000; JSONObject(conn.inputStream.bufferedReader().use { it.readText() }) }
                finally { conn.disconnect() }
            } catch (_: Exception) { null }
            handler.post {
                if (closed || isFinishing || isDestroyed) {
                    pollActive = false
                    return@post
                }
                if (data != null) {
                    val state = data.optString("state")
                    val installedVer = data.optString("installedVersion", "")
                    if (targetVersion.isBlank()) {
                        val lv = OtaUiGuard.normalizeVersion(data.optString("latestVersion"))
                        if (lv.isNotEmpty() && lv != OtaUiGuard.normalizeVersion(installedVer)) {
                            targetVersion = lv
                        }
                    }
                    when (OtaUiGuard.classifyProgressPoll(state, seenUpdate, seenRestarting, installedVer, targetVersion)) {
                        OtaProgressOutcome.PROGRESS -> {
                            seenUpdate = true
                            allowBackClose = false
                            if (state == "restarting") seenRestarting = true
                            title.text = if (state == "restarting") "Завершаем обновление" else "Обновляем станцию"
                            details.text = data.optString("progressText").ifBlank { "Пожалуйста, не отключайте питание" }
                            val value = data.optInt("progressPct", 0).coerceIn(0, 100)
                            percent.text = "$value%"
                            if (value != lastProgress) {
                                progressAnim?.cancel()
                                progressAnim = ObjectAnimator.ofInt(progress, "progress", progress.progress, value * 10).apply {
                                    duration = 450; interpolator = DecelerateInterpolator(); start()
                                }
                                lastProgress = value
                            }
                        }
                        OtaProgressOutcome.ERROR -> {
                            allowBackClose = true
                            pollActive = false
                            val errMsg = data.optString("error").ifBlank {
                                data.optString("lastError").ifBlank { "Попробуйте ещё раз" }
                            }
                            title.text = "Не удалось обновиться"
                            details.text = "$errMsg\nНажмите Назад, чтобы закрыть"
                            percent.text = ""
                            return@post
                        }
                        OtaProgressOutcome.ROLLED_BACK -> {
                            allowBackClose = true
                            pollActive = false
                            title.text = "Обновление остановлено (откат)"
                            val instLabel = OtaUiGuard.normalizeVersion(installedVer).ifBlank { "?" }
                            val tgtLabel = targetVersion.ifBlank { "?" }
                            details.text = "Служба openstationd вернулась к версии v$instLabel вместо v$tgtLabel.\nНажмите Назад, чтобы закрыть"
                            percent.text = ""
                            return@post
                        }
                        OtaProgressOutcome.SUCCESS_REBOOTING -> {
                            allowBackClose = true
                            pollActive = false
                            title.text = "Обновление установлено"
                            details.text = "Перезапуск сервисов завершён…"
                            percent.text = "100%"
                            handler.postDelayed({ if (!closed && !isFinishing && !isDestroyed) finish() }, 2500L)
                            return@post
                        }
                        OtaProgressOutcome.WAIT -> {}
                    }
                } else if (seenUpdate) {
                    details.text = "Связь временно недоступна. Проверяем состояние…"
                }
                handler.postDelayed({ poll() }, 700L)
            }
        }
    }

    override fun onPause() {
        progressAnim?.cancel()
        super.onPause()
    }

    override fun onDestroy() {
        closed = true
        pollActive = false
        progressAnim?.cancel()
        progressAnim = null
        handler.removeCallbacksAndMessages(null)
        super.onDestroy()
    }
}
