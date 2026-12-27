package com.openstation.launcher

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothGattServer
import android.bluetooth.BluetoothGattServerCallback
import android.bluetooth.BluetoothGattService
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothServerSocket
import android.bluetooth.BluetoothSocket
import android.bluetooth.le.AdvertiseCallback
import android.bluetooth.le.AdvertiseData
import android.bluetooth.le.AdvertiseSettings
import android.bluetooth.le.BluetoothLeAdvertiser
import android.content.Context
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import android.os.SystemClock
import android.util.Base64
import android.util.Log
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.net.HttpURLConnection
import java.net.URL
import java.util.Collections
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import kotlin.concurrent.thread

/**
 * Always-on zero-config Bluetooth transport for OpenStation Mobile.
 *
 * Runs TWO simultaneous pairless Bluetooth transports from boot (even on a freshly flashed
 * station with zero Wi-Fi and no HDMI screen):
 *   1. BLE Peripheral Advertiser + BLE GATT Server (`SERVICE_UUID`) — zero pairing prompt,
 *      continuous advertisement, GZIP-compressed chunked JSON RPC.
 *   2. Pairless Classic Bluetooth Insecure RFCOMM Server (`listenUsingInsecureRfcommWithServiceRecord`) —
 *      high-throughput framed GZIP JSON RPC; when the station has no Wi-Fi IPv4, Classic BT
 *      discoverability is also refreshed automatically so any phone finds "OpenStation Max".
 */
@SuppressLint("MissingPermission")
internal class BluetoothRemoteServer(private val context: Context) {
    companion object {
        private const val TAG = "BtRemoteServer"
        private const val PREFS_NAME = "openstation_bt"
        private const val KEY_EXPLICIT_OFF = "adapter_explicit_off"
        private val defaultDeviceName: String get() = StationCapabilities.editionName
        private const val WATCHDOG_INTERVAL_MS = 18_000L
    }

    private val appCtx = context.applicationContext
    private val mainHandler = Handler(Looper.getMainLooper())
    private val wifiProvisioner = StationWifiProvisioner(appCtx)
    private val rpcExecutor = Executors.newCachedThreadPool { r ->
        Thread(r, "OsBtRpcWorker").apply { isDaemon = true }
    }
    private val bleSendLock = Any()
    private val msgIdCounter = AtomicInteger(1)

    @Volatile private var running = false
    @Volatile private var gattServer: BluetoothGattServer? = null
    @Volatile private var advertiser: BluetoothLeAdvertiser? = null
    @Volatile private var advertising = false
    @Volatile private var bleAdvertiseRetryAfterMs = 0L
    @Volatile private var noWifiSinceMs = 0L
    @Volatile private var lastAutoEnableAttemptMs = 0L
    @Volatile private var rfcommServerSocket: BluetoothServerSocket? = null
    @Volatile private var rfcommThread: Thread? = null

    private val bleClients = Collections.newSetFromMap(ConcurrentHashMap<String, Boolean>())
    private val rfcommClients = ConcurrentHashMap<BluetoothSocket, String>()
    private val assemblers = ConcurrentHashMap<String, BluetoothRpcFraming.BleChunkAssembler>()
    private val mtuPayloadByAddr = ConcurrentHashMap<String, Int>()
    private val notifyLatches = ConcurrentHashMap<String, CountDownLatch>()

    private val watchdogRunnable = object : Runnable {
        override fun run() {
            if (!running) return
            try {
                tickWatchdog()
            } catch (t: Throwable) {
                Log.w(TAG, "watchdog error: ${t.message}")
            }
            if (running) mainHandler.postDelayed(this, WATCHDOG_INTERVAL_MS)
        }
    }

    fun start() {
        if (running) return
        running = true
        mainHandler.post {
            ensureStarted()
            mainHandler.removeCallbacks(watchdogRunnable)
            mainHandler.postDelayed(watchdogRunnable, 5_000L)
        }
    }

    fun stop() {
        running = false
        mainHandler.removeCallbacks(watchdogRunnable)
        stopTransports()
        rpcExecutor.shutdownNow()
    }

    fun isRemoteClient(address: String?): Boolean {
        if (address.isNullOrBlank()) return false
        return bleClients.contains(address) || rfcommClients.containsValue(address)
    }

    fun isBleAdvertising(): Boolean = advertising

