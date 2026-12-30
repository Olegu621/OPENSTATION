package com.openstation.launcher

import android.app.Activity
import android.animation.ValueAnimator
import android.content.Intent
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Typeface
import android.os.Bundle
import android.os.SystemClock
import android.provider.Settings
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import org.json.JSONObject
import java.util.concurrent.Executors
import kotlin.math.min
import kotlin.math.roundToInt

/** The approval controls never sit at an edge, even on a badly cropped TV. */
@Suppress("DEPRECATION")
class DisplaySettingsActivity : Activity() {
    private val worker = Executors.newSingleThreadExecutor { Thread(it,"TV calibration") }
    private lateinit var screen: FrameLayout
    private lateinit var guides: Corners
    private lateinit var title: TextView
    private lateinit var displayInfo: TextView
    private lateinit var size: Stepper
    private lateinit var rate: Stepper
    private lateinit var hint: TextView
    private lateinit var result: TextView
    private lateinit var test: TextView
    private lateinit var reset: TextView
    private lateinit var androidButton: TextView
    private lateinit var controls: LinearLayout
    private lateinit var approve: LinearLayout
    private lateinit var keep: TextView
    private var scale = 1f
    private var rates = listOf(0)
    private var originalMargin = 0
    private var originalRate = 0
    private var wanted = 0
    private var wantedRate = 0
    private var system = false
    private var waiting = true
    private var trying = false
    private var deadline = 0L
    private var ticket = 0L
    @Volatile private var leaving = false
    @Volatile private var pendingTicket = 0L

    private fun px(v: Int) = (v * scale).roundToInt()
    private fun text(label: String, sp: Int, color: Int = TvStage.WHITE, medium: Boolean = false) =
        TextView(this).apply {
            text = label
            gravity = Gravity.CENTER
            includeFontPadding = false
            typeface = Typeface.create(if (medium) "sans-serif-medium" else "sans-serif", Typeface.NORMAL)
            setTextColor(color)
            setTextSize(TypedValue.COMPLEX_UNIT_PX, sp * scale)
        }

    private fun button(label: String, click: () -> Unit) = text(label, 17, medium=true).apply {
        isFocusable = true
        setTextColor(TvStage.colors(TvStage.WHITE))
        TvStage.focus(this,0x24ffffff,13f)
        setOnClickListener { if (!waiting) click() }
    }

    private fun row() = LinearLayout(this).apply { gravity = Gravity.CENTER }
    private fun cell(w: Int, h: Int, gap: Int = 0) = LinearLayout.LayoutParams(px(w),px(h)).apply {
        marginStart = px(gap)
        marginEnd = px(gap)
    }

    private inner class Stepper(val change: (Int) -> Unit, accept: () -> Unit) :
        TextView(this@DisplaySettingsActivity) {
        private val arrow = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            strokeCap = Paint.Cap.ROUND
            strokeWidth = px(2).toFloat()
        }
        private var touchSide = 0
        private var downAllowed = true
        private var upAllowed = true

        init {
            isFocusable = true
            gravity = Gravity.CENTER
            includeFontPadding = false
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            setTextSize(TypedValue.COMPLEX_UNIT_PX, 18f * scale)
            setTextColor(TvStage.colors(TvStage.WHITE))
            TvStage.focus(this,0x24ffffff,13f)
            setOnClickListener { if (!waiting) accept() }
            setOnKeyListener { _,code,event ->
                val dir = when (code) {
                    KeyEvent.KEYCODE_DPAD_LEFT -> -1
                    KeyEvent.KEYCODE_DPAD_RIGHT -> 1
                    else -> return@setOnKeyListener false
                }
                if (!waiting && event.action == KeyEvent.ACTION_DOWN) change(dir)
                true
            }
        }

        fun bind(value: String, left: Boolean, right: Boolean) {
            downAllowed = left
            upAllowed = right
            text = value
            invalidate()
        }

