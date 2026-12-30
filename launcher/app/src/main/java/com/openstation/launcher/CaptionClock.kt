package com.openstation.launcher

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.text.BreakIterator
import java.util.Locale
import kotlin.math.sin

/** Layout uses UTF-16 offsets. Animation moves by complete display characters. */
internal class CaptionGlyphs {
    private val iterator = BreakIterator.getCharacterInstance(Locale.ROOT)
    private var offsets = IntArray(64)
    var size = 0
        private set

    fun setText(text: String) {
        if (offsets.size <= text.length) offsets = IntArray(text.length + 1)
        iterator.setText(text)
        var at = iterator.first()
        size = 0
        offsets[0] = 0
        while (at < text.length) {
            at = iterator.next()
            if (at == BreakIterator.DONE) break
            if (at < text.length) {
                val next = text.codePointAt(at)
                // Older Android ICU versions split some emoji sequences.
                if (next == 0x200d || text[at - 1] == '\u200d' || next in 0x1f3fb..0x1f3ff ||
                    next in 0xfe00..0xfe0f || next in 0xe0100..0xe01ef) continue
            }
            offsets[++size] = at
        }
        // Do not keep full transcripts alive on inactive overlays.
        iterator.setText("")
    }

    fun offset(count: Int): Int = offsets[count.coerceIn(0, size)]
    fun firstAtOrAfter(start: Int): Int {
        val found = offsets.binarySearch(start, 0, size + 1)
        return if (found >= 0) found else -found - 1
    }

    companion object {
        fun tail(text: String, limit: Int): String {
            if (text.length <= limit) return text
            var start = text.length - limit
            if (start < text.length && text[start].isLowSurrogate()) start++
            return text.substring(start)
        }
    }
}

/** Fixed-point reveal speed plus a separate fall phase, updated without allocating. */
internal class CaptionClock(useNative: Boolean = NativeNavigation.enabled) {
    private val buffer = if (useNative) ByteBuffer.allocateDirect(56).order(ByteOrder.nativeOrder()) else null
    private var start = 0L
    private var tick = 0L
    private var erase = -1L
    private var total = 0
    private var units = 0
    private var speed = 80
    var count = 0
        private set
    var fall = 0f
        private set
    var scale = 1f
        private set
    var lift = 0f
        private set
    var opacity = 255
        private set

    fun update(now: Long, length: Int, reset: Boolean, instant: Boolean, dismissing: Boolean) {
        if (buffer != null) {
            val flags = (if (reset) 1 else 0) or (if (instant) 2 else 0) or (if (dismissing) 4 else 0)
            check(NativeNavigation.caption(buffer, now, length, flags))
            count = buffer.getInt(0)
            fall = buffer.getFloat(4)
            scale = buffer.getFloat(8)
            lift = buffer.getFloat(12)
            opacity = buffer.getInt(16)
            return
        }
        if (reset || total == 0) {
            start = now
            tick = now
            erase = -1
            units = 2000
            speed = 80
            total = 0
        }
        val dt = (now - tick).coerceIn(0L, 2000L).toInt()
        tick = now
        if (dismissing) {
            if (erase < 0L) erase = now
            fall = if (instant) 1f else ((now - erase) / 580f).coerceIn(0f,1f)
        } else {
            erase = -1
            fall = 0f
            if (total != length) {
                speed = maxOf(80, length - units / 2000)
                total = length
            }
            val full = length * 2000
            units = if (instant) full else (units + dt * speed).coerceIn(2000,full)
            count = units / 2000
            if (units == full) speed = 80
        }
        val elapsed = (now - start).coerceAtLeast(0L)
        scale = if (instant) 1f else .88f + .12f * ease(elapsed / 190f)
        lift = if (instant) 0f else 2f * sin(elapsed * .004f)
        opacity = (255 * (1 - ease(fall * 1.35f))).toInt()
    }
}
