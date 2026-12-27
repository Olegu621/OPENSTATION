package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class MatrixSpectrumTest {
    private val levels = FloatArray(24)

    @Test fun impulseThenSilenceClearsEveryColumnWithoutATail() {
        val analyzer = MatrixSpectrum(1024, 48_000)
        val fft = ByteArray(1024) { 64 }
        assertTrue(analyzer.read(fft, levels))
        assertTrue(levels.all { it > 0.9f && it <= 1f })
        fft.fill(0)
        assertFalse(analyzer.read(fft, levels))
        assertTrue(levels.all { it == 0f })
        fft[0] = 127
        fft[1] = -128
        assertFalse(analyzer.read(fft, levels))
        fft.fill(-1)
        assertFalse(analyzer.read(fft, levels))
        assertTrue(levels.all { it == 0f })
    }

    @Test fun bassAndTrebleKeepTheirOwnStrength() {
        val analyzer = MatrixSpectrum(1024, 48_000)
        val fft = ByteArray(1024)
        fft[2] = 40 // 46.875 Hz
        fft[4] = -32 // 93.75 Hz
        fft[2 * 256 + 1] = -40 // 12 kHz
        assertTrue(analyzer.read(fft, levels))
        assertEquals(3, levels.count { it > 0f })
        assertTrue(levels[0] > levels[1] && levels[1] > 0f)
        assertTrue(levels.takeLast(4).maxOrNull()!! > 0.85f * levels[0])
        fft[2] = 0
        fft[4] = 0
        assertTrue(analyzer.read(fft, levels))
        assertTrue(levels.take(5).all { it == 0f })
    }

    @Test fun eachUsableBinLightsExactlyOneColumnAtEveryCaptureSize() {
        for (size in listOf(128, 256, 512, 1024)) {
            for (rate in listOf(32_000, 44_100, 48_000)) {
                val analyzer = MatrixSpectrum(size, rate)
                val fft = ByteArray(size)
                val seen = mutableSetOf<Int>()
                for (bin in 1 until size / 2) {
                    fft[2 * bin] = -128
                    val active = analyzer.read(fft, levels)
                    fft[2 * bin] = 0
                    if (bin * rate >= 20_000 * size) {
                        assertFalse(active)
                    } else {
                        assertTrue(active)
                        assertEquals(1, levels.count { it > 0f })
                        seen.add(levels.indexOfFirst { it > 0f })
                    }
                }
                assertEquals((0..23).toList(), seen.toList())
            }
        }
    }
}
