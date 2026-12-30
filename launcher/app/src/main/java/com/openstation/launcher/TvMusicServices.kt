package com.openstation.launcher

import org.json.JSONArray
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL

/** Opening a player and changing the preferred service are deliberately separate operations. */
internal object TvMusicServices {
    val stock = TvNavigation.services + "navidrome"
    val catalog = setOf("spotify", "soundcloud", "qobuz", "tidal")
    private val pluginId = Regex("plugin:[a-z0-9][a-z0-9_-]{1,47}")

    fun supported(value: String?): String? {
        val id = value?.trim().orEmpty()
        if (id.isEmpty()) return null
        val normalized = MusicHomeDisplayPolicy.normalizeProvider(id)
        return normalized.takeIf { it in stock || pluginId.matches(it) }
    }

    /** GET /services combines the manifest's actions with the plugin's own live status. */
    data class Plugin(val id: String, val name: String, val actions: Set<String>, val state: YmPlayerSnapshot) {
        val active get() = state.playing || state.paused || state.buffering

        fun resolve(action: String): String? {
            if (action == "play_pause") {
                if (!active && "play_my_wave" in actions) return "play_my_wave"
                if ("play_pause" in actions) return "play_pause"
                // The router can decide play vs. pause using a fresh status when both are bound.
                if (active && "play" in actions && "pause" in actions) return "play_pause"
                return (if (state.playing || state.buffering) "pause" else "play").takeIf { it in actions }
            }
            if (action == "play" && !active && "play_my_wave" in actions) return "play_my_wave"
            if (!active && action in setOf("next", "prev", "stop", "pause", "like", "dislike", "seek", "shuffle"))
                return null
            return action.takeIf { it in actions }
        }
    }

    fun plugin(response: JSONObject, provider: String): Plugin? {
        if (!pluginId.matches(provider) || !response.optBoolean("ok")) return null
        val services = response.optJSONArray("services") ?: return null
        val row = (0 until services.length()).asSequence().mapNotNull { services.optJSONObject(it) }
            .firstOrNull { it.optString("id") == provider } ?: return null
        val name = row.optString("name").trim().ifBlank { title(provider) }
        val status = row.optJSONObject("status")
        val phase = status?.optString("state")
        val failure = when {
            status == null || !status.optBoolean("ok") || status.optString("error").isNotBlank() ||
                phase !in setOf("playing", "paused", "idle") -> "Не удалось получить состояние плеера"
            !status.optBoolean("available", true) -> "Проверьте настройки плагина в веб-пульте"
            else -> ""
        }
        val declared = row.optJSONArray("actions")
        val actions = if (declared == null || failure.isNotBlank()) emptySet() else
            (0 until declared.length()).mapNotNull { declared.opt(it) as? String }.toSet()
        val active = failure.isBlank() && phase != "idle"
        val buffering = active && status?.optBoolean("buffering") == true
        val track = if (active && status != null) YmPlayerSnapshot.buildFlatTrack(
            status.optString("itemId"), status.optString("title").ifBlank { name },
            status.optString("artist"), status.optString("album"), "",
            status.optLong("durationMs"), status.optBoolean("liked")
        ) else null
        val state = YmPlayerSnapshot(
            playing = active && phase == "playing" && !buffering,
            paused = active && phase == "paused", buffering = buffering,
            sourceType = provider, sourceLabel = name, currentTrack = track,
            durationMs = track?.durationMs ?: 0L,
            positionMs = if (active) status?.optLong("positionMs")?.coerceAtLeast(0L) ?: 0L else 0L,
            lastError = failure
        )
        return Plugin(provider, name, actions, state)
    }

    /** Yandex publishes queue types such as my_wave, search, local and playlist. */
    fun playing(local: YmPlayerSnapshot?, remote: YmPlayerSnapshot?): String? = when {
        local != null && (local.playing || local.buffering) -> supported(local.sourceType) ?: "yandex"
        remote != null && (remote.playing || remote.buffering) -> supported(remote.sourceType)
        else -> null
    }

    fun target(request: String?, playing: String?, preferred: String): String =
        supported(request) ?: supported(playing) ?: supported(preferred) ?: "yandex"

    // Owner selection and rendering share one reading. Query Yandex separately
    // only when another local player owns the service and Yandex was requested.
    inline fun displayed(
        service: String, local: YmPlayerSnapshot?, spotify: YmPlayerSnapshot?,
        external: YmPlayerSnapshot?, readYandex: () -> YmPlayerSnapshot
    ): YmPlayerSnapshot {
        if (service == "yandex") {
            if (local != null && (supported(local.sourceType) ?: "yandex") == "yandex") return local
            return readYandex()
        }
        val state = when {
            service == "spotify" -> spotify
            service.startsWith("plugin:") -> external
            else -> local
        }
        return state?.takeIf { supported(it.sourceType) == service }
            ?: YmPlayerSnapshot(sourceType = service, sourceLabel = title(service))
    }

