package com.openstation.mobile

import org.json.JSONObject

/** One HTTP request needed to control the currently active station player. */
sealed class MusicActionPlan {
    data class Post(
        val path: String,
        val body: JSONObject,
        val command: String = "music",
    ) : MusicActionPlan()

    data class ToggleRadioFavorite(val trackId: String) : MusicActionPlan()
}

/**
 * Mirrors dispatchActiveMusicAction() from the OpenStation 2.0.27 web UI.
 * Version 1.6 used /api/music/command for everything, but 2.0 routes radio,
 * SoundCloud, Spotify/plugins and external TV players to their own endpoints.
 */
object MusicActionRouter {
    fun plan(action: String, music: StationMusic): MusicActionPlan? {
        val source = music.sourceType
        val preferred = music.preferredProvider.ifBlank { "yandex" }
        val active = music.isActive

        if (active && source == "external") {
            val mapped = when (action) {
                "PLAY_PAUSE" -> "play_pause"
                "NEXT" -> "next"
                "PREV" -> "prev"
                else -> return null
            }
            return MusicActionPlan.Post(
                path = "/api/music/external/command",
                body = JSONObject()
                    .put("action", mapped)
                    .put("package", music.externalPackage),
            )
        }

        if ((active && source == "radio") || (!active && preferred == "radio")) {
            return when (action) {
                "PLAY_PAUSE" -> radio("toggle")
                "NEXT" -> radio("next")
                "PREV" -> radio("prev")
                "LIKE" -> MusicActionPlan.ToggleRadioFavorite(music.trackId)
                else -> null
            }
        }

        if ((active && source == "soundcloud") || (!active && preferred == "soundcloud")) {
            val mapped = when (action) {
                "PLAY_PAUSE" -> if (active) "play_pause" else "play_wave"
                "NEXT" -> "next"
                "PREV" -> "prev"
                "LIKE" -> if (music.liked) "unlike" else "like"
                else -> return null
            }
            val body = JSONObject().put("action", mapped)
            if (action == "LIKE" && music.trackId.isNotBlank()) {
                body.put("trackId", music.trackId)
            }
            return MusicActionPlan.Post("/api/music/soundcloud/command", body)
        }

        val spotifyActive = active && (source == "spotify" || source.startsWith("plugin:"))
        val spotifyPreferred = !active && (preferred == "spotify" || preferred.startsWith("plugin:"))
        if (spotifyActive || spotifyPreferred) {
            val target = if (active) source else preferred
            val mapped = when (action) {
                "PLAY_PAUSE" -> when {
                    active -> "play_pause"
                    target.startsWith("plugin:") -> "play_my_wave"
                    else -> "play"
                }
                "NEXT" -> "next"
                "PREV" -> "prev"
                "LIKE" -> if (target == "spotify" && music.liked) "dislike" else "like"
                else -> return null
            }
            return MusicActionPlan.Post(
                path = "/api/music/control",
                body = JSONObject()
                    .put("action", mapped)
                    .put("service", target)
                    .put("fromUi", true),
            )
        }

        return MusicActionPlan.Post(
            path = "/api/music/command",
            body = JSONObject()
                .put("cmd", "music_action")
                .put("action", action),
        )
    }

    private fun radio(action: String): MusicActionPlan.Post =
        MusicActionPlan.Post("/api/radio/command", JSONObject().put("action", action))
}
