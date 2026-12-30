package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test
import kotlin.math.roundToInt

class ScreenPolicyTest {
    @Test fun frequencyAndSizeNeverChangeResolution() {
        val rng = java.util.Random(0x281080)
        repeat(30_000) {
            val width = if (rng.nextBoolean()) 1920 else rng.nextInt(3841)
            val height = if (rng.nextBoolean()) 1080 else rng.nextInt(2161)
            val fps = if (it % 5 == 0) Float.fromBits(rng.nextInt()) else (rng.nextFloat() * 520f)
            val expected = if (width == 1920 && height == 1080 && fps in 20f..500f) (fps * 1000).roundToInt() else 0
            assertEquals(expected, ScreenPolicy.rate(1920,1080,width,height,fps))
        }
        assertEquals("59,94 Гц", ScreenPolicy.label(59940))
        assertEquals("60 Гц", ScreenPolicy.label(ScreenPolicy.rate(1920,1080,1920,1080,60.000004f)))
        assertEquals("Авто", ScreenPolicy.label(0))
        assertEquals("1920 × 1080",ScreenPolicy.resolution(1920,1080,true))
        assertEquals("2340 × 1080",ScreenPolicy.resolution(1080,2340,true))
        assertEquals("1080 × 2340",ScreenPolicy.resolution(2340,1080,false))
    }

    @Test fun previewIsReversibleAndLimited() {
        for (i in -50..90) for (j in -50..90) {
            fun margin(value: Int) = if (value in 0..60 && value % 5 == 0) value else 0
            assertEquals((margin(i) - j.coerceIn(-1, 1)*5).coerceIn(0,60),ScreenPolicy.margin(i,j))
            val scale = ScreenPolicy.scale(i,j)
            assertEquals((500f-margin(j))/(500f-margin(i)), scale, 0f)
            assertEquals(1f, scale*ScreenPolicy.scale(j,i), 0.000001f)
        }
    }
}
