package com.openstation.mobile

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.util.Base64
import android.util.Log
import okhttp3.MediaType.Companion.toMediaTypeOrNull
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.util.concurrent.CopyOnWriteArraySet
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * App-wide zero-config connection engine for OpenStation Mobile.
 *
 * Automatically discovers and connects to the user's OpenStation Max via Bluetooth
 * (even on a brand-new freshly flashed station with no Wi-Fi!) and seamlessly upgrades
 * bulk HTTP + WebSocket traffic to LAN Wi-Fi whenever the phone and station share a network,
 * while keeping Bluetooth alive for instant failover and Wi-Fi provisioning.
 */
class StationTransportManager private constructor(context: Context) {

    enum class TransportMode {
        DISCONNECTED,
        SEARCHING,
        BLUETOOTH,
        WIFI,
        BLUETOOTH_AND_WIFI,
    }

    data class ConnectionSnapshot(
        val mode: TransportMode,
        val stationName: String,
        val firmware: String,
        val btAddress: String,
        val btTransport: String,
        val lanBaseUrl: String,
        val wifiConnected: Boolean,
        val wifiSsid: String,
        val wifiIp: String,
        val statusHint: String,
    ) {
        val isConnected: Boolean
            get() = mode == TransportMode.BLUETOOTH ||
                mode == TransportMode.WIFI ||
                mode == TransportMode.BLUETOOTH_AND_WIFI

        val hasLan: Boolean
            get() = mode == TransportMode.WIFI || mode == TransportMode.BLUETOOTH_AND_WIFI
    }

    data class ApiResult(
        val status: Int,
        val contentType: String,
        val body: String,
        val isBase64: Boolean,
    )

    interface Listener {
        fun onTransportStateChanged(snapshot: ConnectionSnapshot)
        fun onTelemetryMessage(rawWsJson: String)
        fun onDiscoveredBtStation(station: BluetoothStationClient.DiscoveredBtStation) {}
    }

    private val appCtx = context.applicationContext
    private val mainHandler = Handler(Looper.getMainLooper())
    private val store = StationStore(appCtx)
    val btClient = BluetoothStationClient(appCtx)

    private val listeners = CopyOnWriteArraySet<Listener>()
    private val workerPool = Executors.newCachedThreadPool { r ->
        Thread(r, "OsmTransport").apply { isDaemon = true }
    }
    private val scheduler: ScheduledExecutorService = Executors.newSingleThreadScheduledExecutor { r ->
        Thread(r, "OsmPoll").apply { isDaemon = true }
    }

    private val http = OkHttpClient.Builder()
        .connectTimeout(2500, TimeUnit.MILLISECONDS)
        .readTimeout(12, TimeUnit.SECONDS)
        .callTimeout(18, TimeUnit.SECONDS)
        .build()

    private val longHttp = http.newBuilder()
        .connectTimeout(3500, TimeUnit.MILLISECONDS)
        .readTimeout(30, TimeUnit.SECONDS)
        .callTimeout(35, TimeUnit.SECONDS)
        .build()

    private val wsHttp = http.newBuilder()
        .connectTimeout(3500, TimeUnit.MILLISECONDS)
        .readTimeout(0, TimeUnit.MILLISECONDS)
        .callTimeout(0, TimeUnit.MILLISECONDS)
        .pingInterval(20, TimeUnit.SECONDS)
        .build()

    private val connectingBt = AtomicBoolean(false)
    private val autoConnectActive = AtomicBoolean(false)
    private var mdns: MdnsDiscovery? = null
    private var lanWebSocket: WebSocket? = null
    private var btPollFuture: ScheduledFuture<*>? = null

    @Volatile private var btConnected = false
    @Volatile private var lanVerified = false
    @Volatile private var lanBaseUrl = ""
    @Volatile private var stationName = "OpenStation Max"
    @Volatile private var firmware = ""
    @Volatile private var wifiConnected = false
    @Volatile private var wifiSsid = ""
    @Volatile private var wifiIp = ""
    @Volatile private var statusHint = "Ищем станцию по Bluetooth и Wi-Fi…"
    @Volatile private var lastMicMuted = false