    fun setExplicitAdapterDisabled(disabled: Boolean) {
        try {
            appCtx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
                .edit()
                .putBoolean(KEY_EXPLICIT_OFF, disabled)
                .apply()
        } catch (_: Throwable) {}
    }

    private fun isExplicitAdapterDisabled(): Boolean =
        try {
            appCtx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
                .getBoolean(KEY_EXPLICIT_OFF, false)
        } catch (_: Throwable) {
            false
        }

    fun onBluetoothStateChanged(state: Int) {
        if (!running) return
        when (state) {
            BluetoothAdapter.STATE_ON -> {
                bleAdvertiseRetryAfterMs = 0L
                ensureStarted()
            }
            BluetoothAdapter.STATE_OFF, BluetoothAdapter.STATE_TURNING_OFF -> stopTransports()
        }
    }

    fun ensureStarted() {
        if (!running) return
        val bm = appCtx.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
        val adapter = bm?.adapter ?: BluetoothAdapter.getDefaultAdapter() ?: return

        val nowMs = SystemClock.elapsedRealtime()
        val hasWifiIp = SetupAddress.isUsableIpv4(LocalNetworkAddress.find(appCtx))
        if (hasWifiIp) {
            noWifiSinceMs = 0L
        } else if (noWifiSinceMs == 0L) {
            noWifiSinceMs = nowMs
        }
        val sustainedNoWifi = !hasWifiIp && (nowMs - noWifiSinceMs) >= 90_000L

        if (!adapter.isEnabled) {
            val st = adapter.state
            if (st == BluetoothAdapter.STATE_TURNING_ON || st == BluetoothAdapter.STATE_TURNING_OFF) return
            // Respect explicit off; only override after 90s continuous lack of Wi-Fi IP so
            // transient DHCP/roaming glitches never flip Bluetooth back on spontaneously.
            if (!isExplicitAdapterDisabled() || sustainedNoWifi) {
                if (lastAutoEnableAttemptMs > 0L && (nowMs - lastAutoEnableAttemptMs) < 60_000L) return
                lastAutoEnableAttemptMs = nowMs
                if (sustainedNoWifi && isExplicitAdapterDisabled()) {
                    setExplicitAdapterDisabled(false)
                }
                try {
                    val ok = adapter.enable()
                    Log.i(TAG, "Auto-enabling Bluetooth adapter for OpenStation Mobile (ok=$ok, hasWifi=$hasWifiIp, sustainedNoWifi=$sustainedNoWifi)")
                } catch (t: Throwable) {
                    Log.w(TAG, "adapter.enable() failed: ${t.message}")
                }
            }
            return
        }

        lastAutoEnableAttemptMs = 0L
        ensureFriendlyAdapterName(adapter)
        if (bm != null && gattServer == null) {
            startGattServer(bm)
        }
        if (gattServer != null && !advertising && nowMs >= bleAdvertiseRetryAfterMs) {
            startBleAdvertising(adapter, minimal = false)
        }
        if (rfcommServerSocket == null) {
            startRfcommServer(adapter)
        }
        refreshOfflineDiscoverability(adapter, hasWifiIp)
    }

    fun stopTransports() {
        try {
            advertiser?.stopAdvertising(advertiseCallback)
        } catch (_: Throwable) {}
        advertising = false
        advertiser = null

        try {
            gattServer?.close()
        } catch (_: Throwable) {}
        gattServer = null

        val listener = synchronized(this) {
            val old = rfcommServerSocket
            rfcommServerSocket = null
            rfcommThread?.interrupt()
            rfcommThread = null
            old
        }
        try { listener?.close() } catch (_: Throwable) {}
        // Closing the listener and interrupting a worker do not unblock socket.read().
        for (socket in rfcommClients.keys) {
            rfcommClients.remove(socket)
            try { socket.close() } catch (_: Throwable) {}
        }

        bleClients.clear()
        assemblers.clear()
        mtuPayloadByAddr.clear()
        notifyLatches.values.forEach { it.countDown() }
        notifyLatches.clear()
    }

    private fun tickWatchdog() {
        val bm = appCtx.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
        val adapter = bm?.adapter ?: BluetoothAdapter.getDefaultAdapter() ?: return
        ensureStarted()
    }

