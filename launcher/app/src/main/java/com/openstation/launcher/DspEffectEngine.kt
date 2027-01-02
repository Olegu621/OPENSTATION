package com.openstation.launcher

import android.annotation.TargetApi
import android.media.audiofx.DynamicsProcessing
import android.os.Build
import org.json.JSONObject
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.WeakHashMap
import kotlin.math.abs

internal data class PostEqBandSpec(val cutoffHz: Float, val gainDb: Float)

internal data class PostEqInputSpec(val cutoffHz: Double, val gainDb: Double)

internal data class MbcInputSpec(
    val enabled: Boolean,
    val cutoffHz: Double,
    val attackMs: Double,
    val releaseMs: Double,
    val ratio: Double,
    val thresholdDb: Double,
    val kneeWidthDb: Double,
    val preGainDb: Double,
    val postGainDb: Double
)

internal data class LimiterInputSpec(
    val enabled: Boolean,
    val attackMs: Double,
    val releaseMs: Double,
    val ratio: Double,
    val thresholdDb: Double,
    val postGainDb: Double
)

internal data class MbcBandSpec(
    val enabled: Boolean,
    val cutoffHz: Float,
    val attackMs: Float,
    val releaseMs: Float,
    val ratio: Float,
    val thresholdDb: Float,
    val kneeWidthDb: Float,
    val preGainDb: Float,
    val postGainDb: Float
)

internal data class LimiterSpec(
    val enabled: Boolean,
    val attackMs: Float,
    val releaseMs: Float,
    val ratio: Float,
    val thresholdDb: Float,
    val postGainDb: Float
)

internal data class DspCommand(
    val enabled: Boolean,
    val preset: String,
    val preGainDb: Float,
    val postEqBands: List<PostEqBandSpec>,
    val mbcEnabled: Boolean,
    val mbcBands: List<MbcBandSpec>,
    val limiter: LimiterSpec
)

internal object DspEffectMapper {
    // Android DynamicsProcessing.EqBand takes upper band-edge cutoff frequencies, not center frequencies:
    // geometric means between ISO 10-band octave centers {31.25, 62.5, 125, 250, 500, 1k, 2k, 4k, 8k, 16k} Hz.
    val PRE_EQ_CUTOFF_FREQS = floatArrayOf(44f, 88f, 177f, 354f, 707f, 1414f, 2828f, 5657f, 11314f, 22000f)
    val DEFAULT_POST_EQ_FREQS = floatArrayOf(40f, 110f, 320f, 1800f, 6500f, 13500f)
    val DEFAULT_POST_EQ_CUTOFFS = floatArrayOf(66f, 188f, 760f, 3420f, 9370f, 20000f)
    val EQ16_FREQS_HZ = floatArrayOf(
        25f, 40f, 63f, 100f, 160f, 250f, 400f, 630f,
        1000f, 1600f, 2500f, 4000f, 6300f, 10000f, 14000f, 18000f
    )
    val EQ16_CUTOFF_FREQS = floatArrayOf(
        31.6f, 50.2f, 79.4f, 126.5f, 200.0f, 316.2f, 502.0f, 793.7f,
        1264.9f, 2000.0f, 3162.3f, 5020.0f, 7937.3f, 11832.2f, 15874.5f, 20000.0f
    )
    val DEFAULT_MBC_CUTOFFS = floatArrayOf(240f, 3200f, 22000f)

    private val profiles = object : ThreadLocal<ByteBuffer>() {
        override fun initialValue(): ByteBuffer =
            ByteBuffer.allocateDirect((6 + 16) * Float.SIZE_BYTES).order(ByteOrder.nativeOrder())
    }
    @Volatile private var nativeProfiles = NativeNavigation.enabled

    // The Rust profile overwrites the 16 detail slots. Keep the existing mapper
    // available to bridge APKs and hosts without this JNI entry point.
    private fun resolveProfile(base: FloatArray, detail: FloatArray, count: Int): Boolean {
        if (!nativeProfiles) return false
        val buf = profiles.get() ?: return false
        for (i in base.indices) buf.putFloat(i * 4, base[i])
        for (i in detail.indices) buf.putFloat((6 + i) * 4, detail[i])
        try {
            if (!NativeNavigation.equalizerProfile(buf, count)) return false
        } catch (_: UnsatisfiedLinkError) {
            nativeProfiles = false
            return false
        }
        for (i in 0 until count) detail[i] = buf.getFloat((6 + i) * 4)
        return true
    }

