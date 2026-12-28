package com.openstation.launcher

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.graphics.Typeface
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.TextView
import com.openstation.launcher.RemotePairingProgress.Step

class RemoteSetupActivity : Activity() {
    companion object {
        const val EXTRA_FORCE_SCAN = "forceScan"
        const val EXTRA_AFTER_FORGET = "afterForget"
        private const val SCAN_MS = 60_000L
    }

    private val handler = Handler(Looper.getMainLooper())
    private var progress = RemotePairingProgress()
    private lateinit var remote: WizardHeroGlyphView
    private lateinit var titleTv: TextView
    private lateinit var hint: TextView
    private lateinit var status: TextView
    private lateinit var retry: TextView
    private lateinit var forget: TextView
    private lateinit var close: TextView
    private val steps = mutableListOf<TextView>()
    private var scanDeadline = 0L

    // Размеры макета задаются в dp для ТВ с разной плотностью экрана.
    private fun dp(value: Int) =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value.toFloat(), resources.displayMetrics).toInt()

    // На ТВ этапы не интерактивны: стрелки перемещают фокус только между действиями.
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        StationAudioService.ensureStarted(this)
        val root = LinearLayout(this).apply {
            gravity = Gravity.CENTER
            orientation = LinearLayout.HORIZONTAL
            TvStage.backdrop(this, TvStage.Style.STATION)
        }
        val width = resources.configuration.screenWidthDp.coerceAtMost(1050)
        val heroSize = minOf(width / 3, resources.configuration.screenHeightDp * 2 / 3)
        remote = WizardHeroGlyphView(this, WizardHeroGlyphView.Mode.REMOTE)
        root.addView(remote, dp(heroSize), dp(heroSize))
        val column = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(column, dp(width * 54 / 100), WRAP_CONTENT)
        column.addView(label("ПОДКЛЮЧЕНИЕ ПУЛЬТА", 12, TvStage.MUTED).apply { letterSpacing = 0.12f })
        val rail = LinearLayout(this).apply { setPadding(0, dp(18), 0, dp(20)) }
        for (step in Step.values()) {
            val chip = label("", 14, TvStage.MUTED).apply {
                gravity = Gravity.CENTER
                setPadding(0, dp(9), 0, dp(9))
            }
            steps.add(chip)
            rail.addView(chip, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f).apply {
                if (step != Step.BUTTONS) marginEnd = dp(7)
            })
        }
        column.addView(rail, MATCH_PARENT, WRAP_CONTENT)
        titleTv = label("", 29, TvStage.WHITE).apply { typeface = Typeface.DEFAULT_BOLD }
        column.addView(titleTv)
        hint = label("", 17, UiTokens.TEXT_SECONDARY).apply {
            setLineSpacing(dp(2).toFloat(), 1f)
            setPadding(0, dp(8), 0, dp(14))
            minLines = 3
        }
        column.addView(hint, MATCH_PARENT, WRAP_CONTENT)
        status = label("", 15, TvStage.BLUE).apply { minLines = 2 }
        column.addView(status, MATCH_PARENT, WRAP_CONTENT)
        val actions = LinearLayout(this).apply { setPadding(0, dp(15), 0, 0) }
        retry = action("Повторить поиск") { begin(forceScan = true) }
        forget = action("Забыть пульт") { confirmForget() }
        close = action("Закрыть") { finish() }
        actions.addView(retry)
        actions.addView(close)
        actions.addView(forget)
        column.addView(actions)
        setContentView(root)
        begin(intent.getBooleanExtra(EXTRA_FORCE_SCAN, false))
    }

    // Дубликат команды во время сопряжения не должен перебить системный запрос Android.
    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        val force = intent.getBooleanExtra(EXTRA_FORCE_SCAN, false)
        if (intent.getBooleanExtra(EXTRA_AFTER_FORGET, false) || progress.canRestart(force)) begin(force)
    }

    // Общая типографика мастера использует палитру лаунчера.
    private fun label(value: String, size: Int, color: Int) = TextView(this).apply {
        text = value
        textSize = size.toFloat()
        setTextColor(color)
    }

    // Контрастное выделение текущей кнопки доступно и для экранной крестовины.
    private fun action(value: String, click: () -> Unit) = label(value, 14, TvStage.WHITE).apply {
        setTextColor(TvStage.colors(TvStage.WHITE))
        TvStage.focus(this, WizardColors.raised, 9f)
        setPadding(dp(15), dp(12), dp(15), dp(12))
        isFocusable = true
        setOnClickListener { click() }
        layoutParams = LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { marginEnd = dp(9) }
    }

    // Сброс всех пар — самостоятельное действие, а не часть обычного повтора.
    private fun confirmForget() {
        val dialog = AlertDialog.Builder(this)
            .setIcon(R.drawable.ic_sp_broom)
            .setTitle("Забыть пульты станции?")
            .setMessage("Станция удалит сохранённые подключения пультов Яндекса и начнёт новый поиск.")
            .setNegativeButton("Отмена", null)
            .setPositiveButton("Забыть и найти") { _, _ -> begin(forceScan = true, forgetFirst = true) }
            .show()
        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).requestFocus()
    }

    // У каждой попытки свой объект состояния. Ответы предыдущей попытки больше не меняют экран.
    private fun begin(forceScan: Boolean, forgetFirst: Boolean = false) {
        handler.removeCallbacksAndMessages(null)
        progress = RemotePairingProgress()
        render()
        awaitManager(progress, forceScan, forgetFirst, 0)
    }

    // Служба может стартовать позже экрана. Удаление выполняется только после явного подтверждения.
    private fun awaitManager(attempt: RemotePairingProgress, forceScan: Boolean, forgetFirst: Boolean, count: Int) {
        if (isFinishing || isDestroyed || progress !== attempt) return
        val manager = StationAudioService.instance?.bleRemoteManager
        if (manager == null) {
            if (count < 10) {
                handler.postDelayed({ awaitManager(attempt, forceScan, forgetFirst, count + 1) }, 500L)
            } else {
                attempt.update("error", "Служба пульта не запустилась. Повторите поиск.")
                render()
            }
            return
        }
        if (forgetFirst) {
            manager.forgetBondedRemotes { _, _ -> awaitManager(attempt, true, false, 0) }
            return
        }
        manager.startAutoScanAndPair(SCAN_MS, forceScan = forceScan) { state, detail ->
            if (isFinishing || isDestroyed || progress !== attempt || !attempt.busy) return@startAutoScanAndPair
            attempt.update(state, detail)
            if (attempt.searching) scanDeadline = SystemClock.elapsedRealtime() + SCAN_MS
            render()
        }
    }

    // Обратный отсчёт относится только к сканированию, а не ко всему сопряжению.
    private val countdown = object : Runnable {
        // Если сторонний экран остановил поиск без ответа, не оставляем мастер на нуле.
        override fun run() {
            val remaining = scanDeadline - SystemClock.elapsedRealtime()
            if (remaining < -1000L) {
                progress.update("error", "Поиск прерван. Повторите попытку.")
                render()
                return
            }
            status.text = if (remaining > 0) getString(R.string.remote_pair_countdown, (remaining + 999) / 1000)
                else "Завершаем поиск…"
            handler.postDelayed(this, 1000L)
        }
    }

    // Оставляем причину ошибки и отмеченный шаг до явного повтора либо закрытия.
    private fun render() {
        handler.removeCallbacks(countdown)
        val current = progress.step.ordinal
        val color = when {
            progress.connected -> WizardColors.success
            progress.failed -> WizardColors.error
            else -> TvStage.BLUE
        }
        steps.forEachIndexed { index, chip ->
            val done = progress.connected || index < current
            val active = !done && index == current
            val prefix = if (done) "✓" else if (active && progress.failed) "!" else "${index + 1}"
            chip.text = getString(R.string.remote_pair_step, prefix, Step.values()[index].label)
            chip.setTextColor(if (active) TvStage.INK else if (done) WizardColors.success else TvStage.MUTED)
            chip.background = TvStage.face(if (active) color else WizardColors.raised, dp(8).toFloat())
        }
        remote.connected = progress.step == Step.BUTTONS
        titleTv.text = progress.title
        hint.text = progress.hint
        status.setTextColor(color)
        status.accessibilityLiveRegion = if (progress.searching) View.ACCESSIBILITY_LIVE_REGION_NONE
            else View.ACCESSIBILITY_LIVE_REGION_POLITE
        val device = if (progress.busy) null else StationAudioService.instance?.bleRemoteManager?.getRemoteStatus()
        if (progress.searching) countdown.run() else {
            val battery = device?.batteryPct?.takeIf { progress.connected && it in 0..100 }
            status.text = if (battery == null) progress.detail else getString(R.string.remote_pair_battery, progress.detail, battery)
        }
        retry.visibility = if (progress.busy) View.GONE else View.VISIBLE
        retry.text = if (progress.connected) "Другой пульт" else "Повторить поиск"
        forget.visibility = if (device?.bonded == true) View.VISIBLE else View.GONE
        close.text = if (progress.connected) "Готово" else "Закрыть"
        if (progress.failed) retry.requestFocus() else close.requestFocus()
    }

    // Системный диалог сопряжения временно перекрывает мастер, поэтому не отменяем поиск в onPause.
    override fun onDestroy() {
        handler.removeCallbacksAndMessages(null)
        if (progress.busy) StationAudioService.instance?.bleRemoteManager?.stopScan()
        super.onDestroy()
    }
}
