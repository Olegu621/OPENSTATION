package com.openstation.launcher

import kotlin.math.ln

internal data class RankedTrackCandidate(
    val track: YmTrack,
    val isBestTrack: Boolean = false,
    val isUgc: Boolean = false,
    val likesCount: Int = 0,
    val originalIndex: Int = 0,
    val contentType: String = "",
    val genre: String = ""
)

internal object YandexMusicSearchPolicy {
    private val FILLER_WORDS = setOf(
        "включи", "поставь", "запусти", "найди", "сыграй", "играй", "слушать",
        "трек", "песню", "песня", "песни", "композицию", "композиция", "музыку", "музыка",
        "альбом", "album", "плейлист", "playlist", "подборку", "подборка",
        "группу", "группы", "исполнителя", "пожалуйста", "алиса"
    )

    private val LIKED_PHRASES = setOf(
        "избранное", "избранные", "избранный", "избранном",
        "мои лайки", "лайки", "лайкнутые", "понравившиеся",
        "понравившиеся треки", "понравившиеся песни",
        "любимые", "любимые треки", "любимые песни", "любимая музыка",
        "мне нравится", "моя коллекция", "мои любимые"
    )

    private val COVER_MARKERS = listOf(
        "cover", "кавер", "tribute", "трибьют", "8-bit", "8 bit", "8bit",
        "lullaby", "колыбельная", "piano version", "на пианино", "acoustic version",
        "parody", "пародия", "ai cover", "remake", "ремейк", "в стиле", "кавер версия"
    )

    private val KARAOKE_MARKERS = listOf(
        "karaoke", "караоке", "instrumental", "инструментал", "минус", "minus", "backing track"
    )

    private val REMIX_MARKERS = listOf(
        "remix", "ремикс", "nightcore", "sped up", "speed up", "slowed", "reverb",
        "bass boosted", "bassboost", "mashup", "мэшап", "hardstyle", "phonk edit",
        "vip mix", "club mix", "radio edit", "extended mix"
    )

    private val LIVE_MARKERS = listOf(
        "live", "концерт", "акустика на", "unplugged"
    )

    private val SPOKEN_QUERY_PREFIXES = listOf(
        "сказк", "сказоч", "аудиосказ", "аудиокниг", "страшилк", "подкаст", "podcast",
        "басн", "радиоспектакл", "спектакл", "былин", "колыбельн"
    )

    private val SPOKEN_QUERY_EXACT = setOf(
        "книга", "книгу", "книги", "выпуск", "выпуска", "выпуски", "эпизод", "эпизоды",
        "рассказ", "рассказы", "истории", "история", "сказки", "сказка", "сказку", "сказок"
    )

    private val SPOKEN_META_TOKENS = setOf(
        "podcast", "podcast-episode", "podcast_episode", "audiobook", "audiobooks",
        "fairy-tale", "fairy_tale", "fairytale", "fairytales", "forchildren",
        "children", "kids", "spoken", "literature", "story", "stories", "book", "books"
    )

    private val RAP_GENRE_TOKENS = setOf(
        "rap", "rusrap", "foreignrap", "hiphop", "hip-hop", "trap", "phonk", "drill"
    )

    fun wantsSpokenContent(rawQuery: String): Boolean {
        val tokens = tokenize(rawQuery)
        return tokens.any { tok ->
            tok in SPOKEN_QUERY_EXACT || SPOKEN_QUERY_PREFIXES.any { tok.startsWith(it) }
        }
    }

    fun wantsPodcastNewestFirst(rawQuery: String): Boolean {
        val tokens = tokenize(rawQuery)
        val hasPodcastWord = tokens.any {
            it.startsWith("подкаст") || it.startsWith("podcast") ||
                it == "выпуск" || it == "выпуска" || it == "эпизод"
        }
        val hasStoryWord = tokens.any {
            it.startsWith("сказк") || it.startsWith("аудиосказ") ||
                it.startsWith("аудиокниг") || it.startsWith("страшилк") ||
                it.startsWith("басн") || it == "книга" || it == "книгу"
        }
        return hasPodcastWord && !hasStoryWord
    }

