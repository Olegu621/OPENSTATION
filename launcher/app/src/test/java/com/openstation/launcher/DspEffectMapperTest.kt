package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DspEffectMapperTest {
    @Test fun profileBufferRejectsInvalidLayoutsWithoutWriting() {
        if (java.lang.Boolean.getBoolean("openstation.requireNative")) assertTrue(NativeNavigation.enabled)
        org.junit.Assume.assumeTrue(NativeNavigation.enabled)
        val buffer = java.nio.ByteBuffer.allocateDirect(22 * 4).order(java.nio.ByteOrder.nativeOrder())
        buffer.putFloat(0, 3f)
        buffer.putFloat(6 * 4, 2f)
        assertFalse(NativeNavigation.equalizerProfile(buffer, 15))
        assertFalse(NativeNavigation.equalizerProfile(java.nio.ByteBuffer.allocate(88), 6))
        assertFalse(NativeNavigation.equalizerProfile(java.nio.ByteBuffer.allocateDirect(84), 16))
        assertEquals(2f, buffer.getFloat(6 * 4), 0f)
        assertTrue(NativeNavigation.equalizerProfile(buffer, 16))
        assertEquals(5f, buffer.getFloat(6 * 4), 0f)
        assertEquals(3f, buffer.getFloat(7 * 4), 0f)
        assertEquals(1.125f, NativeNavigation.loudnessStep(0f, 250L, 0L, -500, true, true), 0.00001f)
        val frame = java.nio.ByteBuffer.allocateDirect(EqFrameLayout.FLOATS * 4)
            .order(java.nio.ByteOrder.nativeOrder())
        frame.putFloat(0, 44f)
        frame.putFloat(20 * 4, 9f)
        assertEquals(-1f, NativeNavigation.equalizerStep(frame, 0f, 0, 0, true), 0f)
        assertEquals(1f, frame.getFloat(4), 0f)
        assertTrue(NativeNavigation.equalizerStep(frame, 0f, 17, 0, true).isNaN())
        assertEquals(1f, frame.getFloat(4), 0f)
    }

    @Test fun profilesFollowLogarithmicCentresAndRetainSixBandCutoffs() {
        val base = List(6) { i -> PostEqInputSpec(100.0 + i * 100.0, i * 2.0) }
        val detail = DoubleArray(16) { i -> if (i == 9) -3.0 else 0.0 }
        fun mapped(n: Int) = DspEffectMapper.resolveDspCommand(
            true, "custom", 0.0, base, false, emptyList(), null, true, detail, n
        ).postEqBands
        repeat(3) {
            val wide = mapped(16)
            assertEquals(0f, wide.first().gainDb, 0f)
            assertEquals((2 * kotlin.math.ln(63.0/40) / kotlin.math.ln(110.0/40)).toFloat(), wide[2].gainDb, 0.00001f)
            assertEquals(10f, wide.last().gainDb, 0f)
            val small = mapped(6)
            assertEquals(5f, small[3].gainDb, 0f)
            assertEquals(400f, small[3].cutoffHz, 0f)
            assertEquals(10f, small.last().gainDb, 0f)
        }
    }

    @Test fun compressorGainsDoNotOverwriteHighEqBandsInNativeFrame() {
        val buf = java.nio.FloatBuffer.allocate(EqFrameLayout.FLOATS)
        assertEquals(68, buf.capacity())
        buf.put(29, 7f)
        for (count in listOf(16, 6)) {
            val cmd = DspEffectMapper.resolveDspCommand(
                true, "studio", 0.0, emptyList(), true,
                listOf(240.0, 3200.0, 22000.0).mapIndexed { i, edge ->
                    MbcInputSpec(i != 1, edge, 5.0, 110.0, 1.0, -18.0, 6.0, 0.0, i + 1.0)
                }, null, true, DoubleArray(16) { if (it == 12) 9.0 else 0.0 }, count
            )
            EqFrameLayout.writeDsp(buf, cmd.postEqBands, cmd.mbcBands)
            assertEquals(7f, buf[29], 0f)
            cmd.postEqBands.forEachIndexed { i, band ->
                assertEquals(band.cutoffHz, buf[30 + 2 * i], 0f)
                assertEquals(band.gainDb, buf[31 + 2 * i], 0f)
            }
            if (count == 16) assertEquals(9f, buf[55], 0f)
            assertEquals(240f, buf[62], 0f)
            assertEquals(1f, buf[63], 0f)
            assertEquals(0f, buf[65], 0f)
            assertEquals(3f, buf[67], 0f)
        }
    }

    @Test fun resolvesBassBoostOntoLowPreEqBandsWithoutClipping() {
        val base = FloatArray(10) { if (it == 0) 10f else 0f }
        val res = DspEffectMapper.resolvePreEqWithBassBoost(base, 100)
        assertEquals(12f, res[0], 0.001f)
        assertEquals(2.5f, res[1], 0.001f)
        assertEquals(1.2f, res[2], 0.001f)
        assertEquals(0f, res[5], 0.001f)
    }

    @Test fun bypassesPostEqAndMbcWhenDspDisabled() {
        val cmd = DspEffectMapper.resolveDspCommand(
            enabled = false,
            preset = "club",
            preGainDb = 4.0,
            postEqInputs = listOf(PostEqInputSpec(40.0, 6.0)),
            mbcEnabledFlag = true,
            mbcInputs = listOf(MbcInputSpec(true, 240.0, 5.0, 110.0, 3.0, -20.0, 6.0, 0.0, 1.0)),
            limiterInput = LimiterInputSpec(true, 1.5, 80.0, 8.0, -3.0, 0.0)
        )
        assertFalse(cmd.enabled)
        assertEquals(0f, cmd.preGainDb, 0.001f)
        assertFalse(cmd.mbcEnabled)
        assertEquals(0f, cmd.postEqBands[0].gainDb, 0.001f)
        assertTrue(cmd.limiter.enabled)
        assertEquals(-3f, cmd.limiter.thresholdDb, 0.001f)
    }

    @Test fun enforcesStrictlyIncreasingMbcCutoffsAndFiniteClamping() {
        val cmd = DspEffectMapper.resolveDspCommand(
            enabled = true,
            preset = "night",
            preGainDb = 99.0,
            postEqInputs = emptyList(),
            mbcEnabledFlag = true,
            mbcInputs = listOf(
                MbcInputSpec(true, 300.0, 5.0, 110.0, 50.0, -120.0, 6.0, 0.0, 0.0),
                MbcInputSpec(true, 200.0, 5.0, 110.0, 0.2, 5.0, 6.0, 0.0, 0.0),
                MbcInputSpec(true, Double.NaN, 5.0, 110.0, 2.0, -16.0, 6.0, 0.0, 0.0)
            ),
            limiterInput = null
        )
        assertTrue(cmd.enabled)
        assertEquals(12f, cmd.preGainDb, 0.001f)
        assertTrue(cmd.mbcEnabled)
        assertEquals(3, cmd.mbcBands.size)
        assertTrue(cmd.mbcBands[0].cutoffHz < cmd.mbcBands[1].cutoffHz)
        assertTrue(cmd.mbcBands[1].cutoffHz < cmd.mbcBands[2].cutoffHz)
        assertEquals(20f, cmd.mbcBands[0].ratio, 0.001f)
        assertEquals(-60f, cmd.mbcBands[0].thresholdDb, 0.001f)
        assertEquals(1f, cmd.mbcBands[1].ratio, 0.001f)
        assertEquals(0f, cmd.mbcBands[1].thresholdDb, 0.001f)
    }

    @Test fun preEqCutoffsAreStrictlyIncreasingOctaveUpperEdges() {
        val cutoffs = DspEffectMapper.PRE_EQ_CUTOFF_FREQS
        assertEquals(10, cutoffs.size)
        for (i in 1 until cutoffs.size) {
            assertTrue(cutoffs[i] > cutoffs[i - 1])
        }
        assertTrue(cutoffs[0] > 31f && cutoffs[0] < 62f)
        assertTrue(cutoffs[9] >= 20000f)
    }

    @Test fun combinedBoostReadbackIsNotClampedToTheOldInputLimit() {
        val cmd = DspEffectMapper.resolveDspCommand(
            true, "custom", -1.0, emptyList(), false, emptyList(), null
        )
        assertTrue(DspReceipt.matches(cmd, -23f, -24f, false, false, floatArrayOf()))
        assertFalse(DspReceipt.matches(cmd, -23f, -18f, false, false, floatArrayOf()))
    }

    @Test fun mapsEq16BandsOnto16BandPostEqAndFoldsFor6BandFallback() {
        val base6 = List(6) { i ->
            PostEqInputSpec(DspEffectMapper.DEFAULT_POST_EQ_CUTOFFS[i].toDouble(), 0.0)
        }
        val gains16 = DoubleArray(16) { i -> if (i == 8) 6.0 else if (i == 0) -4.0 else 0.0 }
        val cmd16 = DspEffectMapper.resolveDspCommand(
            enabled = true,
            preset = "studio",
            preGainDb = 0.0,
            postEqInputs = base6,
            mbcEnabledFlag = false,
            mbcInputs = emptyList(),
            limiterInput = null,
            eq16Enabled = true,
            eq16GainsDb = gains16,
            targetPostEqCount = 16
        )
        assertEquals(16, cmd16.postEqBands.size)
        assertEquals(-4f, cmd16.postEqBands[0].gainDb, 0.001f)
        assertEquals(6f, cmd16.postEqBands[8].gainDb, 0.001f)
        assertEquals(0f, cmd16.postEqBands[15].gainDb, 0.001f)
        for (i in 1 until 16) {
            assertTrue(cmd16.postEqBands[i].cutoffHz > cmd16.postEqBands[i - 1].cutoffHz)
        }

        val cmd6 = DspEffectMapper.resolveDspCommand(
            enabled = true,
            preset = "studio",
            preGainDb = 0.0,
            postEqInputs = base6,
            mbcEnabledFlag = false,
            mbcInputs = emptyList(),
            limiterInput = null,
            eq16Enabled = true,
            eq16GainsDb = gains16,
            targetPostEqCount = 6
        )
        assertEquals(6, cmd6.postEqBands.size)
        assertTrue(cmd6.postEqBands[0].gainDb < -1.0f)
        assertTrue(cmd6.postEqBands[3].gainDb > 1.0f)
    }
}
