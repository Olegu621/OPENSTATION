package com.openstation.launcher

import kotlin.math.cos
import kotlin.math.exp
import kotlin.math.sin

/** Spatial harmonics are fixed. Only the time component changes between frames. */
internal class RadioSpectrum {
    private val segments = FloatArray(80 * 4)
    private val envelope = DoubleArray(80) {
        val t = it / 79.0
        fun peak(center: Double, width: Double) = exp(-(t - center) * (t - center) * width)
        0.18 + .79 * peak(.13, 113.0) + .42 * peak(.4, 73.0) + .25 * peak(.69, 64.0)
    }
    private val aSin = DoubleArray(80) { .09 * sin(it * 48.0 / 79) }
    private val aCos = DoubleArray(80) { .09 * cos(it * 48.0 / 79) }
    private val bSin = DoubleArray(80) { .13 * sin(it * 2.71) }
    private val bCos = DoubleArray(80) { .13 * cos(it * 2.71) }
    private val cSin = DoubleArray(80) { .09 * sin(it * 1.11) }
    private val cCos = DoubleArray(80) { .09 * cos(it * 1.11) }

    fun lines(w: Float, h: Float, uptime: Long): FloatArray {
        val phase = (uptime % 6000L) * Math.PI / 3000
        val a = sin(phase)
        val b = cos(phase)
        val c = sin(phase * 3)
        val d = cos(phase * 3)
        val e = sin(phase * 4)
        val f = cos(phase * 4)
        val center = h * .395f
        for (i in envelope.indices) {
            val amplitude = envelope[i] + aSin[i] * b + aCos[i] * a
            val texture = .78 + bCos[i] * d - bSin[i] * c + cSin[i] * f - cCos[i] * e
            val bar = (h * .38 * amplitude * texture).toFloat().coerceAtMost(h * .37f)
            val j = i * 4
            val x = w * ((i + .5f) / 80f)
            segments[j] = x
            segments[j + 1] = center - bar
            segments[j + 2] = x
            segments[j + 3] = center + bar
        }
        return segments
    }
}
