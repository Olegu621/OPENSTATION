package com.openstation.launcher

import kotlin.math.abs
import kotlin.math.roundToLong

/** Navigation geometry in page coordinates and measured screen pixels. */
internal object TvMotion {
    fun slideDuration(start: Float, target: Float): Long {
        val distance = abs(target - start)
        if (distance < .005f) return 0
        return (100f + 180f * distance.coerceAtMost(1f) +
            70f * (distance - 1f).coerceIn(0f, 1f)).roundToLong()
    }

    fun crossesPage(position: Int, start: Float, target: Float): Boolean =
        position > minOf(start, target) - 1f && position < maxOf(start, target) + 1f

    fun settingsOffset(index: Int, rowStride: Int, viewport: Int, contentHeight: Int): Int {
        if (rowStride <= 0 || viewport <= 0) return 0
        val visible = (viewport / rowStride).coerceAtLeast(1)
        return ((index - visible / 2) * rowStride).coerceIn(0, (contentHeight - viewport).coerceAtLeast(0))
    }
}
