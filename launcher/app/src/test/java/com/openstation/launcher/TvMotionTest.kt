package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class TvMotionTest {
    @Test fun shorterReversalsTakeLessTimeAndNearTargetSnaps() {
        assertEquals(0L, TvMotion.slideDuration(1.002f, 1f))
        val full = TvMotion.slideDuration(1f, 2f)
        assertTrue(TvMotion.slideDuration(1.2f, 1f) in 1 until full)
        assertEquals(full, TvMotion.slideDuration(1f, 0f))
        assertTrue(TvMotion.slideDuration(2f, 0f) > full)
    }

    @Test fun neighboringSlidesDoNotDrawTheThirdPageButMidSlideRedirectsMayNeedIt() {
        assertFalse(TvMotion.crossesPage(0, 1f, 2f))
        assertFalse(TvMotion.crossesPage(2, 1f, 0f))
        assertTrue(TvMotion.crossesPage(1, 0f, 2f))
        for (page in 0..2) assertTrue(TvMotion.crossesPage(page, .9f, 2f))
    }

    @Test fun scrollFollowsFocusOneRowAtATimeIncludingRoundedTvSizes() {
        for ((stride, viewport) in listOf(64 to 386, 85 to 515, 128 to 772, 200 to 230)) {
            val content = 17 * stride
            var previous = 0
            for (index in 0..16) {
                val offset = TvMotion.settingsOffset(index, stride, viewport, content)
                assertTrue(offset in previous..(previous + stride))
                assertTrue(index * stride >= offset)
                assertTrue((index + 1) * stride <= offset + viewport)
                previous = offset
            }
            assertEquals(content - viewport, previous)
        }
    }

    @Test fun shortListsAndUnmeasuredRowsHaveNoOffset() {
        assertEquals(0, TvMotion.settingsOffset(1, 64, 386, 128))
        assertEquals(0, TvMotion.settingsOffset(2, 0, 386, 1000))
        assertEquals(0, TvMotion.settingsOffset(2, 64, 0, 1000))
    }
}
