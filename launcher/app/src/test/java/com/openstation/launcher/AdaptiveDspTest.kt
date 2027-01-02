package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class AdaptiveDspTest {
    private val dsp = AdaptiveDsp()
    private fun cmd(preset: String = "music", enabled: Boolean = true) =
        DspEffectMapper.resolveDspCommand(enabled, preset, -2.0,
            listOf(PostEqInputSpec(40.0, 3.0), PostEqInputSpec(110.0, 1.0)),
            true, emptyList(), null)

    @Test fun bassIsBoundedAndFadesWithVolume() {
        val base = cmd()
        val low = dsp.target(base, 10, true, 0f)
        assertEquals(3.5f, low.postEqBands[1].gainDb, 0.001f)
        assertTrue(low.preGainDb < base.preGainDb)
        assertEquals(base, dsp.target(base, 45, true, 0f))
        assertEquals(base, dsp.target(base, 0, true, 0f))
        assertEquals(base, dsp.target(base, 10, false, 0f))
        for (p in listOf("night","speech","stock")) assertEquals(cmd(p), dsp.target(cmd(p),10,true,0f))
        assertEquals(cmd(enabled=false), dsp.target(cmd(enabled=false),10,true,6f))
    }

    @Test fun normalizationNeverAmplifiesSilenceAndReleasesStaleMeter() {
        assertEquals(0f, dsp.meter(1000, -9600, true))
        repeat(30) { dsp.meter(1500L + it*350L, -500, true) }
        assertEquals(6f, dsp.meter(12000, -500, true))
        assertEquals(6f, dsp.meter(12300, null, true))
        repeat(30) { dsp.meter(13000L + it*350L, null, true) }
        assertEquals(0f, dsp.meter(24000, null, true))
        assertEquals(0f, dsp.meter(24500, -500, false))
    }

    @Test fun unchangedMixReusesBandsAndZeroDoesNotKeepTheRampAlive() {
        val base = cmd()
        assertSame(base, dsp.target(base, 70, true, 0f))
        assertSame(base.postEqBands, dsp.target(base, 70, true, 2f).postEqBands)
        val output = EqOutput()
        assertTrue(output.matches(FloatArray(10) { -0f }))
        assertFalse(output.matches(FloatArray(10) { if (it == 2) 1f else 0f }))
        assertFalse(output.matches(FloatArray(9)))
    }

    @Test fun trackChangeAndStaleDataDoNotCarryOverTheOldBoost() {
        fun read(t: Long, rms: Int?, track: String = "a") =
            dsp.meterBidirectional(t, rms, true, track)
        repeat(24) { read(it * 350L, -4100) }
        assertEquals(-5f, read(8400, -4100), 0f)
        assertEquals(-1.75f, read(8750, null, "b"), 0f)
        assertEquals(-1.75f, read(9000, -9600, "b"), 0f)
        assertEquals(0f, read(10000, null, "b"), 0f)
        assertEquals(0f, dsp.meterBidirectional(10400, -500, false, "b"), 0f)
        assertEquals(1f, read(10800, -500, "b"), 0f)
    }

    @Test fun rampReversesFromLastFrameAndLandsOnExactTarget() {
        val a = cmd()
        val b = cmd(enabled=false)
        val middle = dsp.blend(a,b,0.5f)
        assertTrue(middle.enabled && middle.mbcEnabled)
        assertEquals(1.5f,middle.postEqBands[0].gainDb,0.001f)
        assertEquals(middle,dsp.blend(middle,a,0f))
        assertEquals(a,dsp.blend(middle,a,1f))
        assertEquals(b,dsp.blend(a,b,1f))
        val gains = (0..10).map { dsp.blend(a,b,it/10f).postEqBands[0].gainDb }
        assertTrue(gains.zipWithNext().all { (x,y) -> x >= y && x-y < 0.5f })
    }
}
