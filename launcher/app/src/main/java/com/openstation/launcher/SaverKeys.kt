package com.openstation.launcher

import android.view.KeyEvent

/** A gesture belongs to the layer that received its first down. Repeats and
 * the matching up must not activate a control underneath a fading saver. */
internal class SaverKeys(useNative: Boolean = NativeNavigation.enabled) {
    enum class Action { PASS, CONSUME, DISMISS, PREVIOUS, NEXT }

    // Allow chords and more than one remote. No KeyEvent references, no
    // allocations on repeat. A fresh DOWN always replaces a missing UP.
    private val buffer = if (useNative) java.nio.ByteBuffer.allocateDirect(72) else null
    private val held = if (useNative) LongArray(0) else LongArray(8)
    private var count = 0

    fun route(open: Boolean, device: Int, key: Int, action: Int, repeat: Int): Action {
        if (!open && count == 0) return Action.PASS
        if (buffer != null) {
            val result = NativeNavigation.route(buffer, open, device, key, action, repeat)
            check(result >= 0)
            count = result ushr 8
            return Action.entries[result and 255]
        }
        val id = (device.toLong() shl 32) or (key.toLong() and 0xffffffffL)
        val fresh = action == KeyEvent.ACTION_DOWN && repeat == 0
        for (i in 0 until count) {
            if (held[i] != id) continue
            if (fresh || action == KeyEvent.ACTION_UP) held[i] = held[--count]
            if (!fresh) return Action.CONSUME
            break
        }
        if (!open) return Action.PASS
        when (key) {
            KeyEvent.KEYCODE_VOLUME_UP, KeyEvent.KEYCODE_VOLUME_DOWN, KeyEvent.KEYCODE_VOLUME_MUTE,
            KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE, KeyEvent.KEYCODE_MEDIA_PLAY, KeyEvent.KEYCODE_MEDIA_PAUSE,
            KeyEvent.KEYCODE_MEDIA_NEXT, KeyEvent.KEYCODE_MEDIA_PREVIOUS, KeyEvent.KEYCODE_MEDIA_STOP -> return Action.PASS
        }
        if (!fresh) return Action.CONSUME
        if (count == held.size) {
            held.copyInto(held, 0, 1)
            count--
        }
        held[count++] = id
        return when (key) {
            KeyEvent.KEYCODE_DPAD_LEFT -> Action.PREVIOUS
            KeyEvent.KEYCODE_DPAD_RIGHT -> Action.NEXT
            else -> Action.DISMISS
        }
    }
}
