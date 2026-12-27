package com.openstation.mobile

import org.json.JSONObject
import java.util.ArrayDeque

/** Preserve ordering of taps on the slower Bluetooth link without queuing a request per animation frame. */
internal class RemoteInputQueue(
    private val now: () -> Long,
    private val send: (String, String, () -> Unit) -> Unit,
) {
    private data class Input(val cmd: String, val body: JSONObject, val time: Long)
    private val pending = ArrayDeque<Input>()
    private var sending = false
    private var generation = 0

    @Synchronized
    fun clear() {
        pending.clear()
        sending = false
        generation++
    }

    @Synchronized
    fun offer(obj: JSONObject): Boolean {
        val cmd = obj.optString("cmd")
        val body = JSONObject()
        val previous = pending.peekLast()?.takeIf { it.cmd == cmd && now() - it.time < 250 }
        when (cmd) {
            "key" -> {
                val action = obj.optString("action")
                if (action.isBlank()) return false
                body.put("action", action)
            }
            "mouse_move" -> {
                for (axis in listOf("dx", "dy")) {
                    body.put(axis, obj.optInt(axis, 0) + (previous?.body?.optInt(axis, 0) ?: 0))
                }
            }
            "mouse_scroll" -> body.put("scroll", obj.optInt("dy", 0) + (previous?.body?.optInt("scroll", 0) ?: 0))
            "mouse_click" -> body.put("click", true).put("button", obj.optInt("button", 0))
                .put("count", obj.optInt("count", 1))
            else -> return false
        }
        if (previous != null && (cmd == "mouse_move" || cmd == "mouse_scroll")) pending.removeLast()
        if (pending.size >= 12) return false
        pending.add(Input(cmd, body, now()))
        pump()
        return true
    }

    private fun pump() {
        if (sending) return
        while (pending.isNotEmpty()) {
            val next = pending.removeFirst()
            // Never play a backlog of old taps after a network stall.
            if (now() - next.time > 1200) continue
            sending = true
            val session = generation
            val path = if (next.cmd == "key") "/api/remote/key" else "/api/remote/mouse"
            send(path, next.body.toString()) {
                synchronized(this) {
                    if (generation == session) {
                        sending = false
                        pump()
                    }
                }
            }
            break
        }
    }
}