    private fun interpBasePostEqAt(baseGains: FloatArray, freqHz: Float): Float {
        val f = freqHz.coerceIn(DEFAULT_POST_EQ_FREQS.first(), DEFAULT_POST_EQ_FREQS.last())
        val lf = kotlin.math.ln(f.toDouble())
        for (i in 0 until DEFAULT_POST_EQ_FREQS.size - 1) {
            val f0 = DEFAULT_POST_EQ_FREQS[i]
            val f1 = DEFAULT_POST_EQ_FREQS[i + 1]
            if (f <= f1) {
                val l0 = kotlin.math.ln(f0.toDouble())
                val l1 = kotlin.math.ln(f1.toDouble())
                val t = ((lf - l0) / (l1 - l0)).toFloat().coerceIn(0f, 1f)
                return baseGains[i] + (baseGains[i + 1] - baseGains[i]) * t
            }
        }
        return baseGains.last()
    }

    private fun nearestBasePostBandIndex(freqHz: Float): Int {
        val lf = kotlin.math.ln(freqHz.coerceAtLeast(20f).toDouble())
        var bestIdx = 0
        var bestDist = Double.MAX_VALUE
        for (i in DEFAULT_POST_EQ_FREQS.indices) {
            val d = abs(lf - kotlin.math.ln(DEFAULT_POST_EQ_FREQS[i].toDouble()))
            if (d < bestDist) {
                bestDist = d
                bestIdx = i
            }
        }
        return bestIdx
    }

    fun finiteOr(v: Double, fallback: Float): Float =
        if (v.isFinite()) v.toFloat() else fallback

    fun resolvePreEqWithBassBoost(bands10: FloatArray, bassBoostPct: Int): FloatArray {
        val out = FloatArray(10) { i ->
            val v = if (i < bands10.size && bands10[i].isFinite()) bands10[i] else 0f
            v.coerceIn(-12f, 12f)
        }
        val pct = bassBoostPct.coerceIn(0, 100) / 100f
        if (pct > 0f) {
            out[0] = (out[0] + pct * 3.5f).coerceIn(-12f, 12f) // 31 Hz
            out[1] = (out[1] + pct * 2.5f).coerceIn(-12f, 12f) // 62 Hz
            out[2] = (out[2] + pct * 1.2f).coerceIn(-12f, 12f) // 125 Hz
        }
        return out
    }

