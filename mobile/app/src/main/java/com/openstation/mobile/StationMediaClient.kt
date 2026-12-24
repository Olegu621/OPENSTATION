package com.openstation.mobile

import android.os.Handler
import android.os.Looper
import android.util.Log
import okhttp3.Call
import okhttp3.Callback
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import org.json.JSONObject
import java.io.IOException
import java.util.concurrent.TimeUnit

/**
 * Native bridge to the station daemon.
 *
 * The web panel already speaks to the same endpoints; this class keeps a
 * WebSocket open while the media notification/service is alive so the player
 * state arrives without polling. Every callback is delivered on the main thread.
 */
class StationMediaClient(
    private val listener: Listener,
) {
    interface Listener {
        fun onStationState(music: StationMusic, assistant: StationAssistant?)
        fun onStationMeta(meta: StationMeta)
        fun onConnectionChanged(connected: Boolean)
        fun onAssistantEvent(state: String, text: String?)
        fun onCommandResult(command: String, ok: Boolean)
    }

    private val mainHandler = Handler(Looper.getMainLooper())
    private val jsonType = "application/json; charset=utf-8".toMediaType()

    // A WebSocket lives much longer than a normal call: it must not inherit
    // the HTTP call timeout, otherwise OkHttp would close it every few seconds.
    private val wsHttp = OkHttpClient.Builder()
        .connectTimeout(5, TimeUnit.SECONDS)
        .readTimeout(0, TimeUnit.MILLISECONDS)
        .callTimeout(0, TimeUnit.MILLISECONDS)
        .pingInterval(20, TimeUnit.SECONDS)
        .build()

    private val http = OkHttpClient.Builder()
        .connectTimeout(5, TimeUnit.SECONDS)
        .readTimeout(8, TimeUnit.SECONDS)
        .callTimeout(12, TimeUnit.SECONDS)
        .build()

    @Volatile private var baseUrl: String = ""
    @Volatile private var running = false
    private var socket: WebSocket? = null
    private var retryAttempt = 0
    private var knownAssistant: StationAssistant? = null
    private var lastMeta = StationMeta()

    // Guard against a late reconnect from a previous station address.
    private var generation = 0

    fun connect(url: String) {
        val normalized = url.trimEnd('/')
        if (normalized.isEmpty()) return
        if (running && normalized == baseUrl) return
        baseUrl = normalized
        running = true
        retryAttempt = 0
        generation++
        lastMeta = StationMeta()
        closeSocket()
        openSocket(generation)
        fetchStatus(generation)
    }

    fun disconnect() {
        running = false
        generation++
        mainHandler.removeCallbacksAndMessages(null)
        closeSocket()
        notifyConnection(false)
    }

    /** Dispatches a transport/like action using the OpenStation 2.0 provider rules. */
    fun performMusicAction(action: String, music: StationMusic) {
        when (val plan = MusicActionRouter.plan(action, music)) {
            is MusicActionPlan.Post -> post(plan.path, plan.body, plan.command)
            is MusicActionPlan.ToggleRadioFavorite -> toggleRadioFavorite(plan.trackId)
            null -> Unit
        }
    }

    fun playMyWave(mood: String = "any") {
        post("/api/music/command", JSONObject()
            .put("cmd", "play_my_wave")
            .put("mood", mood)
            .put("openUi", false), "music")
    }

    fun seekTo(positionMs: Long) {
        post("/api/music/command", JSONObject()
            .put("cmd", "music_action")
            .put("action", "SEEK_TO")
            .put("positionMs", positionMs.coerceAtLeast(0L)), "music")
    }

    fun setVolume(percent: Int) {
        post("/api/audio/volume", JSONObject()
            .put("percent", percent.coerceIn(0, 100)), "volume")
    }

    /**
     * The station UI sends {cmd:"mute_toggle"} on the live WebSocket and falls
     * back to PATCHing config.audio.micMuted via /api/config.
     */
    fun toggleMicrophone() {
        val ws = socket
        if (ws != null) {
            val sent = try {
                ws.send("{\"cmd\":\"mute_toggle\"}")
            } catch (_: Exception) {
                false
            }
            if (sent) return
        }
        post("/api/config", JSONObject().put(
            "audio",
            JSONObject().put("micMuted", !lastMeta.micMuted),
        ), "mic")
    }

    fun toggleAssistant() {
        if (knownAssistant?.isBusy == true) stopAssistant() else startAssistant()
    }

    fun startAssistant() {
        post("/api/assistant/trigger", JSONObject().put("reason", "mobile"), "assistant")
    }

    fun stopAssistant() {
        post("/api/assistant/stop", JSONObject(), "assistant")
    }

    private fun openSocket(gen: Int) {
        if (!running || gen != generation) return
        val wsUrl = baseUrl
            .replaceFirst("https://", "wss://")
            .replaceFirst("http://", "ws://") + "/ws"
        val request = try {
            Request.Builder().url(wsUrl).build()
        } catch (e: Exception) {
            Log.w(TAG, "Bad WebSocket URL: $wsUrl", e)
            scheduleReconnect(gen)
            return
        }
        socket = wsHttp.newWebSocket(request, object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) {
                if (!running || gen != generation) {
                    webSocket.close(1000, "stale connection")
                    return
                }
                retryAttempt = 0
                notifyConnection(true)
            }

            override fun onMessage(webSocket: WebSocket, text: String) {
                if (!running || gen != generation) return
                handleMessage(text)
            }

            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) {
                Log.w(TAG, "WebSocket failed: ${t.message}")
                notifyConnection(false)
                scheduleReconnect(gen)
            }

            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) {
                notifyConnection(false)
                scheduleReconnect(gen)
            }
        })
    }

    private fun handleMessage(text: String) {
        try {
            val msg = JSONObject(text)
            when (msg.optString("type")) {
                "telemetry" -> {
                    val data = msg.optJSONObject("data") ?: return
                    updateMeta(data)
                    val music = StationMusic.fromJson(data.optJSONObject("music")) ?: return
                    val assistant = StationAssistant.fromJson(data.optJSONObject("assistant"))
                    if (assistant != null) knownAssistant = assistant
                    mainHandler.post { listener.onStationState(music, assistant) }
                }
                "assistant_event" -> {
                    val state = msg.optString("state", "idle")
                    val active = state != "idle" && state != "error"
                    knownAssistant = StationAssistant(state, active)
                    val textOut = msg.optString("text", "").ifBlank { null }
                    mainHandler.post { listener.onAssistantEvent(state, textOut) }
                }
            }
        } catch (e: Exception) {
            Log.w(TAG, "Cannot parse WS message", e)
        }
    }

    private fun fetchStatus(gen: Int) {
        val request = Request.Builder().url("$baseUrl/api/status").build()
        http.newCall(request).enqueue(object : Callback {
            override fun onFailure(call: Call, e: IOException) {
                // The socket will reconnect and deliver telemetry; no need to spam.
                Log.d(TAG, "Status fetch failed: ${e.message}")
            }

            override fun onResponse(call: Call, response: Response) {
                response.use {
                    if (!it.isSuccessful || gen != generation) return
                    try {
                        val root = JSONObject(it.body?.string().orEmpty())
                        updateMeta(root)
                        val music = StationMusic.fromJson(root.optJSONObject("music")) ?: return
                        val assistant = StationAssistant.fromJson(root.optJSONObject("assistant"))
                        if (assistant != null) knownAssistant = assistant
                        mainHandler.post { listener.onStationState(music, assistant) }
                    } catch (e: Exception) {
                        Log.w(TAG, "Cannot parse /api/status", e)
                    }
                }
            }
        })
    }

    private fun updateMeta(root: JSONObject) {
        var meta = lastMeta
        root.optString("firmwareVersion").takeIf { it.isNotBlank() }?.let {
            if (it != meta.firmwareVersion) meta = meta.copy(firmwareVersion = it)
        }
        root.optString("device").takeIf { it.isNotBlank() }?.let {
            if (it != meta.stationName) meta = meta.copy(stationName = it)
        }
        root.optJSONObject("audio")?.let { audio ->
            if (audio.has("volumePercent")) {
                val pct = audio.optInt("volumePercent", -1)
                if (pct in 0..100 && pct != meta.volumePercent) {
                    meta = meta.copy(volumePercent = pct)
                }
            }
            if (audio.has("micHardwareMuted")) {
                val muted = audio.optBoolean("micHardwareMuted", false)
                if (muted != meta.micHardwareMuted) {
                    meta = meta.copy(micHardwareMuted = muted)
                }
            }
        }
        root.optJSONObject("config")?.optJSONObject("audio")?.let { audioCfg ->
            if (audioCfg.has("micMuted")) {
                val muted = audioCfg.optBoolean("micMuted", false)
                if (muted != meta.micMuted) {
                    meta = meta.copy(micMuted = muted)
                }
            }
        }
        if (meta != lastMeta) {
            lastMeta = meta
            mainHandler.post { listener.onStationMeta(meta) }
        }
    }

    private fun toggleRadioFavorite(trackId: String) {
        val request = try {
            Request.Builder().url("$baseUrl/api/radio/state").build()
        } catch (_: Exception) {
            listener.onCommandResult("music", false)
            return
        }
        http.newCall(request).enqueue(object : Callback {
            override fun onFailure(call: Call, e: IOException) {
                mainHandler.post { listener.onCommandResult("music", false) }
            }

            override fun onResponse(call: Call, response: Response) {
                response.use {
                    if (!it.isSuccessful) {
                        mainHandler.post { listener.onCommandResult("music", false) }
                        return
                    }
                    val root = try {
                        JSONObject(it.body?.string().orEmpty())
                    } catch (_: Exception) {
                        null
                    }
                    val lastId = root?.optString("lastStationId", "").orEmpty()
                    val id = if (trackId.startsWith("radio:")) {
                        trackId.substring("radio:".length)
                    } else {
                        lastId
                    }
                    if (root == null || id.isBlank()) {
                        mainHandler.post { listener.onCommandResult("music", false) }
                        return
                    }
                    var favorite = false
                    val stations = root.optJSONArray("stations")
                    if (stations != null) {
                        for (i in 0 until stations.length()) {
                            val st = stations.optJSONObject(i) ?: continue
                            if (st.optString("id") == id) {
                                favorite = st.optBoolean("favorite", false)
                                break
                            }
                        }
                    }
                    post(
                        "/api/radio/stations",
                        JSONObject()
                            .put("action", "favorite")
                            .put("id", id)
                            .put("favorite", !favorite),
                        "music",
                    )
                }
            }
        })
    }

    private fun post(path: String, body: JSONObject, command: String) {
        if (baseUrl.isEmpty()) {
            listener.onCommandResult(command, false)
            return
        }
        val request = Request.Builder()
            .url(baseUrl + path)
            .post(body.toString().toRequestBody(jsonType))
            .build()
        http.newCall(request).enqueue(object : Callback {
            override fun onFailure(call: Call, e: IOException) {
                Log.w(TAG, "POST $path failed: ${e.message}")
                mainHandler.post { listener.onCommandResult(command, false) }
            }

            override fun onResponse(call: Call, response: Response) {
                val ok = response.use {
                    if (!it.isSuccessful) return@use false
                    val text = it.body?.string().orEmpty()
                    text.isBlank() || !text.contains("\"ok\":false")
                }
                mainHandler.post { listener.onCommandResult(command, ok) }
            }
        })
    }

    private fun scheduleReconnect(gen: Int) {
        if (!running || gen != generation) return
        retryAttempt = (retryAttempt + 1).coerceAtMost(5)
        val delay = when (retryAttempt) {
            1 -> 1_000L
            2 -> 2_000L
            3 -> 5_000L
            4 -> 10_000L
            else -> 20_000L
        }
        mainHandler.postDelayed({
            if (running && gen == generation) {
                closeSocket()
                openSocket(gen)
            }
        }, delay)
    }

    private fun notifyConnection(connected: Boolean) {
        mainHandler.post { listener.onConnectionChanged(connected) }
    }

    private fun closeSocket() {
        try {
            socket?.close(1000, "service stop")
        } catch (_: Exception) {
        }
        socket = null
    }

    companion object {
        private const val TAG = "StationMediaClient"
    }
}
