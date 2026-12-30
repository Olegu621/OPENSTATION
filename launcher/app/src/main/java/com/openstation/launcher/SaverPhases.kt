package com.openstation.launcher

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer

/** Reuse one instance on the UI thread. Progress runs from home (0) to asleep (1). */
internal class SaverPhases(useNative: Boolean = NativeNavigation.enabled) {
    private val buffer = if (useNative) ByteBuffer.allocateDirect(20 * 4).order(ByteOrder.nativeOrder()) else null
    private val values = buffer?.asFloatBuffer() ?: FloatBuffer.allocate(20)
    val background get() = values[0]
    val clock get() = values[1]
    val top get() = values[2]
    val dock get() = values[3]
    val widgets get() = values[4]
    val details get() = values[5]
    val alice get() = values[6]

    val topY get() = values[7]
    val dockY get() = values[8]
    val hintY get() = values[9]
    val leftX get() = values[10]
    val rightX get() = values[11]
    val zoom get() = values[12]
    val shiftX get() = values[13]
    val clockY get() = values[14]
    val shiftY get() = values[15]
    val weatherY get() = values[16]
    val playerY get() = values[17]
    val patrolAlpha get() = values[18]
    val clockOffset get() = values[19]
    val nativeEnabled get() = buffer != null

    init { update(0f) }

    fun update(progress: Float) = project(progress, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, false, 0, 0, 0f, 0f, 0f)

    fun project(progress: Float, width: Int, height: Int, barHeight: Int,
                dockTop: Int, hintTop: Int, leftEdge: Int, rightEdge: Int,
                clockTop: Int, clockW: Int, clockH: Int, compact: Boolean,
                weatherInset: Int, playerInset: Int, x: Float, y: Float, start: Float) {
        if (buffer != null) {
            check(NativeNavigation.project(buffer, progress, width, height, barHeight, dockTop, hintTop,
                leftEdge, rightEdge, clockTop, clockW, clockH, compact, weatherInset, playerInset, x, y, start))
            return
        }
        val out = values.array()
        fallback(progress, out)
        out[7] = -barHeight * top
        out[8] = (height - dockTop - barHeight) * dock
        out[9] = (height - hintTop - barHeight) * dock
        out[10] = -leftEdge * widgets
        out[11] = (width - rightEdge) * widgets
        val factor = minOf(clockW / 480f, clockH / 272f) * if (compact) .66f else 1f
        val stage = minOf(width / 960f, height / 540f)
        out[12] = if (factor > 0f && stage > 0f) 1f + (1.29f * stage / factor - 1f) * clock else 1f
        val amount = if (start > 0f && !progress.isNaN()) (progress / start).coerceIn(0f, 1f) else 0f
        out[19] = height * .432f - (barHeight + clockTop + clockH * .5f)
        out[13] = x * amount
        out[14] = clockOffset * clock + y * amount
        out[15] = y * amount
        out[16] = -(1f - details) * weatherInset
        out[17] = (1f - details) * playerInset
        out[18] = (1f - alice / .45f).coerceIn(0f, 1f)
    }

    companion object {
        private fun phase(progress: Float, start: Float, end: Float): Float {
            val t = ((progress - start) / (end - start)).coerceIn(0f, 1f)
            return t * t * (3f - 2f * t)
        }

        internal fun fallback(progress: Float, out: FloatArray) {
            val p = if (progress.isNaN()) 0f else progress
            out[0] = phase(p, 0f, .90f)
            out[1] = phase(p, .08f, .96f)
            out[2] = phase(p, 0f, .58f)
            out[3] = phase(p, 0f, .56f)
            out[4] = phase(p, .04f, .68f)
            out[5] = phase(p, .42f, 1f)
            out[6] = phase(p, .18f, .88f)
        }
    }
}