    init {
        btClient.listener = object : BluetoothStationClient.Listener {
            override fun onBtStationDiscovered(station: BluetoothStationClient.DiscoveredBtStation) {
                listeners.forEach { it.onDiscoveredBtStation(station) }
                if (autoConnectActive.get() && !btConnected && connectingBt.compareAndSet(false, true)) {
                    statusHint = "Найдена ${station.name} · подключаемся по Bluetooth…"
                    publishSnapshot()
                    workerPool.execute {
                        try {
                            val ok = btClient.connectDiscoveredBlocking(station)
                            if (!ok && autoConnectActive.get() && !btConnected) {
                                btClient.startDiscovery()
                            }
                        } finally {
                            connectingBt.set(false)
                        }
                    }
                }
            }

            override fun onBtConnected(address: String, name: String, transportKind: String) {
                btConnected = true
                stationName = name.ifBlank { stationName }
                statusHint = "Подключено по Bluetooth ($transportKind)"
                publishSnapshot()
                workerPool.execute {
                    syncHelloOverBluetooth()
                    ensureTelemetryStream()
                }
            }

            override fun onBtDisconnected(reason: String) {
                btConnected = false
                if (!lanVerified) {
                    statusHint = "Связь Bluetooth потеряна · переподключаемся…"
                }
                publishSnapshot()
                ensureTelemetryStream()
                if (autoConnectActive.get()) {
                    mainHandler.postDelayed({
                        if (autoConnectActive.get() && !btConnected) {
                            startAutoConnect()
                        }
                    }, 1500L)
                }
            }
        }
    }

    fun addListener(l: Listener) {
        listeners.add(l)
        l.onTransportStateChanged(snapshot())
    }

    fun removeListener(l: Listener) {
        listeners.remove(l)
    }

    fun snapshot(): ConnectionSnapshot {
        val mode = when {
            btConnected && lanVerified -> TransportMode.BLUETOOTH_AND_WIFI
            btConnected -> TransportMode.BLUETOOTH
            lanVerified -> TransportMode.WIFI
            autoConnectActive.get() || connectingBt.get() -> TransportMode.SEARCHING
            else -> TransportMode.DISCONNECTED
        }
        return ConnectionSnapshot(
            mode = mode,
            stationName = stationName,
            firmware = firmware,
            btAddress = btClient.connectedAddress,
            btTransport = btClient.connectedKind,
            lanBaseUrl = if (lanVerified) lanBaseUrl else "",
            wifiConnected = wifiConnected,
            wifiSsid = wifiSsid,
            wifiIp = wifiIp,
            statusHint = statusHint,
        )
    }

    /**
     * Starts zero-config parallel auto-discovery & auto-connection:
     *   1. Saved Bluetooth MAC fast reconnect
     *   2. Live BLE + Classic Bluetooth scan for any OpenStation Max (works right after fresh flash!)
     *   3. Saved LAN IP probe + mDNS LAN scan
     */
    fun startAutoConnect(explicitBaseUrl: String? = null, explicitBtAddress: String? = null) {
        autoConnectActive.set(true)
        if (!btConnected && !lanVerified) {
            statusHint = if (!btClient.isAdapterEnabled()) {
                "Включите Bluetooth для автоподключения без Wi-Fi или дождитесь поиска в сети…"
            } else if (!BluetoothStationClient.hasPermissions(appCtx)) {
                "Разрешите доступ к Bluetooth для автоподключения к станции…"
            } else {
                "Ищем станцию по Bluetooth и Wi-Fi…"
            }
            publishSnapshot()
        }

        // 1. Explicit or saved LAN URL probe in parallel
        val candidateLan = explicitBaseUrl?.trim()?.trimEnd('/').orEmpty()
            .ifEmpty { store.current()?.baseUrl.orEmpty() }
        if (candidateLan.isNotEmpty()) {
            workerPool.execute { probeAndActivateLan(candidateLan) }
        }

        // 2. Explicit or saved Bluetooth MAC fast reconnect + live BLE/Classic scan
        if (BluetoothStationClient.hasPermissions(appCtx) && btClient.isAdapterEnabled()) {
            val targetBt = explicitBtAddress?.trim()?.uppercase().orEmpty()
                .ifEmpty { store.current()?.btAddress.orEmpty() }
                .ifEmpty { store.lastBtAddress() }

            if (!btConnected) {
                if (targetBt.isNotEmpty() && connectingBt.compareAndSet(false, true)) {
                    workerPool.execute {
                        try {
                            val ok = btClient.connectByAddress(targetBt, store.current()?.displayName ?: "OpenStation Max")
                            if (!ok && !btConnected) {
                                btClient.startDiscovery()
                            }
                        } finally {
                            connectingBt.set(false)
                        }
                    }
                } else {
                    btClient.startDiscovery()
                }
            }
        }

        // 3. mDNS LAN discovery in parallel if LAN isn't verified yet
        if (!lanVerified && explicitBaseUrl.isNullOrBlank()) {
            mainHandler.post {
                try {
                    mdns?.stop()
                    mdns = MdnsDiscovery(
                        context = appCtx,
                        onFound = { found ->
                            if (!lanVerified) {
                                val url = try {
                                    StationAddress.parse(found.host, found.port).baseUrl
                                } catch (_: Throwable) {
                                    ""
                                }
                                if (url.isNotEmpty()) {
                                    workerPool.execute { probeAndActivateLan(url) }
                                }
                            }
                        },
                        onFinished = {},
                    ).also { it.start(6000L) }
                } catch (_: Throwable) {}
            }
        }
    }

