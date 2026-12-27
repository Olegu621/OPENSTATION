package com.openstation.launcher

import android.animation.ObjectAnimator
import android.animation.ValueAnimator
import android.app.Activity
import android.graphics.Typeface
import android.graphics.drawable.BitmapDrawable
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView

class RemoteSetupActivity : Activity() {
    private val handler = Handler(Looper.getMainLooper())
    private lateinit var statusTv: TextView
    private lateinit var pairingHint: TextView
    private val pairingSteps = "Зажмите «Домой» и «Громкость −» примерно на 5 секунд.\nКогда индикатор замигает, отпустите кнопки."
    private lateinit var scanDot: View
    private lateinit var scanDotBg: GradientDrawable
    private lateinit var scanBadgeTv: TextView
    private lateinit var btnRetry: TextView
    private lateinit var btnClose: TextView
    private var dotAnimator: ObjectAnimator? = null
    private var active = true

    private fun dp(v: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), resources.displayMetrics).toInt()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setBackgroundDrawable(null)
        LiquidGlassKit.ensureInitialized(this)
        StationAudioService.ensureStarted(this)

        val root = FrameLayout(this).apply {
            val wall = LiquidGlassKit.sharpWallpaper
            if (wall != null) {
                background = BitmapDrawable(resources, wall)
            } else {
                setBackgroundColor(UiTokens.BACKGROUND)
            }
        }

        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(34), dp(28), dp(34), dp(26))
        }
        UiTokens.surface(card, panel = true)

        val badgeRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(12), dp(5), dp(14), dp(5))
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                bottomMargin = dp(14)
            }
        }

        scanDotBg = GradientDrawable().apply {
            shape = GradientDrawable.OVAL
            setColor(UiTokens.BRAND)
        }
        scanDot = View(this).apply {
            background = scanDotBg
            layoutParams = LinearLayout.LayoutParams(dp(9), dp(9)).apply {
                marginEnd = dp(8)
            }
        }
        scanBadgeTv = TextView(this).apply {
            text = "Поиск по Bluetooth"
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 11f
            letterSpacing = 0.09f
            typeface = Typeface.DEFAULT_BOLD
        }
        badgeRow.addView(scanDot)
        badgeRow.addView(scanBadgeTv)
        card.addView(badgeRow)

        card.addView(TextView(this).apply {
            text = "Подключение пульта"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 25f
            gravity = Gravity.CENTER
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
        })

        pairingHint = TextView(this).apply {
            text = pairingSteps
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 14.5f
            gravity = Gravity.CENTER
            setLineSpacing(dp(4).toFloat(), 1.0f)
            maxWidth = dp(520)
            setPadding(0, dp(10), 0, dp(16))
        }
        card.addView(pairingHint)

        statusTv = TextView(this).apply {
            text = "Подготовка Bluetooth…"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 14f
            gravity = Gravity.CENTER
            setPadding(dp(18), dp(12), dp(18), dp(12))
            UiTokens.surface(this)
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                bottomMargin = dp(20)
            }
        }
        card.addView(statusTv)

        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
        }

        btnRetry = makeAction("Повторить поиск", primary = true) {
            StationAudioService.instance?.bleRemoteManager?.stopScan()
            setScanVisual("scanning", "Ищем пульт ещё раз…")
            startSearch(0, forceScan = true)
        }.apply {
            SpriteIcons.setStart(this, R.drawable.ic_refresh, 16, 6, UiTokens.ACCENT)
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                marginEnd = dp(12)
            }
        }

        val btnForget = makeAction("Забыть и найти", primary = false) {
            val mgr = StationAudioService.instance?.bleRemoteManager
            if (mgr == null) {
                setScanVisual("error", "Служба пульта ещё запускается.")
                return@makeAction
            }
            setScanVisual("scanning", "Удаляем старое подключение и ищем пульт…")
            mgr.forgetBondedRemotes { _, _ ->
                if (active) startSearch(0, forceScan = true)
            }
        }.apply {
            SpriteIcons.setStart(this, R.drawable.ic_sp_broom, 16, 6, UiTokens.TEXT_PRIMARY)
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                marginEnd = dp(12)
            }
        }

        btnClose = makeAction("Закрыть", primary = false) {
            finish()
        }

        btnRow.addView(btnRetry)
        btnRow.addView(btnForget)
        btnRow.addView(btnClose)
        card.addView(btnRow)

        root.addView(
            card,
            FrameLayout.LayoutParams(dp(640), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER)
        )
        setContentView(root)

        startDotPulse()
        startSearch(0, forceScan = false)
        btnClose.requestFocus()
    }

    private fun makeAction(label: String, primary: Boolean, onClick: () -> Unit): TextView {
        return TextView(this).apply {
            text = label
            textSize = 14f
            gravity = Gravity.CENTER
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(if (primary) UiTokens.ACCENT else UiTokens.TEXT_PRIMARY)
            setPadding(dp(22), dp(11), dp(22), dp(11))
            isFocusable = true
            isClickable = true
            setBackgroundResource(R.drawable.bg_choice_tv)
            SpatialUiKit.disableSystemHighlight(this)
            setOnClickListener { onClick() }
        }
    }

    private fun startDotPulse() {
        dotAnimator?.cancel()
        dotAnimator = ObjectAnimator.ofFloat(scanDot, View.ALPHA, 1f, 0.25f, 1f).apply {
            duration = 1100L
            repeatCount = ValueAnimator.INFINITE
            start()
        }
    }

    private fun stopDotPulse() {
        dotAnimator?.cancel()
        dotAnimator = null
        scanDot.alpha = 1f
    }

    private fun setScanVisual(state: String, detail: String) {
        statusTv.text = detail
        pairingHint.text = when (state) {
            "connected" -> "Проверьте стрелки на пульте.\nВыберите «Закрыть» и нажмите OK."
            "not_found" -> "Поднесите пульт ближе к станции.\nПроверьте, что батарейки заряжены."
            else -> pairingSteps
        }
        when (state) {
            "connected" -> {
                stopDotPulse()
                scanDotBg.setColor(UiTokens.ACTIVE)
                scanBadgeTv.text = "Bluetooth"
                scanBadgeTv.setTextColor(UiTokens.ACTIVE)
                statusTv.setTextColor(UiTokens.ACTIVE)
                val mgr = StationAudioService.instance?.bleRemoteManager
                val st = mgr?.getRemoteStatus()
                if (st != null && st.batteryPct >= 0 && !detail.contains("%")) {
                    statusTv.text = "$detail · Заряд ${st.batteryPct}%"
                }
            }
            "not_found", "error" -> {
                stopDotPulse()
                scanDotBg.setColor(UiTokens.BRAND)
                scanBadgeTv.text = "Повторите поиск"
                scanBadgeTv.setTextColor(UiTokens.ACCENT)
                statusTv.setTextColor(UiTokens.ACCENT)
                btnRetry.requestFocus()
            }
            else -> {
                scanDotBg.setColor(UiTokens.BRAND)
                scanBadgeTv.text = "Поиск по Bluetooth"
                scanBadgeTv.setTextColor(UiTokens.TEXT_SECONDARY)
                statusTv.setTextColor(UiTokens.TEXT_PRIMARY)
                if (dotAnimator == null) startDotPulse()
            }
        }
    }

    private fun startSearch(attempt: Int, forceScan: Boolean = false) {
        if (!active) return
        val manager = StationAudioService.instance?.bleRemoteManager
        if (manager == null) {
            if (attempt >= 10) {
                setScanVisual("error", "Служба пульта не запустилась. Нажмите «Повторить поиск».")
            } else {
                handler.postDelayed({ startSearch(attempt + 1, forceScan) }, 500)
            }
            return
        }
        manager.startAutoScanAndPair(60000L, forceScan = forceScan) { state, detail ->
            handler.post {
                if (active) setScanVisual(state, detail)
            }
        }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK && event?.repeatCount == 0) {
            finish()
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onDestroy() {
        active = false
        stopDotPulse()
        handler.removeCallbacksAndMessages(null)
        StationAudioService.instance?.bleRemoteManager?.stopScan()
        super.onDestroy()
    }
}
