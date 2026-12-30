package com.openstation.launcher

import kotlin.math.abs

/**
 * Single writer on StationDSP. Only the result is read by the mix reporter.
 * Zero is pending, a negative revision means the effect rejected the profile.
 * Unversioned messages from older daemons are accepted until the first revision.
 */
internal class DspReceipt {
    private var revision = 0L
    @Volatile var result = 0L
        private set
    val needsCheck: Boolean get() = revision > 0L && result == 0L

    fun begin(id: Long): Boolean {
        if (id < revision || (id > 0L && id == result)) return false
        revision = id
        result = 0L
        return true
    }

    fun applied() { result = revision }
    fun failed() { result = -revision }

    companion object {
        // Allow hardware rounding, but never acknowledge a different band layout.
        fun matches(expected: DspCommand, headroom: Float, inputDb: Float,
                    full: Boolean, enabled: Boolean, actual: FloatArray): Boolean {
            val input = (expected.preGainDb + headroom).coerceIn(-18f, 12f)
            if (!inputDb.isFinite() || !input.isFinite() || abs(inputDb - input) > 0.1f) return false
            if (!full) return true
            val bands = expected.postEqBands
            val active = expected.enabled && bands.any { abs(it.gainDb) > 0.02f }
            if (enabled != active || actual.size != bands.size || (actual.size != 6 && actual.size != 16))
                return false
            return !active || actual.indices.all { i ->
                actual[i].isFinite() && abs(actual[i] - bands[i].gainDb) <= 0.1f
            }
        }
    }
}