    fun connectToExplicitStation(baseUrl: String?, btAddress: String?, name: String?) {
        autoConnectActive.set(true)
        if (!name.isNullOrBlank()) stationName = name
        if (!baseUrl.isNullOrBlank()) {
            lanVerified = false
            lanBaseUrl = baseUrl.trim().trimEnd('/')
            closeLanWebSocket()
        }
        if (!btAddress.isNullOrBlank() && btClient.connectedAddress != btAddress.trim().uppercase()) {
            btClient.disconnect()
            btConnected = false
        }
        publishSnapshot()
        startAutoConnect(explicitBaseUrl = baseUrl, explicitBtAddress = btAddress)
    }

    fun refreshWifiAndLanStateAsync() {
        workerPool.execute {
            if (btConnected) {
                syncHelloOverBluetooth()
            } else if (lanVerified && lanBaseUrl.isNotEmpty()) {
                probeAndActivateLan(lanBaseUrl)
            }
        }
    }

    fun onStationWifiConfigured(ssid: String, ip: String) {
        wifiConnected = ip.isNotBlank() || ssid.isNotBlank()
        if (ssid.isNotBlank()) wifiSsid = ssid
        if (ip.isNotBlank()) {
            wifiIp = ip
            val newUrl = "http://$ip:8080"
            rememberCurrentStation(newUrl)
            workerPool.execute { probeAndActivateLan(newUrl) }
        }
        publishSnapshot()
    }

    private fun syncHelloOverBluetooth() {
        val resp = btClient.executeRpc("GET", "/api/bt/hello", timeoutMs = 6000L) ?: return
        if (resp.status != 200) return
        try {
            val j = JSONObject(resp.body)
            val dev = j.optString("device").trim()
            val fw = j.optString("firmwareVersion").trim()
            if (dev.isNotEmpty()) stationName = dev
            if (fw.isNotEmpty()) firmware = fw

            val wifi = j.optJSONObject("wifi")
            if (wifi != null) {
                wifiConnected = wifi.optBoolean("connected", false)
                wifiSsid = wifi.optString("ssid", "")
                wifiIp = wifi.optString("ip", "")
            }
            val advertisedLan = j.optString("lanUrl").trim().trimEnd('/')
            rememberCurrentStation(advertisedLan)
            publishSnapshot()

            if (advertisedLan.isNotEmpty()) {
                probeAndActivateLan(advertisedLan)
            }
        } catch (t: Throwable) {
            Log.w(TAG, "syncHelloOverBluetooth parse error: ${t.message}")
        }
    }

    private fun probeAndActivateLan(candidateUrl: String): Boolean {
        val clean = candidateUrl.trim().trimEnd('/')
        if (clean.isEmpty()) return false
        return try {
            val address = StationAddress.parse(clean, StationAddress.DEFAULT_PORT)
            val info = StationProbe.probe(address)
            lanBaseUrl = address.baseUrl
            lanVerified = true
            if (info.device.isNotBlank()) stationName = info.device
            if (info.firmware.isNotBlank()) firmware = info.firmware
            if (info.ip.isNotBlank()) {
                wifiIp = info.ip
                wifiConnected = true
            }
            // Refresh Wi-Fi SSID if /api/wifi/status is available on v2.0.22+
            try {
                val wResp = executeLanHttp("GET", "/api/wifi/status", "application/json", "", false)
                if (wResp != null && wResp.status == 200) {
                    val wj = JSONObject(wResp.body)
                    if (wj.optBoolean("ok")) {
                        wifiConnected = wj.optBoolean("connected", wifiConnected)
                        wifiSsid = wj.optString("ssid", wifiSsid)
                        val wip = wj.optString("ip")
                        if (wip.isNotBlank()) wifiIp = wip
                    }
                }
            } catch (_: Throwable) {}

            rememberCurrentStation(address.baseUrl)
            statusHint = if (btConnected) {
                "Подключено: Bluetooth + Wi-Fi (${address.host})"
            } else {
                "Подключено по Wi-Fi (${address.host})"
            }
            publishSnapshot()
            ensureTelemetryStream()
            true
        } catch (_: Throwable) {
            if (lanBaseUrl == clean) {
                lanVerified = false
                publishSnapshot()
                ensureTelemetryStream()
            }
            false
        }
    }

