package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class DspReceiptTest {
    private fun profile(count: Int) = DspEffectMapper.resolveDspCommand(
        true, "custom", -1.5, emptyList(), false, emptyList(), null,
        true, DoubleArray(16) { (it % 5 - 2).toDouble() }, count
    )

    @Test fun startupSnapshotCannotReplaceNewerUdpUpdate() {
        val s = DspReceipt()
        assertTrue(s.begin(0L))
        assertFalse(s.needsCheck)
        assertTrue(s.begin(22L))
        assertTrue(s.needsCheck)
        assertFalse(s.begin(21L))
        assertFalse(s.begin(0L))
        s.applied()
        assertFalse(s.begin(22L))
        assertEquals(22L, s.result)
        assertTrue(s.begin(24L))
        assertEquals(0L, s.result)
        assertFalse(s.begin(23L))
        s.applied()
        assertEquals(24L, s.result)
    }

    @Test fun failedApplyCanRetryTheSameRevision() {
        val s = DspReceipt()
        assertTrue(s.begin(100L))
        s.failed()
        assertEquals(-100L, s.result)
        assertTrue(s.begin(100L))
        assertTrue(s.needsCheck)
        s.applied()
        assertEquals(100L, s.result)
        assertFalse(s.begin(-1L))
        assertFalse(s.begin(99L))
        assertFalse(s.begin(100L))
    }

    @Test fun verifyBothFoldedAndFullLayouts() {
        for (bands in listOf(6, 16)) {
            val p = profile(bands)
            val actual = p.postEqBands.map { it.gainDb }.toFloatArray()
            fun check(values: FloatArray, enabled: Boolean = true) =
                DspReceipt.matches(p, -2f, -3.5f, true, enabled, values)
            assertEquals(bands, actual.size)
            assertTrue(check(actual))
            assertFalse(check(actual, false))
            assertFalse(check(actual.copyOf(if (bands == 16) 6 else 16)))
            for (i in actual.indices) {
                val wrong = actual.copyOf()
                wrong[i] += 1f
                assertFalse(check(wrong))
                wrong[i] = Float.NaN
                assertFalse(check(wrong))
            }
        }
    }

    @Test fun inputIncludesHeadroomAndRejectsUnreadableEffects() {
        val p = profile(16)
        fun check(db: Float) = DspReceipt.matches(p, -2.0f, db, false, false, floatArrayOf())
        assertTrue(check(-3.5f))
        assertTrue(check(-3.49f))
        assertFalse(check(-1.5f))
        assertFalse(check(0f))
        assertFalse(check(Float.NaN))
        assertFalse(check(Float.POSITIVE_INFINITY))
    }

    @Test fun bypassRequiresTheEffectToActuallyTurnOff() {
        val p = profile(16).copy(enabled = false)
        val gains = FloatArray(16)
        assertFalse(DspReceipt.matches(p, 0f, -1.5f, true, true, gains))
        assertTrue(DspReceipt.matches(p, 0f, -1.5f, true, false, gains))
    }
}
