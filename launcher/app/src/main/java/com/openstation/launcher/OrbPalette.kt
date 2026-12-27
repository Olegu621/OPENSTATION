package com.openstation.launcher

// Round to an 8-level step for the cached glow. A rounded 256 must stay bright.
internal fun auraChannel(value: Int): Int = minOf((value + 4) / 8 * 8, 255)