    fun isSpokenMeta(type: String = "", metaType: String = "", genre: String = ""): Boolean {
        for (raw in listOf(type, metaType, genre)) {
            val low = raw.trim().lowercase()
            if (low.isEmpty()) continue
            if (low in SPOKEN_META_TOKENS) return true
            if (low.contains("podcast") || low.contains("audiobook") ||
                low.contains("fairy") || low.contains("child") || low.contains("сказ")) {
                return true
            }
        }
        return false
    }

    fun isRapOrHipHopGenre(genre: String): Boolean {
        val low = genre.trim().lowercase()
        if (low.isEmpty()) return false
        return low in RAP_GENRE_TOKENS || low.contains("rap") || low.contains("hiphop") || low.contains("hip-hop")
    }

    fun titleMatchRatio(query: String, candidateTitle: String): Double {
        val qTokens = cleanQueryTokens(query).distinct()
        if (qTokens.isEmpty()) return 0.0
        val titleWords = tokenize(candidateTitle)
        if (titleWords.isEmpty()) return 0.0
        val normQ = qTokens.joinToString(" ")
        val normTitle = titleWords.joinToString(" ")
        if (normQ == normTitle) return 1.0
        val matched = qTokens.count { tokenMatchesWordList(it, titleWords) }
        return matched.toDouble() / qTokens.size.toDouble()
    }

    /**
     * Decides whether a matching collection (podcast, audiobook, fairy-tale album, or best album)
     * should be expanded and played ahead of loose track search results.
     * Prevents fairy tales like "Машкины страшилки" from playing an unrelated rap track.
     */
    fun shouldPreferCollection(
        query: String,
        collectionTitle: String,
        collectionType: String = "",
        collectionMetaType: String = "",
        collectionGenre: String = "",
        isBest: Boolean = false,
        topTrackTitle: String = "",
        topTrackContentType: String = "",
        topTrackGenre: String = "",
        explicitTrackHint: Boolean = false
    ): Boolean {
        if (explicitTrackHint || collectionTitle.isBlank()) return false
        val colMatch = titleMatchRatio(query, collectionTitle)
        if (colMatch < 0.6) return false
        val colIsSpoken = isSpokenMeta(collectionType, collectionMetaType, collectionGenre) ||
            wantsSpokenContent(collectionTitle)
        val queryWantsSpoken = wantsSpokenContent(query)
        val trackIsSpoken = isSpokenMeta(topTrackContentType, "", topTrackGenre)
        if (colIsSpoken && (!trackIsSpoken || queryWantsSpoken || isBest || colMatch >= 0.99)) {
            return true
        }
        if (queryWantsSpoken && isBest && !trackIsSpoken) return true
        val trackMatch = if (topTrackTitle.isNotBlank()) titleMatchRatio(query, topTrackTitle) else 0.0
        if (isBest && colMatch >= 0.99 && trackMatch < 0.8) return true
        return false
    }

    fun normalize(raw: String): String =
        raw.lowercase()
            .replace('ё', 'е')
            .replace(Regex("""[«»"'`.,!?()\[\]{}:;/\\—–\-_+]+"""), " ")
            .replace(Regex("""\s+"""), " ")
            .trim()

    fun tokenize(raw: String): List<String> =
        normalize(raw).split(' ').filter { it.isNotBlank() }

    fun cleanQueryTokens(rawQuery: String): List<String> =
        tokenize(rawQuery).filter { it !in FILLER_WORDS }

    fun isLikedTracksQuery(rawQuery: String, hintTitle: String = "", hintArtist: String = ""): Boolean {
        if (hintTitle.isNotBlank() || hintArtist.isNotBlank()) return false
        val norm = normalize(rawQuery)
        if (norm.isEmpty()) return false
        if (norm in LIKED_PHRASES) return true
        val stripped = cleanQueryTokens(rawQuery).joinToString(" ")
        return stripped.isNotEmpty() && stripped in LIKED_PHRASES
    }

    // Only the generic request implies a collection. Preserve an explicitly
    // requested artist, song, album or personal playlist, even with a similar name.
    fun wantsKidsPlaylist(rawQuery: String, hintTitle: String = "", hintArtist: String = ""): Boolean {
        if (hintTitle.isNotBlank() || hintArtist.isNotBlank()) return false
        val words = tokenize(rawQuery).filterNot {
            it in setOf("включи", "поставь", "запусти", "сыграй", "алиса", "мне", "пожалуйста", "подборку", "плейлист")
        }
        return words.joinToString(" ") in setOf(
            "детская музыка", "детскую музыку", "музыка для детей", "музыку для детей",
            "детские песни", "детские песенки", "песни для детей", "песенки для детей",
            "детской музыки", "детских песен"
        )
    }

