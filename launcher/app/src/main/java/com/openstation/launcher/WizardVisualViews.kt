package com.openstation.launcher

import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Typeface
import android.util.TypedValue
import android.view.Choreographer
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin

internal object WizardColors {
    val canvas = TvStage.INK
    val panel = UiTokens.SURFACE
    val raised = 0xff2a3244.toInt()
    val border = UiTokens.BORDER
    val text = TvStage.WHITE
    val muted = TvStage.MUTED
    val signal = TvStage.BLUE
    val accent = TvStage.BLUE
    val success = Color.rgb(0x83, 0xd6, 0xab)
    val warning = Color.rgb(0xf2, 0xc3, 0x7b)
    val error = Color.rgb(0xff, 0x96, 0x8a)
}

/** Share the app artwork across TV headers, including the first start. */
internal class OpenStationMark(context: Context) : android.widget.ImageView(context) {
    init {
        setImageResource(R.mipmap.ic_launcher)
        scaleType = ScaleType.FIT_CENTER
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }
}

class WizardStepRailView(
    context: Context,
    labels: Array<String>,
    private val onStepSelected: (Int) -> Unit
) : LinearLayout(context) {

    private val buttons = ArrayList<TextView>(labels.size)
    private fun dp(value: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value.toFloat(), resources.displayMetrics).toInt()

    init {
        orientation = HORIZONTAL
        gravity = Gravity.CENTER
        setPadding(dp(2), dp(2), dp(2), dp(2))
        val labelColors = ColorStateList(
            arrayOf(intArrayOf(android.R.attr.state_focused), intArrayOf(android.R.attr.state_selected), intArrayOf()),
            intArrayOf(WizardColors.canvas, WizardColors.text, WizardColors.muted),
        )
        labels.forEachIndexed { index, label ->
            val button = TextView(context).apply {
                text = label
                textSize = 12.5f
                setTextColor(labelColors)
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                gravity = Gravity.CENTER
                isSingleLine = true
                val side = dp(if (resources.configuration.fontScale > 1.1f) 6 else 10)
                setPadding(side, dp(8), side, dp(8))
                isFocusable = true
                setBackgroundResource(R.drawable.bg_wizard_step)
                setOnClickListener { onStepSelected(index + 1) }
                layoutParams = LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
                    .apply { if (index < labels.lastIndex) marginEnd = dp(3) }
            }
            buttons.add(button)
            addView(button)
        }
    }

    fun setActiveStep(step: Int) {
        buttons.forEachIndexed { index, button ->
            button.isSelected = index + 1 == step
            if (button.isSelected) button.post {
                if (button.isSelected && !hasFocus()) {
                    button.requestRectangleOnScreen(android.graphics.Rect(0, 0, button.width, button.height), true)
                }
            }
        }
    }
}

/** Show the microphone reading from the last station sample, not a synthetic waveform. */
class WizardWaveformView(context: Context) : View(context) {
    private val meter = Paint(Paint.ANTI_ALIAS_FLAG)
    private var level = 0f
    private var speech = false

    fun updateTelemetry(rms: Int, noiseFloor: Int, vadSpeech: Boolean) {
        val aboveNoise = max(0f, rms.toFloat() - noiseFloor)
        val next = (aboveNoise / max(220f, noiseFloor * 1.5f + 220f)).coerceAtMost(1f)
        if (next != level || speech != vadSpeech) {
            level = next
            speech = vadSpeech
            invalidate()
        }
    }

    override fun onDraw(canvas: Canvas) {
        val count = 32
        val step = width.toFloat() / count
        val filled = (level * count + 0.5f).toInt()
        for (i in 0 until count) {
            meter.color = when {
                i >= filled -> WizardColors.border
                speech -> WizardColors.signal
                else -> WizardColors.muted
            }
            val left = i * step + step * 0.14f
            canvas.drawRect(left, height * 0.25f, left + step * 0.72f, height * 0.75f, meter)
        }
    }
}


/**
 * Interactive 24-LED Top Halo Ring + Mini Front Dot-Matrix preview of Station Max.
 */
class WizardLedRingPreviewView(context: Context) : View(context) {

    var ringMode: String = "music"
        set(value) {
            if (value == field) return
            field = value
            invalidate()
            updateAnimation()
        }
    var ringColor: Int = Color.parseColor("#00D4FF")
        set(value) {
            if (field == value) return
            field = value
            invalidate()
        }
    var audioLevel: Float = 0.35f

    private var phase = 0f
    private var running = false
    private var active = false
    private var lastFrameNs = 0L