    fun resolveDspCommand(
        enabled: Boolean,
        preset: String,
        preGainDb: Double,
        postEqInputs: List<PostEqInputSpec>,
        mbcEnabledFlag: Boolean,
        mbcInputs: List<MbcInputSpec>,
        limiterInput: LimiterInputSpec?,
        eq16Enabled: Boolean = false,
        eq16GainsDb: DoubleArray? = null,
        targetPostEqCount: Int = DEFAULT_POST_EQ_FREQS.size
    ): DspCommand {
        val cleanPreset = preset.ifBlank { "studio" }
        val cleanPreGain = if (enabled) finiteOr(preGainDb, 0f).coerceIn(-12f, 12f) else 0f

        val baseGains = FloatArray(DEFAULT_POST_EQ_FREQS.size) { i ->
            val item = postEqInputs.getOrNull(i)
            if (enabled && item != null) finiteOr(item.gainDb, 0f).coerceIn(-12f, 12f) else 0f
        }
        val cleanEq16 = FloatArray(EQ16_FREQS_HZ.size) { i ->
            if (enabled && eq16Enabled && eq16GainsDb != null && i < eq16GainsDb.size) {
                finiteOr(eq16GainsDb[i], 0f).coerceIn(-12f, 12f)
            } else {
                0f
            }
        }
        val wide = targetPostEqCount == EQ16_FREQS_HZ.size
        val mapped = enabled && resolveProfile(baseGains, cleanEq16, if (wide) 16 else 6)
        val postBands = if (wide) {
            ArrayList<PostEqBandSpec>(EQ16_FREQS_HZ.size).apply {
                for (i in EQ16_FREQS_HZ.indices) {
                    val gain = when {
                        !enabled -> 0f
                        mapped -> cleanEq16[i]
                        else -> (interpBasePostEqAt(baseGains, EQ16_FREQS_HZ[i]) + cleanEq16[i]).coerceIn(-12f, 12f)
                    }
                    add(PostEqBandSpec(EQ16_CUTOFF_FREQS[i], gain))
                }
            }
        } else {
            if (!mapped && enabled && eq16Enabled && eq16GainsDb != null) {
                val foldSums = FloatArray(DEFAULT_POST_EQ_FREQS.size)
                val foldCnt = IntArray(DEFAULT_POST_EQ_FREQS.size)
                for (i in EQ16_FREQS_HZ.indices) {
                    val bucket = nearestBasePostBandIndex(EQ16_FREQS_HZ[i])
                    foldSums[bucket] += cleanEq16[i]
                    foldCnt[bucket]++
                }
                for (i in baseGains.indices) {
                    if (foldCnt[i] > 0) baseGains[i] = (baseGains[i] + foldSums[i] / foldCnt[i]).coerceIn(-12f, 12f)
                }
            }
            ArrayList<PostEqBandSpec>(DEFAULT_POST_EQ_FREQS.size).apply {
                for (i in DEFAULT_POST_EQ_FREQS.indices) {
                    val item = postEqInputs.getOrNull(i)
                    val hz = finiteOr(item?.cutoffHz ?: DEFAULT_POST_EQ_CUTOFFS[i].toDouble(), DEFAULT_POST_EQ_CUTOFFS[i])
                        .coerceIn(20f, 22000f)
                    val gdb = if (mapped) cleanEq16[i] else baseGains[i]
                    add(PostEqBandSpec(hz, gdb))
                }
            }
        }

        val mbcEnabled = enabled && mbcEnabledFlag
        val mbcBands = ArrayList<MbcBandSpec>(DEFAULT_MBC_CUTOFFS.size)
        var prevCutoff = 20f
        for (i in DEFAULT_MBC_CUTOFFS.indices) {
            val item = mbcInputs.getOrNull(i)
            val rawCutoff = finiteOr(item?.cutoffHz ?: DEFAULT_MBC_CUTOFFS[i].toDouble(), DEFAULT_MBC_CUTOFFS[i])
            val cutoff = maxOf(prevCutoff + 10f, rawCutoff).coerceAtMost(24000f)
            prevCutoff = cutoff
            val ratio = finiteOr(item?.ratio ?: 1.0, 1f).coerceIn(1f, 20f)
            val thresh = finiteOr(item?.thresholdDb ?: -18.0, -18f).coerceIn(-60f, 0f)
            val atk = finiteOr(item?.attackMs ?: 5.0, 5f).coerceIn(0.5f, 100f)
            val rel = finiteOr(item?.releaseMs ?: 110.0, 110f).coerceIn(10f, 1000f)
            val knee = finiteOr(item?.kneeWidthDb ?: 6.0, 6f).coerceIn(0f, 24f)
            val preG = finiteOr(item?.preGainDb ?: 0.0, 0f).coerceIn(-12f, 12f)
            val postG = finiteOr(item?.postGainDb ?: 0.0, 0f).coerceIn(-12f, 12f)
            val bEn = mbcEnabled && (item?.enabled ?: true)
            mbcBands.add(MbcBandSpec(bEn, cutoff, atk, rel, ratio, thresh, knee, preG, postG))
        }

        val lim = LimiterSpec(
            enabled = limiterInput?.enabled ?: true,
            attackMs = finiteOr(limiterInput?.attackMs ?: 1.5, 1.5f).coerceIn(0.1f, 50f),
            releaseMs = finiteOr(limiterInput?.releaseMs ?: 80.0, 80f).coerceIn(10f, 500f),
            ratio = finiteOr(limiterInput?.ratio ?: if (enabled) 10.0 else 4.0, 4f).coerceIn(1f, 20f),
            thresholdDb = finiteOr(limiterInput?.thresholdDb ?: -0.5, -0.5f).coerceIn(-12f, 0f),
            postGainDb = finiteOr(limiterInput?.postGainDb ?: 0.0, 0f).coerceIn(-12f, 12f)
        )

        return DspCommand(
            enabled = enabled,
            preset = cleanPreset,
            preGainDb = cleanPreGain,
            postEqBands = postBands,
            mbcEnabled = mbcEnabled,
            mbcBands = mbcBands,
            limiter = lim
        )
    }

