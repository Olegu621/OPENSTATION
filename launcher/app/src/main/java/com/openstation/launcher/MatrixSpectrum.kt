package com.openstation.launcher

import kotlin.math.ceil
import kotlin.math.ln
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sqrt

/** Maps Android's packed, signed 8-bit FFT to the 24 UDP levels used by the matrix. */
internal class MatrixSpectrum(private val size: Int, sampleRateHz: Int) {
    companion object {
        const val BANDS = 24
        const val FRAME_MS = 33L
    }

    private val edges = IntArray(BANDS + 1)

    init {
        require(size >= 2 * (BANDS + 1) && sampleRateHz > 0)
        // Android stores DC and Nyquist separately at bytes 0 and 1.
        // A four-bin offset keeps the low end nearly linear before the log rise.
        // Reserve at least one unique bin for each column even with a small FFT.
        val end = ceil(20_000.0 * size / sampleRateHz).toInt().coerceIn(BANDS + 1, size / 2)
        val ratio = 1.0 + (end - 1) / 4.0
        edges[0] = 1
        for (i in 1..BANDS) {
            val boundary = 1 + (4 * (ratio.pow(i.toDouble() / BANDS) - 1)).roundToInt()
            edges[i] = boundary.coerceIn(edges[i - 1] + 1, end - (BANDS - i))
        }
    }

    // No temporal smoothing here. The LED renderer controls attack and decay.
    fun read(fft: ByteArray, levels: FloatArray): Boolean {
        require(fft.size == size && levels.size == BANDS)
        var signal = false
        for (band in 0 until BANDS) {
            val first = edges[band]
            val end = edges[band + 1]
            var peak = 0
            var energy = 0
            for (bin in first until end) {
                val re = fft[2 * bin].toInt()
                val im = fft[2 * bin + 1].toInt()
                val power = re * re + im * im
                energy += power
                if (power > peak) peak = power
            }
            // Ignore the one-count quantization floor. Include peak power so a
            // single treble component survives the wider high-frequency bands.
            if (peak <= 2) {
                levels[band] = 0f
            } else {
                signal = true
                val amplitude = sqrt(peak * 0.75f + energy * 0.25f / (end - first))
                levels[band] = (ln(1f + (amplitude - 1f) * 0.45f) / 3.4f).coerceIn(0f, 1f)
            }
        }
        return signal
    }
}