    private val chassisPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val rimPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    private val ledGlowPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val ledCorePaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val matrixDotPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val hsv = floatArrayOf(0f, 0.9f, 1f)

    private val frameCb = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!running) return
            val dt = if (lastFrameNs == 0L) 0.016f else ((frameTimeNanos - lastFrameNs) / 1_000_000_000f).coerceIn(0.001f, 0.05f)
            lastFrameNs = frameTimeNanos
            phase += dt * 2.8f
            val liveEnergy = max(LiveOrbState.musicOverall, max(LiveOrbState.ttsRms, LiveOrbState.micRms))
            audioLevel += ((liveEnergy.coerceIn(0.08f, 1f)) - audioLevel) * 0.25f
            invalidate()
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    fun setPreviewActive(visible: Boolean) {
        active = visible
        updateAnimation()
    }

    private fun updateAnimation() {
        val animate = active && ringMode != "off" && ringMode != "solid"
        if (animate == running) return
        running = animate
        lastFrameNs = 0L
        if (animate) Choreographer.getInstance().postFrameCallback(frameCb)
        else Choreographer.getInstance().removeFrameCallback(frameCb)
    }

    override fun onDetachedFromWindow() {
        setPreviewActive(false)
        super.onDetachedFromWindow()
    }

    override fun onDraw(canvas: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        val sz = min(w, h)
        if (sz <= 8f) return
        val cx = w * 0.5f
        val cy = h * 0.5f
        val outerR = sz * 0.44f
        val ledRingR = sz * 0.37f

        // Station dark anodized top lid silhouette
        chassisPaint.color = WizardColors.canvas
        canvas.drawCircle(cx, cy, outerR, chassisPaint)
        rimPaint.strokeWidth = max(1.2f, sz * 0.008f)
        rimPaint.color = WizardColors.border
        canvas.drawCircle(cx, cy, outerR, rimPaint)

        // Subtle miniature 5x3 central LED matrix icon inside speaker top
        val dotR = max(1.0f, sz * 0.017f)
        val step = sz * 0.048f
        val matrixPhase = phase * 1.4f
        for (row in -1..1) {
            for (col in -2..2) {
                val active = ringMode != "off" && ((col + 2 + row + 3) % 2 == 0 || sin(matrixPhase + col * 0.9f) > 0.1f)
                val colr = if (ringMode == "off") WizardColors.border
                else Color.argb(if (active) 210 else 65, Color.red(ringColor), Color.green(ringColor), Color.blue(ringColor))
                matrixDotPaint.color = colr
                canvas.drawCircle(cx + col * step, cy + row * step, dotR, matrixDotPaint)
            }
        }

        // 24 individual perimeter LEDs matching the real Station Max hardware ring
        val ledCount = 24
        val nodeR = max(1.6f, sz * 0.029f)
        for (i in 0 until ledCount) {
            val angle = (i.toFloat() / ledCount) * (2f * PI.toFloat()) - PI.toFloat() * 0.5f
            val lx = cx + cos(angle) * ledRingR
            val ly = cy + sin(angle) * ledRingR

            var alpha = 1.0f
            var col = ringColor
            when (ringMode) {
                "off" -> {
                    alpha = 1f
                    col = WizardColors.border
                }
                "rainbow" -> {
                    hsv[0] = ((i.toFloat() / ledCount) * 360f + phase * 65f) % 360f
                    hsv[1] = 0.92f
                    hsv[2] = 1.0f
                    col = Color.HSVToColor(hsv)
                }
                "breathe" -> {
                    alpha = 0.25f + 0.75f * (0.5f + 0.5f * sin(phase * 1.3f))
                }
                "spinner" -> {
                    val head = (phase * 4.5f) % ledCount
                    val d = min(kotlin.math.abs(i - head), ledCount - kotlin.math.abs(i - head))
                    alpha = (1f - d / 5.5f).coerceIn(0.14f, 1.0f)
                }
                "music", "spectrum" -> {
                    hsv[0] = (185f + (i.toFloat() / ledCount) * 140f + phase * 30f) % 360f
                    hsv[1] = 0.85f
                    hsv[2] = 1.0f
                    val dynamicColor = Color.HSVToColor(hsv)
                    val pulse = 0.45f + 0.55f * audioLevel * (0.5f + 0.5f * sin(phase * 2.2f + i * 0.7f))
                    col = dynamicColor
                    alpha = pulse.coerceIn(0.25f, 1.0f)
                }
            }

            val glowA = if (ringMode == "off") 0 else (alpha * 55f).toInt().coerceIn(0, 255)
            val coreA = (alpha * 255f).toInt().coerceIn(0, 255)
            ledGlowPaint.color = Color.argb(glowA, Color.red(col), Color.green(col), Color.blue(col))
            ledCorePaint.color = Color.argb(coreA, Color.red(col), Color.green(col), Color.blue(col))
            canvas.drawCircle(lx, ly, nodeR * 2.2f, ledGlowPaint)
            canvas.drawCircle(lx, ly, nodeR, ledCorePaint)
        }
    }
}

