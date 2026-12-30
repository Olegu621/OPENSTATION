package com.openstation.launcher

import java.util.Locale

/** Wire names stay in Kotlin. The Rust engine chooses one owner and whether
 * to start an idle service. Unknown requests never reach another player. */
internal object MusicActionRouting {
    // IDs and operation groups are the stable transport.rs ABI.
    private val names = listOf("", "yandex", "radio", "soundcloud", "qobuz", "tidal", "navidrome",
        "spotify", "external")
    private const val PLUGIN = 9
    private const val LAUNCH = 16
    private val queueTypes = setOf("ym", "yandex_music", "yandex-music", "my_wave", "track", "playlist",
        "playlists", "podcast", "podcast_episode", "audiobook", "chart", "likes", "liked", "search",
        "search_single", "recent_then_wave", "track_then_wave", "history", "local", "artist", "album",
        "playlistoftheday", "playlist-of-the-day", "playlist_of_the_day")
    private fun serviceId(value: String, queues: Boolean = true): Int {
        val s = value.trim().lowercase(Locale.ROOT)
        if (queues && s in queueTypes) return 1
        if (s.startsWith("plugin:") && TvMusicServices.supported(s) != null) return PLUGIN
        return names.indexOf(s)
    }

    private fun operation(value: String) = when (value.trim().uppercase(Locale.ROOT)) {
        "PLAY", "PLAY_PAUSE", "TOGGLE", "RESUME", "PLAY_ONLY" -> 1
        "MOVE_FORWARD", "NEXT" -> 2
        "MOVE_BACKWARD", "PREV", "PREVIOUS" -> 3
        "PAUSE" -> 4
        "STOP" -> 5
        "LIKE" -> 6
        "DISLIKE" -> 7
        "UNLIKE", "TOGGLE_LIKE", "REPEAT", "REPEAT_CYCLE", "REPEAT_TOGGLE", "REPEAT_OFF",
        "REPEAT_TRACK", "REPEAT_ONE", "REPEAT_ALL" -> 8
        "SEEK_TO", "SEEK_BY" -> 9
        "PLAY_LIKED", "LIKED", "PLAY_CHART", "CHART", "MY_WAVE", "WAVE" -> 10
        "PLAY_MY_WAVE" -> 11
        "SHUFFLE", "SHUFFLE_TOGGLE", "SHUFFLE_ON", "SHUFFLE_OFF",
        "ALWAYS_SHUFFLE_ON", "ALWAYS_SHUFFLE_OFF", "ALWAYS_SHUFFLE_TOGGLE" -> 12
        else -> 0
    }

    fun otherLocalProviders(selection: String, native: Boolean = NativeNavigation.enabled): List<String> {
        val id = serviceId(selection, queues = false)
        val mask = if (native) NativeNavigation.otherPlayers(id) else when (id) {
            in 1..6 -> 63 xor (1 shl (id - 1))
            7, PLUGIN -> 63
            else -> 0
        }
        if (mask == 0) return emptyList()
        return (1..6).filter { mask and (1 shl (it - 1)) != 0 }.map { names[it] }
    }

    fun isIdleStartAction(action: String) = operation(action) == 1

    data class Route(val provider: String, val launch: String? = null)

    fun route(action: String, service: String, owner: String, preferred: String, local: String,
              native: Boolean = NativeNavigation.enabled): Route? {
        val op = operation(action)
        val request = serviceId(service)
        val playing = serviceId(owner)
        val pinned = serviceId(preferred)
        val loaded = serviceId(local)
        val choice = if (native) NativeNavigation.transport(op, request, playing, pinned, loaded)
            else fallback(op, request, playing, pinned, loaded)
        if (choice == 0) return null
        val id = choice and 15
        val target = when {
            id != PLUGIN -> names.getOrNull(id) ?: return null
            request == PLUGIN -> service.trim().lowercase(Locale.ROOT)
            playing == PLUGIN -> owner.trim().lowercase(Locale.ROOT)
            else -> preferred.trim().lowercase(Locale.ROOT)
        }
        if (choice and LAUNCH == 0) return Route(target)
        val launch = when (op) {
            1 -> if (id == 2 || id == 7 || id == PLUGIN) "play" else "play_wave"
            2 -> "next"
            3 -> "prev"
            else -> return null
        }
        return Route(target, launch)
    }

    private fun fallback(op: Int, request: Int, playing: Int, pinned: Int, local: Int): Int {
        if (op !in 1..12 || request !in 0..PLUGIN) return 0
        val target = when {
            request > 0 -> request
            op == 10 || op == 11 -> 1
            playing != 0 -> playing
            else -> pinned
        }
        val launch = if (op in 1..3) target or LAUNCH else 0
        return when (target) {
            1 -> 1
            in 2..6 -> when {
                target != local -> launch
                op <= 6 || (target != 2 && op <= 9) -> target
                else -> 0
            }
            7, PLUGIN -> when {
                playing == 0 && request == 0 -> launch
                op <= 7 || op == 9 || op == 11 -> target
                else -> 0
            }
            8 -> if (op <= 5 && (request != 0 || playing == 8)) 8 else 0
            else -> 0
        }
    }

    fun streamSeekMs(relative: Boolean, positionMs: Long, seconds: Long, currentMs: Long,
                     native: Boolean = NativeNavigation.enabled): Long? {
        if (native) return NativeNavigation.seek(relative, positionMs, seconds, currentMs).takeIf { it >= 0L }
        if (relative) {
            if (seconds !in -600L..600L || seconds == 0L) return null
            return (currentMs.coerceIn(-600_000L, 36_600_000L) + seconds * 1000L).coerceIn(0L, 36_000_000L)
        }
        if (positionMs != -1L) return positionMs.takeIf { it in 0L..36_000_000L }
        return seconds.takeIf { it in 0L..36000L }?.times(1000L)
    }

    // Compatibility callers supply their own active owner.
    fun shouldForwardToRadio(action: String, service: String, radioActiveOwner: Boolean): Boolean {
        val id = if (radioActiveOwner) "radio" else ""
        return route(action, service, id, "", "radio")?.provider == "radio"
    }

    fun shouldForwardToSoundCloud(action: String, service: String, scActiveOwner: Boolean): Boolean {
        val id = if (scActiveOwner) "soundcloud" else ""
        return route(action, service, id, "", "soundcloud")?.provider == "soundcloud"
    }

    fun shouldForwardToStream(action: String, service: String, activeStreamProvider: String): Boolean {
        val result = route(action, service, activeStreamProvider, "", service.ifBlank { activeStreamProvider }) ?: return false
        return serviceId(result.provider) in 4..6
    }
}
