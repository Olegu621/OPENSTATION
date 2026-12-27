package com.openstation.launcher

import org.json.JSONObject

/** Only a standalone song selected by the listener opts into this continuation. */
internal object SearchTrackWave {
    const val SOURCE = "track_then_wave"
    const val NEXT = "Далее · Моя волна по треку"

    fun isSpoken(item: JSONObject): Boolean {
        val album = item.optJSONArray("albums")?.optJSONObject(0)
        fun spoken(row: JSONObject) = YandexMusicSearchPolicy.isSpokenMeta(
            row.optString("type"), row.optString("metaType"), row.optString("genre")
        )
        return spoken(item) || (album != null && spoken(album))
    }

    fun spokenTitle(title: String, album: String): Boolean =
        YandexMusicSearchPolicy.wantsSpokenContent("$title $album")

    fun eligible(requested: Boolean, kind: String, id: String, queue: List<String>, tracks: List<YmTrack>): Boolean {
        if (!requested || kind != "track" || id.isBlank() || queue.isNotEmpty()) return false
        val song = tracks.singleOrNull() ?: return false
        return !song.spoken && !spokenTitle(song.title, song.album) && song.localPath == null && song.available &&
            id.trim().substringBefore(':') in listOf(song.id, song.stableId)
    }

    // Only the specific track seed was rejected. Auth failures and account
    // restrictions must never trigger a second request.
    class UnavailableSeed(status: Int) : Exception("Волна по треку недоступна (HTTP $status)")

    fun start(song: YmTrack, fetch: (List<String>) -> YmRotorBatch): Pair<List<String>, YmRotorBatch> {
        val seed = listOf("track:${song.id}")
        val excluded = setOf(song.id, song.stableId)
        fun load(keys: List<String>): YmRotorBatch {
            val batch = fetch(keys)
            return batch.copy(tracks = batch.tracks.filterNot { it.id in excluded || it.stableId in excluded })
        }
        val seeded = try { load(seed) } catch (_: UnavailableSeed) { null }
        if (seeded != null && (seeded.promoBan || seeded.tracks.isNotEmpty())) return seed to seeded
        val fallback = listOf("user:onyourwave")
        return fallback to load(fallback)
    }
}
