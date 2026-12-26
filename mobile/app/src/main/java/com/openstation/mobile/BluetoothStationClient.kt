package com.openstation.mobile

import android.Manifest
import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothSocket
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import android.util.Log
import org.json.JSONObject
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

/**
 * Discovers OpenStation Max units over BLE + Classic Bluetooth and executes pairless JSON RPCs
 * over Insecure RFCOMM (high throughput) or chunked GZIP BLE GATT (universal zero-pairing).
 */
@SuppressLint("MissingPermission")
class BluetoothStationClient(context: Context) {

    data class DiscoveredBtStation(
        val address: String,
        val name: String,
        val rssi: Int,
        val hasOpenStationService: Boolean,
        val isBleOnly: Boolean,
        val device: BluetoothDevice,
    )

    data class RpcResponse(
        val status: Int,
        val contentType: String,
        val body: String,
        val isBase64: Boolean,
    )

    interface Listener {
        fun onBtStationDiscovered(station: DiscoveredBtStation)
        fun onBtConnected(address: String, name: String, transportKind: String)
        fun onBtDisconnected(reason: String)
    }

    private val appCtx = context.applicationContext
    private val mainHandler = Handler(Looper.getMainLooper())
    private val ioExecutor = Executors.newCachedThreadPool { r ->
        Thread(r, "OsmBtClient").apply { isDaemon = true }
    }
    private val reqIdGen = AtomicInteger(1)
    private val msgIdGen = AtomicInteger(1)
    private val pending = ConcurrentHashMap<Int, PendingCall>()

    @Volatile var listener: Listener? = null
    @Volatile var connectedAddress: String = ""
        private set
    @Volatile var connectedName: String = ""
        private set
    @Volatile var connectedKind: String = ""
        private set

    private var activeSession: BtSession? = null
    private val sessionLock = Any()

    // Discovery state
    @Volatile private var scanning = false
    private var bleScanCallback: ScanCallback? = null
    private var classicReceiverRegistered = false
    private val discoveredByAddr = ConcurrentHashMap<String, DiscoveredBtStation>()

    private class PendingCall {
        val latch = CountDownLatch(1)
        val result = AtomicReference<RpcResponse?>()
    }

    private interface BtSession {
        val kind: String
        fun isAlive(): Boolean
        fun sendFrame(jsonText: String): Boolean
        fun close()
    }

    companion object {
        private const val TAG = "OsmBtClient"

        fun requiredPermissions(): Array<String> =
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                arrayOf(
                    Manifest.permission.BLUETOOTH_SCAN,
                    Manifest.permission.BLUETOOTH_CONNECT,
                )
            } else {
                arrayOf(
                    Manifest.permission.ACCESS_FINE_LOCATION,
                )
            }