    private fun ensureFriendlyAdapterName(adapter: BluetoothAdapter) {
        try {
            val cur = adapter.name?.trim().orEmpty()
            val baseName = defaultDeviceName
            if (cur.isEmpty() ||
                cur.startsWith("Yandex.Max", ignoreCase = true) ||
                cur.startsWith("Yandex.Station", ignoreCase = true) ||
                (StationCapabilities.isStationOne && cur.startsWith("OpenStation Max", ignoreCase = true))
            ) {
                val suffix = cur.substringAfter('-', "").substringAfter('(', "").substringBefore(')').take(6)
                val target = if (suffix.isNotEmpty()) "$baseName ($suffix)" else baseName
                if (cur != target) {
                    adapter.name = target
                    Log.i(TAG, "Set friendly Bluetooth adapter name: '$cur' -> '$target'")
                }
            }
        } catch (t: Throwable) {
            Log.w(TAG, "Failed to update adapter name: ${t.message}")
        }
    }

    private fun refreshOfflineDiscoverability(adapter: BluetoothAdapter, hasWifiIp: Boolean) {
        try {
            // Keep Classic BT discoverable whenever Wi-Fi is unconfigured OR when the board's
            // BT controller lacks BLE Multi-Advertising (so OpenStation Mobile always discovers
            // the station instantly over Bluetooth on all hardware revisions 0008 / 00052 / 00053!).
            if (!hasWifiIp || !advertising) {
                if (adapter.scanMode != BluetoothAdapter.SCAN_MODE_CONNECTABLE_DISCOVERABLE) {
                    val setScanMode = adapter.javaClass.getMethod(
                        "setScanMode",
                        Int::class.javaPrimitiveType,
                        Int::class.javaPrimitiveType
                    )
                    // duration=0 keeps connectable+discoverable active without expiring after 300s
                    setScanMode.invoke(adapter, BluetoothAdapter.SCAN_MODE_CONNECTABLE_DISCOVERABLE, 0)
                    Log.i(TAG, "Enabled Classic BT DISCOVERABLE for OpenStation Mobile (hasWifi=$hasWifiIp, bleAdv=$advertising)")
                }
            } else if (adapter.scanMode == BluetoothAdapter.SCAN_MODE_NONE) {
                val setScanMode = adapter.javaClass.getMethod(
                    "setScanMode",
                    Int::class.javaPrimitiveType,
                    Int::class.javaPrimitiveType
                )
                setScanMode.invoke(adapter, BluetoothAdapter.SCAN_MODE_CONNECTABLE, 0)
            }
        } catch (_: Throwable) {}
    }

    // --- Transport 1: BLE GATT Server + BLE Peripheral Advertiser ------------

    private val advertiseCallback = object : AdvertiseCallback() {
        override fun onStartSuccess(settingsInEffect: AdvertiseSettings?) {
            if (!running || advertiser == null) return
            advertising = true
            Log.i(TAG, "BLE Advertising active for OpenStation Mobile (${BluetoothRpcFraming.SERVICE_UUID})")
        }

        override fun onStartFailure(errorCode: Int) {
            if (!running || advertiser == null) return
            if (errorCode == ADVERTISE_FAILED_ALREADY_STARTED) {
                advertising = true
                bleAdvertiseRetryAfterMs = 0L
                return
            }
            advertising = false
            val backoffMs = if (errorCode == ADVERTISE_FAILED_FEATURE_UNSUPPORTED) 600_000L else 60_000L
            bleAdvertiseRetryAfterMs = SystemClock.elapsedRealtime() + backoffMs
            Log.w(TAG, "BLE Advertising start failed (code=$errorCode, retry in ${backoffMs / 1000}s)")
            if (errorCode == ADVERTISE_FAILED_DATA_TOO_LARGE) {
                val adapter = BluetoothAdapter.getDefaultAdapter()
                if (adapter != null && adapter.isEnabled) {
                    bleAdvertiseRetryAfterMs = 0L
                    startBleAdvertising(adapter, minimal = true)
                }
            }
        }
    }

