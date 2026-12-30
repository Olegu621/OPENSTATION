package com.openstation.launcher

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.util.LruCache

/** Small, layered pixel puppets. All poses use the same floor line, including mirrored frames. */
internal class PixelCast {
    enum class Pose(val frameMs: Long = 270L) {
        IDLE, WALK(94), RUN(68), CLIMB(94), PERCH, LOOK, JUMP(94), LISTEN(155), THINK, SPEAK(112),
        SUMMON(112), WATCH, TYPE(68), PRESS(112), DRAW(94), WAVE(112), ERROR(155);

        fun blinking(t: Long) = t % 4010L in 2640..2740 || t % 6730L in 5360..5430

        // LISTEN moves the head and ear bars together. SPEAK also has a
        // half-open mouth. Collapse only levels producing identical pixels.
        fun voiceFrame(level: Float): Int = when (this) {
            LISTEN -> if (level >= .4f) 2 else 0
            SPEAK -> when { level >= .4f -> 2; level >= .2f -> 1; else -> 0 }
            else -> 0
        }

        /** At rest a new display list is needed only for a new sprite or an eyelid change. */
        fun nextFrameIn(t: Long): Long {
            val a = t % 4010L
            val b = t % 6730L
            val blinkA = when { a < 2640 -> 2640 - a; a <= 2740 -> 2741 - a; else -> Long.MAX_VALUE }
            val blinkB = when { b < 5360 -> 5360 - b; b <= 5430 -> 5431 - b; else -> Long.MAX_VALUE }
            return minOf(frameMs - t % frameMs, blinkA, blinkB)
        }
    }
    enum class Role { ALICE, SYSTEM, SEARCH, MEDIA, ARTIST, HOME }

    private val lastKeys = IntArray(Role.values().size) { -1 }
    private val lastImages = arrayOfNulls<Bitmap>(lastKeys.size)
    private val paint = Paint().apply { isFilterBitmap = false; isAntiAlias = false }
    private val raster by lazy(LazyThreadSafetyMode.NONE) { PixelRaster() }

    fun draw(c: Canvas, x: Float, y: Float, height: Float, facingRight: Boolean, role: Role,
             pose: Pose, timeMs: Long, level: Float) {
        if (height <= 0f || !height.isFinite()) return
        val t = timeMs.coerceAtLeast(0)
        val step = (t / pose.frameMs % 8).toInt()
        val blink = pose.blinking(t)
        val voice = pose.voiceFrame(level)
        val key = (((role.ordinal * 32 + pose.ordinal) * 8 + step) * 4 + voice) * 2 + if (blink) 1 else 0
        val index = role.ordinal
        val image = if (lastKeys[index] == key) lastImages[index]!! else {
            val bitmap = cache.get(key) ?: render(role, pose, step, blink, voice).also { cache.put(key, it) }
            lastKeys[index] = key
            lastImages[index] = bitmap
            bitmap
        }
        val scale = height / FLOOR
        val save = c.save()
        c.translate(x, y)
        c.scale(if (facingRight) scale else -scale, scale)
        c.drawBitmap(image, -W / 2f, -(FLOOR + TOP).toFloat(), paint)
        c.restoreToCount(save)
    }

    private fun render(role: Role, pose: Pose, step: Int, blink: Boolean, voice: Int): Bitmap {
        val pixels = raster.render(role, pose, step, blink, voice)
        return Bitmap.createBitmap(pixels, W, H, Bitmap.Config.ARGB_8888)
    }

    private companion object {
        // Share immutable textures across the launcher, tutorial and transient service windows.
        private val cache = LruCache<Int, Bitmap>(72)
        const val W = PixelRaster.WIDTH
        const val TOP = 6
        const val H = PixelRaster.HEIGHT
        const val FLOOR = 47
    }
}
