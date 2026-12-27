package com.openstation.launcher

import kotlin.math.*
import org.junit.Assert.*
import org.junit.Test

class RadioSpectrumTest {
    @Test fun matchesOriginalWaveAtAllBarsWithoutReplacingBuffer() {
        val spectrum = RadioSpectrum()
        val buffer = spectrum.lines(800f, 200f, 0)
        for (ms in listOf(0L, 17L, 616L, 2555L, 5999L, 6000L, 27000602L)) {
            assertSame(buffer, spectrum.lines(800f, 200f, ms))
            val phase = (ms % 6000) * PI / 3000
            for (i in 0..79) {
                val t = i / 79.0
                val amp = .09 + .79 * exp(-(t - .13).pow(2) * 113) + .42 * exp(-(t - .4).pow(2) * 73) +
                    .25 * exp(-(t - .69).pow(2) * 64) + .09 * (1 + sin(48 * t + phase))
                val texture = .78 + .13 * cos(i * 2.71 + phase * 3) + .09 * sin(i * 1.11 - phase * 4)
                val half = (76 * amp * texture).toFloat().coerceAtMost(74f)
                assertEquals(i * 10f + 5f, buffer[4 * i], .001f)
                assertEquals(79f - half, buffer[4 * i + 1], .001f)
                assertEquals(buffer[4 * i], buffer[4 * i + 2], 0f)
                assertEquals(79f + half, buffer[4 * i + 3], .001f)
            }
        }
    }
}