/** Selection stays visible while focus moves to another colour. */
internal class WizardColorSwatch(context: Context, private val color: Int) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        strokeCap = Paint.Cap.ROUND
        strokeJoin = Paint.Join.ROUND
    }
    private val check = Path()
    private val checkColor = if (3 * Color.red(color) + 6 * Color.green(color) + Color.blue(color) > 1450) {
        WizardColors.canvas
    } else WizardColors.text

    override fun drawableStateChanged() {
        super.drawableStateChanged()
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        val unit = min(width, height) / 32f
        val cx = width / 2f
        val cy = height / 2f
        paint.style = Paint.Style.FILL
        paint.color = color
        canvas.drawCircle(cx, cy, unit * 10.5f, paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = 2.4f * unit
        if (isFocused || isPressed) {
            paint.color = WizardColors.text
            canvas.drawCircle(cx, cy, unit * 14.5f, paint)
        }
        if (isSelected) {
            paint.color = checkColor
            check.rewind()
            check.moveTo(cx - 5f * unit, cy)
            check.lineTo(cx - unit, cy + 4f * unit)
            check.lineTo(cx + 5f * unit, cy - 4f * unit)
            canvas.drawPath(check, paint)
        }
    }
}

/** Diagrams are drawn in a 200-unit square and only redrawn on a state change. */
class WizardHeroGlyphView(
    context: Context,
    private val glyphMode: Mode,
) : View(context) {
    enum class Mode { REMOTE, WIFI, OTA, MUSIC }

    var connected: Boolean = false
        set(value) {
            if (field == value) return
            field = value
            invalidate()
        }
    var ethernet: Boolean = false
        set(value) {
            if (field == value) return
            field = value
            invalidate()
        }
    var otaProgress: Int = -1
        set(value) {
            if (field == value) return
            field = value
            invalidate()
        }

    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        strokeJoin = Paint.Join.ROUND
        strokeCap = Paint.Cap.ROUND
    }
    private val box = RectF()
    private val path = Path()
    private val ink = Color.rgb(12, 13, 13)
    private val rim = Color.rgb(104, 108, 106)
    private val groove = Color.rgb(42, 44, 44)

    private fun fill(color: Int): Paint {
        paint.style = Paint.Style.FILL
        paint.color = color
        return paint
    }

    private fun stroke(color: Int, width: Float): Paint {
        paint.style = Paint.Style.STROKE
        paint.color = color
        paint.strokeWidth = width
        return paint
    }

    override fun onDraw(canvas: Canvas) {
        val scale = min(width, height) / 200f
        if (scale <= 0f) return
        canvas.save()
        canvas.translate(width / 2f, height / 2f)
        canvas.scale(scale, scale)
        when (glyphMode) {
            Mode.REMOTE -> drawRemote(canvas)
            Mode.WIFI -> drawNetwork(canvas)
            Mode.OTA -> drawUpdate(canvas)
            Mode.MUSIC -> drawRecord(canvas)
        }
        canvas.restore()
    }

    // Show the exact pair of buttons to hold, then highlight OK after pairing.
    private fun drawRemote(canvas: Canvas) {
        val light = WizardColors.text
        val highlight = WizardColors.signal
        val pair = if (connected) rim else highlight
        box.set(-35f, -97f, 35f, 97f)
        canvas.drawRoundRect(box, 17f, 17f, fill(WizardColors.raised))
        canvas.drawRoundRect(box, 17f, 17f, stroke(rim, 1.2f))
        canvas.drawCircle(0f, -80f, 9f, fill(ink))
        box.set(-4f, -84f, 4f, -76f)
        canvas.drawArc(box, -50f, 280f, false, stroke(light, 1.2f))
        canvas.drawLine(0f, -85f, 0f, -80f, paint)
        canvas.drawCircle(0f, -38f, 26f, fill(ink))
        canvas.drawCircle(0f, -38f, 26f, stroke(rim, 1.2f))
        canvas.drawCircle(0f, -38f, 12f, fill(if (connected) highlight else WizardColors.raised))
        canvas.save()
        canvas.translate(0f, -38f)
        repeat(4) {
            canvas.drawLine(-2.5f, -18f, 0f, -21f, stroke(light, 1.4f))
            canvas.drawLine(0f, -21f, 2.5f, -18f, paint)
            canvas.rotate(90f)
        }
        canvas.restore()
        for (i in -1..1) canvas.drawCircle(i * 21f, 3f, 9f, fill(ink))
        canvas.drawCircle(0f, 3f, 9f, stroke(pair, if (connected) 1f else 2f))
        path.rewind()
        path.moveTo(-4f, 3f)
        path.lineTo(0f, -1f)
        path.lineTo(4f, 3f)
        path.lineTo(4f, 7f)
        path.lineTo(-4f, 7f)
        path.close()
        canvas.drawPath(path, stroke(light, 1.2f))
        for (i in -1..1) canvas.drawLine(17f, 3f + i * 3f, 25f, 3f + i * 3f, paint)
        canvas.drawLine(-24f, 3f, -17f, 3f, paint)
        canvas.drawLine(-24f, 3f, -21f, 0f, paint)
        canvas.drawLine(-24f, 3f, -21f, 6f, paint)
        box.set(-10f, 20f, 10f, 69f)
        canvas.drawRoundRect(box, 10f, 10f, fill(ink))
        canvas.drawRoundRect(box, 10f, 10f, stroke(rim, 1f))
        canvas.drawLine(-4f, 31f, 4f, 31f, stroke(light, 1.5f))
        canvas.drawLine(0f, 27f, 0f, 35f, paint)
        canvas.drawLine(-4f, 58f, 4f, 58f, paint)
        if (!connected) canvas.drawCircle(0f, 58f, 10f, stroke(pair, 2f))
    }

    private fun drawNetwork(canvas: Canvas) {
        val signal = if (connected) WizardColors.success else WizardColors.signal
        if (ethernet) {
            box.set(-42f, -48f, 42f, 19f)
            canvas.drawRoundRect(box, 7f, 7f, stroke(WizardColors.text, 5f))
            for (i in 0..5) canvas.drawLine(i * 11f - 27.5f, -45f, i * 11f - 27.5f, -26f, stroke(signal, 4f))
            canvas.drawLine(0f, 20f, 0f, 64f, stroke(WizardColors.text, 6f))
            canvas.drawLine(-17f, 30f, 17f, 30f, stroke(WizardColors.text, 5f))
        } else {
            canvas.drawCircle(0f, 44f, 10f, fill(signal))
            for (i in 1..3) {
                val r = i * 28f + 10f
                box.set(-r, 44f - r, r, 44f + r)
                canvas.drawArc(box, -135f, 90f, false,
                    stroke(if (connected) WizardColors.text else rim, 8f))
            }
        }
    }

    private fun drawUpdate(canvas: Canvas) {
        canvas.drawCircle(0f, 0f, 82f, stroke(WizardColors.border, 3f))
        if (otaProgress >= 0) {
            box.set(-82f, -82f, 82f, 82f)
            canvas.drawArc(box, -90f, otaProgress.coerceIn(0, 100) * 3.6f, false, stroke(WizardColors.signal, 5f))
        }
        if (connected) {
            canvas.drawLine(-29f, 1f, -8f, 22f, stroke(WizardColors.success, 7f))
            canvas.drawLine(-8f, 22f, 30f, -22f, paint)
        } else {
            canvas.drawLine(0f, -35f, 0f, 13f, stroke(WizardColors.signal, 6f))
            canvas.drawLine(-18f, -4f, 0f, 14f, paint)
            canvas.drawLine(0f, 14f, 18f, -4f, paint)
            canvas.drawLine(-31f, 34f, 31f, 34f, stroke(WizardColors.text, 5f))
        }
    }

    private fun drawRecord(canvas: Canvas) {
        canvas.drawCircle(0f, 0f, 96f, fill(ink))
        for (i in 0..11) {
            val r = 37f + i * 5f
            canvas.drawCircle(0f, 0f, r, stroke(groove, 1f))
            box.set(-r, -r, r, r)
            canvas.drawArc(box, -73f, 29f, false, stroke(WizardColors.border, 1f))
            canvas.drawArc(box, 107f, 29f, false, paint)
        }
        canvas.drawCircle(0f, 0f, 30f, fill(WizardColors.signal))
        canvas.drawCircle(0f, 0f, 5f, fill(ink))
    }
}
