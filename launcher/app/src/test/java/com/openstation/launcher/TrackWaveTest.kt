package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class TrackWaveTest {
    private val song = YmTrack("123", "123", "18 мне уже", "Руки Вверх!", "Альбом", "7", "", 200000)

    @Test fun exactArtistAndTitleWinOverRemixAndCover() {
        val results = listOf(song.copy(title="18 мне уже (Remix)"), song.copy(artists="Кавер"), song)
        assertEquals(song, TrackWave.bestSong("Руки вверх — 18 мне уже", results))
        assertEquals(song, TrackWave.bestSong("18 мне уже Руки вверх", results))
        assertEquals(results.first(), TrackWave.bestSong("Руки вверх 18 мне уже Remix", results))
    }

    @Test fun preserveCollectionAndSpokenRequests() {
        for (q in listOf("Руки вверх", "альбом 18 мне уже", "плейлист 18 мне уже", "подкаст 18 мне уже")) {
            assertNull(q, TrackWave.bestSong(q, listOf(song)))
        }
    }

    @Test fun skipUnavailableTracks() {
        assertNull(TrackWave.bestSong("18 мне уже", listOf(song.copy(available=false))))
    }

    @Test fun seedIsTrackIdWithoutAlbumAndLabelKeepsOriginalTitle() {
        val origin = TrackWave.from(song)!!
        assertEquals("track:123", origin.seed)
        assertTrue(origin.matches(song.copy(id="456")))
        assertFalse(origin.matches(song.copy(id="456", realId="456")))
        assertEquals("Моя волна по треку «18 мне уже» · Руки Вверх!", origin.label)
        assertNull(TrackWave.from(song.copy(id="local", realId="")))
    }
}
