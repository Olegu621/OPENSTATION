package com.openstation.launcher

import android.content.Context
import android.graphics.*
import android.view.View
import kotlin.math.*

/** A static cover drawn at the actual display resolution, with no animation loop. */
internal class StationWaveCover(context: Context, service: String = "yandex") : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.DITHER_FLAG)
    private val curve = Path()
    // Reuse the same illustration with a distinct tint on each player's empty cover.
    init {
        val tone = when (service) {
            "spotify" -> 0xff27db9e.toInt()
            "tidal" -> 0xff26dbff.toInt()
            "qobuz" -> 0xff737aff.toInt()
            "navidrome" -> 0xffce81fd.toInt()
            "radio" -> 0xff5d9ffa.toInt()
            "soundcloud" -> 0xffff8844.toInt()
            else -> 0
        }
        if (tone != 0) {
            val r = Color.red(tone) / 255f
            val g = Color.green(tone) / 255f
            val b = Color.blue(tone) / 255f
            paint.colorFilter = ColorMatrixColorFilter(floatArrayOf(
                r, .18f, .08f, 0f, 0f,
                .77f * g, .46f, .07f, 0f, 0f,
                .74f * b, .19f, .54f, 0f, 0f,
                0f, 0f, 0f, 1f, 0f
            ))
        }
    }
    private val veil = RadialGradient(428f, 550f, 580f, 0xff51212e.toInt(), 0xff05091c.toInt(), Shader.TileMode.CLAMP)
    private val shine = RadialGradient(0f,0f,1f,intArrayOf(0xdfffebac.toInt(),0x99ff782a.toInt(),
        0x55ef4a0f,0x00ff641c),floatArrayOf(0f,.12f,.4f,1f), Shader.TileMode.CLAMP)
    private val metal = LinearGradient(0f,720f,970f,240f,intArrayOf(
        0xff80b5f0.toInt(),0xffd06548.toInt(),0xffffde96.toInt(),0xffff6d37.toInt(),
        0xffa0211e.toInt(),0xffffb45d.toInt(),0xffa8cffa.toInt()),
        floatArrayOf(0f,.19f,.42f,.53f,.70f,.85f,1f),Shader.TileMode.CLAMP)

    private fun glint(canvas: Canvas, x: Float, y: Float, sx: Float, sy: Float, angle: Float) {
        val n = canvas.save()
        canvas.translate(x,y)
        canvas.rotate(angle)
        canvas.scale(sx,sy)
        paint.style = Paint.Style.FILL
        paint.shader = shine
        paint.alpha = 245
        canvas.drawCircle(0f,0f,1f,paint)
        canvas.restoreToCount(n)
    }

    override fun onDraw(canvas: Canvas) {
        val save = canvas.save()
        canvas.scale(width / 1000f, height / 1000f)
        paint.style = Paint.Style.FILL
        paint.shader = veil
        paint.alpha = 255
        canvas.drawRect(0f,0f,1000f,1000f,paint)
        paint.style = Paint.Style.STROKE
        paint.shader = metal
        // Two curved sheets share a narrow waist. Vary both tangents with
        // depth, otherwise the bottom reflection collapses to a straight ray.
        for (i in 0..84) {
            val t = i / 84f
            val v = sin(t * PI).toFloat()
            curve.reset()
            curve.moveTo(-50f + 260f*t, 774f + 301f*t)
            curve.cubicTo(191f + 304f*t, 601f + 239f*t, 287f, 685f, 425f + 30f*t, 548f + 34f*t)
            curve.cubicTo(556f - 273f*t, 391f + 430f*t, 879f + 200f*v, 690f + 254f*t, 1100f - 388f*t, 910f + 212f*t)
            paint.alpha = 12
            paint.strokeWidth = 9f
            canvas.drawPath(curve,paint)
            paint.alpha = 51 + (110 * abs(cos(i*.34))).toInt()
            paint.strokeWidth = if (i%9 == 0) 2.45f else 1.15f
            canvas.drawPath(curve,paint)
        }
        for (i in 0..122) {
            val t = i/122f
            val v = sin(t*PI).toFloat()
            val z = cos(t*PI).toFloat()
            val x = 432f + 60f*t
            val y = 556f - 11f*v + 30f*t
            curve.reset()
            curve.moveTo(-70f, 368f+384f*t)
            curve.cubicTo(76f, 674f + 116f*t, 311f - 93f*t, 496f + 218f*t, x, y)
            curve.cubicTo(605f + 170f*t, 644f - 240f*t, 582f - 190f*v, 91f + 156f*t, 786f + 83f*t, 59f + 258f*t)
            curve.cubicTo(1025f + 59f*z, 20f + 355f*t, 983f - 87f*v, 442f, 1085f, 527f + 214f*t)
            paint.alpha = 16
            paint.strokeWidth = 10f
            canvas.drawPath(curve,paint)
            paint.alpha = 76 + (167f * abs(sin(i*.68))).toInt()
            paint.strokeWidth = if (i%9 == 0) 3.2f else 1.4f
            canvas.drawPath(curve,paint)
        }
        glint(canvas,450f,559f,247f,100f,-19f)
        glint(canvas,450f,559f,161f,12f,-19f)
        glint(canvas,721f,108f,126f,29f,-37f)
        canvas.restoreToCount(save)
    }
}