    private fun rememberCurrentStation(urlCandidate: String) {
        val addr = if (urlCandidate.isNotBlank()) {
            try { StationAddress.parse(urlCandidate, StationAddress.DEFAULT_PORT) } catch (_: Throwable) { null }
        } else if (lanBaseUrl.isNotBlank()) {
            try { StationAddress.parse(lanBaseUrl, StationAddress.DEFAULT_PORT) } catch (_: Throwable) { null }
        } else {
            null
        }
        val btAddr = btClient.connectedAddress
        if (addr == null && btAddr.isBlank()) return
        store.remember(
            Station(
                address = addr,
                btAddress = btAddr,
                name = stationName,
                firmware = firmware,
                lastSeen = System.currentTimeMillis(),
            )
        )
    }

    // --- Unified API Execution (LAN Fast-Path + Bluetooth Zero-Config Fallback) ---

    fun executeApi(
        method: String,
        pathWithQuery: String,
        contentType: String = "application/json",
        body: String = "",
        isBase64: Boolean = false,
    ): ApiResult {
        val cleanPath = if (pathWithQuery.startsWith("/")) pathWithQuery else "/$pathWithQuery"

        // Note: Wi-Fi connect/forget may momentarily bounce the station's Wi-Fi interface!
        // Always prefer Bluetooth for `/api/wifi/connect` when Bluetooth is connected so the
        // response arrives reliably even while the station switches routers!
        val preferBtForWifiSwitch = btConnected && cleanPath.startsWith("/api/wifi/connect")

        if (!preferBtForWifiSwitch && lanVerified && lanBaseUrl.isNotEmpty()) {
            val lanRes = executeLanHttp(method, cleanPath, contentType, body, isBase64)
            if (lanRes != null) return lanRes
            // LAN dropped (e.g. router changed or Wi-Fi switched): fail over to Bluetooth immediately!
            lanVerified = false
            closeLanWebSocket()
            publishSnapshot()
            ensureTelemetryStream()
        }

        if (btConnected) {
            val timeoutMs = when {
                cleanPath.startsWith("/api/wifi/connect") -> 28_000L
                cleanPath.startsWith("/api/wifi/scan") -> 20_000L
                cleanPath.startsWith("/api/assistant/") -> 25_000L
                else -> 14_000L
            }
            val btRes = btClient.executeRpc(method, cleanPath, contentType, body, isBase64, timeoutMs)
            if (btRes != null) {
                return ApiResult(btRes.status, btRes.contentType, btRes.body, btRes.isBase64)
            }
        }

        // Last-chance LAN attempt if lanBaseUrl is known
        if (lanBaseUrl.isNotEmpty()) {
            val lanRes = executeLanHttp(method, cleanPath, contentType, body, isBase64)
            if (lanRes != null) {
                lanVerified = true
                publishSnapshot()
                ensureTelemetryStream()
                return lanRes
            }
        }

        return ApiResult(
            status = 503,
            contentType = "application/json",
            body = """{"ok":false,"error":"Нет связи со станцией (ищем по Bluetooth и Wi-Fi…)"}""",
            isBase64 = false,
        )
    }

    fun executeApiAsync(
        method: String,
        pathWithQuery: String,
        contentType: String = "application/json",
        body: String = "",
        isBase64: Boolean = false,
        onDone: (ApiResult) -> Unit,
    ) {
        workerPool.execute {
            val res = executeApi(method, pathWithQuery, contentType, body, isBase64)
            onDone(res)
        }
    }

    /** Fetches static UI assets from LAN when verified so post-OTA Web UI updates appear live. */
    fun fetchLanStaticAsset(path: String): Pair<String, ByteArray>? {
        if (!lanVerified || lanBaseUrl.isEmpty()) return null
        val clean = if (path.startsWith("/")) path else "/$path"
        val req = try {
            Request.Builder()
                .url("$lanBaseUrl$clean")
                .get()
                .build()
        } catch (_: Throwable) {
            return null
        }
        return try {
            http.newCall(req).execute().use { resp ->
                if (!resp.isSuccessful) return null
                val ct = resp.header("Content-Type").orEmpty()
                val bytes = resp.body?.bytes() ?: return null
                ct to bytes
            }
        } catch (_: Throwable) {
            null
        }
    }

