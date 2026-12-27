package com.openstation.launcher

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class SearchTrackWaveTest {
    private val song = YmTrack("7", "17", "Лето", "Группа", "Сторона А", "2", "", 1000)
    private val similar = song.copy(id = "9", realId = "9", title = "Зима")
    private fun batch(vararg tracks: YmTrack) = YmRotorBatch("s", "b", tracks.toList())

    @Test fun onlyStandaloneExplicitSearchSongsQualify() {
        fun enabled(flag: Boolean = true, kind: String = "track", id: String = "7",
                    ids: List<String> = emptyList(), tracks: List<YmTrack> = listOf(song)) =
            SearchTrackWave.eligible(flag, kind, id, ids, tracks)
        assertTrue(enabled())
        assertTrue(enabled(id = "17:2"))
        assertFalse(enabled(flag = false))
        for (kind in listOf("album", "artist", "playlist", "podcast", "podcast_episode", "audiobook")) {
            assertFalse(kind, enabled(kind = kind))
        }
        assertFalse(enabled(id = "9"))
        assertFalse(enabled(ids = listOf("7")))
        assertFalse(enabled(tracks = listOf(song, similar)))
        assertFalse(enabled(tracks = listOf(song.copy(title = "Подкаст о природе"))))
        assertFalse(enabled(tracks = listOf(song.copy(localPath = "local.mp3"))))
    }

    @Test fun spokenSearchRowsAndFetchedMetadataAreProtected() {
        assertTrue(SearchTrackWave.isSpoken(JSONObject().put("type", "podcast-episode")))
        val item = JSONObject("""{"id":"7","title":"Звезда","albums":[{"metaType":"audiobook"}]}""")
        val track = requireNotNull(YmTrack.fromApiJson(item))
        assertFalse(SearchTrackWave.eligible(true, "track", "7", emptyList(), listOf(track)))
    }

    @Test fun theSeedAndItsAliasesAreNeverTheFirstRecommendation() {
        val (keys, result) = SearchTrackWave.start(song) {
            assertEquals(listOf("track:7"), it)
            batch(song, song.copy(id = "8"), similar)
        }
        assertEquals(listOf("track:7"), keys)
        assertEquals(listOf(similar), result.tracks)
    }

    @Test fun unavailableOrEmptyTrackRadioFallsBackOnce() {
        for (reason in listOf("unavailable", "empty", "repeated")) {
            var calls = 0
            val (keys, result) = SearchTrackWave.start(song) {
                if (++calls == 1) when (reason) {
                    "unavailable" -> throw SearchTrackWave.UnavailableSeed(404)
                    "empty" -> batch()
                    else -> batch(song)
                } else batch(song, similar)
            }
            assertEquals(2, calls)
            assertEquals(listOf("user:onyourwave"), keys)
            assertEquals(listOf(similar), result.tracks)
        }
    }

    @Test fun noRetryOnAuthOrAccountRestrictions() {
        var calls = 0
        val error = runCatching {
            SearchTrackWave.start(song) {
                calls++
                throw YandexMusicApi.AuthException(401, "login")
            }
        }.exceptionOrNull()
        assertTrue(error is YandexMusicApi.AuthException)
        assertEquals(1, calls)
        val restricted = SearchTrackWave.start(song) { calls++; batch().copy(promoBan = true) }
        assertTrue(restricted.second.promoBan)
        assertEquals(2, calls)
    }
}
