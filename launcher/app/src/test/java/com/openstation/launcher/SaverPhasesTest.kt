package com.openstation.launcher

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class SaverPhasesTest {
    private val phases = SaverPhases()

    private fun sample(p: Float): FloatArray = with(phases) {
        update(p)
        floatArrayOf(background, clock, top, dock, widgets, details, alice)
    }

    @Test fun limits() {
        for (p in listOf(Float.NEGATIVE_INFINITY, -1f, 0f, Float.NaN))
            assertArrayEquals(FloatArray(7), sample(p), 0f)
        for (p in listOf(1f, 2f, Float.POSITIVE_INFINITY))
            assertArrayEquals(FloatArray(7) { 1f }, sample(p), 0f)
    }

    @Test fun enteringAndWakingFollowTheSamePath() {
        val expected = FloatArray(7)
        val frames = (0..4096).map { step ->
            val p = step / 4096f
            SaverPhases.fallback(p, expected)
            val frame = sample(p)
            assertArrayEquals(expected, frame, .000001f)
            frame
        }
        for (i in frames.indices.reversed()) {
            assertArrayEquals(frames[i], sample(i / 4096f), 0f)
            if (i > 0) for (k in frames[i].indices) {
                assertTrue(frames[i][k] in frames[i - 1][k]..1f)
                assertTrue(frames[i][k] - frames[i - 1][k] < .001f)
            }
        }
    }

    @Test fun clockGrowsWhileControlsLeave() {
        phases.update(.42f)
        assertTrue(phases.dock > .8f && phases.top > .8f && phases.widgets > .6f)
        assertTrue(phases.background > phases.clock && phases.clock > phases.alice)
        assertTrue(phases.alice > 0f && phases.details == 0f)
    }
}