    fun acceptsChoice(response: JSONObject, provider: String): Boolean =
        response.optBoolean("ok") && response.optString("error").isBlank() &&
            response.optString("provider") == provider && response.optBoolean("locked")

    fun title(id: String) = if (id == "radio") "Радио" else MusicHomeDisplayPolicy.sourceLabel(id)

    fun description(id: String) = when (id) {
        "spotify" -> "Spotify Connect и ваша медиатека"
        "soundcloud" -> "Тренды, лента и независимые артисты"
        "qobuz" -> "Альбомы и подборки Qobuz"
        "tidal" -> "Подборки и избранное TIDAL"
        "navidrome" -> "Музыка с вашего сервера"
        "radio" -> "Станции и прямой эфир"
        "yandex" -> "Моя волна и коллекция"
        else -> "Музыкальный плагин станции"
    }

    fun transport(action: String, hasTrack: Boolean): String = when {
        hasTrack -> action
        action == "play" || action == "play_pause" -> "play_my_wave"
        else -> action
    }

    fun selection(provider: String): JSONObject = JSONObject().put("provider", provider).put("locked", true)

    fun command(provider: String, action: String, query: String = ""): JSONObject {
        require(supported(provider) == provider)
        return JSONObject().put("service", provider).put("action", action).put("fromUi", true).apply {
            if (query.isNotBlank()) put("query", query.trim())
        }
    }

    fun playItem(provider: String, items: List<JSONObject>, index: Int): JSONObject {
        require(provider in catalog)
        val song = items[index]
        require(song.optBoolean("playable", true) && song.optString("id").isNotBlank())
        val payload = JSONObject().put("action", "play")
        if (provider == "spotify") {
            val next = JSONArray()
            items.drop(index + 1).filter { it.optBoolean("playable", true) && it.optString("kind") == "track" }
                .take(30).forEach { next.put(it.optString("id")) }
            return payload.put("id", song.optString("id")).put("kind", song.optString("kind", "track"))
                .put("nextTracks", next)
        }
        // Keep the selected track in the bounded queue even when unavailable items precede it.
        val queue = JSONArray()
        items.drop(index).asSequence().filter { it.optBoolean("playable", true) }.take(30).forEach { queue.put(it) }
        return payload.put("track", song).put("queue", queue)
    }
}

/** Loopback only. No account keys are handled by the TV transport. */
internal object TvMusicGateway {
    class Failure(val detail: String) : Exception(detail)

    fun request(endpoint: String, body: JSONObject? = null): JSONObject {
        val connection = URL("http://127.0.0.1:8080/api/music/$endpoint").openConnection() as HttpURLConnection
        try {
            connection.instanceFollowRedirects = false
            connection.connectTimeout = 2500
            connection.readTimeout = if (endpoint == "provider") 3500 else 16000
            if (body != null) {
                connection.requestMethod = "POST"
                connection.setRequestProperty("Content-Type", "application/json")
                connection.doOutput = true
                connection.outputStream.use { it.write(body.toString().toByteArray(Charsets.UTF_8)) }
            }
            val ok = connection.responseCode in 200..299
            val stream = if (ok) connection.inputStream else connection.errorStream
            val result = stream?.bufferedReader(Charsets.UTF_8)?.use { JSONObject(it.readText()) }
                ?: throw Failure("Нет ответа от станции")
            if (!ok || !result.optBoolean("ok", true) || result.optString("error").isNotBlank()) {
                val reason = result.optString("error")
                val safe = reason.takeIf { it.any { ch -> ch in 'А'..'я' } && !it.contains("://") &&
                    !it.contains("token", true) && !it.contains("bearer", true) }?.take(160)
                throw Failure(safe ?: "Сервис недоступен. Проверьте подключение и вход в аккаунт.")
            }
            return result
        } finally {
            connection.disconnect()
        }
    }
}

internal fun providerRequest(value: String? = null): JSONObject {
    val reply = TvMusicGateway.request("provider", value?.let(TvMusicServices::selection))
    if (value != null && !TvMusicServices.acceptsChoice(reply, value))
        throw TvMusicGateway.Failure("Станция не подтвердила выбор плеера")
    return reply
}
