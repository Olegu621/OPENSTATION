package com.openstation.launcher

import kotlin.math.roundToInt

internal object ScreenPolicy {
    fun rate(cw: Int, ch: Int, w: Int, h: Int, hz: Float): Int =
        if (NativeNavigation.enabled) NativeNavigation.refreshRate(cw, ch, w, h, hz)
        else if (cw > 0 && ch > 0 && cw == w && ch == h && hz in 20f..500f) (hz * 1000).roundToInt() else 0

    fun margin(value: Int, direction: Int = 0): Int {
        if (NativeNavigation.enabled) return NativeNavigation.tvMargin(value, direction)
        val current = if (value in 0..60 && value % 5 == 0) value else 0
        return (current - direction.coerceIn(-1, 1) * 5).coerceIn(0, 60)
    }

    fun scale(from: Int, to: Int): Float =
        if (NativeNavigation.enabled) NativeNavigation.previewScale(from, to)
        else (1000f - 2 * margin(to)) / (1000f - 2 * margin(from))

    fun resolution(width: Int, height: Int, landscape: Boolean): String =
        if ((width >= height) == landscape) "$width × $height" else "$height × $width"

    fun label(milliHz: Int): String {
        if (milliHz <= 0) return "Авто"
        val whole = milliHz / 1000
        val fraction = (milliHz % 1000).toString().padStart(3, '0').trimEnd('0')
        return whole.toString() + (if (fraction.isEmpty()) "" else "," + fraction) + " Гц"
    }
}
