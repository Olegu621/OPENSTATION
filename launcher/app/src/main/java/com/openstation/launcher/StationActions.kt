package com.openstation.launcher

import android.os.SystemClock
import org.json.JSONObject

/** Render-only events from the local service. No commands, credentials or UI text are executed here. */
internal object StationActions {
    val live = ActionLedger()
    private val toolName = Regex("[a-z][a-z0-9_]{0,47}")
    private val keys = setOf("UP", "DOWN", "LEFT", "RIGHT", "BACK", "HOME", "OK", "SEARCH",
        "MENU", "PLAY", "PAUSE", "PLAY_PAUSE", "STOP", "NEXT", "PREV", "MUTE", "VOL_UP", "VOL_DOWN")
    private val apps = setOf("YouTube", "SmartTube", "Настройки", "Кинопоиск", "Маркет",
        "Радио", "Яндекс Музыка", "Spotify", "SoundCloud", "TIDAL", "Qobuz")
    private val safeLabel = Regex("[А-Яа-яЁёA-Za-z0-9 +,.«»—–-]{1,58}")
    private val safeRow = Regex("[.rgbcyw]{1,64}")
    private val roles = PixelCast.Role.values().associateBy { it.name }

    fun receive(event: JSONObject) {
        val id = event.optLong("id", -1)
        if (id < 0) return
        val now = SystemClock.elapsedRealtime()
        when (event.optString("phase")) {
            "start" -> {
                val tool = event.optString("tool")
                if (!toolName.matches(tool)) return
                val role = roles[event.optString("role")]?.takeUnless { it == PixelCast.Role.ALICE }
                    ?: PixelCast.Role.SYSTEM
                val label = event.optString("label").takeIf { safeLabel.matches(it) } ?: "Выполняю команду"
                val target = when (tool) {
                    "remote_control" -> event.optString("key").takeIf { it in keys }
                    "launch_app", "manage_apps", "play_video", "music_control" ->
                        event.optString("app").takeIf { it in apps }
                    else -> null
                }
                val rows = event.optJSONArray("rows")?.takeIf { it.length() in 1..64 }?.let { a ->
                    List(a.length()) { a.optString(it) }.takeIf { list ->
                        list.all { safeRow.matches(it) && it.length == list.first().length }
                    }
                }.orEmpty()
                fun point(name: String) = event.optDouble(name).toFloat().takeIf { it in 0f..1f }
                live.begin(StationStep(id, if (target == null) tool else "$tool $target", label,role,now,
                    point("x"),point("y"),rows,event.optString("subject")=="drone"))
            }
            "done", "error" -> live.finish(id, now, event.optString("phase")=="error")
            else -> return
        }
        LiveOrbState.notifyListenersDebounced()
    }
}