    fun parseDspCommand(obj: JSONObject, targetPostEqCount: Int = DEFAULT_POST_EQ_FREQS.size): DspCommand {
        val enabled = obj.optBoolean("enabled", false)
        val preset = obj.optString("preset", "studio")
        val preGainDb = obj.optDouble("preGainDb", 0.0)

        val peqArr = obj.optJSONArray("postEqBands")
        val postEqInputs = ArrayList<PostEqInputSpec>(DEFAULT_POST_EQ_FREQS.size)
        for (i in DEFAULT_POST_EQ_FREQS.indices) {
            val bo = peqArr?.optJSONObject(i)
            postEqInputs.add(
                PostEqInputSpec(
                    cutoffHz = bo?.optDouble("cutoffHz", DEFAULT_POST_EQ_CUTOFFS[i].toDouble())
                        ?: DEFAULT_POST_EQ_CUTOFFS[i].toDouble(),
                    gainDb = bo?.optDouble("gainDb", 0.0) ?: 0.0
                )
            )
        }
        val eq16Enabled = obj.optBoolean("eq16Enabled", false)
        val eq16Arr = obj.optJSONArray("eq16Bands")
        val eq16Gains = if (eq16Enabled && eq16Arr != null) {
            DoubleArray(EQ16_FREQS_HZ.size) { i ->
                eq16Arr.optJSONObject(i)?.optDouble("gainDb", 0.0)
                    ?: eq16Arr.optDouble(i, 0.0)
            }
        } else null

        val mbcEnabledFlag = obj.optBoolean("mbcEnabled", false)
        val mbcArr = obj.optJSONArray("mbcBands")
        val mbcInputs = ArrayList<MbcInputSpec>(DEFAULT_MBC_CUTOFFS.size)
        for (i in DEFAULT_MBC_CUTOFFS.indices) {
            val bo = mbcArr?.optJSONObject(i)
            mbcInputs.add(
                MbcInputSpec(
                    enabled = bo?.optBoolean("enabled", true) ?: true,
                    cutoffHz = bo?.optDouble("cutoffHz", DEFAULT_MBC_CUTOFFS[i].toDouble())
                        ?: DEFAULT_MBC_CUTOFFS[i].toDouble(),
                    attackMs = bo?.optDouble("attackMs", 5.0) ?: 5.0,
                    releaseMs = bo?.optDouble("releaseMs", 110.0) ?: 110.0,
                    ratio = bo?.optDouble("ratio", 1.0) ?: 1.0,
                    thresholdDb = bo?.optDouble("thresholdDb", -18.0) ?: -18.0,
                    kneeWidthDb = bo?.optDouble("kneeWidthDb", 6.0) ?: 6.0,
                    preGainDb = bo?.optDouble("preGainDb", 0.0) ?: 0.0,
                    postGainDb = bo?.optDouble("postGainDb", 0.0) ?: 0.0
                )
            )
        }

        val limObj = obj.optJSONObject("limiter")
        val limInput = LimiterInputSpec(
            enabled = limObj?.optBoolean("enabled", true) ?: true,
            attackMs = limObj?.optDouble("attackMs", 1.5) ?: 1.5,
            releaseMs = limObj?.optDouble("releaseMs", 80.0) ?: 80.0,
            ratio = limObj?.optDouble("ratio", if (enabled) 10.0 else 4.0) ?: if (enabled) 10.0 else 4.0,
            thresholdDb = limObj?.optDouble("thresholdDb", -0.5) ?: -0.5,
            postGainDb = limObj?.optDouble("postGainDb", 0.0) ?: 0.0
        )

        return resolveDspCommand(
            enabled = enabled,
            preset = preset,
            preGainDb = preGainDb,
            postEqInputs = postEqInputs,
            mbcEnabledFlag = mbcEnabledFlag,
            mbcInputs = mbcInputs,
            limiterInput = limInput,
            eq16Enabled = eq16Enabled,
            eq16GainsDb = eq16Gains,
            targetPostEqCount = targetPostEqCount
        )
    }

    private val lastAppliedByEffect = WeakHashMap<Any, Pair<DspCommand, Boolean>>()

    fun invalidate(effect: Any?) {
        if (effect != null) synchronized(lastAppliedByEffect) { lastAppliedByEffect.remove(effect) }
    }

    @TargetApi(Build.VERSION_CODES.P)
    fun diagnoseEffect(dp: DynamicsProcessing, cmd: DspCommand, full: Boolean, headroom: Float): String? {
        if (!dp.enabled) return "enabled=false"
        if (!dp.hasControl()) return "hasControl=false"
        val expectedInput = cmd.preGainDb + headroom
        for (channel in 0..1) {
            val input = dp.getInputGainByChannelIndex(channel)
            val eq = if (full) dp.getPostEqByChannelIndex(channel) else null
            val gains = if (eq == null) FloatArray(0) else FloatArray(eq.bandCount) { eq.getBand(it).gain }
            if (!DspReceipt.matches(cmd, headroom, input, full, eq?.isEnabled == true, gains)) {
                val postActive = cmd.enabled && cmd.postEqBands.any { kotlin.math.abs(it.gainDb) > 0.02f }
                val bandDiff = if (full && eq != null && eq.bandCount == cmd.postEqBands.size) {
                    val idx = gains.indices.firstOrNull { i ->
                        !gains[i].isFinite() || kotlin.math.abs(gains[i] - cmd.postEqBands[i].gainDb) > 0.1f
                    }
                    if (idx != null) " band[$idx]=${gains[idx]} expected=${cmd.postEqBands[idx].gainDb}" else ""
                } else ""
                return "ch$channel input=$input expected=$expectedInput full=$full postEn=${eq?.isEnabled} expectedPostEn=$postActive bands=${gains.size} expectedBands=${cmd.postEqBands.size}$bandDiff"
            }
        }
        return null
    }