    private fun executeLanHttp(
        method: String,
        pathWithQuery: String,
        contentType: String,
        body: String,
        isBase64: Boolean,
    ): ApiResult? {
        val base = lanBaseUrl
        if (base.isEmpty()) return null
        val upper = method.uppercase()
        val client = if (pathWithQuery.startsWith("/api/wifi/") ||
            pathWithQuery.startsWith("/api/apps/upload") ||
            pathWithQuery.startsWith("/api/assistant/")
        ) longHttp else http

        return try {
            val builder = Request.Builder().url("$base$pathWithQuery")
            if (upper == "POST" || upper == "PUT" || upper == "PATCH") {
                val rawBytes = if (isBase64) {
                    Base64.decode(body, Base64.DEFAULT)
                } else {
                    body.toByteArray(Charsets.UTF_8)
                }
                val media = contentType.ifBlank { "application/json; charset=utf-8" }.toMediaTypeOrNull()
                builder.method(upper, rawBytes.toRequestBody(media))
            } else if (upper == "DELETE") {
                builder.delete()
            } else {
                builder.get()
            }

            client.newCall(builder.build()).execute().use { resp ->
                val ct = resp.header("Content-Type")?.trim().orEmpty().ifEmpty { "application/json" }
                val stream = resp.body?.byteStream()
                val out = ByteArrayOutputStream()
                if (stream != null) {
                    val buf = ByteArray(8192)
                    var tot = 0
                    while (tot < 2 * 1024 * 1024) {
                        val n = stream.read(buf)
                        if (n < 0) break
                        out.write(buf, 0, n)
                        tot += n
                    }
                }
                val bytes = out.toByteArray()
                val isText = ct.startsWith("application/json", ignoreCase = true) ||
                    ct.startsWith("text/", ignoreCase = true) ||
                    ct.contains("javascript", ignoreCase = true) ||
                    ct.contains("svg", ignoreCase = true)
                if (isText) {
                    ApiResult(resp.code, ct, String(bytes, Charsets.UTF_8), false)
                } else {
                    ApiResult(resp.code, ct, Base64.encodeToString(bytes, Base64.NO_WRAP), true)
                }
            }
        } catch (_: Throwable) {
            null
        }
    }

    // --- Live Telemetry Stream (Real LAN WebSocket OR Bluetooth Status Poller) ---

    @Synchronized
    private fun ensureTelemetryStream() {
        if (lanVerified && lanBaseUrl.isNotEmpty()) {
            stopBtPollingLocked()
            if (lanWebSocket == null) {
                openLanWebSocketLocked(lanBaseUrl)
            }
        } else if (btConnected) {
            closeLanWebSocketLocked()
            startBtPollingLocked()
        } else {
            closeLanWebSocketLocked()
            stopBtPollingLocked()
        }
    }

