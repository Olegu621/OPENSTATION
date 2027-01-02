package com.openstation.launcher

import kotlin.math.abs

/** Stateful control of the global media mix. No application or stream volume writes. */
internal class AdaptiveDsp {
    // Each meter owns its clock. Native and fallback use the same unrounded
    // history, so a change of backend never resets a running adjustment.
    private class Meter(private val bidirectional: Boolean) {
        private var level = 0f
        private var lastMeterMs = -1L
        private var lastUpdate = -1L
        private var native = NativeNavigation.enabled

        fun read(now: Long, rmsMb: Int?, enabled: Boolean, changed: Boolean = false): Float {
            if (!enabled) {
                level = 0f
                lastMeterMs = -1L
                lastUpdate = -1L
                return 0f
            }
            val dt = if (lastUpdate < 0L) 250L else (now - lastUpdate).coerceIn(0L, 500L)
            lastUpdate = now
            val floor = if (bidirectional) -4800 else -5500
            val rms = rmsMb?.takeIf { it in floor..0 }
            if (rms != null) lastMeterMs = now
            val age = if (lastMeterMs < 0L) -1L else now - lastMeterMs
            level = nextLevel(dt, age, rms, changed)
            return kotlin.math.round(level * 4f) / 4f
        }

        private fun nextLevel(dt: Long, age: Long, rms: Int?, changed: Boolean): Float {
            if (native) {
                try {
                    return NativeNavigation.loudnessStep(level, dt, age, rms ?: Int.MIN_VALUE, bidirectional, changed)
                } catch (_: UnsatisfiedLinkError) {
                    native = false
                }
            }
            val prev = if (changed) level * 0.35f else level
            val hold = if (bidirectional) 1500L else 1200L
            val desired = when {
                rms != null -> ((rms / 100f + 19f) * 0.72f).coerceIn(if (bidirectional) -5f else 0f, 6f)
                age in 0L until hold -> prev
                else -> 0f
            }
            val rate = when {
                desired > prev -> if (bidirectional) 0.0045f else 0.004f
                changed -> 0.004f
                bidirectional -> 0.0018f
                else -> 0.0012f
            }
            return prev + (desired - prev).coerceIn(-dt * rate, dt * rate)
        }
    }

    private val reduction = Meter(false)
    private val tracks = Meter(true)
    private var lastTrackKey = ""

    fun meter(now: Long, rmsMb: Int?, enabled: Boolean) = reduction.read(now, rmsMb, enabled)

    fun meterBidirectional(now: Long, rmsMb: Int?, enabled: Boolean, trackKey: String): Float {
        val changed = enabled && trackKey.isNotEmpty() && trackKey != lastTrackKey
        if (!enabled) lastTrackKey = "" else if (changed) lastTrackKey = trackKey
        return tracks.read(now, rmsMb, enabled, changed)
    }

    fun target(base: DspCommand, volume: Int, autoBass: Boolean, reduction: Float): DspCommand {
        if (!base.enabled) return base
        // Smoothly taper to zero by 45%. Keep bypass and night/speech profiles unboosted.
        val t = ((45 - volume.coerceIn(0, 100)) / 35f).coerceIn(0f, 1f)
        val lift = if (autoBass && volume > 0 && base.preset != "night" && base.preset != "speech" && base.preset != "stock")
            2.5f * t * t * (3f - 2f * t) else 0f
        val trim = (base.preGainDb - reduction.coerceIn(-5f, 6f) - lift * 0.4f).coerceIn(-12f, 8f)
        if (lift == 0f) return if (trim == base.preGainDb) base else base.copy(preGainDb = trim)
        val bands = if (base.postEqBands.size == 6) {
            base.postEqBands.mapIndexed { i, band ->
                val add = when (i) { 0 -> lift * 0.60f; 1 -> lift; else -> 0f }
                if (add == 0f) band else band.copy(gainDb = (band.gainDb + add).coerceAtMost(12f))
            }
        } else {
            base.postEqBands.map { band ->
                val add = when {
                    band.cutoffHz <= 80f -> lift * 0.60f
                    band.cutoffHz <= 180f -> lift
                    else -> 0f
                }
                if (add == 0f) band else band.copy(gainDb = (band.gainDb + add).coerceAtMost(12f))
            }
        }
        return base.copy(preGainDb = trim, postEqBands = bands)
    }

    // Always interpolate from the last frame actually sent, including mid-ramp retargets.
    fun blend(from: DspCommand, to: DspCommand, fraction: Float): DspCommand {
        if (fraction <= 0f) return from
        if (fraction >= 1f || from.postEqBands.size != to.postEqBands.size ||
            from.mbcBands.size != to.mbcBands.size) return to
        val t = fraction * fraction * (3f - 2f * fraction)
        fun mix(a: Float, b: Float) = if (abs(a - b) < 0.0001f) b else a + (b - a) * t
        val bands = to.postEqBands.mapIndexed { i, b ->
            b.copy(gainDb = mix(from.postEqBands[i].gainDb, b.gainDb))
        }
        val mbc = to.mbcBands.mapIndexed { i, b ->
            val a = from.mbcBands[i]
            b.copy(
                enabled = a.enabled || b.enabled,
                ratio = mix(if (a.enabled) a.ratio else 1f, if (b.enabled) b.ratio else 1f),
                thresholdDb = mix(a.thresholdDb, b.thresholdDb),
                preGainDb = mix(a.preGainDb, b.preGainDb),
                postGainDb = mix(a.postGainDb, b.postGainDb)
            )
        }
        return to.copy(
            enabled = from.enabled || to.enabled,
            preGainDb = mix(from.preGainDb, to.preGainDb),
            postEqBands = bands,
            mbcEnabled = from.mbcEnabled || to.mbcEnabled,
            mbcBands = mbc,
            limiter = to.limiter.copy(
                ratio = mix(from.limiter.ratio, to.limiter.ratio),
                thresholdDb = mix(from.limiter.thresholdDb, to.limiter.thresholdDb)
            )
        )
    }
}