    fun verifyEffect(dp: DynamicsProcessing, cmd: DspCommand, full: Boolean, headroom: Float): Boolean =
        diagnoseEffect(dp, cmd, full, headroom) == null

    @TargetApi(Build.VERSION_CODES.P)
    fun applyToDynamicsProcessing(
        dp: DynamicsProcessing,
        cmd: DspCommand,
        fullStages: Boolean
    ) {
        val prevEntry = synchronized(lastAppliedByEffect) { lastAppliedByEffect[dp] }
        val prevRaw = prevEntry?.first
        val prevCmd = if (
            prevRaw != null &&
            prevEntry.second == fullStages &&
            prevRaw.postEqBands.size == cmd.postEqBands.size &&
            prevRaw.mbcBands.size == cmd.mbcBands.size
        ) prevRaw else null

        if (fullStages) {
            val postActive = cmd.enabled && cmd.postEqBands.any { abs(it.gainDb) > 0.02f }
            val prevPostActive = prevCmd != null && prevCmd.enabled && prevCmd.postEqBands.any { abs(it.gainDb) > 0.02f }
            if (prevCmd == null || prevPostActive != postActive) {
                val peq = DynamicsProcessing.Eq(true, postActive, cmd.postEqBands.size)
                cmd.postEqBands.forEachIndexed { idx, spec ->
                    peq.setBand(idx, DynamicsProcessing.EqBand(postActive, spec.cutoffHz, spec.gainDb))
                }
                dp.setPostEqAllChannelsTo(peq)
            } else {
                cmd.postEqBands.forEachIndexed { idx, spec ->
                    if (prevCmd.postEqBands[idx] != spec) {
                        dp.setPostEqBandAllChannelsTo(idx, DynamicsProcessing.EqBand(postActive, spec.cutoffHz, spec.gainDb))
                    }
                }
            }

            if (prevCmd == null || prevCmd.mbcEnabled != cmd.mbcEnabled) {
                val mbc = DynamicsProcessing.Mbc(true, cmd.mbcEnabled, cmd.mbcBands.size)
                cmd.mbcBands.forEachIndexed { idx, spec ->
                    mbc.setBand(
                        idx,
                        DynamicsProcessing.MbcBand(
                            spec.enabled,
                            spec.cutoffHz,
                            spec.attackMs,
                            spec.releaseMs,
                            spec.ratio,
                            spec.thresholdDb,
                            spec.kneeWidthDb,
                            -90f,
                            1f,
                            spec.preGainDb,
                            spec.postGainDb
                        )
                    )
                }
                dp.setMbcAllChannelsTo(mbc)
            } else {
                cmd.mbcBands.forEachIndexed { idx, spec ->
                    if (prevCmd.mbcBands[idx] != spec) {
                        dp.setMbcBandAllChannelsTo(
                            idx,
                            DynamicsProcessing.MbcBand(
                                spec.enabled,
                                spec.cutoffHz,
                                spec.attackMs,
                                spec.releaseMs,
                                spec.ratio,
                                spec.thresholdDb,
                                spec.kneeWidthDb,
                                -90f,
                                1f,
                                spec.preGainDb,
                                spec.postGainDb
                            )
                        )
                    }
                }
            }
        }

        if (prevCmd == null || prevCmd.limiter != cmd.limiter) {
            dp.setLimiterAllChannelsTo(
                DynamicsProcessing.Limiter(
                    true,
                    cmd.limiter.enabled,
                    0,
                    cmd.limiter.attackMs,
                    cmd.limiter.releaseMs,
                    cmd.limiter.ratio,
                    cmd.limiter.thresholdDb,
                    cmd.limiter.postGainDb
                )
            )
        }

        synchronized(lastAppliedByEffect) {
            lastAppliedByEffect[dp] = Pair(cmd, fullStages)
        }
    }
}
