package com.openstation.launcher

import java.util.Locale

/** An explicit service must not be redirected to another player's active session. */
internal object MusicActionRouting {
    private val streamProviders = setOf("qobuz", "tidal", "navidrome")
    private val localProviders = listOf("yandex", "radio", "soundcloud") + streamProviders

    /** A missing or malformed selection must never turn into a global stop. */
    fun otherLocalProviders(selection: String): List<String> {
        val selected = selection.trim().lowercase(Locale.ROOT)
        if (selected == "spotify" || (selected.startsWith("plugin:") && selected.length > 7))
            return localProviders
        if (selected !in localProviders) return emptyList()
        return localProviders - selected
    }

    private val idleStartActions = setOf(
        "PLAY", "PLAY_PAUSE", "TOGGLE", "RESUME", "PLAY_ONLY"
    )
    private val radioActions = setOf(
        "PLAY", "PLAY_PAUSE", "TOGGLE", "RESUME", "PLAY_ONLY", "PAUSE", "STOP",
        "MOVE_FORWARD", "NEXT", "MOVE_BACKWARD", "PREV", "PREVIOUS", "LIKE"
    )
    private val soundCloudActions = setOf(
        "PLAY", "PLAY_PAUSE", "TOGGLE", "RESUME", "PLAY_ONLY", "PAUSE", "STOP",
        "MOVE_FORWARD", "NEXT", "MOVE_BACKWARD", "PREV", "PREVIOUS",
        "LIKE", "DISLIKE", "UNLIKE", "TOGGLE_LIKE", "SEEK_TO", "SEEK_BY",
        "REPEAT", "REPEAT_CYCLE", "REPEAT_TOGGLE", "REPEAT_OFF", "REPEAT_TRACK", "REPEAT_ONE", "REPEAT_ALL"
    )

    fun isIdleStartAction(action: String): Boolean =
        action.trim().uppercase(Locale.ROOT) in idleStartActions

    fun streamSeekMs(relative: Boolean, positionMs: Long, seconds: Long, currentMs: Long): Long? {
        if (relative) {
            if (seconds !in -600L..600L || seconds == 0L) return null
            return (currentMs + seconds * 1000L).coerceIn(0L, 36_000_000L)
        }
        if (positionMs >= 0L) return positionMs.takeIf { it <= 36_000_000L }
        return seconds.takeIf { it in 0L..36000L }?.times(1000L)
    }

    fun shouldForwardToRadio(action: String, service: String, radioActiveOwner: Boolean): Boolean {
        val svc = service.trim().lowercase(Locale.ROOT)
        val act = action.trim().uppercase(Locale.ROOT)
        if (act !in radioActions) return false
        return svc == "radio" || (radioActiveOwner && svc.isEmpty())
    }

    fun shouldForwardToSoundCloud(action: String, service: String, scActiveOwner: Boolean): Boolean {
        val svc = service.trim().lowercase(Locale.ROOT)
        val act = action.trim().uppercase(Locale.ROOT)
        if (act !in soundCloudActions) return false
        return svc == "soundcloud" || (scActiveOwner && svc.isEmpty())
    }

    fun shouldForwardToStream(action: String, service: String, activeStreamProvider: String): Boolean {
        val svc = service.trim().lowercase(Locale.ROOT)
        val act = action.trim().uppercase(Locale.ROOT)
        if (act !in soundCloudActions) return false
        val active = activeStreamProvider.trim().lowercase(Locale.ROOT)
        return svc in streamProviders || (active in streamProviders && svc.isEmpty())
    }
}