    /**
     * Returns Yandex Rotor station seed (e.g. "genre:jazz") when the query is a pure
     * generic genre request ("джаз", "джазовая музыка", "в джазовом стиле",
     * "композиции в джазовом исполнении"). Returns empty string for songs/artists.
     */
    fun detectGenreSeed(rawQuery: String, hintTitle: String = "", hintArtist: String = ""): String {
        if (hintTitle.isNotBlank() || hintArtist.isNotBlank()) return ""
        if (rawQuery.contains(" - ")) return ""
        val allToks = tokenize(rawQuery)
        if (allToks.isEmpty()) return ""
        val songWords = setOf(
            "песню", "песня", "трек", "сингл", "альбом", "album",
            "подкаст", "podcast", "аудиокнига", "сказка", "сказку"
        )
        if (allToks.any { it in songWords }) return ""
        val filler = setOf(
            "включи", "поставь", "запусти", "найди", "сыграй", "играй", "слушать",
            "пожалуйста", "алиса", "мне", "что", "нибудь", "какую", "какие",
            "музыка", "музыку", "музыки", "музыкой", "песни", "композиции", "композиций",
            "треки", "треков", "в", "стиле", "жанре", "жанр", "исполнении", "направлении",
            "подборку", "подборка", "волну", "поток", "радио", "music", "style", "genre",
            "songs", "tracks", "playlist", "плейлист", "по", "типа", "из", "для"
        )
        val core = allToks.filterNot { it in filler }
        if (core.isEmpty() || core.size > 2) return ""
        if (core.size == 1) {
            return when (core[0]) {
                "джаз", "джаза", "джазу", "джазовый", "джазовая", "джазовую",
                "джазовой", "джазовом", "джазовые", "джазовых", "jazz" -> "genre:jazz"
                "рок", "рока", "роковый", "роковая", "роковую", "роковом", "роковые", "rock" -> "genre:rock"
                "поп", "попса", "попсу", "поповый", "поповая", "pop" -> "genre:pop"
                "рэп", "рэпа", "реп", "rap", "hiphop", "хипхоп" -> "genre:rap"
                "классика", "классику", "классический", "классическая", "классическую",
                "классической", "классическом", "classical", "classic" -> "genre:classical"
                "электроника", "электронику", "электронный", "электронная", "электронную",
                "электронной", "electronic", "electro", "edm" -> "genre:electronics"
                "техно", "techno" -> "genre:techno"
                "хаус", "house" -> "genre:house"
                "транс", "trance" -> "genre:trance"
                "эмбиент", "ambient" -> "genre:ambient"
                "лоуфай", "лофай", "lofi" -> "genre:lofi"
                "блюз", "блюза", "блюзовый", "блюзовая", "блюзовую", "блюзовом", "blues" -> "genre:blues"
                "метал", "металл", "металлический", "metal" -> "genre:metal"
                "панк", "панка", "punk" -> "genre:punk"
                "инди", "indie" -> "genre:indie"
                "фолк", "folk" -> "genre:folk"
                "шансон", "шансона", "chanson" -> "genre:shanson"
                "регги", "reggae" -> "genre:reggae"
                "кантри", "country" -> "genre:country"
                "соул", "soul" -> "genre:soul"
                "фанк", "funk" -> "genre:funk"
                "диско", "disco" -> "genre:disco"
                "рнб", "арэнби", "rnb" -> "genre:rnb"
                "лаунж", "lounge" -> "genre:lounge"
                "инструментал", "инструментальная", "инструментальную", "инструментальный", "instrumental" -> "genre:instrumental"
                "саундтрек", "саундтреки", "soundtrack" -> "genre:soundtrack"
                else -> ""
            }
        }
        return when (core.joinToString(" ")) {
            "хип хоп", "hip hop" -> "genre:rap"
            "ло фи", "ло фай", "lo fi" -> "genre:lofi"
            "поп музыка", "поп музыку" -> "genre:pop"
            "рок музыка", "рок музыку" -> "genre:rock"
            "джаз музыка", "джаз музыку" -> "genre:jazz"
            "панк рок", "punk rock" -> "genre:punk"
            "тяжелый метал", "heavy metal" -> "genre:metal"
            "r b" -> "genre:rnb"
            else -> ""
        }
    }

