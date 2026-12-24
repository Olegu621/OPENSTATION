package com.openstation.launcher

/** In-memory history in playback order. Only the player mutates it under its lock. */
internal class WaveHistory {
    private val played = LinkedHashSet<String>()

    fun reset() = played.clear()

    fun visit(track: YmTrack) {
        played.remove(track.stableId)
        played.add(track.stableId)
        if (played.size > WaveRepeatFilter.windows.last()) played.remove(played.first())
    }

    fun snapshot(window: Int) = WaveRepeatFilter(played.toList().takeLast(window))
}

/** Immutable snapshot so the optional network request never holds the player lock. */
internal class WaveRepeatFilter(private val recent: List<String>) {
    companion object {
        const val KEY = "wave_repeat_window"
        const val DEFAULT = 40
        val windows = listOf(0, 20, DEFAULT, 60)
        fun threshold(window: Int) = if (window == 0) 2 else 5
    }

    fun select(tail: List<YmTrack>, first: List<YmTrack>, retry: (List<String>) -> List<YmTrack>): List<YmTrack> {
        val seen = tail.mapTo(HashSet()) { it.stableId }
        val candidates = first.filter { seen.add(it.stableId) }
        val fresh = candidates.filterNot { it.stableId in recent }
        if (fresh.isNotEmpty() || first.isEmpty()) return fresh

        // Tell Rotor about the rejected batch too, without resending skip feedback.
        val next = retry((tail + first).map { it.rotorTrackKey }.distinct())
        val extra = next.filter { seen.add(it.stableId) }
        val alternatives = extra.filterNot { it.stableId in recent }
        if (alternatives.isNotEmpty()) return alternatives

        // Relax only the history rule, never duplicate a track already queued.
        return listOfNotNull((candidates + extra).minByOrNull { recent.indexOf(it.stableId) })
    }
}