        fun hasPermissions(context: Context): Boolean =
            requiredPermissions().all {
                context.checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED
            }
    }

    fun getAdapter(): BluetoothAdapter? {
        val bm = appCtx.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
        return bm?.adapter ?: BluetoothAdapter.getDefaultAdapter()
    }

    fun isAdapterEnabled(): Boolean =
        try {
            getAdapter()?.isEnabled == true
        } catch (_: Throwable) {
            false
        }

    fun isConnected(): Boolean =
        synchronized(sessionLock) { activeSession?.isAlive() == true }

    // --- Discovery (BLE + Bonded + Classic Fallback) -------------------------

    fun startDiscovery(classicFallbackDelayMs: Long = 350L) {
        if (!hasPermissions(appCtx)) return
        val adapter = getAdapter() ?: return
        if (!adapter.isEnabled) return
        if (scanning) return
        scanning = true
        discoveredByAddr.clear()

        // 1. Immediately inspect bonded Classic/Dual devices
        try {
            adapter.bondedDevices?.forEach { dev ->
                val name = try { dev.name.orEmpty() } catch (_: Throwable) { "" }
                if (BluetoothRpcFraming.isStationBluetoothName(name)) {
                    reportDiscovered(
                        DiscoveredBtStation(
                            address = dev.address,
                            name = name.ifBlank { "OpenStation Max" },
                            rssi = -50,
                            hasOpenStationService = false,
                            isBleOnly = dev.type == BluetoothDevice.DEVICE_TYPE_LE,
                            device = dev,
                        )
                    )
                }
            }
        } catch (_: Throwable) {}

        // 2. Unfiltered BLE scan matching SERVICE_UUID or OpenStation/Yandex.Max device name
        //    (Unfiltered avoids Samsung/Xiaomi hardware filter bugs on 128-bit custom service UUIDs!)
        try {
            val scanner = adapter.bluetoothLeScanner
            if (scanner != null) {
                val cb = object : ScanCallback() {
                    override fun onScanResult(callbackType: Int, result: ScanResult?) {
                        result?.let { handleBleScanResult(it) }
                    }

                    override fun onBatchScanResults(results: MutableList<ScanResult>?) {
                        results?.forEach { handleBleScanResult(it) }
                    }

                    override fun onScanFailed(errorCode: Int) {
                        Log.w(TAG, "BLE scan failed: code=$errorCode")
                    }
                }
                bleScanCallback = cb
                val settings = ScanSettings.Builder()
                    .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY)
                    .build()
                scanner.startScan(null, settings, cb)
            }
        } catch (t: Throwable) {
            Log.w(TAG, "startScan exception: ${t.message}")
        }

        // 3. Classic Bluetooth inquiry fallback if BLE hasn't already connected after delay
        mainHandler.postDelayed({
            if (!scanning || isConnected()) return@postDelayed
            startClassicInquiry(adapter)
        }, classicFallbackDelayMs)
    }

    fun stopDiscovery() {
        scanning = false
        val adapter = getAdapter()
        val cb = bleScanCallback
        bleScanCallback = null
        if (cb != null && adapter != null && adapter.isEnabled) {
            try { adapter.bluetoothLeScanner?.stopScan(cb) } catch (_: Throwable) {}
        }
        if (classicReceiverRegistered) {
            classicReceiverRegistered = false
            try { appCtx.unregisterReceiver(classicReceiver) } catch (_: Throwable) {}
        }
        try {
            if (adapter?.isDiscovering == true) adapter.cancelDiscovery()
        } catch (_: Throwable) {}
    }

    private fun handleBleScanResult(result: ScanResult) {
        if (!scanning) return
        val dev = result.device ?: return
        val record = result.scanRecord
        val hasService = record?.serviceUuids?.any {
            it == ParcelUuid(BluetoothRpcFraming.SERVICE_UUID)
        } == true
        val advName = record?.deviceName?.trim().orEmpty()
        val devName = try { dev.name?.trim().orEmpty() } catch (_: Throwable) { "" }
        val name = advName.ifEmpty { devName }
        if (!hasService && !BluetoothRpcFraming.isStationBluetoothName(name)) return

        val displayName = name.ifBlank { "OpenStation Max" }
        val devType = try { dev.type } catch (_: Throwable) { BluetoothDevice.DEVICE_TYPE_LE }
        reportDiscovered(
            DiscoveredBtStation(
                address = dev.address,
                name = displayName,
                rssi = result.rssi,
                hasOpenStationService = hasService,
                isBleOnly = (devType == BluetoothDevice.DEVICE_TYPE_LE || devType == BluetoothDevice.DEVICE_TYPE_UNKNOWN),
                device = dev,
            )
        )
    }

    private val classicReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (!scanning || intent?.action != BluetoothDevice.ACTION_FOUND) return
            val dev: BluetoothDevice = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
            } else {
                @Suppress("DEPRECATION")
                intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE)
            } ?: return
            val name = intent.getStringExtra(BluetoothDevice.EXTRA_NAME)?.trim().orEmpty()
                .ifEmpty { try { dev.name?.trim().orEmpty() } catch (_: Throwable) { "" } }
            if (!BluetoothRpcFraming.isStationBluetoothName(name)) return
            val rssi = intent.getShortExtra(BluetoothDevice.EXTRA_RSSI, (-65).toShort()).toInt()
            reportDiscovered(
                DiscoveredBtStation(
                    address = dev.address,
                    name = name.ifBlank { "OpenStation Max" },
                    rssi = rssi,
                    hasOpenStationService = false,
                    isBleOnly = dev.type == BluetoothDevice.DEVICE_TYPE_LE,
                    device = dev,
                )
            )
        }
    }

    private fun startClassicInquiry(adapter: BluetoothAdapter) {
        if (!hasPermissions(appCtx) || !adapter.isEnabled) return
        if (!classicReceiverRegistered) {
            try {
                val filter = IntentFilter(BluetoothDevice.ACTION_FOUND)
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    appCtx.registerReceiver(classicReceiver, filter, Context.RECEIVER_EXPORTED)
                } else {
                    appCtx.registerReceiver(classicReceiver, filter)
                }
                classicReceiverRegistered = true
            } catch (_: Throwable) {}
        }
        try {
            if (!adapter.isDiscovering) adapter.startDiscovery()
        } catch (_: Throwable) {}
    }

    private fun reportDiscovered(item: DiscoveredBtStation) {
        val prev = discoveredByAddr[item.address]
        val upgraded = if (prev == null) {
            item
        } else {
            item.copy(
                name = item.name.takeIf { it != "OpenStation Max" || prev.name.isBlank() } ?: prev.name,
                hasOpenStationService = item.hasOpenStationService || prev.hasOpenStationService,
            )
        }
        discoveredByAddr[item.address] = upgraded
        if (prev == null || (!prev.hasOpenStationService && upgraded.hasOpenStationService)) {
            mainHandler.post { listener?.onBtStationDiscovered(upgraded) }
        }
    }

    // --- Connection (BLE GATT + Pairless Insecure RFCOMM) --------------------

    fun connectByAddress(address: String, displayName: String = "OpenStation Max"): Boolean {
        if (!hasPermissions(appCtx)) return false
        val adapter = getAdapter() ?: return false
        if (!adapter.isEnabled) return false
        val clean = address.trim().uppercase()
        val cached = discoveredByAddr[clean]
        val device = cached?.device ?: try {
            adapter.getRemoteDevice(clean)
        } catch (_: Throwable) {
            return false
        }
        val preferBle = cached?.hasOpenStationService == true ||
            cached?.isBleOnly == true ||
            (try { device.type } catch (_: Throwable) { BluetoothDevice.DEVICE_TYPE_UNKNOWN }) == BluetoothDevice.DEVICE_TYPE_LE
        return connectDeviceBlocking(device, displayName.ifBlank { cached?.name ?: "OpenStation Max" }, preferBle)
    }

    fun connectDiscoveredBlocking(target: DiscoveredBtStation): Boolean {
        val preferBle = target.hasOpenStationService || target.isBleOnly
        return connectDeviceBlocking(target.device, target.name, preferBle)
    }

    private fun connectDeviceBlocking(
        device: BluetoothDevice,
        displayName: String,
        preferBle: Boolean,
    ): Boolean {
        if (!hasPermissions(appCtx)) return false
        stopDiscovery()
        disconnectInternal(notify = false)

        val session: BtSession? = if (preferBle) {
            connectBleGattBlocking(device) ?: connectRfcommBlocking(device)
        } else {
            connectRfcommBlocking(device) ?: connectBleGattBlocking(device)
        }
        if (session == null) return false

        synchronized(sessionLock) {
            activeSession = session
            connectedAddress = device.address
            connectedName = displayName.ifBlank { "OpenStation Max" }
            connectedKind = session.kind
        }
        mainHandler.post {
            if (synchronized(sessionLock) { activeSession !== session }) return@post
            listener?.onBtConnected(connectedAddress, connectedName, connectedKind)
        }
        return true
    }

    fun disconnect() {
        disconnectInternal(notify = true)
    }

    private fun disconnectInternal(notify: Boolean) {
        val old: BtSession?
        synchronized(sessionLock) {
            old = activeSession
            activeSession = null
            connectedAddress = ""
            connectedName = ""
            connectedKind = ""
        }
        old?.close()
        failAllPending()
        if (notify && old != null) {
            mainHandler.post { listener?.onBtDisconnected("closed") }
        }
    }

    private fun onTransportDropped(droppedSession: BtSession, reason: String) {
        var shouldNotify = false
        synchronized(sessionLock) {
            if (activeSession === droppedSession) {
                activeSession = null
                connectedAddress = ""
                connectedName = ""
                connectedKind = ""
                shouldNotify = true
            }
        }
        droppedSession.close()
        if (shouldNotify) {
            failAllPending()
            mainHandler.post { listener?.onBtDisconnected(reason) }
        }
    }

    private fun failAllPending() {
        val keys = pending.keys.toList()
        for (k in keys) {
            pending.remove(k)?.latch?.countDown()
        }
    }

    // --- RPC Execution -------------------------------------------------------

    fun executeRpc(
        method: String,
        pathWithQuery: String,
        contentType: String = "application/json",
        body: String = "",
        isBase64: Boolean = false,
        timeoutMs: Long = 14_000L,
        expectedAddress: String = connectedAddress,
    ): RpcResponse? {
        val session = synchronized(sessionLock) {
            if (expectedAddress != connectedAddress) return null
            activeSession
        } ?: return null
        if (!session.isAlive()) return null

        val id = reqIdGen.getAndIncrement()
        val call = PendingCall()
        pending[id] = call

        val reqJson = JSONObject()
            .put("id", id)
            .put("m", method)
            .put("p", pathWithQuery)
            .put("ct", contentType)
            .put("b", body)
            .put("b64", isBase64)
            .toString()

        return try {
            if (!session.sendFrame(reqJson)) {
                pending.remove(id)
                return null
            }
            call.latch.await(timeoutMs, TimeUnit.MILLISECONDS)
            call.result.get()
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
            null
        } catch (_: SecurityException) {
            // Permission may be revoked while a BLE write is queued.
            onTransportDropped(session, "permission")
            null
        } finally {
            pending.remove(id)
        }
    }

    private fun dispatchIncomingFrame(rawJson: String) {
        try {
            val obj = JSONObject(rawJson)
            val id = obj.optInt("id", -1)
            if (id < 0) return
            val call = pending[id] ?: return
            call.result.set(
                RpcResponse(
                    status = obj.optInt("s", 200),
                    contentType = obj.optString("ct", "application/json"),
                    body = obj.optString("b", ""),
                    isBase64 = obj.optBoolean("b64", false),
                )
            )
            call.latch.countDown()
        } catch (t: Throwable) {
            Log.w(TAG, "Malformed BT RPC response: ${t.message}")
        }
    }

    // --- Session Implementation A: Pairless Insecure RFCOMM ------------------

    private fun connectRfcommBlocking(device: BluetoothDevice): BtSession? {
        var socket: BluetoothSocket? = null
        return try {
            getAdapter()?.let { if (it.isDiscovering) it.cancelDiscovery() }
            socket = device.createInsecureRfcommSocketToServiceRecord(BluetoothRpcFraming.RFCOMM_UUID)
            val connectLatch = CountDownLatch(1)
            val connectedOk = AtomicBoolean(false)
            val sockRef = socket
            ioExecutor.execute {
                try {
                    sockRef.connect()
                    connectedOk.set(true)
                } catch (_: Throwable) {
                } finally {
                    connectLatch.countDown()
                }
            }
            if (!connectLatch.await(2600L, TimeUnit.MILLISECONDS) || !connectedOk.get()) {
                try { socket.close() } catch (_: Throwable) {}
                return null
            }

            val rfSession = object : BtSession {
                override val kind: String = "RFCOMM"
                private val closed = AtomicBoolean(false)

                override fun isAlive(): Boolean = !closed.get() && sockRef.isConnected

                override fun sendFrame(jsonText: String): Boolean {
                    if (!isAlive()) return false
                    return try {
                        BluetoothRpcFraming.writeRfcommFrame(sockRef.outputStream, jsonText)
                        true
                    } catch (t: Throwable) {
                        Log.w(TAG, "RFCOMM send error: ${t.message}")
                        onTransportDropped(this, "rfcomm_write_failed")
                        false
                    }
                }

                override fun close() {
                    if (closed.compareAndSet(false, true)) {
                        try { sockRef.close() } catch (_: Throwable) {}
                    }
                }
            }

            ioExecutor.execute {
                try {
                    val input = sockRef.inputStream
                    while (rfSession.isAlive()) {
                        val frame = BluetoothRpcFraming.readRfcommFrame(input) ?: break
                        dispatchIncomingFrame(frame)
                    }
                } catch (_: Throwable) {
                } finally {
                    onTransportDropped(rfSession, "rfcomm_eof")
                }
            }
            Log.i(TAG, "Connected to ${device.address} over Insecure RFCOMM")
            rfSession
        } catch (t: Throwable) {
            try { socket?.close() } catch (_: Throwable) {}
            null
        }
    }

    // --- Session Implementation B: BLE GATT (MTU 512 + GZIP Chunked) ---------

    private fun connectBleGattBlocking(device: BluetoothDevice): BtSession? {
        val readyLatch = CountDownLatch(1)
        val readyOk = AtomicBoolean(false)
        val closed = AtomicBoolean(false)
        val assembler = BluetoothRpcFraming.BleChunkAssembler()
        val writeLock = Any()
        val writeLatchRef = AtomicReference<CountDownLatch?>()
        val writeOk = AtomicBoolean(false)
        var maxChunkBytes = 20
        var reqChar: BluetoothGattCharacteristic? = null
        var gattRef: BluetoothGatt? = null
        val servicesRequested = AtomicBoolean(false)

        lateinit var bleSession: BtSession

        val callback = object : BluetoothGattCallback() {
            private fun discoverOnce(gatt: BluetoothGatt) {
                if (closed.get() || !servicesRequested.compareAndSet(false, true)) return
                if (!try { gatt.discoverServices() } catch (_: SecurityException) { false }) {
                    readyLatch.countDown()
                }
            }

            override fun onConnectionStateChange(gatt: BluetoothGatt, status: Int, newState: Int) {
                if (newState == BluetoothProfile.STATE_CONNECTED) {
                    try { gatt.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH) } catch (_: Throwable) {}
                    val mtuStarted = try { gatt.requestMtu(512) } catch (_: Throwable) { false }
                    if (!mtuStarted) {
                        discoverOnce(gatt)
                    } else {
                        // Safety timer if controller doesn't fire onMtuChanged
                        mainHandler.postDelayed({ discoverOnce(gatt) }, 900L)
                    }
                } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                    if (!readyOk.get()) {
                        readyLatch.countDown()
                    } else {
                        onTransportDropped(bleSession, "ble_disconnected")
                    }
                    writeLatchRef.getAndSet(null)?.countDown()
                }
            }

            override fun onMtuChanged(gatt: BluetoothGatt, mtu: Int, status: Int) {
                if (status == BluetoothGatt.GATT_SUCCESS && mtu > 23) {
                    maxChunkBytes = (mtu - 3).coerceIn(20, 512)
                }
                discoverOnce(gatt)
            }

            override fun onServicesDiscovered(gatt: BluetoothGatt, status: Int) {
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    readyLatch.countDown()
                    return
                }
                val svc = gatt.getService(BluetoothRpcFraming.SERVICE_UUID)
                val tx = svc?.getCharacteristic(BluetoothRpcFraming.CHAR_REQ_UUID)
                val rx = svc?.getCharacteristic(BluetoothRpcFraming.CHAR_RESP_UUID)
                if (tx == null || rx == null) {
                    readyLatch.countDown()
                    return
                }
                reqChar = tx
                val cccd = rx.getDescriptor(BluetoothRpcFraming.CCCD_UUID)
                // Without a confirmed subscription no RPC response can reach us.
                try {
                    if (cccd == null || !gatt.setCharacteristicNotification(rx, true)) {
                        readyLatch.countDown()
                        return
                    }
                    val wroteDesc = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                        gatt.writeDescriptor(
                            cccd,
                            BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                        ) == BluetoothStatusCodes.SUCCESS
                    } else {
                        @Suppress("DEPRECATION")
                        run {
                            cccd.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                            gatt.writeDescriptor(cccd)
                        }
                    }
                    if (!wroteDesc) readyLatch.countDown()
                } catch (_: SecurityException) {
                    readyLatch.countDown()
                }
            }

            override fun onDescriptorWrite(
                gatt: BluetoothGatt,
                descriptor: BluetoothGattDescriptor,
                status: Int,
            ) {
                if (descriptor.uuid == BluetoothRpcFraming.CCCD_UUID) {
                    readyOk.set(status == BluetoothGatt.GATT_SUCCESS)
                    readyLatch.countDown()
                }
            }

            override fun onCharacteristicWrite(
                gatt: BluetoothGatt,
                characteristic: BluetoothGattCharacteristic,
                status: Int,
            ) {
                writeOk.set(status == BluetoothGatt.GATT_SUCCESS)
                writeLatchRef.getAndSet(null)?.countDown()
            }

            // API 33+ callback
            override fun onCharacteristicChanged(
                gatt: BluetoothGatt,
                characteristic: BluetoothGattCharacteristic,
                value: ByteArray,
            ) {
                if (characteristic.uuid == BluetoothRpcFraming.CHAR_RESP_UUID) {
                    handleIncomingBleChunk(value)
                }
            }

            // API < 33 callback (guarded so API 33+ never processes a chunk twice)
            @Suppress("DEPRECATION")
            override fun onCharacteristicChanged(
                gatt: BluetoothGatt,
                characteristic: BluetoothGattCharacteristic,
            ) {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) return
                if (characteristic.uuid == BluetoothRpcFraming.CHAR_RESP_UUID) {
                    val copy = characteristic.value?.copyOf() ?: return
                    handleIncomingBleChunk(copy)
                }
            }

            private fun handleIncomingBleChunk(bytes: ByteArray) {
                val complete = try {
                    assembler.feed(bytes)
                } catch (t: Throwable) {
                    Log.w(TAG, "BLE client assemble error: ${t.message}")
                    assembler.reset()
                    null
                } ?: return
                dispatchIncomingFrame(complete)
            }
        }

        bleSession = object : BtSession {
            override val kind: String = "BLE"

            override fun isAlive(): Boolean = !closed.get() && readyOk.get() && gattRef != null

            override fun sendFrame(jsonText: String): Boolean {
                val g = gattRef ?: return false
                val ch = reqChar ?: return false
                if (!isAlive()) return false
                val msgId = msgIdGen.getAndIncrement() and 0xFF
                val chunks = try {
                    BluetoothRpcFraming.encodeBleChunks(jsonText, msgId, maxChunkBytes)
                } catch (_: Throwable) {
                    return false
                }
                synchronized(writeLock) {
                    for (chunk in chunks) {
                        if (!isAlive()) return false
                        val latch = CountDownLatch(1)
                        writeOk.set(false)
                        writeLatchRef.set(latch)
                        val started = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                            g.writeCharacteristic(
                                ch,
                                chunk,
                                BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                            ) == BluetoothStatusCodes.SUCCESS
                        } else {
                            @Suppress("DEPRECATION")
                            run {
                                ch.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                                ch.value = chunk
                                g.writeCharacteristic(ch)
                            }
                        }
                        if (!started) {
                            writeLatchRef.set(null)
                            return false
                        }
                        if (!latch.await(2000L, TimeUnit.MILLISECONDS) || !writeOk.get()) {
                            writeLatchRef.set(null)
                            return false
                        }
                    }
                }
                return true
            }

            override fun close() {
                if (closed.compareAndSet(false, true)) {
                    writeLatchRef.getAndSet(null)?.countDown()
                    try { gattRef?.disconnect() } catch (_: Throwable) {}
                    try { gattRef?.close() } catch (_: Throwable) {}
                    gattRef = null
                }
            }
        }

        gattRef = try {
            device.connectGatt(appCtx, false, callback, BluetoothDevice.TRANSPORT_LE)
        } catch (t: Throwable) {
            Log.w(TAG, "connectGatt failed: ${t.message}")
            null
        } ?: return null

        val ok = try {
            readyLatch.await(6500L, TimeUnit.MILLISECONDS) && bleSession.isAlive()
        } catch (_: InterruptedException) {
            false
        }
        if (!ok) {
            bleSession.close()
            return null
        }
        Log.i(TAG, "Connected to ${device.address} over BLE GATT (chunk=$maxChunkBytes)")
        return bleSession
    }
}