    fun genreSeedLabel(seed: String): String = when (seed.lowercase()) {
        "genre:jazz" -> "Джаз"
        "genre:rock" -> "Рок"
        "genre:pop" -> "Поп"
        "genre:rap" -> "Рэп и хип-хоп"
        "genre:classical" -> "Классика"
        "genre:electronics" -> "Электроника"
        "genre:techno" -> "Техно"
        "genre:house" -> "Хаус"
        "genre:trance" -> "Транс"
        "genre:ambient" -> "Эмбиент"
        "genre:lofi" -> "Lo-Fi"
        "genre:blues" -> "Блюз"
        "genre:metal" -> "Метал"
        "genre:punk" -> "Панк"
        "genre:indie" -> "Инди"
        "genre:folk" -> "Фолк"
        "genre:shanson" -> "Шансон"
        "genre:reggae" -> "Регги"
        "genre:country" -> "Кантри"
        "genre:soul" -> "Соул"
        "genre:funk" -> "Фанк"
        "genre:disco" -> "Диско"
        "genre:rnb" -> "R&B"
        "genre:lounge" -> "Лаунж"
        "genre:instrumental" -> "Инструментал"
        "genre:soundtrack" -> "Саундтреки"
        else -> ""
    }

    fun isSingleSongResultSet(rawQuery: String, tracks: List<YmTrack>, hintTitle: String = "", hintArtist: String = ""): Boolean {
        if (tracks.size <= 1) return tracks.size == 1
        if (hintTitle.isNotBlank()) return true
        val norm = normalize(rawQuery)
        if (norm.contains("альбом") || norm.contains("album") || norm.contains("плейлист") ||
            norm.contains("playlist") || norm.contains("подборк") || norm.contains("сказк") ||
            norm.contains("подкаст") || norm.contains("аудиокниг")) return false
        if (rawQuery.contains(" - ")) return true
        if (Regex("""\b(трек|песню|песня|композицию|композиция|сингл)\b""").containsMatchIn(norm)) return true
        val topNorm = normalize(stripVersionSuffix(tracks.first().title).first)
        if (topNorm.isNotEmpty()) {
            val sameTitleCount = tracks.take(6).count {
                normalize(stripVersionSuffix(it.title).first) == topNorm
            }
            if (sameTitleCount >= 2) return true
        }
        return false
    }

    fun kidsPlaylistScore(title: String, editorial: Boolean): Int {
        val name = normalize(title)
        val match = when {
            name in setOf("детская музыка", "детские песни", "музыка для детей", "песни для детей") -> 3
            name.startsWith("детские песни ") || name.startsWith("детские песенки ") ||
                name.startsWith("детская музыка ") || name.startsWith("музыка для детей ") -> 2
            name.endsWith(" для детей") || name.endsWith(" для малышей") -> 1
            else -> return 0
        }
        return match + if (editorial) 4 else 0
    }

    private fun stripVersionSuffix(rawTitle: String): Pair<String, String> {
        val m = Regex("""^(.*?)(?:\s*[\(\[]([^\)\]]+)[\)\]]|\s+-\s+(.+))$""").find(rawTitle.trim())
        if (m == null) return rawTitle.trim() to ""
        val base = m.groupValues[1].trim()
        val tail = (m.groupValues[2].ifBlank { m.groupValues[3] }).trim()
        return if (base.isNotEmpty()) base to tail else rawTitle.trim() to ""
    }

    private fun containsMarker(hay: String, markers: List<String>): Boolean {
        val normHay = " " + normalize(hay) + " "
        return markers.any { marker ->
            val nm = normalize(marker)
            normHay.contains(" $nm ")
        }
    }

    private fun tokenMatchesWordList(queryTok: String, words: List<String>): Boolean {
        if (words.any { it == queryTok }) return true
        if (queryTok.length >= 4) {
            return words.any { w ->
                w.length >= 4 && (w.startsWith(queryTok) || queryTok.startsWith(w))
            }
        }
        return false
    }

