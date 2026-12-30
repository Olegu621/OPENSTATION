package com.openstation.launcher

import org.junit.Assert.assertFalse
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class MusicPanelRefreshTest {
    private val refresh = MusicPanelRefresh()
    private val paused = YmPlayerSnapshot(paused = true, positionMs = 12_500L)

    @Test fun marqueePreservesBothStopsAndOnlyMovesBetweenThem() {
        val line = MusicTitleMarquee()
        fun frame(now: Long, delay: Long, x: Float) {
            assertEquals(delay, line.sample(now, 84f, playing = true, changed = now == 100L))
            assertEquals(x, line.offset, .001f)
        }
        frame(100, 2600, 0f)
        frame(350, 2350, 0f)
        frame(2699, 1, 0f)
        frame(2700, 0, 0f)
        frame(3700, 0, 42f)
        frame(4700, 2600, 84f)
        frame(7200, 100, 84f)
        frame(8300, 0, 42f)
        frame(9300, 2600, 0f)
    }

    @Test fun pausedTitleDoesNotMoveOnFocusUpdatesOrJumpOnResume() {
        val line = MusicTitleMarquee()
        line.sample(0, 84f, true, true)
        line.sample(3600, 84f, true, false)
        assertEquals(-1L, line.sample(3700, 84f, false, false))
        assertEquals(-1L, line.sample(9000, 84f, false, false))
        assertEquals(42f, line.offset, .001f)
        assertEquals(0L, line.sample(12000, 84f, true, false))
        assertEquals(42f, line.offset, .001f)
        assertEquals(2600L, line.sample(13000, 84f, true, false))
        assertEquals(84f, line.offset, .001f)
        assertEquals(2600L, line.sample(13001, 84f, true, true))
        assertEquals(0f, line.offset, .001f)
        assertEquals(-1L, line.sample(13200, 0f, true, false))
    }

    @Test fun networkFailureIsNotAPausedTrack() {
        val lost = YmPlayerSnapshot(lastError = "Unable to resolve host service.invalid")
        assertTrue(lost.playbackFailure() == "Проверьте подключение к сети")
        assertTrue(lost.copy(playing = true).playbackFailure() == null)
        assertTrue(lost.copy(buffering = true).playbackFailure() == null)
        assertTrue(lost.copy(paused = true).playbackFailure() == null)
        assertTrue(lost.copy(lastError = "Войдите в аккаунт").playbackFailure() == "Войдите в аккаунт")
    }

    @Test fun failedCoverRecoversOnTheSamePausedTrackWithoutPollingTheNetwork() {
        val request = MusicCoverRequest()
        request.select("a")
        var at = 100L
        for (delay in listOf(2_000L, 8_000L, 30_000L, 120_000L, 300_000L, 300_000L)) {
            val id = request.begin(at)!!
            request.select("a")
            assertTrue(request.begin(at + 100_000L) == null)
            assertTrue(request.complete(id, false, at))
            at += delay
            request.select("a")
            assertTrue(request.begin(at - 1) == null)
        }
        val last = request.begin(at)!!
        assertTrue(request.complete(last, true, at))
        assertFalse(request.complete(last, false, at))
        assertTrue(request.begin(at + 600_000L) == null)
    }

    @Test fun oldArtworkCannotReplaceTheCurrentTrackAfterSkippingBack() {
        val request = MusicCoverRequest()
        assertTrue(request.begin(0L) == null)
        request.select("a")
        val old = request.begin(0L)!!
        request.select("b")
        val other = request.begin(10L)!!
        request.select("a")
        val fresh = request.begin(20L)!!
        assertFalse(request.complete(old, true, 30L))
        assertFalse(request.complete(other, false, 40L))
        assertTrue(request.complete(fresh, true, 50L))
        request.select(" ")
        assertTrue(request.begin(60L) == null)
    }

    @Test fun idleSamplesOnlyRefreshVisibleClockWhenMinuteChanges() {
        assertTrue(refresh.needsDraw(paused, 2, false, 0L))
        refresh.drawn(paused, 2, false, 0L, moving = false)
        for (i in 1..119) assertFalse(refresh.needsDraw(paused.copy(), 2, false, i * 500L))
        assertTrue(refresh.needsDraw(paused, 2, false, 60_000L))
        refresh.drawn(paused, 2, true, 0L, moving = false)
        assertFalse(refresh.needsDraw(paused, 2, true, 60_000L))
    }

    @Test fun pauseDoesNotMaskSeekErrorFocusOrModeChanges() {
        refresh.drawn(paused, 2, false, 0L, moving = false)
        assertTrue(refresh.needsDraw(paused.copy(positionMs = 90_000L), 2, false, 500L))
        assertTrue(refresh.needsDraw(paused.copy(lastError = "Ошибка"), 2, false, 500L))
        assertTrue(refresh.needsDraw(paused, 3, false, 500L))
        assertTrue(refresh.needsDraw(paused, 2, true, 500L))
        assertTrue(refresh.needsDraw(null, 2, false, 500L))
        assertTrue(refresh.needsDraw(paused, 2, false, 1_000L))
    }

    @Test fun animatedOrPlayingFramesAreNeverReusedAsStatic() {
        refresh.drawn(paused, 2, true, 0L, moving = true)
        assertTrue(refresh.needsDraw(paused, 2, true, 500L))
        val playing = paused.copy(paused = false, playing = true)
        refresh.drawn(playing, 2, true, 0L, moving = false)
        assertTrue(refresh.needsDraw(playing, 2, true, 500L))
    }
}