    private fun startBleAdvertising(adapter: BluetoothAdapter, minimal: Boolean) {
        try {
            val adv = adapter.bluetoothLeAdvertiser
            if (adv == null) {
                bleAdvertiseRetryAfterMs = SystemClock.elapsedRealtime() + 600_000L
                Log.w(TAG, "BluetoothLeAdvertiser not supported on this controller; RFCOMM remains active")
                return
            }
            advertiser = adv
            val settings = AdvertiseSettings.Builder()
                .setAdvertiseMode(AdvertiseSettings.ADVERTISE_MODE_LOW_LATENCY)
                .setTxPowerLevel(AdvertiseSettings.ADVERTISE_TX_POWER_HIGH)
                .setConnectable(true)
                .setTimeout(0)
                .build()
            val primaryData = AdvertiseData.Builder()
                .setIncludeDeviceName(false)
                .setIncludeTxPowerLevel(false)
                .addServiceUuid(ParcelUuid(BluetoothRpcFraming.SERVICE_UUID))
                .build()
            if (minimal) {
                adv.startAdvertising(settings, primaryData, advertiseCallback)
            } else {
                val scanResp = AdvertiseData.Builder()
                    .setIncludeDeviceName(true)
                    .setIncludeTxPowerLevel(false)
                    .build()
                adv.startAdvertising(settings, primaryData, scanResp, advertiseCallback)
            }
        } catch (t: Throwable) {
            advertising = false
            Log.w(TAG, "startBleAdvertising exception: ${t.message}")
        }
    }

    private fun startGattServer(bm: BluetoothManager) {
        try {
            val server = bm.openGattServer(appCtx, gattCallback) ?: run {
                Log.w(TAG, "openGattServer returned null")
                return
            }
            val service = BluetoothGattService(
                BluetoothRpcFraming.SERVICE_UUID,
                BluetoothGattService.SERVICE_TYPE_PRIMARY
            )
            val reqChar = BluetoothGattCharacteristic(
                BluetoothRpcFraming.CHAR_REQ_UUID,
                BluetoothGattCharacteristic.PROPERTY_WRITE or
                    BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE,
                BluetoothGattCharacteristic.PERMISSION_WRITE
            )
            val respChar = BluetoothGattCharacteristic(
                BluetoothRpcFraming.CHAR_RESP_UUID,
                BluetoothGattCharacteristic.PROPERTY_NOTIFY or
                    BluetoothGattCharacteristic.PROPERTY_READ,
                BluetoothGattCharacteristic.PERMISSION_READ
            )
            val cccd = BluetoothGattDescriptor(
                BluetoothRpcFraming.CCCD_UUID,
                BluetoothGattDescriptor.PERMISSION_READ or BluetoothGattDescriptor.PERMISSION_WRITE
            )
            respChar.addDescriptor(cccd)
            service.addCharacteristic(reqChar)
            service.addCharacteristic(respChar)
            if (!server.addService(service)) {
                server.close()
                Log.w(TAG, "GATT service registration rejected; watchdog will retry")
                return
            }
            gattServer = server
            Log.i(TAG, "BLE GATT Server started (${BluetoothRpcFraming.SERVICE_UUID})")
        } catch (t: Throwable) {
            Log.e(TAG, "startGattServer failed", t)
        }
    }

    private val gattCallback = object : BluetoothGattServerCallback() {
        override fun onConnectionStateChange(device: BluetoothDevice?, status: Int, newState: Int) {
            val addr = device?.address ?: return
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                if (!running || gattServer == null) return
                bleClients.add(addr)
                assemblers[addr] = BluetoothRpcFraming.BleChunkAssembler()
                mtuPayloadByAddr.putIfAbsent(addr, 20)
                Log.i(TAG, "BLE remote phone connected: $addr")
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                bleClients.remove(addr)
                assemblers.remove(addr)
                mtuPayloadByAddr.remove(addr)
                notifyLatches.remove(addr)?.countDown()
                Log.i(TAG, "BLE remote phone disconnected: $addr")
                // Some Android 9 BT controllers stop advertising upon BLE connection; ensure it keeps advertising!
                mainHandler.postDelayed({
                    if (running) {
                        advertising = false
                        ensureStarted()
                    }
                }, 350L)
            }
        }

        override fun onMtuChanged(device: BluetoothDevice?, mtu: Int) {
            val addr = device?.address ?: return
            val maxPayload = (mtu - 3).coerceIn(20, 512)
            mtuPayloadByAddr[addr] = maxPayload
            Log.i(TAG, "BLE MTU negotiated with $addr: mtu=$mtu (payload=$maxPayload)")
        }

