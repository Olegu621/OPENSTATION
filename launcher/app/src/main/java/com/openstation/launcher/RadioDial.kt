package com.openstation.launcher

import android.content.Context
import android.graphics.Canvas
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Shader
import android.os.SystemClock
import android.view.View

/** A tuning dial. Its marker follows the selected station in the current list. */
internal class RadioDial(context: Context) : View(context) {
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { strokeCap = Paint.Cap.ROUND }
    private var spectrum: Shader? = null
    private val bars = RadioSpectrum()
    private val ticks = FloatArray(97 * 4)
    private var selected = .5f
    private var markerFrom = .5f
    private var started = 0L
    private var tuned = false

    private fun markerAt(now: Long): Float {
        if (started == 0L) return selected
        val left = (1f - (now - started) / 180f).coerceIn(0f, 1f)
        if (left == 0f) started = 0L
        return selected + (markerFrom - selected) * left * left * left
    }
    private var live = false

    fun tune(position: Int, count: Int, playing: Boolean) {
        val fraction = if (count < 2) .5f else (position.toFloat() / (count - 1)).coerceIn(0f, 1f)
        if (tuned && selected == fraction && live == playing) return
        if (selected != fraction) {
            val now = SystemClock.uptimeMillis()
            markerFrom = markerAt(now)
            started = if (tuned && isShown && hasWindowFocus()) now else 0L
            selected = fraction
        }
        tuned = true
        live = playing
        invalidate()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        for (i in 0..96) {
            val x = w * (i + .5f) / 97f
            val half = h * (if (i % 12 == 0) .084f else .029f)
            ticks[i * 4] = x
            ticks[i * 4 + 1] = h * .88f - half
            ticks[i * 4 + 2] = x
            ticks[i * 4 + 3] = h * .88f + half
        }
        spectrum = if (w == 0) null else LinearGradient(
            0f, 0f, w.toFloat(), 0f,
            intArrayOf(0x1d94bdf3, 0xb99ac5fb.toInt(), 0xffcbb6fa.toInt(),
                0xff95d2ff.toInt(), 0xa581b7f4.toInt(), 0x1199c3ff),
            null, Shader.TileMode.CLAMP
        )
    }

    override fun onWindowFocusChanged(hasWindowFocus: Boolean) {
        super.onWindowFocusChanged(hasWindowFocus)
        if (hasWindowFocus && live) invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        if (width <= 0 || height <= 0) return
        val w = width.toFloat()
        val h = height.toFloat()
        val now = SystemClock.uptimeMillis()
        val animate = hasWindowFocus() && isShown &&
            (android.os.Build.VERSION.SDK_INT < 26 || android.animation.ValueAnimator.areAnimatorsEnabled())
        if (!animate) started = 0L
        stroke.shader = spectrum
        stroke.strokeWidth = w / 164f
        canvas.drawLines(bars.lines(w, h, if (animate && live) now else 0L), stroke)
        stroke.strokeWidth = w / 625f
        canvas.drawLines(ticks, stroke)
        stroke.shader = null
        stroke.strokeWidth = w / 173f
        stroke.color = TvStage.GOLD
        val marker = w * (.12f + markerAt(now) * .76f)
        canvas.drawLine(marker, h * .774f, marker, h * .978f, stroke)
        if (animate && (live || started != 0L)) postInvalidateOnAnimation()
    }
}
