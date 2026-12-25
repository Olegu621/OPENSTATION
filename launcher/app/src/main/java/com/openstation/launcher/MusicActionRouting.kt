package com.openstation.launcher

import java.util.Locale

/** An explicit service must not be redirected to another player's active session. */
internal object MusicActionRouting {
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
        val isStream = { p: String -> p == "qobuz" || p == "tidal" || p == "navidrome" }
        return isStream(svc) || (isStream(active) && svc.isEmpty())
    }
}