        override fun onDescriptorWriteRequest(
            device: BluetoothDevice?,
            requestId: Int,
            descriptor: BluetoothGattDescriptor?,
            preparedWrite: Boolean,
            responseNeeded: Boolean,
            offset: Int,
            value: ByteArray?,
        ) {
            if (device != null && responseNeeded) {
                try {
                    gattServer?.sendResponse(device, requestId, BluetoothGatt.GATT_SUCCESS, offset, value)
                } catch (_: Throwable) {}
            }
        }

        override fun onDescriptorReadRequest(
            device: BluetoothDevice?,
            requestId: Int,
            offset: Int,
            descriptor: BluetoothGattDescriptor?,
        ) {
            if (device != null) {
                try {
                    gattServer?.sendResponse(
                        device,
                        requestId,
                        BluetoothGatt.GATT_SUCCESS,
                        0,
                        BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                    )
                } catch (_: Throwable) {}
            }
        }

        override fun onCharacteristicReadRequest(
            device: BluetoothDevice?,
            requestId: Int,
            offset: Int,
            characteristic: BluetoothGattCharacteristic?,
        ) {
            if (device == null) return
            val infoBytes = buildHelloJson().toString().toByteArray(Charsets.UTF_8)
            val slice = if (offset in 0 until infoBytes.size) {
                infoBytes.copyOfRange(offset, infoBytes.size)
            } else {
                ByteArray(0)
            }
            try {
                gattServer?.sendResponse(device, requestId, BluetoothGatt.GATT_SUCCESS, offset, slice)
            } catch (_: Throwable) {}
        }

        override fun onCharacteristicWriteRequest(
            device: BluetoothDevice?,
            requestId: Int,
            characteristic: BluetoothGattCharacteristic?,
            preparedWrite: Boolean,
            responseNeeded: Boolean,
            offset: Int,
            value: ByteArray?,
        ) {
            if (device == null || !running || gattServer == null) return
            val addr = device.address
            bleClients.add(addr)
            val copy = value?.copyOf() ?: ByteArray(0)
            if (responseNeeded) {
                try {
                    gattServer?.sendResponse(device, requestId, BluetoothGatt.GATT_SUCCESS, offset, value)
                } catch (_: Throwable) {}
            }
            if (characteristic?.uuid != BluetoothRpcFraming.CHAR_REQ_UUID) return

            val assembler = assemblers.getOrPut(addr) { BluetoothRpcFraming.BleChunkAssembler() }
            val fullMsg = try {
                assembler.feed(copy)
            } catch (t: Throwable) {
                Log.w(TAG, "BLE frame assembly error from $addr: ${t.message}")
                assembler.reset()
                null
            } ?: return

            try {
                rpcExecutor.execute {
                    if (!running || assemblers[addr] !== assembler) return@execute
                    val respJson = executeRpcRequest(fullMsg)
                    if (assemblers[addr] === assembler) sendBleResponse(device, respJson, assembler)
                }
            } catch (_: RejectedExecutionException) { /* service has stopped */ }
        }