    fun buildStructuredQuery(query: String, hintTitle: String, hintArtist: String): String {
        val q = query.trim()
        if (q.isNotEmpty() && (hintTitle.isBlank() || hintArtist.isBlank() ||
                normalize(q) !in setOf(normalize(hintArtist), normalize(hintTitle)))) return q
        return listOf(hintArtist.trim(), hintTitle.trim()).filter { it.isNotEmpty() }.joinToString(" ")
    }

    // One JNI crossing for the whole result set. A missing native backend
    // keeps the legacy ranking used by older builds and JVM tests.
    fun songMatch(query: String, title: String, artist: String, tracks: List<YmTrack>): Int {
        if (!NativeNavigation.enabled || tracks.size > 256) return 0
        val fields = ArrayList<String>(3 + 2 * tracks.size)
        fields.add(query)
        fields.add(title)
        fields.add(artist)
        for (track in tracks) {
            fields.add(track.title)
            fields.add(track.artists)
        }
        if (fields.any { '\u0000' in it } || fields.sumOf { it.length.toLong() } > 131072L) return 0
        val bytes = fields.joinToString("\u0000").toByteArray(Charsets.UTF_8)
        if (bytes.size > 131072) return 0
        val packet = java.nio.ByteBuffer.allocateDirect(bytes.size)
        packet.put(bytes)
        packet.rewind()
        return try {
            NativeNavigation.songMatch(packet, bytes.size)
        } catch (_: UnsatisfiedLinkError) {
            0
        }
    }

    fun chooseRecording(query: String, title: String, artist: String, ranked: List<YmTrack>): List<YmTrack> {
        val pick = songMatch(query, title, artist, ranked)
        if (pick < 0) return emptyList()
        if (pick < 2 || pick > ranked.size) return ranked
        return ranked.toMutableList().apply { add(0, removeAt(pick - 1)) }
    }

