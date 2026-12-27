package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class YandexPlaybackRecoveryTest {
    @Test fun failedPreparationIsNotAListen() {
        val playback = YandexMusicPlayer.TrackPlayback()
        playback.observe(-1)
        assertEquals(0L, playback.positionMs)
        assertTrue(playback.markStarted())
    }

    @Test fun retryAfterStallKeepsTheLastValidPositionAndOneStart() {
        val playback = YandexMusicPlayer.TrackPlayback()
        assertTrue(playback.markStarted())
        playback.observe(14_000)
        playback.observe(51_200)
        playback.observe(0)
        playback.observe(-1)
        assertEquals(51_200L, playback.positionMs)
        assertFalse(playback.markStarted())
        // A second interruption after switching sources continues from here.
        playback.observe(73_550)
        assertEquals(73_550L, playback.positionMs)
        assertFalse(playback.markStarted())
    }

    @Test fun explicitRewindAndReplayAreDifferentFromInvalidSamples() {
        val playback = YandexMusicPlayer.TrackPlayback()
        playback.markStarted()
        playback.observe(18_500)
        playback.seek(4_000)
        assertEquals(4_000L, playback.positionMs)
        playback.seek(0)
        assertEquals(0L, playback.positionMs)
        assertFalse(playback.markStarted())
        // Selecting even the same song again creates a fresh queue selection.
        assertTrue(YandexMusicPlayer.TrackPlayback().markStarted())
    }

    @Test fun stalePositivePositionCannotUndoASeekOrPoisonRecovery() {
        val playback = YandexMusicPlayer.TrackPlayback()
        val seeks = mutableListOf<Int>()
        playback.markStarted()
        playback.observe(74_000)
        playback.seek(12_000) { seeks.add(it) }
        playback.observe(74_020) // Immediate snapshot after seekTo, before the callback.
        assertEquals(12_000L, playback.positionMs)

        playback.detachDecoder() // The original decoder hit an I/O error mid-seek.
        assertFalse(playback.seeking)
        playback.seek(playback.positionMs) { seeks.add(it) }
        playback.observe(45) // Replacement decoder briefly reports its own starting point.
        assertEquals(12_000L, playback.positionMs)
        assertEquals(listOf(12_000, 12_000), seeks)
        assertFalse(playback.markStarted())
        playback.seekCompleted { fail("Unexpected extra seek") }
        playback.observe(12_140)
        assertEquals(12_140L, playback.positionMs)
    }

    @Test fun fastRelativeSeeksCoalesceAndKeepTheLastRequestedPosition() {
        val playback = YandexMusicPlayer.TrackPlayback()
        val seeks = mutableListOf<Int>()
        playback.observe(2_000)
        repeat(3) {
            playback.seek(playback.positionMs + 10_000) { seeks.add(it) }
            playback.observe(2_100)
        }
        assertEquals(listOf(12_000), seeks)
        assertEquals(32_000L, playback.positionMs)
        playback.seekCompleted { seeks.add(it) }
        assertEquals(listOf(12_000, 32_000), seeks)
        playback.observe(12_005)
        assertEquals(32_000L, playback.positionMs)
        playback.seekCompleted { fail("Unexpected extra seek") }
        assertFalse(playback.seeking)
        playback.observe(32_100)
        assertEquals(32_100L, playback.positionMs)
    }

    @Test fun rewindToZeroSurvivesAStaleSampleAndADetachedDecoder() {
        val playback = YandexMusicPlayer.TrackPlayback()
        playback.observe(8_500)
        playback.seek(0) { assertEquals(0, it) }
        playback.observe(8_600)
        playback.detachDecoder()
        playback.seekCompleted { fail("Detached decoder issued a seek") }
        assertFalse(playback.seeking)
        assertEquals(0L, playback.positionMs)
    }

    @Test fun rejectedSeekLeavesTheLastPlayablePosition() {
        val playback = YandexMusicPlayer.TrackPlayback()
        playback.observe(8_000)
        assertThrows(IllegalStateException::class.java) {
            playback.seek(50_000) { throw IllegalStateException() }
        }
        assertFalse(playback.seeking)
        assertEquals(8_000L, playback.positionMs)
    }
}