        override fun onNotificationSent(device: BluetoothDevice?, status: Int) {
            val addr = device?.address ?: return
            notifyLatches[addr]?.countDown()
        }
    }

    private fun sendBleResponse(
        device: BluetoothDevice, jsonText: String, assembler: BluetoothRpcFraming.BleChunkAssembler
    ) {
        val server = gattServer ?: return
        val service = server.getService(BluetoothRpcFraming.SERVICE_UUID) ?: return
        val respChar = service.getCharacteristic(BluetoothRpcFraming.CHAR_RESP_UUID) ?: return
        val addr = device.address
        val maxChunk = mtuPayloadByAddr[addr] ?: 20
        val msgId = msgIdCounter.getAndIncrement() and 0xFF
        val chunks = try {
            BluetoothRpcFraming.encodeBleChunks(jsonText, msgId, maxChunk)
        } catch (t: Throwable) {
            Log.w(TAG, "encodeBleChunks failed: ${t.message}")
            return
        }

        synchronized(bleSendLock) {
            for (chunk in chunks) {
                if (!running || assemblers[addr] !== assembler || server !== gattServer) return
                val latch = CountDownLatch(1)
                notifyLatches[addr] = latch
                val sent = try {
                    respChar.value = chunk
                    server.notifyCharacteristicChanged(device, respChar, false)
                } catch (t: Throwable) {
                    Log.w(TAG, "notifyCharacteristicChanged failed for $addr: ${t.message}")
                    false
                }
                if (!sent) {
                    notifyLatches.remove(addr, latch)
                    SystemClock.sleep(15L)
                    if (!running || assemblers[addr] !== assembler || server !== gattServer) return
                    val retryLatch = CountDownLatch(1)
                    notifyLatches[addr] = retryLatch
                    val retried = try {
                        respChar.value = chunk
                        server.notifyCharacteristicChanged(device, respChar, false)
                    } catch (_: Throwable) { false }
                    if (!retried) {
                        notifyLatches.remove(addr, retryLatch)
                        Log.w(TAG, "Dropping remaining BLE response chunks to $addr")
                        return
                    }
                    if (!awaitNotification(addr, retryLatch)) return
                } else {
                    if (!awaitNotification(addr, latch)) return
                }
            }
        }
    }

    private fun awaitNotification(addr: String, latch: CountDownLatch): Boolean = try {
        latch.await(1500L, TimeUnit.MILLISECONDS)
    } catch (_: InterruptedException) {
        Thread.currentThread().interrupt()
        false
    } finally {
        notifyLatches.remove(addr, latch)
    }

    // --- Transport 2: Pairless Insecure RFCOMM Server ------------------------

    @Synchronized private fun startRfcommServer(adapter: BluetoothAdapter) {
        if (!running || rfcommServerSocket != null) return
        val serverSock = try {
            adapter.listenUsingInsecureRfcommWithServiceRecord(
                BluetoothRpcFraming.RFCOMM_SERVICE_NAME,
                BluetoothRpcFraming.RFCOMM_UUID
            )
        } catch (t: Throwable) {
            Log.w(TAG, "listenUsingInsecureRfcommWithServiceRecord failed: ${t.message}")
            return
        }
        rfcommServerSocket = serverSock
        rfcommThread = thread(isDaemon = true, name = "OsBtRfcommAccept") {
            Log.i(TAG, "Insecure RFCOMM Server listening (${BluetoothRpcFraming.RFCOMM_UUID})")
            try {
                while (running && rfcommServerSocket === serverSock) {
                    val client = serverSock.accept() ?: continue
                    handleRfcommClientAsync(client, serverSock)
                }
            } catch (e: Exception) {
                if (running && rfcommServerSocket === serverSock) Log.w(TAG, "RFCOMM accept failed", e)
            } finally {
                // Keep a stopped listener from blocking the next watchdog retry.
                synchronized(this) {
                    if (rfcommServerSocket === serverSock) {
                        rfcommServerSocket = null
                        rfcommThread = null
                    }
                }
                try { serverSock.close() } catch (_: Throwable) {}
            }
        }
    }

    private fun handleRfcommClientAsync(socket: BluetoothSocket, listener: BluetoothServerSocket) {
        val addr = try { socket.remoteDevice?.address.orEmpty() } catch (_: Throwable) { "" }
        rfcommClients[socket] = addr
        if (!running || rfcommServerSocket !== listener) {
            rfcommClients.remove(socket)
            try { socket.close() } catch (_: Throwable) {}
            return
        }
        val readLoop = Runnable {
            Log.i(TAG, "RFCOMM remote phone connected: $addr")
            try {
                val input = socket.inputStream
                val output = socket.outputStream
                while (running && rfcommServerSocket === listener && socket.isConnected) {
                    val reqStr = BluetoothRpcFraming.readRfcommFrame(input) ?: break
                    // Handle each request asynchronously so overlapping WebView fetches run concurrently!
                    rpcExecutor.execute {
                        if (!running || rfcommServerSocket !== listener || !rfcommClients.containsKey(socket)) return@execute
                        try {
                            val respStr = executeRpcRequest(reqStr)
                            BluetoothRpcFraming.writeRfcommFrame(output, respStr)
                        } catch (t: Throwable) {
                            Log.w(TAG, "RFCOMM write error ($addr): ${t.message}")
                            try { socket.close() } catch (_: Throwable) {}
                        }
                    }
                }
            } catch (t: Throwable) {
                Log.i(TAG, "RFCOMM client disconnected ($addr): ${t.message}")
            } finally {
                rfcommClients.remove(socket)
                try { socket.close() } catch (_: Throwable) {}
            }
        }
        try {
            rpcExecutor.execute(readLoop)
        } catch (_: RejectedExecutionException) {
            rfcommClients.remove(socket)
            try { socket.close() } catch (_: Throwable) {}
        }
    }

    // --- Local Daemon HTTP Proxy & Built-in /api/bt/hello + /api/wifi/* ------

    private fun buildHelloJson(): JSONObject {
        val wifi = wifiProvisioner.getStatusJson()
        val ip = wifi.optString("ip").takeIf { SetupAddress.isUsableIpv4(it) }.orEmpty()
        val adapter = BluetoothAdapter.getDefaultAdapter()
        val btName = try { adapter?.name.orEmpty() } catch (_: Throwable) { "" }
        val isOne = StationCapabilities.isStationOne
        val ed = StationCapabilities.editionName
        return JSONObject()
            .put("ok", true)
            .put("device", btName.ifBlank { ed })
            .put("edition", ed)
            .put("platform", if (isOne) "one" else "max")
            .put("otaChannel", if (isOne) "one" else "max")
            .put("isBeta", isOne)
            .put("hasAndroid", true)
            .put("hasHdmi", true)
            .put("hasLedMatrix", !isOne)
            .put("hasZigbee", !isOne)
            .put("hasRotaryVolume", isOne)
            .put("firmwareVersion", BuildConfig.VERSION_NAME)
            .put("lanIp", ip)
            .put("lanUrl", if (ip.isNotEmpty()) "http://$ip:8080" else "")
            .put("wifi", wifi)
    }

    private fun executeRpcRequest(rawReq: String): String {
        var reqId: Any = 0
        try {
            val req = JSONObject(rawReq)
            reqId = req.opt("id") ?: 0
            val method = req.optString("m", "GET").uppercase()
            val path = req.optString("p", "/api/status")
            val contentType = req.optString("ct", "application/json")
            val bodyStr = req.optString("b", "")
            val bodyIsB64 = req.optBoolean("b64", false)

            if (!path.startsWith("/")) {
                return buildRpcResponse(reqId, 400, "application/json", """{"ok":false,"error":"bad path"}""", false)
            }
            if (path == "/api/bt/hello" || path.startsWith("/api/bt/hello?")) {
                return buildRpcResponse(reqId, 200, "application/json", buildHelloJson().toString(), false)
            }

            // Forward to openstationd on 127.0.0.1:8080
            val proxied = proxyLocalHttp(method, path, contentType, bodyStr, bodyIsB64)
            if (proxied != null) {
                // The driver scan covers both bands. If the daemon is still
                // starting, Android's WifiManager may have results of its own.
                if (method == "GET" && path.substringBefore('?') == "/api/wifi/scan") {
                    val usable = proxied.status == 200 && !proxied.isBase64 && try {
                        val scan = JSONObject(proxied.body)
                        scan.optBoolean("ok") && (scan.optJSONArray("networks")?.length() ?: 0) > 0
                    } catch (_: Exception) {
                        false
                    }
                    if (!usable) {
                        val refresh = !path.contains("refresh=0") && !path.contains("refresh=false")
                        val local = wifiProvisioner.scanJson(refresh)
                        if (local.optBoolean("ok") && (local.optJSONArray("networks")?.length() ?: 0) > 0) {
                            return buildRpcResponse(reqId, 200, "application/json", local.toString(), false)
                        }
                    }
                }
                return buildRpcResponse(reqId, proxied.status, proxied.contentType, proxied.body, proxied.isBase64)
            }

            // Resilient fallback if openstationd is temporarily restarting: serve /api/wifi/* directly!
            if (path.startsWith("/api/wifi/status")) {
                return buildRpcResponse(reqId, 200, "application/json", wifiProvisioner.getStatusJson().toString(), false)
            }
            if (path.startsWith("/api/wifi/scan")) {
                val refresh = !path.contains("refresh=0") && !path.contains("refresh=false")
                return buildRpcResponse(reqId, 200, "application/json", wifiProvisioner.scanJson(refresh).toString(), false)
            }
            if (path.startsWith("/api/wifi/connect") && method == "POST") {
                val bJson = try { JSONObject(bodyStr) } catch (_: Throwable) { JSONObject() }
                return buildRpcResponse(reqId, 200, "application/json", wifiProvisioner.connectFallbackJson(bJson).toString(), false)
            }

            return buildRpcResponse(
                reqId,
                503,
                "application/json",
                """{"ok":false,"error":"Служба станции запускается, подождите пару секунд…"}""",
                false
            )
        } catch (t: Throwable) {
            val msg = JSONObject.quote(t.message ?: "bluetooth rpc error")
            return buildRpcResponse(reqId, 500, "application/json", """{"ok":false,"error":$msg}""", false)
        }
    }

    private data class ProxiedHttp(
        val status: Int,
        val contentType: String,
        val body: String,
        val isBase64: Boolean,
    )

    private fun proxyLocalHttp(
        method: String,
        pathWithQuery: String,
        contentType: String,
        bodyStr: String,
        bodyIsB64: Boolean,
    ): ProxiedHttp? {
        val timeoutMs = when {
            pathWithQuery.startsWith("/api/wifi/connect") -> 28_000
            pathWithQuery.startsWith("/api/wifi/scan") -> 18_000
            pathWithQuery.startsWith("/api/music/yandex/oauth/") -> 13_000
            pathWithQuery.startsWith("/api/assistant/") -> 25_000
            pathWithQuery.startsWith("/api/ota/") -> 25_000
            else -> 10_000
        }
        var conn: HttpURLConnection? = null
        return try {
            conn = (URL("http://127.0.0.1:8080$pathWithQuery").openConnection() as HttpURLConnection).apply {
                requestMethod = method
                connectTimeout = 2500
                readTimeout = timeoutMs
                instanceFollowRedirects = false
                useCaches = false
                setRequestProperty("Accept", "application/json, */*;q=0.8")
                setRequestProperty("Host", "127.0.0.1:8080")
            }
            if (method == "POST" || method == "PUT" || method == "PATCH") {
                val outBytes = if (bodyIsB64) {
                    Base64.decode(bodyStr, Base64.DEFAULT)
                } else {
                    bodyStr.toByteArray(Charsets.UTF_8)
                }
                conn.doOutput = true
                conn.setRequestProperty(
                    "Content-Type",
                    contentType.ifBlank { "application/json" }
                )
                conn.setFixedLengthStreamingMode(outBytes.size)
                conn.outputStream.use { it.write(outBytes) }
            }
            val code = conn.responseCode
            val ct = conn.contentType?.trim().orEmpty().ifEmpty { "application/json" }
            val stream: InputStream? = if (code in 200..299) conn.inputStream else conn.errorStream
            val bytes = stream?.use { readBounded(it, 1536 * 1024) } ?: ByteArray(0)
            val isText = ct.startsWith("application/json", ignoreCase = true) ||
                ct.startsWith("text/", ignoreCase = true) ||
                ct.contains("javascript", ignoreCase = true) ||
                ct.contains("svg", ignoreCase = true)
            if (isText) {
                ProxiedHttp(code, ct, String(bytes, Charsets.UTF_8), false)
            } else {
                ProxiedHttp(code, ct, Base64.encodeToString(bytes, Base64.NO_WRAP), true)
            }
        } catch (_: java.net.SocketTimeoutException) {
            // Keep the WifiManager fallback when the driver is still scanning.
            if (pathWithQuery.startsWith("/api/wifi/")) null
            else ProxiedHttp(504, "application/json",
                """{"error":"Станция не ответила вовремя. Проверьте состояние операции перед повтором."}""", false)
        } catch (_: Throwable) {
            null
        } finally {
            try { conn?.disconnect() } catch (_: Throwable) {}
        }
    }

    private fun readBounded(input: InputStream, maxBytes: Int): ByteArray {
        val out = ByteArrayOutputStream()
        val buf = ByteArray(8192)
        var total = 0
        while (total < maxBytes) {
            val n = input.read(buf, 0, minOf(buf.size, maxBytes - total))
            if (n < 0) break
            out.write(buf, 0, n)
            total += n
        }
        return out.toByteArray()
    }

    private fun buildRpcResponse(
        id: Any,
        status: Int,
        contentType: String,
        body: String,
        isBase64: Boolean,
    ): String =
        JSONObject()
            .put("id", id)
            .put("s", status)
            .put("ct", contentType)
            .put("b", body)
            .put("b64", isBase64)
            .toString()
}
