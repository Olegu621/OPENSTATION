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
        if (applyEvent(live, event, SystemClock.elapsedRealtime())) LiveOrbState.notifyListenersDebounced()
    }

    internal fun applyEvent(ledger: ActionLedger, event: JSONObject, now: Long): Boolean {
        val id = event.optLong("id", -1)
        if (id < 0) return false
        when (val phase = event.optString("phase")) {
            "start" -> {
                val tool = event.optString("tool")
                if (!toolName.matches(tool)) return false
                val role = roles[event.optString("role")]?.takeUnless { it == PixelCast.Role.ALICE }
                    ?: PixelCast.Role.SYSTEM
                val label = event.optString("label").takeIf { safeLabel.matches(it) } ?: "Выполняю команду"
                val target = when (tool) {
                    "remote_control" -> event.optString("key").takeIf { it in keys }
                    "launch_app", "manage_apps", "play_video", "music_control" ->
                        event.optString("app").takeIf { it in apps }
                    else -> null
                }
                val drawing = role == PixelCast.Role.ARTIST && (tool == "draw_tv" || tool == "draw_led_icon")
                val rows = event.optJSONArray("rows")?.takeIf { drawing && it.length() in 1..64 }?.let { a ->
                    List(a.length()) { a.optString(it) }.takeIf { list ->
                        list.all { safeRow.matches(it) && it.length == list.first().length }
                    }
                }.orEmpty()
                // Only real input actions can aim at the screen. A partial target
                // must never create a button press at a fallback coordinate.
                val x = event.optDouble("x").toFloat()
                val y = event.optDouble("y").toFloat()
                val aimed = (tool == "remote_control" || tool == "type_text") && x in 0f..1f && y in 0f..1f
                val limit = if (tool == "run_agent")
                    event.optLong("pendingMs", 30_000L).coerceIn(5_000L, 120_000L)
                else 30_000L
                ledger.begin(StationStep(id, if (target == null) tool else "$tool $target", label, role, now,
                    if (aimed) x else null, if (aimed) y else null, rows,
                    drawing && event.optString("subject") == "drone", pendingMs = limit))
            }
            "done", "error" -> if (event.optBoolean("cancelled", false)) ledger.cancel(id)
                else ledger.finish(id, now, phase == "error")
            else -> return false
        }
        return true
    }
}
