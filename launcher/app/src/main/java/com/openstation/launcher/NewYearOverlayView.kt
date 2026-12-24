package com.openstation.launcher

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RadialGradient
import android.graphics.Shader
import android.os.SystemClock
import android.view.View
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.sin
import kotlin.random.Random

/**
 * Native "Cozy New Year" overlay controlled by the built-in `new_year` plugin.
 * Draws falling warm snowflakes and a gently swaying 14-bulb garland above the
 * launcher UI and screensaver without consuming focus or input events.
 */
class NewYearOverlayView(context: Context) : View(context) {

    private companion object {
        const val BULB_COUNT = 14
        const val MAX_SNOW_COUNT = 140
        const val TWO_PI = (PI * 2.0).toFloat()
        const val FRAME_INTERVAL_MS = 33L
        val BULB_COLORS = intArrayOf(
            0xFFFFD27D.toInt(),
            0xFFFFB65C.toInt(),
            0xFFFF9D7A.toInt(),
            0xFFB9E58F.toInt()
        )
    }

    private val density = resources.displayMetrics.density.coerceAtLeast(1f)
    private var effectEnabled = false
    private var hostActive = false
    private var snowCount = 70
    private var garlandEnabled = true
    private var sceneInitialized = false
    private var sceneW = 0
    private var sceneH = 0
    private var startNs = 0L
    private var lastFrameSec = 0f

    private val flakeX = FloatArray(MAX_SNOW_COUNT)
    private val flakeY = FloatArray(MAX_SNOW_COUNT)
    private val flakeR = FloatArray(MAX_SNOW_COUNT)
    private val flakeSpeed = FloatArray(MAX_SNOW_COUNT)
    private val flakeDrift = FloatArray(MAX_SNOW_COUNT)
    private val flakePhase = FloatArray(MAX_SNOW_COUNT)
    private val flakeAlpha = FloatArray(MAX_SNOW_COUNT)
    private val rnd = Random(1223)

    private val bulbX = FloatArray(BULB_COUNT)
    private val bulbOffsetY = FloatArray(BULB_COUNT)
    private val bulbPhase = FloatArray(BULB_COUNT)
    private val bulbSize = FloatArray(BULB_COUNT)

