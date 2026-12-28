package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class RemotePlaybackTest {
    private val track = YmTrack("42", "", "Утро", "Тест", "", "", "", 93_000L)
    private val spotify = YmPlayerSnapshot(playing = true, currentTrack = track, sourceType = "spotify", spotifyLinked = true)
    private val external = spotify.copy(sourceType = "external", externalPackage = "org.test.player")
    private val paused = spotify.copy(playing = false, paused = true)
    private val idle = YmPlayerSnapshot()
    private val player = RemotePlayback()

    @Test fun disappearOnlyAfterConfirmedOutageAndRecover() {
        assertTrue(player.status(player.beginRead(), spotify, 23L))
        assertFalse(player.failed(player.beginRead(), 70L))
        assertFalse(player.failed(player.beginRead(), 15069L))
        assertSame(spotify, player.current.selected)
        assertTrue(player.failed(player.beginRead(), 15070L))
        assertNull(player.current.spotify)
        assertNull(player.current.selected)
        assertFalse(player.current.playing)
        assertTrue(player.status(player.beginRead(), external, 16070L))
        assertSame(external, player.current.external)
        assertTrue(player.current.playing)
        assertFalse(player.failed(player.beginRead(), 25000L))
        assertSame(external, player.current.selected)
    }

    @Test fun staleStatusCannotResurrectStoppedOrReplacedSong() {
        val old = player.beginRead()
        assertTrue(player.push(true, spotify, "spotify", 80L))
        val retry = player.beginRead()
        assertFalse(player.push(true, idle, "spotify", 80L))
        assertFalse(player.status(old, external, 81L))
        assertFalse(player.status(retry, spotify, 100L))
        assertNull(player.current.selected)
        val delayed = player.beginRead()
        assertTrue(player.status(player.beginRead(), external, 110L))
        assertFalse(player.status(delayed, idle, 151L))
        assertSame(external, player.current.selected)
    }

    @Test fun longPlaybackAndBriefFailureSurviveWithoutPeriodicUpdates() {
        assertTrue(player.push(false, external, "spotify", 0L))
        assertFalse(player.failed(player.beginRead(), 86_400_000L))
        assertTrue(player.current.playing)
        val old = player.beginRead()
        assertTrue(player.status(player.beginRead(), external, 86_401_000L))
        assertFalse(player.failed(old, 86_500_000L))
        assertFalse(player.failed(player.beginRead(), 86_550_000L))
        assertTrue(player.current.playing)
    }

    @Test fun channelSpecificPushAndCompleteStatusHaveDifferentStopSemantics() {
        player.push(true, paused, "spotify", 60L)
        player.push(false, external, "spotify", 62L)
        assertSame(paused, player.current.spotify)
        assertSame(external, player.current.selected)
        player.status(player.beginRead(), external, 63L)
        player.push(false, idle, "spotify", 65L)
        assertSame(paused, player.current.selected)
        assertFalse(player.current.playing)
        player.push(true, spotify, "spotify", 70L)
        player.status(player.beginRead(), idle, 71L)
        assertEquals(RemotePlayback.Snapshot(), player.current)
    }

    @Test fun localPlaybackSurvivesRemoteLossAndPreservesAccount() {
        val local = YmPlayerSnapshot(sourceType = "radio", playing = true, currentTrack = track,
            account = YmAccount(loggedIn = true, login = "tester"))
        player.push(true, spotify, "spotify", 0L)
        val selected = MusicHomeDisplayPolicy.resolveSnapshot(local, player.current.selected, "spotify", false)
        assertEquals("radio", selected.sourceType)
        assertTrue(selected.spotifyLinked)
        player.failed(player.beginRead(), 1L)
        player.failed(player.beginRead(), 16000L)
        val resolved = MusicHomeDisplayPolicy.resolveSnapshot(local, player.current.selected, "spotify", true)
        assertSame(track, resolved.currentTrack)
        assertEquals("tester", resolved.account.login)
        assertTrue(resolved.playing)
        assertTrue(resolved.spotifyLinked)
    }

    @Test fun pausedYandexQueuesBelongToYandexAndKeepLabels() {
        val ext = external.copy(playing = false, paused = true)
        for (queue in listOf("search", "search_single", "my_wave", "track", "track_then_wave",
            "playlist", "album", "artist", "chart", "likes", "recent_then_wave", "local")) {
            val local = paused.copy(sourceType = queue, sourceLabel = "Подборка")
            val result = MusicHomeDisplayPolicy.resolveSnapshot(local, ext, "ym", true)
            assertEquals(queue, result.sourceType)
            assertEquals("Подборка", result.sourceLabel)
            assertTrue(result.paused)
            assertSame(track, result.currentTrack)
            assertEquals(queue, MusicHomeDisplayPolicy.resolveTransportService(result, "radio"))
        }
        for (id in listOf("radio", "tidal", "navidrome", "qobuz", "soundcloud", "spotify", "external", "plugin:ma")) {
            assertEquals(id, MusicHomeDisplayPolicy.resolveTransportService(paused.copy(sourceType = id), "yandex"))
        }
    }

    @Test fun bothBackendsAgreeOnQueueTypesAndPlaybackFlags() {
        if (!NativeNavigation.enabled) return
        val providers = listOf("yandex", "my_wave", "search", "local", "radio", "spotify", "external",
            "plugin:ma", "plugin:other", "qobuz", "navidrome", "tidal", "soundcloud")
        val random = java.util.Random(0x5ca1L)
        fun source() = providers[random.nextInt(providers.size)]
        fun media(channel: String) = YmPlayerSnapshot(sourceType = channel,
            playing = random.nextBoolean(), buffering = random.nextBoolean(), paused = random.nextBoolean(),
            spotifyLinked = random.nextBoolean(), currentTrack = if (random.nextBoolean()) track else null)
        repeat(30_000) {
            val a = media(source())
            val s = if (random.nextBoolean()) media("spotify") else null
            val b = if (random.nextBoolean()) media(source()) else null
            val x = random.nextInt(20).toLong()
            val y = random.nextInt(20).toLong()
            val pref = source()
            val linked = random.nextBoolean()
            fun remote(native: Boolean) = MusicHomeDisplayPolicy.selectDaemonSnapshot(s, b, pref, x, y, native)
            val chosen = remote(false)
            assertSame(chosen, remote(true))
            assertEquals(MusicHomeDisplayPolicy.resolveSnapshot(a, chosen, pref, linked, false),
                MusicHomeDisplayPolicy.resolveSnapshot(a, chosen, pref, linked, true))
        }
    }

    @Test fun lateFailuresAndReconnectsMatchOnBothBackends() {
        if (!NativeNavigation.enabled) return
        val reference = RemotePlayback(false)
        val random = java.util.Random(8)
        var time = 0L
        repeat(10_000) {
            val ticket = player.beginRead()
            assertEquals(ticket, reference.beginRead())
            val delayed = ticket - random.nextInt(3)
            time += random.nextInt(16_000)
            val record = listOf(spotify, external, idle, paused)[random.nextInt(4)]
            val op = random.nextInt(6)
            fun run(state: RemotePlayback): Boolean = when (op) {
                0,1 -> state.status(delayed, record, time)
                2 -> state.push(record.sourceType == "spotify", record, "spotify", time)
                else -> state.failed(delayed, time)
            }
            assertEquals(run(reference), run(player))
            assertEquals(reference.current, player.current)
        }
    }
}