    private fun openLanWebSocketLocked(base: String) {
        val wsUrl = base
            .replaceFirst("https://", "wss://")
            .replaceFirst("http://", "ws://") + "/ws"
        val req = try {
            Request.Builder().url(wsUrl).build()
        } catch (_: Throwable) {
            return
        }
        lanWebSocket = wsHttp.newWebSocket(req, object : WebSocketListener() {
            override fun onMessage(webSocket: WebSocket, text: String) {
                inspectStatusTelemetry(text)
                listeners.forEach { it.onTelemetryMessage(text) }
            }

            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) {
                synchronized(this@StationTransportManager) {
                    if (lanWebSocket === webSocket) lanWebSocket = null
                }
                if (btConnected) {
                    lanVerified = false
                    publishSnapshot()
                    ensureTelemetryStream()
                }
            }

            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) {
                synchronized(this@StationTransportManager) {
                    if (lanWebSocket === webSocket) lanWebSocket = null
                }
            }
        })
    }

    private fun closeLanWebSocket() {
        synchronized(this) { closeLanWebSocketLocked() }
    }

    private fun closeLanWebSocketLocked() {
        try { lanWebSocket?.close(1000, "switch") } catch (_: Throwable) {}
        lanWebSocket = null
    }

    private fun startBtPollingLocked() {
        if (btPollFuture != null) return
        btPollFuture = scheduler.scheduleWithFixedDelay({
            if (!btConnected || lanVerified) return@scheduleWithFixedDelay
            val resp = btClient.executeRpc("GET", "/api/status", timeoutMs = 8000L) ?: return@scheduleWithFixedDelay
            if (resp.status == 200 && resp.body.startsWith("{")) {
                try {
                    val statusObj = JSONObject(resp.body)
                    updateMetadataFromStatus(statusObj)
                    val envelope = JSONObject()
                        .put("type", "telemetry")
                        .put("data", statusObj)
                        .toString()
                    listeners.forEach { it.onTelemetryMessage(envelope) }
                } catch (_: Throwable) {}
            }
        }, 150L, 2200L, TimeUnit.MILLISECONDS)
    }

    private fun stopBtPollingLocked() {
        btPollFuture?.cancel(false)
        btPollFuture = null
    }

    fun sendWsText(text: String) {
        val sent = synchronized(this) {
            lanWebSocket?.send(text) == true
        }
        if (sent) return
        // Pure Bluetooth mode has no WebSocket to the station: handle the
        // commands the web UI sends over /ws that have an HTTP equivalent.
        if (btConnected) {
            try {
                val obj = JSONObject(text)
                when (obj.optString("cmd")) {
                    "mute_toggle" -> {
                        val body = JSONObject().put(
                            "audio",
                            JSONObject().put("micMuted", !lastMicMuted),
                        )
                        executeApiAsync("POST", "/api/config", "application/json", body.toString()) { }
                    }
                    "key" -> {
                        val action = obj.optString("action")
                        if (action.isNotBlank()) {
                            val body = JSONObject().put("action", action)
                            executeApiAsync("POST", "/api/remote/key", "application/json", body.toString()) { }
                        }
                    }
                    "mouse_move" -> {
                        val body = JSONObject()
                            .put("dx", obj.optInt("dx", 0))
                            .put("dy", obj.optInt("dy", 0))
                        executeApiAsync("POST", "/api/remote/mouse", "application/json", body.toString()) { }
                    }
                    "mouse_click" -> {
                        val body = JSONObject()
                            .put("click", true)
                            .put("button", obj.optInt("button", 0))
                            .put("count", obj.optInt("count", 1))
                        executeApiAsync("POST", "/api/remote/mouse", "application/json", body.toString()) { }
                    }
                    "mouse_scroll" -> {
                        val body = JSONObject().put("scroll", obj.optInt("dy", 0))
                        executeApiAsync("POST", "/api/remote/mouse", "application/json", body.toString()) { }
                    }
                }
            } catch (_: Throwable) {}
        }
    }

    private fun inspectStatusTelemetry(wsText: String) {
        try {
            val msg = JSONObject(wsText)
            if (msg.optString("type") == "telemetry") {
                msg.optJSONObject("data")?.let { updateMetadataFromStatus(it) }
            }
        } catch (_: Throwable) {}
    }

    private fun updateMetadataFromStatus(statusObj: JSONObject) {
        var changed = false
        try {
            statusObj.optJSONObject("config")?.optJSONObject("audio")?.let { audioCfg ->
                if (audioCfg.has("micMuted")) {
                    lastMicMuted = audioCfg.optBoolean("micMuted", false)
                }
            }
        } catch (_: Throwable) {}
        val fw = statusObj.optString("firmwareVersion").trim()
        if (fw.isNotEmpty() && fw != firmware) {
            firmware = fw
            changed = true
        }
        val ip = statusObj.optString("ip").trim()
        if (ip.isNotEmpty() && ip != "0.0.0.0" && ip != "127.0.0.1" && ip != wifiIp) {
            wifiIp = ip
            if (!wifiConnected) {
                wifiConnected = true
                changed = true
            }
            if (!lanVerified) {
                val candidate = "http://$ip:8080"
                workerPool.execute { probeAndActivateLan(candidate) }
            }
        }
        if (changed) publishSnapshot()
    }

    private fun publishSnapshot() {
        val snap = snapshot()
        mainHandler.post {
            listeners.forEach { it.onTransportStateChanged(snap) }
        }
    }

    companion object {
        private const val TAG = "OsmTransport"
        @Volatile private var instance: StationTransportManager? = null

        fun get(context: Context): StationTransportManager =
            instance ?: synchronized(this) {
                instance ?: StationTransportManager(context.applicationContext).also { instance = it }
            }
    }
}
