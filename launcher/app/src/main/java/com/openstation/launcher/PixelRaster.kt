package com.openstation.launcher

import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Borrowed ARGB pixels. Only PixelCast's immutable bitmaps enter the shared cache. */
internal class PixelRaster(useNative: Boolean = NativeNavigation.enabled) {
    companion object {
        const val WIDTH = 50
        const val HEIGHT = 54
    }

    private val pixels = IntArray(WIDTH * HEIGHT)
    private val state = if (useNative) ByteBuffer.allocateDirect(pixels.size * 4)
        .order(ByteOrder.nativeOrder()) else null
    private val source = state?.asIntBuffer()
    private val legacy = if (state == null) CompatibilityPixels(pixels) else null

    fun render(role: PixelCast.Role, pose: PixelCast.Pose, step: Int, blink: Boolean, voice: Int): IntArray {
        if (state != null) {
            check(NativeNavigation.sprite(state, role.ordinal, pose.ordinal, step, blink, voice))
            source!!.rewind()
            source.get(pixels)
        } else {
            legacy!!.render(role, pose, step, blink, voice)
        }
        return pixels
    }
}
