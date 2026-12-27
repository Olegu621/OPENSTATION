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
        val edition: String,
        val platform: String,
        val isBeta: Boolean,
        val hasAndroid: Boolean,
        val hasHdmi: Boolean,
        val hasLedMatrix: Boolean,
        val hasZigbee: Boolean,
        val hasRotaryVolume: Boolean,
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

        val displayTitle: String
            get() {
                val base = edition.ifBlank { stationName.ifBlank { "OpenStation" } }
                return if (isBeta && !base.contains("БЕТА", true) && !base.contains("BETA", true)) {
                    "$base · БЕТА"
                } else {
                    base
                }
            }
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
        .retryOnConnectionFailure(false)
        .connectTimeout(2500, TimeUnit.MILLISECONDS)
        .readTimeout(12, TimeUnit.SECONDS)
        .callTimeout(18, TimeUnit.SECONDS)
        .build()

    // The station may take 13 s to scan both bands and 3 s to read saved networks.
    private val scanHttp = http.newBuilder()
        .readTimeout(17, TimeUnit.SECONDS)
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

    private val remoteInput = RemoteInputQueue(android.os.SystemClock::elapsedRealtime) { path, payload, done ->
        executeApiAsync("POST", path, "application/json", payload) { done() }
    }

    private val connectingBt = AtomicBoolean(false)
    private val autoConnectActive = AtomicBoolean(false)
    @Volatile private var selected: StationTarget? = null
    private var mdns: MdnsDiscovery? = null
    private var lanWebSocket: WebSocket? = null
    private var btPollFuture: ScheduledFuture<*>? = null
    private var lanRetry: ScheduledFuture<*>? = null

    @Volatile private var btConnected = false
    @Volatile private var lanVerified = false
    @Volatile private var lanBaseUrl = ""
    @Volatile private var stationName = "OpenStation"
    @Volatile private var edition = ""
    @Volatile private var platform = ""
    @Volatile private var isBeta = false
    @Volatile private var hasAndroid = true
    @Volatile private var hasHdmi = true
    @Volatile private var hasLedMatrix = true
    @Volatile private var hasZigbee = true
    @Volatile private var hasRotaryVolume = false
    @Volatile private var firmware = ""
    @Volatile private var wifiConnected = false
    @Volatile private var wifiSsid = ""
    @Volatile private var wifiIp = ""
    @Volatile private var statusHint = "Ищем станцию по Bluetooth и Wi-Fi…"

    init {
        btClient.listener = object : BluetoothStationClient.Listener {
            override fun onBtStationDiscovered(station: BluetoothStationClient.DiscoveredBtStation) {
                listeners.forEach { it.onDiscoveredBtStation(station) }
                val target = selected
                if (target?.acceptsBluetooth(station.address) == false) return
                if (autoConnectActive.get() && !btConnected && connectingBt.compareAndSet(false, true)) {
                    statusHint = "Найдена ${station.name} · подключаемся по Bluetooth…"
                    publishSnapshot()
                    workerPool.execute {
                        try {
                            val ok = btClient.connectDiscoveredBlocking(station)
                            if (!ok && selected === target && autoConnectActive.get() && !btConnected) {
                                btClient.startDiscovery()
                            }
                        } finally {
                            connectingBt.set(false)
                            if (selected !== target) mainHandler.post { startAutoConnect() }
                        }
                    }
                }
            }

            override fun onBtConnected(address: String, name: String, transportKind: String) {
                if (selected?.acceptsBluetooth(address) == false) {
                    btClient.disconnect()
                    return
                }
                btConnected = true
                if (name.isNotBlank()) {
                    stationName = name
                    val inferred = BluetoothRpcFraming.inferStationPlatform(name)
                    if (inferred.isNotEmpty()) applyPlatformDefaults(inferred)
                }
                statusHint = "Подключено по Bluetooth ($transportKind)"
                publishSnapshot()
                workerPool.execute {
                    syncHelloOverBluetooth()
                    ensureTelemetryStream()
                }
            }

            override fun onBtDisconnected(reason: String) {
                if (btClient.isConnected()) return
                btConnected = false
                remoteInput.clear()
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
            edition = edition,
            platform = platform,
            isBeta = isBeta,
            hasAndroid = hasAndroid,
            hasHdmi = hasHdmi,
            hasLedMatrix = hasLedMatrix,
            hasZigbee = hasZigbee,
            hasRotaryVolume = hasRotaryVolume,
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

    private fun applyPlatformDefaults(plat: String) {
        platform = plat
        when (plat) {
            "midi" -> {
                if (edition.isBlank()) edition = "OpenStation Midi"
                isBeta = true
                hasAndroid = false
                hasHdmi = false
                hasLedMatrix = false
                hasZigbee = true
                hasRotaryVolume = false
            }
            "one" -> {
                if (edition.isBlank()) edition = "OpenStation One"
                isBeta = true
                hasAndroid = true
                hasHdmi = true
                hasLedMatrix = false
                hasZigbee = false
                hasRotaryVolume = true
            }
            "max" -> {
                if (edition.isBlank()) edition = "OpenStation Max"
                isBeta = false
                hasAndroid = true
                hasHdmi = true
                hasLedMatrix = true
                hasZigbee = true
                hasRotaryVolume = false
            }
        }
    }

    /**
     * Starts zero-config parallel auto-discovery & auto-connection:
     *   1. Saved Bluetooth MAC fast reconnect
     *   2. Live BLE + Classic Bluetooth scan for any OpenStation Max (works right after fresh flash!)
     *   3. Saved LAN IP probe + mDNS LAN scan
     */
    fun startAutoConnect() {
        val target = selected
        val saved = store.current()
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
        val candidateLan = target?.baseUrl ?: saved?.baseUrl.orEmpty()
        if (!lanVerified && candidateLan.isNotEmpty()) {
            workerPool.execute { probeAndActivateLan(candidateLan, target) }
        }

        // 2. Explicit or saved Bluetooth MAC fast reconnect + live BLE/Classic scan
        if (BluetoothStationClient.hasPermissions(appCtx) && btClient.isAdapterEnabled()) {
            val targetBt = target?.btAddress ?: saved?.btAddress.orEmpty()

            if (!btConnected) {
                if (targetBt.isNotEmpty() && connectingBt.compareAndSet(false, true)) {
                    workerPool.execute {
                        try {
                            val ok = btClient.connectByAddress(targetBt, if (target != null) stationName else saved?.displayName ?: "OpenStation Max")
                            if (!ok && !btConnected && selected === target) {
                                btClient.startDiscovery()
                            }
                        } finally {
                            connectingBt.set(false)
                            if (selected !== target) mainHandler.post { startAutoConnect() }
                        }
                    }
                } else if (target == null && !connectingBt.get()) {
                    btClient.startDiscovery()
                }
            }
        }

        // 3. mDNS LAN discovery in parallel if LAN isn't verified yet
        if (!lanVerified && target == null) {
            mainHandler.post {
                if (selected != null) return@post
                try {
                    mdns?.stop()
                    mdns = MdnsDiscovery(
                        context = appCtx,
                        onFound = { found ->
                            if (!lanVerified && selected == null) {
                                val url = try {
                                    StationAddress.parse(found.host, found.port).baseUrl
                                } catch (_: Throwable) {
                                    ""
                                }
                                if (url.isNotEmpty()) {
                                    workerPool.execute { probeAndActivateLan(url, null) }
                                }
                            }
                        },
                        onFinished = {},
                    ).also { it.start(6000L) }
                } catch (_: Throwable) {}
            }
        }
    }

    @Synchronized
    fun connectToExplicitStation(baseUrl: String?, btAddress: String?, name: String?, remember: Boolean = true) {
        if (baseUrl.isNullOrBlank() && btAddress.isNullOrBlank()) return
        val target = StationTarget.selected(baseUrl, btAddress, remember, store.all())
        remoteInput.clear()
        selected = target
        autoConnectActive.set(true)
        mdns?.stop()
        mdns = null
        btClient.stopDiscovery()
        stationName = name?.ifBlank { null } ?: "OpenStation"
        edition = ""
        platform = ""
        isBeta = false
        val inferred = BluetoothRpcFraming.inferStationPlatform("$stationName ${baseUrl.orEmpty()}")
        if (inferred.isNotEmpty()) applyPlatformDefaults(inferred)
        firmware = ""
        wifiConnected = false
        wifiSsid = ""
        wifiIp = ""
        lanVerified = false
        lanBaseUrl = ""
        cancelLanRetryLocked()
        closeLanWebSocketLocked()
        stopBtPollingLocked()
        if (!target.acceptsBluetooth(btClient.connectedAddress)) {
            btClient.disconnect()
            btConnected = false
        } else if (btConnected) {
            workerPool.execute { syncHelloOverBluetooth() }
            ensureTelemetryStream()
        }
        publishSnapshot()
        startAutoConnect()
    }

    fun refreshWifiAndLanStateAsync() {
        val target = selected
        workerPool.execute {
            if (selected !== target) return@execute
            if (btConnected) {
                syncHelloOverBluetooth()
            } else if (lanVerified && lanBaseUrl.isNotEmpty()) {
                probeAndActivateLan(lanBaseUrl, target)
            }
        }
    }

    fun onStationWifiConfigured(ssid: String, ip: String) {
        val target = selected
        wifiConnected = ip.isNotBlank() || ssid.isNotBlank()
        if (ssid.isNotBlank()) wifiSsid = ssid
        if (ip.isNotBlank()) {
            wifiIp = ip
            val newUrl = "http://$ip:8080"
            rememberCurrentStation(newUrl)
            workerPool.execute { probeAndActivateLan(newUrl, target) }
        }
        publishSnapshot()
    }

    private fun syncHelloOverBluetooth() {
        val target = selected
        val btAddress = btClient.connectedAddress
        val resp = btClient.executeRpc("GET", "/api/bt/hello", timeoutMs = 6000L) ?: return
        if (resp.status != 200) return
        try {
            val j = JSONObject(resp.body)
            if (target !== selected || btAddress != btClient.connectedAddress) return
            val dev = j.optString("device").trim()
            val ed = j.optString("edition").trim()
            val plat = j.optString("platform").trim().lowercase()
                .ifBlank { BluetoothRpcFraming.inferStationPlatform("$ed $dev") }
            val fw = j.optString("firmwareVersion").trim()
            if (plat.isNotEmpty()) applyPlatformDefaults(plat)
            if (ed.isNotEmpty()) edition = ed
            if (dev.isNotEmpty()) stationName = ed.ifEmpty { dev }
            if (j.has("isBeta")) isBeta = j.optBoolean("isBeta", isBeta)
            if (j.has("hasAndroid")) hasAndroid = j.optBoolean("hasAndroid", hasAndroid)
            if (j.has("hasHdmi")) hasHdmi = j.optBoolean("hasHdmi", hasHdmi)
            if (j.has("hasLedMatrix")) hasLedMatrix = j.optBoolean("hasLedMatrix", hasLedMatrix)
            if (j.has("hasZigbee")) hasZigbee = j.optBoolean("hasZigbee", hasZigbee)
            if (j.has("hasRotaryVolume")) hasRotaryVolume = j.optBoolean("hasRotaryVolume", hasRotaryVolume)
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
                probeAndActivateLan(advertisedLan, target)
            }
        } catch (t: Throwable) {
            Log.w(TAG, "syncHelloOverBluetooth parse error: ${t.message}")
        }
    }

    private fun probeAndActivateLan(candidateUrl: String, target: StationTarget?): Boolean {
        val clean = candidateUrl.trim().trimEnd('/')
        if (clean.isEmpty() || target !== selected) return false
        return try {
            val address = StationAddress.parse(clean, if (clean.contains("://")) null else StationAddress.DEFAULT_PORT)
            val info = StationProbe.probe(address)
            synchronized(this) {
                if (selected !== target) return false
                cancelLanRetryLocked()
                if (lanBaseUrl != address.baseUrl) closeLanWebSocketLocked()
                lanBaseUrl = address.baseUrl
                lanVerified = true
                if (info.platform.isNotBlank()) applyPlatformDefaults(info.platform)
                if (info.edition.isNotBlank()) edition = info.edition
                if (info.displayName.isNotBlank()) stationName = info.displayName
                isBeta = info.isBeta
                hasAndroid = info.hasAndroid
                hasHdmi = info.hasHdmi
                hasLedMatrix = info.hasLedMatrix
                hasZigbee = info.hasZigbee
                hasRotaryVolume = info.hasRotaryVolume
                if (info.firmware.isNotBlank()) firmware = info.firmware
                if (info.ip.isNotBlank()) {
                    wifiIp = info.ip
                    wifiConnected = true
                }
                rememberCurrentStation(address.baseUrl)
                statusHint = if (btConnected) {
                    "Подключено: Bluetooth + Wi-Fi (${address.host})"
                } else {
                    "Подключено по Wi-Fi (${address.host})"
                }
                publishSnapshot()
                ensureTelemetryStream()
            }
            // Refresh Wi-Fi SSID if /api/wifi/status is available on v2.0.22+
            try {
                val wResp = executeLanHttp("GET", "/api/wifi/status", "application/json", "", false, address.baseUrl)
                if (wResp != null && wResp.status == 200) {
                    val wj = JSONObject(wResp.body)
                    if (wj.optBoolean("ok")) {
                        synchronized(this) {
                            if (target !== selected || !lanVerified || lanBaseUrl != address.baseUrl) return false
                            wifiConnected = wj.optBoolean("connected", wifiConnected)
                            wifiSsid = wj.optString("ssid", wifiSsid)
                            val wip = wj.optString("ip")
                            if (wip.isNotBlank()) wifiIp = wip
                            publishSnapshot()
                        }
                    }
                }
            } catch (_: Throwable) {}

            true
        } catch (_: Throwable) {
            synchronized(this) {
                if (target === selected && !lanVerified && lanBaseUrl.isEmpty() && target?.baseUrl == clean) {
                    // A fixed LAN address can be temporarily offline on first launch.
                    lanBaseUrl = clean
                    scheduleLanProbeLocked(target, clean)
                } else if (target === selected && lanBaseUrl == clean) {
                    markLanLostLocked()
                }
            }
            false
        }
    }

    private fun rememberCurrentStation(urlCandidate: String) {
        if (selected?.remember == false) return
        val addr = if (urlCandidate.isNotBlank()) {
            try { StationAddress.parse(urlCandidate) } catch (_: Throwable) { null }
        } else if (lanBaseUrl.isNotBlank()) {
            try { StationAddress.parse(lanBaseUrl) } catch (_: Throwable) { null }
        } else {
            null
        }
        val btAddr = btClient.connectedAddress.takeIf {
            btConnected && selected?.acceptsBluetooth(it) != false
        }.orEmpty()
        if (addr == null && btAddr.isBlank()) return
        store.remember(
            Station(
                address = addr,
                btAddress = btAddr,
                name = stationName,
                platform = platform,
                edition = edition,
                isBeta = isBeta,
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
    ): ApiResult = executeForStation(selected, method, pathWithQuery, contentType, body, isBase64)

    private fun executeForStation(
        target: StationTarget?, method: String, pathWithQuery: String, contentType: String, body: String, isBase64: Boolean
    ): ApiResult {
        val cleanPath = if (pathWithQuery.startsWith("/")) pathWithQuery else "/$pathWithQuery"
        val base = lanBaseUrl
        val btAddress = btClient.connectedAddress
        val routes = requestRoutes(method, cleanPath, lanVerified && base.isNotBlank(), btConnected)
        val scanning = cleanPath.substringBefore('?') == "/api/wifi/scan"
        val started = android.os.SystemClock.elapsedRealtime()
        for (route in routes) {
            if (target !== selected) break
            if (route == ApiRoute.LAN) {
                val lanRes = executeLanHttp(method, cleanPath, contentType, body, isBase64, base)
                if (lanRes != null && target === selected) return lanRes
                synchronized(this) {
                    if (target === selected && lanBaseUrl == base) markLanLostLocked()
                }
                continue
            }
            val timeoutMs = when {
                cleanPath.startsWith("/api/wifi/connect") -> 28_000L
                // Allow a quick LAN failure to fall back to Bluetooth. Do not start a
                // second full scan after a slow timeout: the dialog expires at 26 s.
                scanning -> if (android.os.SystemClock.elapsedRealtime() - started < 3_000) 23_000L else break
                cleanPath.startsWith("/api/music/yandex/oauth/") -> 18_000L
                cleanPath.startsWith("/api/assistant/") -> 25_000L
                else -> 14_000L
            }
            val btRes = btClient.executeRpc(method, cleanPath, contentType, body, isBase64, timeoutMs, btAddress)
            if (btRes != null && target === selected) {
                return ApiResult(btRes.status, btRes.contentType, btRes.body, btRes.isBase64)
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
        val target = selected
        workerPool.execute {
            val res = try {
                executeForStation(target, method, pathWithQuery, contentType, body, isBase64)
            } catch (_: Exception) {
                // Both the WebView bridge and native dialogs wait on the callback.
                ApiResult(503, "application/json", """{"ok":false,"error":"Связь со станцией прервалась. Повторите попытку."}""", false)
            }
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
        base: String,
    ): ApiResult? {
        if (base.isEmpty()) return null
        val upper = method.uppercase()
        val client = when {
            pathWithQuery.substringBefore('?') == "/api/wifi/scan" -> scanHttp
            pathWithQuery.startsWith("/api/wifi/") ||
                pathWithQuery.startsWith("/api/apps/upload") ||
                pathWithQuery.startsWith("/api/assistant/") -> longHttp
            else -> http
        }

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
                    while (true) {
                        val n = stream.read(buf)
                        if (n < 0) break
                        if (out.size() + n > BluetoothRpcFraming.MAX_MESSAGE_BYTES) {
                            return ApiResult(502, "application/json", """{"ok":false,"error":"Слишком большой ответ станции"}""", false)
                        }
                        out.write(buf, 0, n)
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
                synchronized(this@StationTransportManager) {
                    if (lanWebSocket !== webSocket) return
                }
                inspectStatusTelemetry(text)
                listeners.forEach { it.onTelemetryMessage(text) }
            }

            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) {
                socketEnded(webSocket)
            }

            override fun onClosing(webSocket: WebSocket, code: Int, reason: String) {
                webSocket.close(1000, null)
            }

            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) {
                socketEnded(webSocket)
            }
        })
    }

    @Synchronized
    private fun socketEnded(socket: WebSocket) {
        if (lanWebSocket !== socket) return
        lanWebSocket = null
        markLanLostLocked()
    }

    private fun markLanLostLocked() {
        if (!lanVerified) return
        lanVerified = false
        val target = selected
        val base = lanBaseUrl
        statusHint = if (btConnected) "Подключено по Bluetooth" else "Переподключаемся к станции…"
        publishSnapshot()
        ensureTelemetryStream()
        scheduleLanProbeLocked(target, base)
    }

    private fun scheduleLanProbeLocked(target: StationTarget?, base: String) {
        if (lanRetry != null || base.isEmpty()) return
        lanRetry = scheduler.schedule({
            workerPool.execute {
                synchronized(this) {
                    if (selected !== target || lanVerified || base != lanBaseUrl) return@execute
                    lanRetry = null
                }
                if (!probeAndActivateLan(base, target)) synchronized(this) {
                    if (selected === target && !lanVerified && base == lanBaseUrl) scheduleLanProbeLocked(target, base)
                }
            }
        }, 5L, TimeUnit.SECONDS)
    }

    private fun cancelLanRetryLocked() {
        lanRetry?.cancel(false)
        lanRetry = null
    }

    private fun closeLanWebSocketLocked() {
        try { lanWebSocket?.close(1000, "switch") } catch (_: Throwable) {}
        lanWebSocket = null
    }

    private fun startBtPollingLocked() {
        if (btPollFuture != null) return
        val target = selected
        btPollFuture = scheduler.scheduleWithFixedDelay({
            if (!btConnected || lanVerified) return@scheduleWithFixedDelay
            val resp = btClient.executeRpc("GET", "/api/status", timeoutMs = 8000L) ?: return@scheduleWithFixedDelay
            if (target !== selected || !btConnected || lanVerified) return@scheduleWithFixedDelay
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

    fun sendWsText(text: String): Boolean {
        val sent = synchronized(this) {
            lanWebSocket?.send(text) == true
        }
        if (sent) return true
        // Fall back over BT/HTTP when LAN WebSocket is closed or unavailable (e.g. BT-only or station lag).
        return try {
            val obj = JSONObject(text)
            when (obj.optString("cmd")) {
                "mute_toggle" -> {
                    executeApiAsync("POST", "/api/audio/mic/toggle", "application/json", "{}") { res ->
                        if (res.status == 404 || res.status == 405) {
                            // Compatibility fallback for older daemon builds without /api/audio/mic/toggle.
                            executeApiAsync("GET", "/api/status") { st ->
                                val mutedNow = try {
                                    JSONObject(st.body).optJSONObject("audio")?.optBoolean("micMuted", false) ?: false
                                } catch (_: Throwable) { false }
                                val body = JSONObject().put("audio", JSONObject().put("micMuted", !mutedNow)).toString()
                                executeApiAsync("POST", "/api/config", "application/json", body) {}
                            }
                        }
                    }
                    true
                }
                "key", "mouse_move", "mouse_scroll", "mouse_click" -> remoteInput.offer(obj)
                else -> false
            }
        } catch (_: Throwable) {
            false
        }
    }

    /** Dispatches a remote key (e.g. vol_up, vol_down, play_pause) over LAN WS or Bluetooth/HTTP fallback. */
    fun sendRemoteKey(action: String) {
        val sentWs = synchronized(this) {
            lanWebSocket?.send(JSONObject().put("cmd", "key").put("action", action).toString()) == true
        }
        if (!sentWs) {
            remoteInput.offer(JSONObject().put("cmd", "key").put("action", action))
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
        val plat = statusObj.optString("platform").trim().lowercase()
        if (plat.isNotEmpty() && plat != platform) {
            applyPlatformDefaults(plat)
            changed = true
        }
        val ed = statusObj.optString("edition").trim()
        if (ed.isNotEmpty() && ed != edition) {
            edition = ed
            stationName = ed
            changed = true
        }
        if (statusObj.has("isBeta")) {
            val b = statusObj.optBoolean("isBeta", isBeta)
            if (b != isBeta) { isBeta = b; changed = true }
        }
        if (statusObj.has("hasAndroid")) hasAndroid = statusObj.optBoolean("hasAndroid", hasAndroid)
        if (statusObj.has("hasHdmi")) hasHdmi = statusObj.optBoolean("hasHdmi", hasHdmi)
        if (statusObj.has("hasLedMatrix")) hasLedMatrix = statusObj.optBoolean("hasLedMatrix", hasLedMatrix)
        if (statusObj.has("hasZigbee")) hasZigbee = statusObj.optBoolean("hasZigbee", hasZigbee)
        if (statusObj.has("hasRotaryVolume")) hasRotaryVolume = statusObj.optBoolean("hasRotaryVolume", hasRotaryVolume)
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
                val target = selected
                workerPool.execute { probeAndActivateLan(candidate, target) }
            }
        }
        if (changed) publishSnapshot()
    }

    private fun publishSnapshot() {
        val target = selected
        val snap = snapshot()
        mainHandler.post {
            if (selected !== target) return@post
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
