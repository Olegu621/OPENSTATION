package com.openstation.launcher

internal data class TrackWave(val id: String, val title: String, val artist: String) {
    val label get() = "Моя волна по треку «$title»" + if (artist.isBlank()) "" else " · $artist"
    val seed get() = "track:$id"

    fun matches(track: YmTrack) = id == track.id || id == track.stableId

    companion object {
        fun from(track: YmTrack): TrackWave? {
            val id = listOf(track.stableId, track.id).firstOrNull { it.toLongOrNull()?.let { n -> n > 0 } == true }
            return id?.let { TrackWave(it, track.title, track.artists) }
        }

        // Preserve the existing ranking unless there is an exact title / artist match.
        fun bestSong(query: String, ranked: List<YmTrack>): YmTrack? {
            val policy = YandexMusicSearchPolicy
            val words = policy.cleanQueryTokens(query)
            if (words.isEmpty() || policy.wantsSpokenContent(query) ||
                policy.tokenize(query).any { it in setOf("альбом","album","плейлист","playlist","подборка","подборку") }) return null
            val tracks = ranked.filter { it.available }
            val key = words.sorted()
            val exact = tracks.firstOrNull {
                val title = policy.cleanQueryTokens(it.title)
                val artist = policy.cleanQueryTokens(it.artists)
                key == (title + artist).sorted() || key == title.sorted()
            }
            if (exact != null) return exact
            val top = tracks.firstOrNull() ?: return null
            // An artist-only request must still play the artist's catalogue.
            return top.takeIf { policy.cleanQueryTokens(it.title).any(words::contains) &&
                !policy.cleanQueryTokens(it.artists).containsAll(words) }
        }
    }
}
