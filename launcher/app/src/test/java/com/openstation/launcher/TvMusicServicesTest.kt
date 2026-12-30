package com.openstation.launcher

import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class TvMusicServicesTest {
    @Test fun yandexQueueReusesTheOwnerReading() {
        for (type in listOf("my_wave", "search", "playlist", "local", "idle")) {
            val local = YmPlayerSnapshot(sourceType = type)
            assertSame(local, TvMusicServices.displayed("yandex", local, null, null) {
                error("second read for $type")
            })
        }
    }

    @Test fun requestedSourceIsIsolatedFromActiveOwner() {
        val radio = YmPlayerSnapshot(sourceType = "radio", playing = true)
        val spotify = YmPlayerSnapshot(sourceType = "spotify", playing = true)
        val yandex = YmPlayerSnapshot(sourceType = "search", paused = true)
        assertSame(yandex, TvMusicServices.displayed("yandex", radio, spotify, null) { yandex })
        assertSame(radio, TvMusicServices.displayed("radio", radio, spotify, null) { error("unused") })
        assertSame(spotify, TvMusicServices.displayed("spotify", radio, spotify, null) { error("unused") })
        val other = TvMusicServices.displayed("plugin:room", radio, spotify, spotify) { error("unused") }
        assertFalse(other.playing)
        assertEquals("plugin:room", other.sourceType)
    }

    private fun registry(status: JSONObject, vararg actions: String): JSONObject {
        val service = JSONObject().put("id", "plugin:music-assistant").put("name", "Music Assistant")
            .put("actions", JSONArray(actions.toList())).put("status", status)
        val local = JSONObject().put("id", "radio").put("name", "Радио")
        return JSONObject().put("ok", true).put("provider", "yandex")
            .put("services", JSONArray().put(local).put(service))
    }

    @Test fun pluginDisplaysOnlyItsOwnReportedTrackAndActions() {
        val status = JSONObject().put("ok", true).put("available", true).put("state", "playing")
            .put("itemId", "q7").put("title", "Утро").put("artist", "Эфир")
            .put("positionMs", 1900).put("durationMs", 61000)
        val reply = registry(status, "play", "pause", "play_query", "next", "seek")
        val player = TvMusicServices.plugin(reply, "plugin:music-assistant")!!
        assertEquals("Music Assistant", player.name)
        assertEquals("plugin:music-assistant", player.state.sourceType)
        assertTrue(player.state.playing)
        assertEquals("q7", player.state.currentTrack?.id)
        assertEquals("Утро", player.state.currentTrack?.title)
        assertEquals("Эфир", player.state.currentTrack?.artists)
        assertEquals(1900L, player.state.positionMs)
        assertEquals(61000L, player.state.durationMs)
        assertEquals("play_pause", player.resolve("play_pause"))
        for (command in listOf("play_query", "next", "seek")) assertEquals(command, player.resolve(command))
        for (command in listOf("play_liked", "play_my_wave", "prev", "stop", "shuffle"))
            assertNull(player.resolve(command))
        assertNull(TvMusicServices.plugin(reply, "plugin:other"))
        assertNull(TvMusicServices.plugin(reply, "radio"))
    }

    @Test fun pluginTransportDistinguishesDefaultStartFromResume() {
        val status = JSONObject().put("ok", true).put("state", "idle").put("title", "Старая очередь")
        fun player(vararg actions: String) = TvMusicServices.plugin(registry(status, *actions), "plugin:music-assistant")!!
        val idle = player("play", "play_my_wave", "next", "pause")
        assertNull(idle.state.currentTrack)
        assertEquals("play_my_wave", idle.resolve("play_pause"))
        assertNull(idle.resolve("next"))
        assertNull(idle.resolve("pause"))
        assertEquals("play", player("play").resolve("play_pause"))
        assertEquals("play_pause", player("play_pause").resolve("play_pause"))
        status.put("state", "paused")
        assertEquals("play", player("play", "play_my_wave").resolve("play_pause"))
        assertNull(player("play_my_wave").resolve("play_pause"))
        status.put("state", "playing")
        assertEquals("pause", player("pause").resolve("play_pause"))
        assertNull(player("play").resolve("play_pause"))
    }

    @Test fun unavailableOrUnknownPluginStatusNeverEnablesCommands() {
        for (status in listOf(
            JSONObject(),
            JSONObject().put("ok", false).put("state", "playing"),
            JSONObject().put("ok", true).put("state", "unknown"),
            JSONObject().put("ok", true).put("state", "idle").put("available", false)
        )) {
            val player = TvMusicServices.plugin(registry(status, "play", "play_liked"), "plugin:music-assistant")!!
            assertTrue(player.state.lastError.isNotBlank())
            assertFalse(player.active)
            assertTrue(player.actions.isEmpty())
            assertNull(player.resolve("play_pause"))
        }
    }

    @Test fun explicitRequestDoesNotRepinOrFollowOtherPlayback() {
        assertEquals("radio", TvMusicServices.target("radio", "spotify", "yandex"))
        assertEquals("yandex", TvMusicServices.target("ym", "soundcloud", "spotify"))
        assertEquals("navidrome", TvMusicServices.target("navidrome", null, "yandex"))
        val action = TvMusicServices.command("radio", "play_query", "  Вести ФМ  ")
        assertEquals("radio", action.getString("service"))
        assertEquals("Вести ФМ", action.getString("query"))
        assertTrue(action.getBoolean("fromUi"))
        assertFalse(action.has("provider"))
        assertFalse(action.has("locked"))
    }

    @Test fun currentPlaybackHasPriorityOverIdleAndPausedQueues() {
        val ym = YmPlayerSnapshot(sourceType = "search_single", playing = true)
        val sp = YmPlayerSnapshot(sourceType = "spotify", playing = true)
        assertEquals("yandex", TvMusicServices.playing(ym, sp))
        val paused = ym.copy(playing = false, paused = true)
        assertEquals("spotify", TvMusicServices.playing(paused, sp))
        assertNull(TvMusicServices.playing(paused, null))
        assertEquals("tidal", TvMusicServices.target(null, null, "tidal"))
        assertEquals("plugin:player", TvMusicServices.target(null, "plugin:player", "spotify"))
        assertEquals("qobuz", TvMusicServices.target(null, "external", "qobuz"))
    }

    @Test fun pinRequiresMatchingProviderAndExplicitLock() {
        for (service in TvMusicServices.stock + "plugin:player") {
            val payload = TvMusicServices.selection(service)
            assertFalse(TvMusicServices.acceptsChoice(payload, service))
            payload.put("ok", true)
            assertTrue(TvMusicServices.acceptsChoice(payload, service))
            assertFalse(TvMusicServices.acceptsChoice(payload, "unknown"))
            payload.put("locked", false)
            assertFalse(TvMusicServices.acceptsChoice(payload, service))
            payload.put("locked", true).put("error", "save failed")
            assertFalse(TvMusicServices.acceptsChoice(payload, service))
        }
    }

    @Test fun idlePauseAndStopNeverStartAQueue() {
        for (action in listOf("pause", "stop", "like", "next", "prev")) {
            assertEquals(action, TvMusicServices.transport(action, false))
        }
        assertEquals("play_my_wave", TvMusicServices.transport("play_pause", false))
        assertEquals("play_pause", TvMusicServices.transport("play_pause", true))
    }

    @Test fun catalogUsesExactIdsAndOnlyPlayableTracks() {
        val items = (0..89).map { JSONObject().put("id", "track-$it").put("kind", "track").put("playable", it != 52) }
        for (service in listOf("qobuz", "tidal", "soundcloud")) {
            val packet = TvMusicServices.playItem(service, items, 51)
            assertEquals("track-51", packet.getJSONObject("track").getString("id"))
            val queue = packet.getJSONArray("queue")
            assertEquals(30, queue.length())
            assertEquals("track-51", queue.getJSONObject(0).getString("id"))
            assertEquals("track-53", queue.getJSONObject(1).getString("id"))
        }
        val spotify = TvMusicServices.playItem("spotify", items, 51)
        assertEquals("track-51", spotify.getString("id"))
        assertEquals("track-53", spotify.getJSONArray("nextTracks").getString(0))
        assertTrue(runCatching { TvMusicServices.playItem("soundcloud", items, 52) }.isFailure)
        assertTrue(runCatching { TvMusicServices.playItem("plugin:custom", items, 1) }.isFailure)
    }
}
