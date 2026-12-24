package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class WaveRepeatFilterTest {
    private fun song(id: Int) = YmTrack("$id", "$id", "Song $id", "Artist", "Album", "1", "", 1000)
    private fun songs(vararg ids: Int) = ids.map(::song)

    @Test fun rollingWindowUsesPlaybackOrderAndExpiresOldSongs() {
        for (window in listOf(20,40,60)) {
            val history = WaveHistory()
            (1..100).forEach { history.visit(song(it)) }
            val candidates = songs(100-window,101-window,100,101)
            val actual = history.snapshot(window).select(emptyList(), candidates) { error("Unnecessary retry") }
            assertEquals(songs(100-window,101), actual)
        }
    }

    @Test fun aliasesAndDuplicateBatchEntriesAreSkipped() {
        val history = WaveHistory()
        history.visit(song(1))
        val batch = listOf(song(1).copy(id="99"),song(2),song(3),song(3),song(4))
        assertEquals(songs(3,4),history.snapshot(40).select(songs(2),batch){error("Unexpected call")})
    }

    @Test fun retryExcludesRejectedBatchAndRunsOnce() {
        val history = WaveHistory()
        history.visit(song(1))
        var calls = 0
        val result = history.snapshot(40).select(songs(2),songs(1,2,1)) { excluded ->
            calls++
            assertEquals(listOf("2:1","1:1"),excluded)
            songs(1,2,3,3)
        }
        assertEquals(1,calls)
        assertEquals(songs(3),result)
    }

    @Test fun oldestEligibleRepeatIsLastResort() {
        val history = WaveHistory()
        songs(1,2,3,1).forEach(history::visit)
        assertEquals(songs(2),history.snapshot(40).select(songs(3),songs(1,3)){songs(2)})
        assertTrue(history.snapshot(40).select(songs(1,2),songs(1)){songs(2)}.isEmpty())
    }

    @Test fun restartKeepsHistoryUntilExplicitReset() {
        val history = WaveHistory()
        history.visit(song(7))
        assertEquals(songs(8),history.snapshot(40).select(emptyList(),songs(7,8)){error("retry")})
        history.reset()
        assertEquals(songs(7,8),history.snapshot(40).select(emptyList(),songs(7,8)){error("retry")})
    }

    @Test fun stockThresholdWhenOff() {
        assertEquals(2,WaveRepeatFilter.threshold(0))
        assertEquals(5,WaveRepeatFilter.threshold(40))
    }
}
