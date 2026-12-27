package com.openstation.launcher

import android.app.Activity
import android.content.Intent
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RadialGradient
import android.graphics.Shader
import android.graphics.Typeface
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.view.WindowManager
import android.view.animation.DecelerateInterpolator
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import kotlin.concurrent.thread

/** One-time confirmation for a completed OTA, distinct from first-time setup. */
class UpdateCompleteActivity : Activity() {
    private var version = ""
    private var notes = ""
    private lateinit var voiceHint: TextView
    private lateinit var doneBtn: TextView
    private lateinit var speakBtn: TextView
    private var closing = false
    private val prefs by lazy { getSharedPreferences("openstation_update_intro", MODE_PRIVATE) }
    private val launcherPrefs by lazy { getSharedPreferences(SetupWizardActivity.PREFS_NAME, MODE_PRIVATE) }

    private fun dp(value: Int) = (value * resources.displayMetrics.density + 0.5f).toInt()
    private fun label(value: String, size: Float, color: Int, bold: Boolean = false) = TextView(this).apply {
        text = value; textSize = size; setTextColor(color); includeFontPadding = false
        if (bold) setTypeface(typeface, Typeface.BOLD)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.decorView.systemUiVisibility = (View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
            or View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or View.SYSTEM_UI_FLAG_LAYOUT_STABLE)
        version = intent.getStringExtra("version").orEmpty().trim()
        notes = intent.getStringExtra("changelog").orEmpty().trim()
        val root = FrameLayout(this).apply {
            setBackgroundColor(UiTokens.BACKGROUND)
            setPadding(dp(56), dp(32), dp(56), dp(32))
        }
        val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        root.addView(row, FrameLayout.LayoutParams(-1, -1))
        val hero = UpdateLogo(this)
        row.addView(hero, LinearLayout.LayoutParams(0, -1, 0.40f))
        val panel = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; gravity = Gravity.CENTER_VERTICAL }
        row.addView(panel, LinearLayout.LayoutParams(0, -1, 0.60f))
        panel.addView(label("OpenStation", 13f, UiTokens.ACCENT, true))
        panel.addView(label("Всё готово", 40f, UiTokens.TEXT_PRIMARY, true), LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(12) })
        panel.addView(label(if (version.isBlank()) "Обновление установлено" else "Установлена версия $version", 20f, UiTokens.TEXT_SECONDARY),
            LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(8); bottomMargin = dp(20) })
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL; setPadding(dp(22), dp(18), dp(22), dp(18))
            UiTokens.surface(this)
        }
        card.addView(label("Что нового", 13f, UiTokens.TEXT_SECTION, true))
        val scroller = ScrollView(this).apply { isFillViewport = false; isVerticalScrollBarEnabled = true }
        val description = notes.ifBlank { "Подробности доступны в разделе обновлений." }
        scroller.addView(label(description, 17f, UiTokens.TEXT_SECONDARY).apply { setLineSpacing(dp(4).toFloat(), 1f) })
        card.addView(scroller, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(10) })
        panel.addView(card, LinearLayout.LayoutParams(-1, 0, 1f).apply { bottomMargin = dp(14) })
        voiceHint = label("", 13f, UiTokens.TEXT_MUTED)
        panel.addView(voiceHint)
        val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        doneBtn = label("Продолжить", 17f, UiTokens.ACCENT, true).apply {
            gravity = Gravity.CENTER; isFocusable = true; isClickable = true
            setBackgroundResource(R.drawable.bg_choice_tv)
            SpatialUiKit.disableSystemHighlight(this)
            setOnClickListener { closeScreen() }
        }
        buttons.addView(doneBtn, LinearLayout.LayoutParams(dp(170), dp(52)))
        speakBtn = label("Озвучить", 16f, UiTokens.TEXT_PRIMARY, true).apply {
            gravity = Gravity.CENTER; isFocusable = true; isClickable = true
            setBackgroundResource(R.drawable.bg_choice_tv)
            SpatialUiKit.disableSystemHighlight(this)
            setOnClickListener { announce() }
        }
        buttons.addView(speakBtn, LinearLayout.LayoutParams(dp(155), dp(52)).apply { leftMargin = dp(12) })
        panel.addView(buttons, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(12) })
        setContentView(root)
        doneBtn.requestFocus()
        panel.alpha = 0f; panel.translationY = dp(18).toFloat()
        panel.animate().alpha(1f).translationY(0f).setDuration(480).setInterpolator(DecelerateInterpolator()).start()
        hero.alpha = 0f; hero.scaleX = 0.92f; hero.scaleY = 0.92f
        hero.animate().alpha(1f).scaleX(1f).scaleY(1f).setDuration(650).setInterpolator(DecelerateInterpolator()).start()
        if (intent.getBooleanExtra("announce", false) && prefs.getString("announced_version", "") != version) {
            prefs.edit().putString("announced_version", version).apply()
            root.postDelayed({ if (!isFinishing && !closing) announce() }, 1200L)
        }
    }

    private fun post(path: String, body: String): Boolean = try {
        val conn = URL("http://127.0.0.1:8080$path").openConnection() as HttpURLConnection
        try {
            conn.requestMethod = "POST"; conn.doOutput = true; conn.connectTimeout = 3000; conn.readTimeout = 5000
            conn.setRequestProperty("Content-Type", "application/json")
            conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
            conn.responseCode in 200..299
        } finally { conn.disconnect() }
    } catch (_: Exception) { false }

    private fun announce() {
        val summary = notes.replace(Regex("[\\r\\n]+"), " ").take(350)
        val message = "Я обновилась." + if (summary.isNotBlank()) " Что нового: $summary" else " Подробности на экране."
        voiceHint.text = "Готовлю голосовое сообщение…"
        thread(isDaemon = true) {
            val ok = post("/api/assistant/update_announcement", JSONObject().put("text", message).toString())
            runOnUiThread { if (!isFinishing) voiceHint.text = if (ok) "" else "Голос сейчас недоступен — изменения показаны выше." }
        }
    }

    private fun closeScreen() {
        if (closing) return
        closing = true
        if (::doneBtn.isInitialized) {
            doneBtn.isEnabled = false
            doneBtn.alpha = 0.6f
            doneBtn.text = "Загрузка…"
        }
        if (::speakBtn.isInitialized) {
            speakBtn.isEnabled = false
            speakBtn.alpha = 0.5f
        }
        if (::voiceHint.isInitialized) {
            voiceHint.text = "Завершаем обновление…"
        }
        thread(isDaemon = true) {
            post("/api/setup/dismiss_ota_wizard", "{}")
            val dismissed = launcherPrefs.getInt(SetupWizardActivity.KEY_WIZARD_DISMISSED_VER, 0)
            val openWizard = WizardLaunchPolicy.shouldOpenWizard(
                dismissed,
                SetupWizardActivity.CURRENT_WIZARD_VER,
                postOtaPending = false
            )
            if (openWizard) {
                post("/api/setup/reset", "{}")
                launcherPrefs.edit().remove(SetupWizardActivity.KEY_WIZARD_DISMISSED_VER).apply()
            }
            runOnUiThread {
                if (!isFinishing) {
                    if (openWizard) {
                        startActivity(Intent(this, SetupWizardActivity::class.java).apply {
                            putExtra(SetupWizardActivity.EXTRA_MANUAL, false)
                            putExtra(SetupWizardActivity.EXTRA_POST_OTA_VER, version)
                            addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP)
                        })
                    }
                    finish()
                }
            }
        }
    }
    @Deprecated("Used by TV remotes on Android 9")
    override fun onBackPressed() = closeScreen()
}

/** Leave the full orbit visible and blend only the square avatar's outer edge into the TV background. */
private class UpdateLogo(activity: Activity) : ImageView(activity) {
    private val edge = Paint()

    init {
        setImageResource(R.drawable.openstation_avatar)
        scaleType = ScaleType.FIT_CENTER
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        if (w == 0 || h == 0) return
        val background = UiTokens.BACKGROUND
        val clear = background and 0x00ffffff
        edge.shader = RadialGradient(
            w / 2f, h / 2f, minOf(w, h) / 2f,
            intArrayOf(clear, clear, background), floatArrayOf(0f, 0.77f, 1f), Shader.TileMode.CLAMP
        )
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        canvas.drawPaint(edge)
    }
}
