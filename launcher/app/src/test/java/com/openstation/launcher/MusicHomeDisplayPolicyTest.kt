package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class MusicHomeDisplayPolicyTest {

    private fun track(id: String, title: String, artist: String = "Artist") = YmTrack(
        id = id,
        realId = id,
        title = title,
        artists = artist,
        album = "Album",
        albumId = "",
        coverUri = "https://i.scdn.co/image/test",
        durationMs = 180_000L
    )

    @Test
    fun stoppedTrackIsNotAPauseAndDoesNotKeepScreensaverActive() {
        val song = track("1", "Трек")
        for (provider in listOf("my_wave", "radio", "spotify", "external", "plugin:music_assistant")) {
            val stopped = YmPlayerSnapshot(sourceType = provider, currentTrack = song, durationMs = song.durationMs)
            assertEquals("ОСТАНОВЛЕНО", MusicHomeDisplayPolicy.playbackLabel(stopped))
            assertNull(MusicHomeDisplayPolicy.screensaverTrack(stopped))
            assertEquals("yandex", MusicHomeDisplayPolicy.resolveTransportService(stopped, "yandex"))

            val paused = stopped.copy(paused = true)
            assertEquals("НА ПАУЗЕ", MusicHomeDisplayPolicy.playbackLabel(paused))
            assertEquals(song, MusicHomeDisplayPolicy.screensaverTrack(paused))
            assertEquals(provider, MusicHomeDisplayPolicy.resolveTransportService(paused, "yandex"))
            val playing = stopped.copy(playing = true)
            assertEquals("СЕЙЧАС ИГРАЕТ", MusicHomeDisplayPolicy.playbackLabel(playing))
            assertEquals(song, MusicHomeDisplayPolicy.screensaverTrack(playing))
        }
    }

    @Test
    fun errorsAndBufferingDoNotLookLikeAStoppedTrack() {
        val failed = YmPlayerSnapshot(currentTrack = track("2", "Песня"), lastError = "timeout")
        assertEquals("ОШИБКА ВОСПРОИЗВЕДЕНИЯ", MusicHomeDisplayPolicy.playbackLabel(failed))
        assertNull(MusicHomeDisplayPolicy.screensaverTrack(failed))
        val loading = failed.copy(buffering = true, playing = true)
        assertEquals("ЗАГРУЗКА", MusicHomeDisplayPolicy.playbackLabel(loading))
        assertEquals(loading.currentTrack, MusicHomeDisplayPolicy.screensaverTrack(loading))
        assertNull(MusicHomeDisplayPolicy.screensaverTrack(loading.copy(currentTrack = null)))
    }

    @Test
    fun spotifyPlayingOverridesPausedYandexOrSoundCloud() {
        val localPausedYm = YmPlayerSnapshot(
            playing = false,
            paused = true,
            sourceType = "yandex",
            sourceLabel = "Яндекс Музыка",
            currentTrack = track("ym1", "Old YM Track"),
            account = YmAccount(loggedIn = true, login = "oleg", hasPlus = true)
        )
        val daemonSpotify = YmPlayerSnapshot(
            playing = true,
            paused = false,
            sourceType = "spotify",
            sourceLabel = "Spotify",
            currentTrack = track("sp1", "Master of Puppets", "Metallica"),
            spotifyLinked = true
        )
        val res = MusicHomeDisplayPolicy.resolveSnapshot(localPausedYm, daemonSpotify, "yandex", true)
        assertEquals("spotify", res.sourceType)
        assertTrue(res.playing)
        assertEquals("Master of Puppets", res.currentTrack?.title)
        assertEquals("oleg", res.account.login)
        assertEquals("spotify", MusicHomeDisplayPolicy.resolveTransportService(res, "yandex"))
    }

    @Test
    fun externalThirdPartyPlayerOverridesPausedLocalAndRoutesTransportToExternal() {
        val localPausedSc = YmPlayerSnapshot(
            playing = false,
            paused = true,
            sourceType = "soundcloud",
            sourceLabel = "SoundCloud",
            currentTrack = track("sc1", "Old SC Track")
        )
        val daemonExternal = YmPlayerSnapshot(
            playing = true,
            paused = false,
            sourceType = "external",
            sourceLabel = "SmartTube",
            externalPackage = "org.smarttube.stable",
            currentTrack = track("ext:org.smarttube.stable:Lofi", "Lofi Beats", "Lofi Girl")
        )
        val res = MusicHomeDisplayPolicy.resolveSnapshot(localPausedSc, daemonExternal, "yandex", false)
        assertEquals("external", res.sourceType)
        assertEquals("SmartTube", res.sourceLabel)
        assertEquals("org.smarttube.stable", res.externalPackage)
        assertTrue(res.playing)
        assertEquals("Lofi Beats", res.currentTrack?.title)
        assertEquals("external", MusicHomeDisplayPolicy.resolveTransportService(res, "yandex"))
    }

    @Test
    fun localPlayingOverridesPausedSpotify() {
        val localSc = YmPlayerSnapshot(
            playing = true,
            paused = false,
            sourceType = "soundcloud",
            sourceLabel = "SoundCloud",
            currentTrack = track("sc1", "SC Track")
        )
        val daemonPausedSp = YmPlayerSnapshot(
            playing = false,
            paused = true,
            sourceType = "spotify",
            sourceLabel = "Spotify",
            currentTrack = track("sp1", "Old Spotify")
        )
        val res = MusicHomeDisplayPolicy.resolveSnapshot(localSc, daemonPausedSp, "spotify", true)
        assertEquals("soundcloud", res.sourceType)
        assertTrue(res.playing)
        assertEquals("SC Track", res.currentTrack?.title)
        assertEquals("soundcloud", MusicHomeDisplayPolicy.resolveTransportService(res, "spotify"))
    }

    @Test
    fun switchingPreferredProviderInWebUiSwitchesIdleTvMusicScreen() {
        val localPausedYm = YmPlayerSnapshot(
            playing = false,
            paused = true,
            sourceType = "yandex",
            sourceLabel = "Яндекс Музыка",
            currentTrack = track("ym1", "Stale Yandex Track")
        )
        val resSp = MusicHomeDisplayPolicy.resolveSnapshot(localPausedYm, null, "spotify", true)
        assertEquals("spotify", resSp.sourceType)
        assertEquals("Spotify", resSp.sourceLabel)
        assertNull(resSp.currentTrack)
        assertFalse(resSp.playing)
        assertTrue(resSp.spotifyLinked)
        assertEquals("spotify", MusicHomeDisplayPolicy.resolveTransportService(resSp, "spotify"))

        val resSc = MusicHomeDisplayPolicy.resolveSnapshot(localPausedYm, null, "soundcloud", false)
        assertEquals("soundcloud", resSc.sourceType)
        assertEquals("SoundCloud", resSc.sourceLabel)
        assertNull(resSc.currentTrack)
        assertEquals("soundcloud", MusicHomeDisplayPolicy.resolveTransportService(resSc, "soundcloud"))

        val resRadio = MusicHomeDisplayPolicy.resolveSnapshot(localPausedYm, null, "radio", false)
        assertEquals("radio", resRadio.sourceType)
        assertEquals("Интернет-радио", resRadio.sourceLabel)
        assertNull(resRadio.currentTrack)
        assertEquals("radio", MusicHomeDisplayPolicy.resolveTransportService(resRadio, "radio"))
    }

    @Test
    fun flatDaemonFieldsBuildTrackMetadataCleanly() {
        val tr = YmPlayerSnapshot.buildFlatTrack(
            trackId = "ext:com.android.bluetooth:track1",
            title = "Лесник",
            artist = "Король и Шут",
            album = "Будь как дома, Путник",
            coverUrl = "https://i.scdn.co/image/abc",
            durationMs = 192000L,
            liked = true,
            permalinkUrl = "https://open.spotify.com/track/abc"
        )
        assertNotNull(tr)
        assertEquals("ext:com.android.bluetooth:track1", tr?.id)
        assertEquals("Лесник", tr?.title)
        assertEquals("Король и Шут", tr?.artists)
        assertEquals("Будь как дома, Путник", tr?.album)
        assertEquals("https://i.scdn.co/image/abc", tr?.coverUrl(400))
        assertTrue(tr?.liked == true)
        assertEquals(192000L, tr?.durationMs)
        assertNull(YmPlayerSnapshot.buildFlatTrack("", "", "Artist", "", "", 0L, false))
    }

    @Test
    fun separateSpotifyAndExternalSlotsPreventCrossClobbering() {
        val pausedSpotify = YmPlayerSnapshot(
            playing = false,
            paused = true,
            sourceType = "spotify",
            sourceLabel = "Spotify",
            currentTrack = track("sp1", "Spotify Song"),
            spotifyLinked = true
        )
        val playingExternal = YmPlayerSnapshot(
            playing = true,
            paused = false,
            sourceType = "external",
            sourceLabel = "SmartTube",
            externalPackage = "org.smarttube.stable",
            currentTrack = track("ext1", "Video Song")
        )
        val pickedPlaying = MusicHomeDisplayPolicy.selectDaemonSnapshot(
            spotifySnap = pausedSpotify,
            externalSnap = playingExternal,
            preferredProvider = "spotify",
            spotifyUpdatedMs = 100L,
            externalUpdatedMs = 200L
        )
        assertEquals("external", pickedPlaying?.sourceType)

        // When external stops (slot cleared to null), paused Spotify slot survives intact.
        val afterExternalStop = MusicHomeDisplayPolicy.selectDaemonSnapshot(
            spotifySnap = pausedSpotify,
            externalSnap = null,
            preferredProvider = "spotify",
            spotifyUpdatedMs = 100L,
            externalUpdatedMs = 0L
        )
        assertEquals("spotify", afterExternalStop?.sourceType)
        assertEquals("Spotify Song", afterExternalStop?.currentTrack?.title)
    }

    @Test
    fun pausedPluginRemoteSourceIsPreservedOverIdleLocal() {
        val localIdle = YmPlayerSnapshot(playing = false, paused = false, sourceType = "")
        val pluginPaused = YmPlayerSnapshot(
            playing = false,
            paused = true,
            sourceType = "plugin:music_assistant",
            sourceLabel = "Music Assistant",
            currentTrack = track("ma1", "Plugin Track", "Artist")
        )
        val res = MusicHomeDisplayPolicy.resolveSnapshot(localIdle, pluginPaused, "yandex", false)
        assertEquals("plugin:music_assistant", res.sourceType)
        assertTrue(res.paused)
        assertEquals("Plugin Track", res.currentTrack?.title)
    }
}