        override fun onTouchEvent(event: MotionEvent): Boolean {
            if (!isClickable) return false
            val side = when {
                event.x < width*0.27f -> -1
                event.x > width*0.73f -> 1
                else -> 0
            }
            if (event.actionMasked == MotionEvent.ACTION_DOWN) touchSide = side
            if (touchSide == 0) return super.onTouchEvent(event)
            val inside = event.x in 0f..width.toFloat() && event.y in 0f..height.toFloat() && side == touchSide
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> isPressed = inside
                MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_UP -> {
                    isPressed = false
                    if (inside && !waiting && event.actionMasked == MotionEvent.ACTION_UP) change(side)
                    touchSide = 0
                }
            }
            return true
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            if (!isClickable) return
            val dx = px(22).toFloat()
            val dy = px(6).toFloat()
            val y = height/2f
            for (i in 0..1) {
                arrow.color = currentTextColor
                if (!(if (i == 0) downAllowed else upAllowed)) arrow.alpha = 48
                val x = if (i == 0) dx else width-dx
                val x2 = if (i == 0) x+dy else x-dy
                canvas.drawLine(x2,y-dy,x,y,arrow)
                canvas.drawLine(x,y,x2,y+dy,arrow)
            }
        }
    }

    private fun immersive() {
        window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
            View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_LAYOUT_STABLE or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        immersive()
        scale = resources.displayMetrics.let { min(it.widthPixels / 960f,it.heightPixels / 540f) }
        screen = FrameLayout(this)
        TvStage.backdrop(screen, TvStage.Style.SETTINGS)
        guides = Corners()
        screen.addView(guides, FrameLayout.LayoutParams(-1,-1))
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
        }
        screen.addView(content,FrameLayout.LayoutParams(-1,-2,Gravity.CENTER))
        displayInfo = text("",16,TvStage.BLUE,true)
        title = text("Изображение на ТВ",32,medium=true)
        hint = text("Проверяем параметры экрана…",17,TvStage.MUTED).apply { maxLines = 2 }
        content.addView(displayInfo,cell(680,32))
        content.addView(title,cell(680,59))
        content.addView(hint,cell(690,58))
        controls = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; gravity = Gravity.CENTER }
        content.addView(controls,cell(700,210))
        size = Stepper(::adjustSize,::preview).apply { id = View.generateViewId() }
        rate = Stepper(::adjustRate) { adjustRate(1) }.apply { id = View.generateViewId() }
        controls.addView(row().apply {
            addView(text("Размер картинки",19,medium=true).apply { gravity = Gravity.CENTER_VERTICAL },cell(255,52))
            addView(size,cell(248,52))
        },cell(570,66))
        controls.addView(row().apply {
            addView(text("Частота экрана",19,medium=true).apply { gravity = Gravity.CENTER_VERTICAL },cell(255,52))
            addView(rate,cell(248,52))
        },cell(570,66))
        test = button("Проверить",::preview).apply { id = View.generateViewId() }
        reset = button("Сбросить") {
            wanted = 0
            wantedRate = 0
            update()
            test.requestFocus()
        }
        androidButton = button("Экран Android") {
            try { startActivity(Intent(Settings.ACTION_DISPLAY_SETTINGS)) }
            catch (_: RuntimeException) { result.text = "В этой версии Android нет отдельных настроек экрана." }
        }
        controls.addView(row().apply {
            addView(test,cell(162,48,6))
            addView(reset,cell(137,48,6))
            addView(androidButton,cell(177,48,6))
        },cell(660,78))
        result = text("",16,TvStage.GOLD).apply { maxLines = 2 }
        approve = row()
        keep = button("Сохранить") { confirm(true) }
        approve.addView(keep,cell(190,52,7))
        approve.addView(button("Вернуть") { confirm(false) },cell(190,52,7))
        approve.visibility = View.GONE
        content.addView(approve,cell(660,95))
        content.addView(result,cell(690,57))
        controls.visibility = View.INVISIBLE
        setContentView(screen)
        load()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) {
            immersive()
            if (::displayInfo.isInitialized) syncDisplayInfo()
        }
    }

    private fun load() {
        waiting = true
        request(null) { reply ->
            if (reply?.has("error") == true) {
                showError(reply.optString("error"))
                return@request
            }
            waiting = false
            system = reply?.optBoolean("ok") == true && reply.has("permille") && reply.has("width")
            originalMargin = if (system) reply?.optInt("permille",0) ?: 0 else ScreenPreferences.margin(this)
            val modes = ScreenPreferences.rates(windowManager.defaultDisplay)
            rates = if (modes.size > 1) listOf(0) + modes else listOf(0)
            originalRate = ScreenPreferences.rate(this).takeIf { it in rates } ?: 0
            wanted = ScreenPolicy.margin(originalMargin)
            wantedRate = originalRate
            ScreenPreferences.applyRate(this, originalRate)
            controls.visibility = View.VISIBLE
            rate.isFocusable = rates.size > 1
            rate.isClickable = rates.size > 1
            // Down must lead to the primary action, not the closest system shortcut.
            size.nextFocusDownId = if (rates.size > 1) rate.id else test.id
            rate.nextFocusDownId = test.id
            rate.nextFocusUpId = size.id
            val lastSetting = if (rates.size > 1) rate.id else size.id
            test.nextFocusUpId = lastSetting
            reset.nextFocusUpId = lastSetting
            androidButton.nextFocusUpId = lastSetting
            if (rates.size == 1) {
                rate.background = null
                rate.setTextColor(TvStage.MUTED)
            }
            androidButton.visibility = if (Intent(Settings.ACTION_DISPLAY_SETTINGS).resolveActivity(packageManager) != null)
                View.VISIBLE else View.GONE
            size.requestFocus()
            syncDisplayInfo()
            update()
        }
    }

    private fun request(action: String?, id: Long = 0L, callback: (JSONObject?) -> Unit) {
        val margin = wanted
        worker.execute {
            val reply = ScreenPreferences.request(action, margin, id)
            if (action == "preview") pendingTicket = reply?.optLong("ticket") ?: 0L
            runOnUiThread {
                if (!leaving && !isDestroyed && !isFinishing) callback(reply)
            }
        }
    }

    private fun adjustSize(dir: Int) {
        wanted = ScreenPolicy.margin(wanted, dir)
        update()
    }

    private fun adjustRate(dir: Int) {
        if (rates.size < 2) return
        wantedRate = rates[(rates.indexOf(wantedRate) + dir + rates.size) % rates.size]
        update()
    }

    private fun actualRate(): String {
        val d = windowManager.defaultDisplay
        val mode = d.mode
        val hz = ScreenPolicy.rate(mode.physicalWidth,mode.physicalHeight,mode.physicalWidth,mode.physicalHeight,d.refreshRate)
        return ScreenPolicy.label(hz)
    }

    private fun syncDisplayInfo() {
        val mode = windowManager.defaultDisplay.mode
        val metrics = resources.displayMetrics
        val resolution = ScreenPolicy.resolution(mode.physicalWidth,mode.physicalHeight,
            metrics.widthPixels >= metrics.heightPixels)
        val hz = actualRate()
        val info = "$resolution     ·     $hz"
        if (displayInfo.text.toString() != info) displayInfo.text = info
        if (::rate.isInitialized && rates.size == 1) rate.bind(hz,false,false)
    }

    private fun update() {
        val percent = 100 - wanted/5
        size.bind("$percent%",wanted < 60,wanted > 0)
        size.contentDescription = "Размер картинки $percent процентов"
        if (rates.size > 1) rate.bind(ScreenPolicy.label(wantedRate),true,true)
        hint.text = "Подгоните размер стрелками влево и вправо.\nВсе четыре уголка должны быть видны."
        guides.moveTo(ScreenPolicy.scale(if (system) originalMargin else 0,wanted))
        result.text = when {
            !system -> "Размер изменится только в OpenStation. Для других приложений откройте настройки ТВ."
            originalMargin < 0 -> "На ТВ уже есть свои отступы. Сохраните изменения только после проверки."
            rates.size == 1 -> "Размер изменится во всех приложениях.\nДругих частот для этого разрешения нет."
            else -> "Размер изменится во всех приложениях.\nВыбранная частота действует в OpenStation."
        }
    }

    private fun preview() {
        if (waiting || trying) return
        if (originalMargin == wanted && wantedRate == originalRate && (!system || ScreenPreferences.margin(this) == 0)) {
            result.text = "Эти параметры уже установлены."
            return
        }
        waiting = true
        result.text = "Проверяем изображение…"
        if (!system || wanted == originalMargin) {
            startTrial(0L,20)
        } else request("preview") { reply ->
            if (reply?.optBoolean("ok") != true || reply.optLong("ticket") <= 0L) showError(reply?.optString("error").orEmpty())
            else startTrial(reply.optLong("ticket"),reply.optInt("seconds",20))
        }
    }

    private fun startTrial(id: Long, seconds: Int) {
        ticket = id
        waiting = false
        trying = true
        deadline = SystemClock.elapsedRealtime() + (if (id == 0L) 20 else seconds.coerceIn(1,20))*1000L
        ScreenPreferences.applyRate(this,wantedRate)
        controls.visibility = View.GONE
        approve.visibility = View.VISIBLE
        title.text = "Видны все четыре уголка?"
        val ratio = if (system) 1f else ScreenPolicy.scale(0,wanted)
        guides.moveTo(1f, animate = false)
        screen.scaleX = ratio
        screen.scaleY = ratio
        hint.text = "Размер картинки  ${100 - wanted/5}%" +
            if (wantedRate > 0) "     ·     Выбрано  " + ScreenPolicy.label(wantedRate) else ""
        keep.requestFocus()
        tick.run()
    }

    private val tick = object : Runnable {
        override fun run() {
            if (!trying || waiting || leaving) return
            val left = (deadline - SystemClock.elapsedRealtime() + 999L) / 1000L
            if (left <= 0L) return confirm(false)
            syncDisplayInfo()
            result.text = "Прежние параметры вернутся через $left с"
            screen.postDelayed(this, 1000L)
        }
    }

    private fun confirm(accept: Boolean) {
        if (waiting || !trying) return
        val save = accept && SystemClock.elapsedRealtime() < deadline
        waiting = true
        screen.removeCallbacks(tick)
        result.text = if (save) "Сохраняем…" else "Возвращаем прежние параметры…"
        pendingTicket = 0L
        if (ticket == 0L) complete(save)
        else request(if (save) "keep" else "cancel",ticket) { reply ->
            ticket = 0L
            if (save && reply?.optBoolean("ok") != true) showError(reply?.optString("error").orEmpty())
            else complete(save)
        }
    }

    private fun complete(save: Boolean) {
        if (save) ScreenPreferences.save(this, if (system) 0 else wanted, wantedRate)
        else ScreenPreferences.applyRate(this,originalRate)
        trying = false
        finish()
    }

    private fun showError(message: String) {
        if (trying) ScreenPreferences.applyRate(this,originalRate)
        waiting = false
        trying = false
        approve.visibility = View.GONE
        controls.visibility = View.INVISIBLE
        title.text = "Изображение на ТВ"
        hint.text = message.ifBlank { "Станция не подтвердила настройку экрана." }
        result.text = "Нажмите ОК, чтобы проверить ещё раз, или Назад для выхода."
    }

    override fun onKeyDown(code: Int, event: KeyEvent): Boolean {
        if (code == KeyEvent.KEYCODE_BACK && trying) {
            if (!waiting) confirm(false)
            return true
        }
        if (code == KeyEvent.KEYCODE_DPAD_CENTER && !trying && controls.visibility != View.VISIBLE) {
            if (!waiting) load()
            return true
        }
        return super.onKeyDown(code, event)
    }

    // Translucent system windows (including the Home chooser) can hide
    // the approval buttons without stopping this Activity.
    override fun onPause() {
        super.onPause()
        if (trying || waiting) leave()
    }

    override fun onStop() {
        super.onStop()
        leave()
    }

    private fun leave() {
        if (leaving) return
        leaving = true
        screen.removeCallbacks(tick)
        guides.stop()
        // Queued behind the preview, including when Home was pressed mid-request.
        worker.execute {
            val token = pendingTicket
            if (token != 0L) ScreenPreferences.request("cancel",ticket=token)
        }
        worker.shutdown()
        if (!isFinishing) finish()
    }

    private inner class Corners : View(this@DisplaySettingsActivity) {
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { strokeCap = Paint.Cap.ROUND }
        private var ratio = 1f
        private var movement: ValueAnimator? = null

        fun stop() { movement?.cancel(); movement = null }

        fun moveTo(target: Float, animate: Boolean = true) {
            stop()
            if (!animate || ratio == target || !TvStage.motionEnabled(this)) {
                ratio = target
                invalidate()
                return
            }
            movement = ValueAnimator.ofFloat(ratio, target).apply {
                duration = 140
                addUpdateListener { ratio = it.animatedValue as Float; invalidate() }
                start()
            }
        }

        override fun onDraw(canvas: Canvas) {
            val dx = (width * (1f - ratio) / 2f).coerceAtLeast(0f) + px(6)
            val dy = (height * (1f - ratio) / 2f).coerceAtLeast(0f) + px(6)
            val len = px(38).toFloat()
            paint.color = TvStage.BLUE
            paint.strokeWidth = px(3).toFloat()
            for (i in 0..3) {
                val x = if (i % 2 == 0) dx else width-dx
                val y = if (i < 2) dy else height-dy
                val sx = if (i % 2 == 0) 1 else -1
                val sy = if (i < 2) 1 else -1
                canvas.drawLine(x, y, x + sx*len,y,paint)
                canvas.drawLine(x, y, x,y + sy*len,paint)
            }
        }
    }
}
