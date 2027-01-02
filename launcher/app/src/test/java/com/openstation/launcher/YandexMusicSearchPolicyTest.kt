package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class YandexMusicSearchPolicyTest {
    private fun tr(id: String, title: String, artists: String, album: String = "") = YmTrack(
        id = id,
        realId = id,
        title = title,
        artists = artists,
        album = album,
        albumId = "a$id",
        coverUri = "",
        durationMs = 200_000L
    )

    @Test
    fun incompleteQueryUsesBothCatalogFields() {
        val p = YandexMusicSearchPolicy
        assertEquals("Big Baby Tape Windows", p.buildStructuredQuery("Windows", "Windows", "Big Baby Tape"))
        assertEquals("Big Baby Tape Windows", p.buildStructuredQuery("Big Baby Tape", "Windows", "Big Baby Tape"))
        assertEquals("Windows Big Baby Tape", p.buildStructuredQuery("Windows Big Baby Tape", "Windows", "Big Baby Tape"))
        assertEquals("Кино", p.buildStructuredQuery("Кино", "", "Кино"))
    }

    @Test
    fun voiceMatchUsesCatalogCreditsWhenModelReversesTheFields() {
        org.junit.Assume.assumeTrue(NativeNavigation.enabled)
        val p = YandexMusicSearchPolicy
        val rows = listOf(
            tr("1", "Windows", "Другой артист"),
            tr("2", "Сингл", "Big Baby Tape"),
            tr("3", "Windows (Remix)", "Big Baby Tape"),
            tr("4", "Windows", "Big Baby Tape, kizaru")
        )
        for ((title, artist) in listOf("Windows" to "Big Baby Tape", "Big Baby Tape" to "Windows", "" to "")) {
            val ranked = p.chooseRecording("биг бейби тейп виндовс", title, artist, rows)
            assertEquals("4", ranked.first().id)
            assertEquals(4, ranked.map { it.id }.distinct().size)
        }
        assertTrue(p.chooseRecording("Windows", "Windows", "Big Baby Tape", rows.take(1)).isEmpty())
        assertEquals("3", p.chooseRecording("Windows remix", "Windows remix", "Big Baby Tape", rows).first().id)
    }

    @Test
    fun likedQueryDetectionHandlesRussianVariants() {
        assertTrue(YandexMusicSearchPolicy.isLikedTracksQuery("избранное"))
        assertTrue(YandexMusicSearchPolicy.isLikedTracksQuery("включи плейлист избранное"))
        assertTrue(YandexMusicSearchPolicy.isLikedTracksQuery("поставь мои лайки"))
        assertTrue(YandexMusicSearchPolicy.isLikedTracksQuery("любимые треки"))
        assertFalse(YandexMusicSearchPolicy.isLikedTracksQuery("Любэ Конь"))
        assertFalse(YandexMusicSearchPolicy.isLikedTracksQuery("включи плейлист избранное", hintTitle = "Конь"))
    }

    @Test
    fun kidsMusicUsesOneCollectionUnlessASpecificRecordingWasRequested() {
        val policy = YandexMusicSearchPolicy
        for (request in listOf(
            "Алиса, включи детскую музыку!", "детская музыка", "песни для детей",
            "Поставь мне подборку детских песен", "музыку для детей"
        )) assertTrue(request, policy.wantsKidsPlaylist(request))
        for (request in listOf(
            "песню Детская музыка", "альбом Детская музыка", "мой плейлист Детская музыка",
            "детская музыка Моцарта", "детские песни на английском"
        )) assertFalse(request, policy.wantsKidsPlaylist(request))
        assertFalse(policy.wantsKidsPlaylist("Детская музыка", hintTitle = "Детская музыка"))
        assertFalse(policy.wantsKidsPlaylist("Детская музыка", hintArtist = "Исполнитель"))
        assertEquals(0, policy.kidsPlaylistScore("Недетская музыка", true))
        assertTrue(policy.kidsPlaylistScore("Детские песни из мультфильмов", true) >
            policy.kidsPlaylistScore("Детская музыка", false))
    }

    @Test
    fun ranksOriginalLubeHorseAboveCompilationAndCovers() {
        val sectorWrong = RankedTrackCandidate(
            track = tr("1", "Людмила", "Юрий Хой", "Сборник Русский Рок"),
            isBestTrack = false,
            isUgc = false,
            likesCount = 15000,
            originalIndex = 0
        )
        val ugcCover = RankedTrackCandidate(
            track = tr("2", "Конь (Cover)", "Неизвестный бард"),
            isBestTrack = true,
            isUgc = true,
            likesCount = 120,
            originalIndex = 1
        )
        val officialOriginal = RankedTrackCandidate(
            track = tr("3", "Конь", "Любэ", "Зона Любэ"),
            isBestTrack = false,
            isUgc = false,
            likesCount = 250000,
            originalIndex = 2
        )

        val ranked = YandexMusicSearchPolicy.rankCandidates(
            listOf(sectorWrong, ugcCover, officialOriginal),
            rawQuery = "группа Любэ, Конь",
            hintTitle = "Конь",
            hintArtist = "Любэ"
        )
        assertEquals("3", ranked.first().id)
        assertEquals("1", ranked.last().id)
    }

    @Test
    fun penalizesRemixAndKaraokeUnlessRequested() {
        val remix = RankedTrackCandidate(
            track = tr("10", "Звезда по имени Солнце (Phonk Remix)", "DJ Test"),
            isUgc = false,
            likesCount = 80000,
            originalIndex = 0
        )
        val orig = RankedTrackCandidate(
            track = tr("11", "Звезда по имени Солнце", "КИНО"),
            isUgc = false,
            likesCount = 90000,
            originalIndex = 1
        )

        val defaultRanked = YandexMusicSearchPolicy.rankCandidates(
            listOf(remix, orig),
            rawQuery = "Кино Звезда по имени Солнце"
        )
        assertEquals("11", defaultRanked.first().id)

        val remixRequested = YandexMusicSearchPolicy.rankCandidates(
            listOf(remix, orig),
            rawQuery = "Звезда по имени Солнце phonk remix"
        )
        assertEquals("10", remixRequested.first().id)
    }

    @Test
    fun fairyTalesLikeMashkinyStrashilkiBeatRandomRapTracks() {
        assertTrue(YandexMusicSearchPolicy.wantsSpokenContent("Машкины страшилки"))
        assertTrue(YandexMusicSearchPolicy.wantsSpokenContent("включи сказку Колобок"))
        assertFalse(YandexMusicSearchPolicy.wantsPodcastNewestFirst("Машкины страшилки"))
        assertTrue(YandexMusicSearchPolicy.wantsPodcastNewestFirst("включи последний выпуск подкаста Куджи"))

        assertTrue(
            YandexMusicSearchPolicy.shouldPreferCollection(
                query = "Машкины страшилки",
                collectionTitle = "Машкины страшилки",
                collectionType = "podcast",
                collectionMetaType = "podcast",
                collectionGenre = "fairytales",
                isBest = false,
                topTrackTitle = "Машкины страшилки",
                topTrackContentType = "music",
                topTrackGenre = "rusrap",
                explicitTrackHint = false
            )
        )

        val rapTrack = RankedTrackCandidate(
            track = tr("100", "Машкины страшилки", "MC Random", "Уличный альбом"),
            isBestTrack = false,
            isUgc = false,
            likesCount = 15000,
            originalIndex = 0,
            contentType = "music",
            genre = "rusrap"
        )
        val realFairyTale = RankedTrackCandidate(
            track = tr("101", "Машкины страшилки. Выпуск 1", "Маша и Медведь", "Машкины страшилки"),
            isBestTrack = false,
            isUgc = false,
            likesCount = 1200,
            originalIndex = 1,
            contentType = "podcast-episode",
            genre = "fairytales"
        )
        val ranked = YandexMusicSearchPolicy.rankCandidates(
            listOf(rapTrack, realFairyTale),
            rawQuery = "Машкины страшилки"
        )
        assertEquals("101", ranked.first().id)
    }
}