    private val snowPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val snowCorePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.FILL
        color = Color.rgb(255, 248, 230)
    }
    private val wirePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
        color = Color.argb(135, 246, 195, 106)
    }
    private val bulbPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val glowPaint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
    private val garlandPath = Path()

    // Pre-rendered radial glow bitmaps (one per bulb color) to avoid per-frame RadialGradient GC churn.
    private val glowBitmaps: Array<Bitmap> = Array(BULB_COLORS.size) { idx ->
        val size = 96
        val bmp = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888)
        val c = Canvas(bmp)
        val col = BULB_COLORS[idx]
        val cr = Color.red(col)
        val cg = Color.green(col)
        val cb = Color.blue(col)
        val p = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            shader = RadialGradient(
                size * 0.5f,
                size * 0.5f,
                size * 0.5f,
                intArrayOf(
                    Color.argb(195, cr, cg, cb),
                    Color.argb(68, cr, cg, cb),
                    Color.TRANSPARENT
                ),
                floatArrayOf(0f, 0.45f, 1f),
                Shader.TileMode.CLAMP
            )
        }
        c.drawCircle(size * 0.5f, size * 0.5f, size * 0.5f, p)
        bmp
    }

    private val dstRect = android.graphics.RectF()

    private val tickRunnable = object : Runnable {
        override fun run() {
            if (!shouldAnimate()) return
            invalidate()
            postDelayed(this, FRAME_INTERVAL_MS)
        }
    }

    init {
        isClickable = false
        isFocusable = false
        isFocusableInTouchMode = false
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
        visibility = GONE
        wirePaint.strokeWidth = 1.6f * density
    }

    fun configure(enabled: Boolean, snowCount: Int, garland: Boolean) {
        val clampedSnow = snowCount.coerceIn(20, MAX_SNOW_COUNT)
        val changed = effectEnabled != enabled || this.snowCount != clampedSnow || garlandEnabled != garland
        effectEnabled = enabled
        this.snowCount = clampedSnow
        garlandEnabled = garland
        visibility = if (effectEnabled) VISIBLE else GONE
        if (changed) {
            if (effectEnabled) {
                startNs = SystemClock.elapsedRealtimeNanos()
                lastFrameSec = 0f
                if (width > 0 && height > 0) ensureScene(width, height)
            }
            updateAnimationLoop()
            invalidate()
        }
    }

    fun setHostActive(active: Boolean) {
        hostActive = active
        updateAnimationLoop()
    }

    private fun shouldAnimate(): Boolean =
        effectEnabled && hostActive && visibility == VISIBLE && isAttachedToWindow

    private fun updateAnimationLoop() {
        removeCallbacks(tickRunnable)
        if (shouldAnimate()) {
            startNs = SystemClock.elapsedRealtimeNanos()
            lastFrameSec = 0f
            post(tickRunnable)
        }
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        updateAnimationLoop()
    }

    override fun onDetachedFromWindow() {
        removeCallbacks(tickRunnable)
        super.onDetachedFromWindow()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        if (w > 0 && h > 0) ensureScene(w, h)
    }

    private fun ensureScene(w: Int, h: Int) {
        if (sceneInitialized && sceneW == w && sceneH == h) return
        sceneW = w
        sceneH = h
        sceneInitialized = true
        for (i in 0 until MAX_SNOW_COUNT) {
            flakeX[i] = rnd.nextFloat() * w
            flakeY[i] = rnd.nextFloat() * h
            flakeR[i] = (1.6f + rnd.nextFloat() * 2.4f) * density
            flakeSpeed[i] = (18f + rnd.nextFloat() * 34f) * density
            flakeDrift[i] = (8f + rnd.nextFloat() * 22f) * density
            flakePhase[i] = rnd.nextFloat() * TWO_PI
            flakeAlpha[i] = 0.28f + rnd.nextFloat() * 0.42f
        }
        val inset = w * 0.06f
        val span = w * 0.88f
        val step = span / (BULB_COUNT - 1)
        val phasePerBulb = 0.19f * (TWO_PI / 2.6f)
        for (i in 0 until BULB_COUNT) {
            bulbX[i] = inset + i * step
            bulbOffsetY[i] = (6f + 10f * abs(sin(i * 0.55)).toFloat() + (i % 3) * 2f) * density
            bulbPhase[i] = i * phasePerBulb
            bulbSize[i] = (5.2f + (i % 4) * 0.5f) * density
        }
    }

    override fun onDraw(canvas: Canvas) {
        if (!effectEnabled || width <= 0 || height <= 0) return
        ensureScene(width, height)
        val t = ((SystemClock.elapsedRealtimeNanos() - startNs) / 1_000_000_000.0).toFloat()
        val dt = (t - lastFrameSec).coerceIn(0f, 0.05f)
        lastFrameSec = t

        val w = width.toFloat()
        val h = height.toFloat()
        if (dt > 0f) {
            for (i in 0 until snowCount) {
                flakeY[i] += flakeSpeed[i] * dt
                flakeX[i] += sin(t * 1.1f + flakePhase[i]) * flakeDrift[i] * dt
                if (flakeY[i] > h + 12f * density) {
                    flakeY[i] = -10f * density
                    flakeX[i] = rnd.nextFloat() * w
                }
                if (flakeX[i] < -12f * density) flakeX[i] = w + 10f * density
                if (flakeX[i] > w + 12f * density) flakeX[i] = -10f * density
            }
        }

        for (i in 0 until snowCount) {
            val twinkle = 0.75f + 0.25f * sin(t * 1.8f + flakePhase[i])
            val a = (flakeAlpha[i] * twinkle).coerceIn(0f, 1f)
            snowPaint.color = Color.argb((a * 90f).toInt(), 255, 236, 196)
            canvas.drawCircle(flakeX[i], flakeY[i], flakeR[i] * 1.9f, snowPaint)
            snowCorePaint.alpha = (a * 235f).toInt()
            canvas.drawCircle(flakeX[i], flakeY[i], flakeR[i], snowCorePaint)
        }

        if (!garlandEnabled) return

        val swayTop = sin(t * 0.55f) * 3f * density
        val swayDeg = sin(t * TWO_PI / 6.5f) * 0.6f
        val topShift = 22f * density

        canvas.save()
        canvas.rotate(swayDeg, w * 0.5f, 0f)
        garlandPath.reset()
        garlandPath.moveTo(0.04f * w, topShift + 10f * density + swayTop)
        for (i in 0 until BULB_COUNT) {
            val x = bulbX[i]
            val waveY = topShift + (12f + 6f * sin(t * 0.7f + x / w * 5f)) * density
            garlandPath.lineTo(x, waveY + bulbOffsetY[i] * 0.55f + swayTop)
        }
        garlandPath.lineTo(0.96f * w, topShift + 10f * density + swayTop)
        canvas.drawPath(garlandPath, wirePaint)

        for (i in 0 until BULB_COUNT) {
            val x = bulbX[i]
            val waveY = topShift + (12f + 6f * sin(t * 0.7f + x / w * 5f)) * density
            var phaseNorm = (t * 2.6f - bulbPhase[i]) % TWO_PI
            if (phaseNorm < 0f) phaseNorm += TWO_PI
            val pulse = 0.52f + 0.48f * (0.5f + 0.5f * sin(phaseNorm))
            val bobY = sin(phaseNorm) * 2.2f * density
            val y = waveY + bulbOffsetY[i] * 0.55f + swayTop + bobY
            val r = bulbSize[i] * (1.18f + 0.34f * pulse)
            val colorIdx = i % BULB_COLORS.size
            val glowR = r * 3.1f
            glowPaint.alpha = (235f * pulse).toInt().coerceIn(0, 255)
            dstRect.set(x - glowR, y - glowR, x + glowR, y + glowR)
            canvas.drawBitmap(glowBitmaps[colorIdx], null, dstRect, glowPaint)

            bulbPaint.color = blendBright(BULB_COLORS[colorIdx], pulse)
            canvas.drawOval(x - r * 0.78f, y - r * 0.85f, x + r * 0.78f, y + r * 1.05f, bulbPaint)
            bulbPaint.color = Color.argb((175f * pulse).toInt(), 255, 247, 214)
            canvas.drawCircle(x - r * 0.25f, y - r * 0.28f, r * 0.23f, bulbPaint)
        }
        canvas.restore()
    }

    private fun blendBright(color: Int, pulse: Float): Int {
        val k = 0.55f + 0.45f * pulse
        val r = (Color.red(color) * k + (1f - k) * 255f).toInt().coerceIn(0, 255)
        val g = (Color.green(color) * k + (1f - k) * 255f).toInt().coerceIn(0, 255)
        val b = (Color.blue(color) * k + (1f - k) * 255f).toInt().coerceIn(0, 255)
        return Color.rgb(r, g, b)
    }
}
