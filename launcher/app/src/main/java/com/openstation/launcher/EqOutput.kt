package com.openstation.launcher

import android.annotation.TargetApi
import android.media.audiofx.DynamicsProcessing
import android.os.Build
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer

// rust-saver/src/equalizer.rs::Frame reserves all 16 post slots even on 6-band devices.
internal object EqFrameLayout {
    const val PRE_BANDS = 10
    private const val POST_START = PRE_BANDS * 2 + PRE_BANDS // (edge, gain) + targets
    private const val MAKEUP_START = POST_START + 16 * 2
    const val FLOATS = MAKEUP_START + 3 * 2

    fun writeDsp(buf: FloatBuffer, post: List<PostEqBandSpec>, mbc: List<MbcBandSpec>) {
        buf.position(POST_START)
        for (band in post) buf.put(band.cutoffHz).put(band.gainDb)
        buf.position(MAKEUP_START)
        for (band in mbc) buf.put(band.cutoffHz).put(if (band.enabled) band.postGainDb else 0f)
    }
}

/** One direct buffer per effect, owned by StationDSP. */
internal class EqOutput {
    private val frame = ByteBuffer.allocateDirect(EqFrameLayout.FLOATS * Float.SIZE_BYTES).order(ByteOrder.nativeOrder())
    private val floats = frame.asFloatBuffer()
    private val written = FloatArray(EqFrameLayout.PRE_BANDS)
    private var input = 0f
    private var native = NativeNavigation.enabled
    var correction = 0f
        private set

    fun reset() {
        written.fill(0f)
        input = 0f
        correction = 0f
    }

    // Use the same numeric equality as apply(). A slider can send -0.0 dB.
    fun matches(target: FloatArray) = written.size == target.size && written.indices.all { written[it] == target[it] }

    // Layout shared with rust-saver/src/equalizer.rs. Serialize the actual
    // Android cutoffs, including the 6-band fallback and adaptive bass.
    private fun plan(cmd: DspCommand?, full: Boolean, target: FloatArray?): Float {
        val base = cmd?.preGainDb ?: 0f
        floats.clear()
        for (i in written.indices) {
            floats.put(DspEffectMapper.PRE_EQ_CUTOFF_FREQS[i]).put(written[i])
        }
        floats.put(target ?: written)
        val post = if (full && cmd?.enabled == true) cmd.postEqBands else emptyList()
        val mbc = if (full && cmd?.mbcEnabled == true) cmd.mbcBands else emptyList()
        EqFrameLayout.writeDsp(floats, post, mbc)
        if (native) {
            try {
                val value = NativeNavigation.equalizerStep(frame, base, post.size, mbc.size, target != null)
                if (value.isFinite()) return value
            } catch (_: UnsatisfiedLinkError) {
                // Older optional native library.
            }
            native = false
        }
        // Conservative bound for builds without the native module.
        var peak = 0f
        for (i in written.indices) {
            val v = target?.get(i) ?: written[i]
            floats.put(i * 2 + 1, v)
            peak = maxOf(peak, v)
        }
        peak += post.maxOfOrNull { it.gainDb.coerceAtLeast(0f) } ?: 0f
        peak += mbc.maxOfOrNull { if (it.enabled) it.postGainDb.coerceAtLeast(0f) else 0f } ?: 0f
        return base - (peak + base.coerceAtMost(0f)).coerceAtLeast(0f)
    }

    @TargetApi(Build.VERSION_CODES.P)
    fun apply(dp: DynamicsProcessing, cmd: DspCommand?, full: Boolean, target: FloatArray? = null) {
        val next = plan(cmd, full, target)
        // Attenuate before a boost. Restore level only after a cut has landed.
        if (next < input) {
            dp.setInputGainAllChannelsTo(next)
            input = next
        }
        if (target != null) {
            for (i in written.indices) {
                val db = floats.get(2 * i + 1)
                if (written[i] == db) continue
                val band = DynamicsProcessing.EqBand(true, DspEffectMapper.PRE_EQ_CUTOFF_FREQS[i], db)
                dp.setPreEqBandAllChannelsTo(i, band)
                written[i] = db
            }
        } else if (cmd != null) {
            DspEffectMapper.applyToDynamicsProcessing(dp, cmd, full)
        }
        if (next > input) {
            dp.setInputGainAllChannelsTo(next)
            input = next
        }
        correction = input - (cmd?.preGainDb ?: 0f)
    }
}
