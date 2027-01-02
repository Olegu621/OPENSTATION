package com.openstation.launcher

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.view.Gravity
import android.view.View
import android.view.animation.LinearInterpolator
import android.widget.FrameLayout
import kotlin.math.cos

/** A small, bottom-aligned 64 × 56 pixel scene. The host owns entry and exit. */
internal class SleepCompanionView(context: Context) : FrameLayout(context) {
    private val cast = PixelCast()
    private val ink = Paint()
    private var progress = 0f
    private var phase = 0f
    private var closed = false
    private var unit = 0f
    private var attached = false

    // Keep the cast and the quilt on separate display lists. Once asleep, only
    // transform properties change. Neither the clock nor these pixels need recording again.
    private val alice = object : View(context) {
        override fun onDraw(canvas: Canvas) {
            // Same PERCH step on either side of the blink, so the eyelids alone change.
            cast.draw(canvas, width * .5f, height - 3 * unit, 47 * unit, true,
                PixelCast.Role.ALICE, PixelCast.Pose.PERCH, if (closed) 2680L else 2490L, 0f)
        }
    }

    private val quilt = object : View(context) {
        override fun onDraw(c: Canvas) {
            val saved = c.save()
            c.translate(width * .5f, height.toFloat())
            c.scale(unit, unit)
            ink.color = 0x6606111d
            c.drawOval(-20f, -5f, 20f, 0f, ink)
            // Folded indigo blanket with a pale hem and a gold star matching Alice's pin.
            ink.color = 0xff0a1028.toInt()
            c.drawRect(-14f, -13f, 14f, -2f, ink)
            c.drawRect(-17f, -10f, 17f, -3f, ink)
            c.drawRect(-10f, -15f, 10f, -10f, ink)
            ink.color = 0xff405896.toInt()
            c.drawRect(-13f, -12f, 13f, -3f, ink)
            c.drawRect(-16f, -9f, 16f, -4f, ink)
            ink.color = 0xff293a72.toInt()
            c.drawRect(-12f, -5f, 12f, -3f, ink)
            c.drawRect(-15f, -8f, -11f, -4f, ink)
            c.drawRect(11f, -8f, 15f, -4f, ink)
            ink.color = 0xff93b7f4.toInt()
            c.drawRect(-9f, -14f, 9f, -11f, ink)
            c.drawRect(-13f, -12f, -9f, -10f, ink)
            c.drawRect(9f, -12f, 13f, -10f, ink)
            ink.color = 0xffd5efff.toInt()
            c.drawRect(-8f, -14f, 8f, -13f, ink)
            c.drawRect(-7f, -8f, -6f, -7f, ink)
            c.drawRect(6f, -9f, 7f, -8f, ink)
            ink.color = 0xffffd477.toInt()
            c.drawRect(-2f, -8f, 3f, -7f, ink)
            c.drawRect(0f, -10f, 1f, -5f, ink)
            c.restoreToCount(saved)
        }
    }

    private class Z(context: Context) : View(context) {
        private val paint = Paint()
        override fun onDraw(c: Canvas) {
            val saved = c.save()
            c.scale(width / 7f, height / 7f)
            paint.color = 0x99122448.toInt()
            letter(c)
            c.translate(0f, -1f)
            paint.color = 0xffdef2ff.toInt()
            letter(c)
            c.restoreToCount(saved)
        }
        private fun letter(c: Canvas) {
            c.drawRect(1f, 2f, 6f, 3f, paint)
            c.drawRect(4f, 3f, 5f, 4f, paint)
            c.drawRect(3f, 4f, 4f, 5f, paint)
            c.drawRect(2f, 5f, 3f, 6f, paint)
            c.drawRect(1f, 6f, 6f, 7f, paint)
        }
    }

    private val near = Z(context)
    private val far = Z(context)
    private val breathing = ValueAnimator.ofFloat(0f, 1f).apply {
        duration = 4600L
        repeatCount = ValueAnimator.INFINITE
        interpolator = LinearInterpolator()
        addUpdateListener {
            val next = it.animatedFraction
            if (NativeNavigation.enabled && !NativeNavigation.sleepPoseChanged(phase, next, unit))
                return@addUpdateListener
            phase = next
            drawPhase()
        }
    }

    init {
        alpha = 0f
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        alice.setLayerType(LAYER_TYPE_HARDWARE, null)
        quilt.setLayerType(LAYER_TYPE_HARDWARE, null)
        addView(alice, LayoutParams(-1, -1))
        addView(quilt, LayoutParams(-1, -1))
        val size = (16 * resources.displayMetrics.density).toInt().coerceAtLeast(1)
        addView(near, LayoutParams(size, size, Gravity.CENTER_HORIZONTAL or Gravity.TOP))
        addView(far, LayoutParams(size, size, Gravity.CENTER_HORIZONTAL or Gravity.TOP))
    }

    fun prepareLayers() {
        if (isHardwareAccelerated && isLaidOut && attached) {
            alice.buildLayer()
            quilt.buildLayer()
        }
    }

    fun setSleepProgress(progress: Float) {
        val next = progress.coerceIn(0f, 1f)
        if (next == this.progress) return
        val wasAsleep = this.progress == 1f
        this.progress = next
        alpha = (next * 2f).coerceAtMost(1f)
        val eyesClosed = next >= .56f
        if (closed != eyesClosed) {
            closed = eyesClosed
            alice.invalidate()
        }
        if (wasAsleep != (next == 1f)) syncMotion()
        if (next == 0f) phase = 0f
        drawPhase()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        unit = minOf(w / 64f, h / 56f)
        alice.pivotX = w * .5f
        alice.pivotY = h - unit * 15
        drawPhase()
    }

    private fun drawPhase() {
        val t = phase
        val breath = (.5 - .5 * cos(t * 2.0 * Math.PI)).toFloat()
        val tuck = (1f - progress) * unit
        alice.translationY = -4f * tuck - 1.15f * unit * breath
        alice.rotation = progress * (-4f - .8f * breath)
        quilt.translationY = tuck * 14f - .55f * unit * breath
        val reveal = ((progress - .64f) / .36f).coerceIn(0f, 1f)
        drift(near, (t + .17f) % 1f, reveal)
        drift(far, (t + .67f) % 1f, reveal)
    }

    private fun drift(z: View, t: Float, reveal: Float) {
        val side = (5f + 6f * t) * unit
        val scale = side / z.layoutParams.width
        z.scaleX = scale
        z.scaleY = scale
        z.translationX = (15f + 11f * t) * unit
        z.translationY = height - (36f + t * 15f) * unit - z.layoutParams.height * .5f
        z.alpha = reveal * minOf(1f, t * 5f, (1f - t) * 4f)
    }

    private fun syncMotion() {
        if (attached && progress == 1f && windowVisibility == VISIBLE && isShown && TvStage.motionEnabled(this)) {
            if (!breathing.isStarted) breathing.start()
        } else if (breathing.isStarted) breathing.cancel()
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        attached = true
        syncMotion()
    }

    override fun onDetachedFromWindow() {
        attached = false
        breathing.cancel()
        super.onDetachedFromWindow()
    }

    override fun onVisibilityChanged(changedView: View, visibility: Int) {
        super.onVisibilityChanged(changedView, visibility)
        if (attached) syncMotion()
    }

    override fun onWindowVisibilityChanged(visibility: Int) {
        super.onWindowVisibilityChanged(visibility)
        if (attached) syncMotion()
    }
}