    fun rankCandidates(
        candidates: List<RankedTrackCandidate>,
        rawQuery: String,
        hintTitle: String = "",
        hintArtist: String = ""
    ): List<YmTrack> {
        if (candidates.size <= 1) return candidates.map { it.track }

        val fullQueryNorm = normalize(listOf(rawQuery, hintArtist, hintTitle).filter { it.isNotBlank() }.joinToString(" "))
        val qTokens = cleanQueryTokens(
            rawQuery.ifBlank { listOf(hintArtist, hintTitle).filter { it.isNotBlank() }.joinToString(" ") }
        ).distinct()
        val titleTokens = cleanQueryTokens(hintTitle).distinct()
        val artistTokens = cleanQueryTokens(hintArtist).distinct()

        val wantsCover = containsMarker(fullQueryNorm, listOf("cover", "кавер", "трибьют", "tribute"))
        val wantsKaraoke = containsMarker(fullQueryNorm, KARAOKE_MARKERS)
        val wantsRemix = containsMarker(fullQueryNorm, REMIX_MARKERS)
        val wantsLive = containsMarker(fullQueryNorm, LIVE_MARKERS)
        val wantsSpoken = wantsSpokenContent(fullQueryNorm)
        val wantsRap = containsMarker(fullQueryNorm, listOf("рэп", "rap", "хип хоп", "hip hop", "phonk", "фонк"))
        val explicitMusicHint = hintTitle.isNotBlank() ||
            containsMarker(fullQueryNorm, listOf("песня", "песню", "трек", "композиция", "композицию", "сингл"))

        val scored = candidates.map { c ->
            val tr = c.track
            val (baseTitleRaw, suffixRaw) = stripVersionSuffix(tr.title)
            val normBaseTitle = normalize(baseTitleRaw)
            val normFullTitle = normalize(tr.title)
            val normArtists = normalize(tr.artists)

            val baseTitleWords = normBaseTitle.split(' ').filter { it.isNotBlank() }
            val fullTitleWords = normFullTitle.split(' ').filter { it.isNotBlank() }
            val artistWords = normArtists.split(' ').filter { it.isNotBlank() }

            var score = 0

            // Exact & structured artist / track title matching
            val normHintTitle = normalize(hintTitle)
            val normHintArtist = normalize(hintArtist)
            var matchedArtistHint = false
            var matchedTitleHint = false

            if (normHintArtist.isNotEmpty()) {
                when {
                    normArtists == normHintArtist -> {
                        score += 550
                        matchedArtistHint = true
                    }
                    artistTokens.isNotEmpty() && artistTokens.all { tokenMatchesWordList(it, artistWords) } -> {
                        score += 420
                        matchedArtistHint = true
                    }
                    else -> {
                        val hits = artistTokens.count { tokenMatchesWordList(it, artistWords) }
                        if (hits > 0) score += hits * 110 else score -= 350
                    }
                }
            }

            if (normHintTitle.isNotEmpty()) {
                when {
                    normBaseTitle == normHintTitle || normFullTitle == normHintTitle -> {
                        score += 600
                        matchedTitleHint = true
                    }
                    titleTokens.isNotEmpty() && titleTokens.all { tokenMatchesWordList(it, baseTitleWords) } -> {
                        score += 400
                        matchedTitleHint = true
                    }
                    titleTokens.isNotEmpty() && titleTokens.all { tokenMatchesWordList(it, fullTitleWords) } -> {
                        score += 320
                        matchedTitleHint = true
                    }
                    else -> {
                        val hits = titleTokens.count { tokenMatchesWordList(it, fullTitleWords) }
                        if (hits > 0) score += hits * 100 else score -= 400
                    }
                }
            }

            if (matchedArtistHint && matchedTitleHint) score += 350

            // Unstructured multi-token coverage across title & artist
            var titleMatchedCount = 0
            var artistMatchedCount = 0
            var totalUniqueMatched = 0
            for (tok in qTokens) {
                val inTitle = tokenMatchesWordList(tok, baseTitleWords) || tokenMatchesWordList(tok, fullTitleWords)
                val inArtist = tokenMatchesWordList(tok, artistWords)
                if (inTitle) {
                    titleMatchedCount++
                    score += if (tokenMatchesWordList(tok, baseTitleWords)) 130 else 80
                }
                if (inArtist) {
                    artistMatchedCount++
                    score += 120
                }
                if (inTitle || inArtist) totalUniqueMatched++
            }
            if (qTokens.size >= 2) {
                if (totalUniqueMatched == qTokens.size) score += 280
                if (titleMatchedCount > 0 && artistMatchedCount > 0) score += 240
                if (totalUniqueMatched == 0) score -= 600
            } else if (qTokens.size == 1) {
                val only = qTokens[0]
                if (normBaseTitle == only) score += 260
                if (normArtists == only) score += 220
                if (totalUniqueMatched == 0) score -= 450
            }

            // Prefer official catalog tracks over UGC user uploads
            if (c.isUgc) score -= 420 else score += 200

            // Spoken / fairy-tale / audiobook / podcast content alignment
            val trackIsSpoken = isSpokenMeta(c.contentType, "", c.genre) ||
                wantsSpokenContent("${tr.title} ${tr.album}")
            if (wantsSpoken) {
                if (trackIsSpoken) score += 420 else score -= 180
                if (!wantsRap && isRapOrHipHopGenre(c.genre)) score -= 380
            } else if (explicitMusicHint && !trackIsSpoken && c.contentType.equals("music", ignoreCase = true)) {
                score += 80
            } else if (explicitMusicHint && isSpokenMeta(c.contentType, "", "")) {
                score -= 140
            }

            // Best-result boost only if track actually matches the request
            if (c.isBestTrack && totalUniqueMatched > 0) score += 60

            // Penalize covers, karaoke, remixes, live versions unless explicitly requested
            val combinedTitleAndTail = "${tr.title} ${tr.artists} ${tr.album} $suffixRaw"
            if (!wantsCover && containsMarker(combinedTitleAndTail, COVER_MARKERS)) score -= 600
            if (!wantsKaraoke && containsMarker(combinedTitleAndTail, KARAOKE_MARKERS)) score -= 480
            if (!wantsRemix && containsMarker(combinedTitleAndTail, REMIX_MARKERS)) score -= 320
            if (!wantsLive && containsMarker(combinedTitleAndTail, LIVE_MARKERS)) score -= 90

            // Popularity tie-breaker from Yandex Music likesCount
            if (c.likesCount > 0) {
                score += (ln(1.0 + c.likesCount.toDouble()) * 14.0).toInt().coerceIn(0, 180)
            }

            Triple(score, -c.originalIndex, tr)
        }

        return scored
            .sortedWith(compareByDescending<Triple<Int, Int, YmTrack>> { it.first }.thenByDescending { it.second })
            .map { it.third }
    }
}
