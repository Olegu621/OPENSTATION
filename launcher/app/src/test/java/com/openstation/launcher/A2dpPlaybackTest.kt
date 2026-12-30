package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class A2dpPlaybackTest {
    private val source = A2dpPlayback<String> { 21L }

    @Test fun connectionAloneDoesNotImplyPlayback() {
        source.refresh { error("must not query idle Bluetooth") }
        assertEquals(0L, source.snapshot.stream)
        assertFalse(source.event("phone", A2dpPlayback.STARTED))
        source.connected("phone")
        assertEquals(A2dpPlayback.UNKNOWN, source.snapshot.mode)
        source.refresh { null }
        assertEquals(A2dpPlayback.UNKNOWN, source.snapshot.mode)
        source.refresh { false }
        assertEquals(A2dpPlayback.PAUSED, source.snapshot.mode)
    }

    @Test fun playbackEventsHaveStableTokensAndResumeStartsANewStream() {
        source.connected("one")
        assertTrue(source.event("one", A2dpPlayback.STARTED))
        val first = source.snapshot
        assertEquals(A2dpPlayback.PLAYING, first.mode)
        source.connected("one")
        source.refresh { true }
        source.refresh { null }
        assertSame(first, source.snapshot)
        assertFalse(source.event("one", -1))
        assertTrue(source.event("one", A2dpPlayback.STOPPED))
        assertEquals(A2dpPlayback.PAUSED, source.snapshot.mode)
        source.refresh { true }
        assertTrue(source.snapshot.stream > first.stream)
        assertEquals(A2dpPlayback.PLAYING, source.snapshot.mode)
    }

    @Test fun delayedPollCannotReplaceCurrentDevice() {
        source.connected("one")
        source.refresh { source.connected("two"); true }
        source.disconnected("one")
        assertFalse(source.event("one", A2dpPlayback.STARTED))
        assertEquals("two", source.snapshot.peer)
        assertEquals(A2dpPlayback.UNKNOWN, source.snapshot.mode)
        source.refresh { source.event("two", A2dpPlayback.STOPPED); true }
        assertEquals(A2dpPlayback.PAUSED, source.snapshot.mode)
        source.refresh { source.disconnected(null); true }
        assertEquals(A2dpPlayback.DISCONNECTED, source.snapshot.mode)
        assertEquals(0L, source.snapshot.stream)
    }

    @Test fun reconnectToSamePhoneNeverReusesActiveToken() {
        source.connected("phone")
        source.refresh { true }
        val old = source.snapshot.stream
        source.disconnected("phone")
        source.connected("phone")
        source.refresh { true }
        assertTrue(source.snapshot.stream > old)
    }
}
