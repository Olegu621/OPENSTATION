package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.abs

class OrbPaletteTest {
    @Test fun roundingNeverWrapsBrightChannelsToBlack() {
        var previous = 0
        for (channel in 0..255) {
            val current = auraChannel(channel)
            assertTrue(current in previous..255)
            assertTrue(abs(current - channel) <= 4)
            previous = current
        }
        assertEquals(0, auraChannel(0))
        assertEquals(255, auraChannel(252))
        assertEquals(255, auraChannel(255))
    }
}
