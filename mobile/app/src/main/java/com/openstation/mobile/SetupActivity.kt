package com.openstation.mobile

import android.app.Activity
import android.app.AlertDialog
import android.bluetooth.BluetoothAdapter
import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.text.Editable
import android.text.TextWatcher
import android.view.LayoutInflater
import android.view.View
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast
import java.text.DateFormat
import java.util.Date
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

class SetupActivity : Activity() {

    private lateinit var hostInput: EditText
    private lateinit var portInput: EditText
    private lateinit var rememberCheck: CheckBox
    private lateinit var connectButton: Button
    private lateinit var discoverButton: Button
    private lateinit var connectProgress: ProgressBar
    private lateinit var statusText: TextView
    private lateinit var savedList: LinearLayout
    private lateinit var savedSection: View
    private lateinit var bluetoothButton: Button
    private var resumeBluetooth = false
    private var discoveryId = 0
    private val discoveryTimeout = Runnable { if (discovering) finishDiscovery() }
    private lateinit var discoveredSection: LinearLayout
    private lateinit var discoveredList: LinearLayout
    private lateinit var discoveredEmpty: TextView
    private lateinit var versionText: TextView

    private lateinit var store: StationStore
    private lateinit var btScanner: BluetoothStationClient
    private val executor: ExecutorService = Executors.newSingleThreadExecutor()
    private val seenDiscoveredKeys = HashSet<String>()

    private var mdns: MdnsDiscovery? = null
    private var probing = false
    private var discovering = false
    private var discoveredCount = 0
    private var fromMain = false

    override fun onCreate(savedInstanceState: Bundle?) {
        applyStationTheme()
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_setup)

        store = StationStore(this)
        btScanner = BluetoothStationClient(this).also {
            it.listener = object : BluetoothStationClient.Listener {
                override fun onBtStationDiscovered(station: BluetoothStationClient.DiscoveredBtStation) {
                    onDiscoveredBluetooth(station)
                }

                override fun onBtConnected(address: String, name: String, transportKind: String) = Unit
                override fun onBtDisconnected(reason: String) = Unit
            }
        }
        fromMain = intent.getBooleanExtra(IntentKeys.EXTRA_FROM_MAIN, false)

        bindViews()
        applyPrefill()
        renderSaved()

        connectButton.setOnClickListener { connect() }
        discoverButton.setOnClickListener { discover() }
        bluetoothButton.setOnClickListener { searchBluetooth() }
        findViewById<View>(R.id.setupBack).setOnClickListener { finish() }

        hostInput.setOnEditorActionListener { _, actionId, _ ->
            if (actionId == EditorInfo.IME_ACTION_NEXT) {
                portInput.requestFocus()
                true
            } else {
                false
            }
        }
        portInput.setOnEditorActionListener { _, actionId, _ ->
            if (actionId == EditorInfo.IME_ACTION_DONE) {
                connect()
                true
            } else {
                false
            }
        }

        // Local discovery is independent of the optional Bluetooth permission.
        discover()
    }

    private fun bindViews() {
        hostInput = findViewById(R.id.hostInput)
        portInput = findViewById(R.id.portInput)
        rememberCheck = findViewById(R.id.rememberCheck)
        connectButton = findViewById(R.id.connectButton)
        discoverButton = findViewById(R.id.discoverButton)
        connectProgress = findViewById(R.id.connectProgress)
        statusText = findViewById(R.id.statusText)
        savedList = findViewById(R.id.savedList)
        savedSection = findViewById(R.id.savedSection)
        bluetoothButton = findViewById(R.id.bluetoothButton)
        discoveredSection = findViewById(R.id.discoveredSection)
        discoveredList = findViewById(R.id.discoveredList)
        discoveredEmpty = findViewById(R.id.discoveredEmpty)
        versionText = findViewById(R.id.versionText)

        versionText.text = getString(R.string.version_format, BuildConfig.VERSION_NAME)
        versionText.setOnClickListener { MobileUpdater.checkForUpdate(this, manual = true) }
        findViewById<View>(R.id.checkUpdateButton)?.setOnClickListener {
            MobileUpdater.checkForUpdate(this, manual = true)
        }
        val presets = mapOf(
            findViewById<View>(R.id.presetMaxChip) to "station-max.local",
            findViewById<View>(R.id.presetMidiChip) to "station-midi.local",
            findViewById<View>(R.id.presetOneChip) to "station-one.local"
        )
        presets.forEach { (button, host) -> button.setOnClickListener { selectPresetHost(host) } }
        hostInput.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit
            override fun afterTextChanged(s: Editable?) {
                val host = s.toString().trim()
                presets.forEach { (button, address) -> button.isSelected = host.equals(address, ignoreCase = true) }
            }
        })
    }

    private fun selectPresetHost(host: String) {
        if (probing) return
        hostInput.setText(host)
        hostInput.setSelection(host.length)
        hostInput.error = null
        statusText.visibility = View.GONE
        if (portInput.text.toString().isBlank()) {
            portInput.setText(StationAddress.DEFAULT_PORT.toString())
        }
    }

    private fun applyPrefill() {
        val prefillHost = intent.getStringExtra(IntentKeys.EXTRA_PREFILL_HOST)
        val prefillPort = intent.getIntExtra(
            IntentKeys.EXTRA_PREFILL_PORT,
            StationAddress.DEFAULT_PORT
        )

        val host = prefillHost?.takeIf { it.isNotBlank() }
            ?: store.lastHost()
        val port = if (prefillHost?.isNotBlank() == true) prefillPort else store.lastPort()

        if (host.isNotBlank()) {
            hostInput.setText(host)
        }
        portInput.setText(port.toString())
        if (host.isBlank()) {
            statusText.visibility = View.GONE
        }
    }

    private fun connect() {
        if (probing) return

        val rawHost = hostInput.text.toString().trim()
        if (rawHost.isEmpty()) {
            hostInput.error = getString(R.string.error_host_required)
            hostInput.requestFocus()
            return
        }
        hostInput.error = null

        val portText = portInput.text.toString().trim()
        val fallbackPort = if (portText.isEmpty()) {
            StationAddress.DEFAULT_PORT
        } else {
            portText.toIntOrNull()
        }
        if (fallbackPort == null || fallbackPort !in 1..65535) {
            portInput.error = getString(R.string.error_port_invalid)
            portInput.requestFocus()
            return
        }
        portInput.error = null

        val address = try {
            StationAddress.parse(rawHost, fallbackPort)
        } catch (_: Exception) {
            hostInput.error = getString(R.string.error_host_required)
            hostInput.requestFocus()
            return
        }

        stopAllDiscovery()
        if (discoveredCount == 0) discoveredEmpty.setText(R.string.setup_search_none)
        hideKeyboard()
        showBusy(true, discovering = false)
        statusText.visibility = View.GONE

        executor.execute {
            try {
                val info = StationProbe.probe(address)
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        onProbeSuccess(info)
                    }
                }
            } catch (e: ProbeException) {
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        showBusy(false, discovering = false)
                        showError(probeErrorMessage(e))
                    }
                }
            } catch (_: Exception) {
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        showBusy(false, discovering = false)
                        showError(getString(R.string.error_connect))
                    }
                }
            }
        }
    }

    private fun selectBluetoothStation(btAddress: String, name: String) {
        stopAllDiscovery()
        val plat = BluetoothRpcFraming.inferStationPlatform(name)
        val ed = when (plat) {
            "one" -> "OpenStation One"
            "midi" -> "OpenStation Midi"
            "max" -> "OpenStation Max"
            else -> ""
        }
        if (rememberCheck.isChecked) {
            store.remember(
                Station(
                    address = null,
                    btAddress = btAddress,
                    name = name,
                    platform = plat,
                    edition = ed,
                    isBeta = plat == "one" || plat == "midi",
                    firmware = "",
                    lastSeen = System.currentTimeMillis(),
                )
            )
        }
        val result = Intent()
            .putExtra(IntentKeys.EXTRA_REMEMBER, rememberCheck.isChecked)
            .putExtra(IntentKeys.EXTRA_BT_ADDRESS, btAddress)
            .putExtra(IntentKeys.EXTRA_STATION_NAME, name)
        finishWithSelection(result)
    }

    private fun onProbeSuccess(info: StationInfo) {
        showBusy(false, discovering = false)

        val displayName = info.displayName.ifBlank {
            info.hostname.ifBlank { info.address.displayAddress }
        }
        val station = Station(
            address = info.address,
            name = displayName,
            platform = info.platform,
            edition = info.edition,
            isBeta = info.isBeta,
            firmware = info.firmware,
            lastSeen = System.currentTimeMillis(),
        )
        if (rememberCheck.isChecked) {
            store.remember(station)
        }
        Toast.makeText(this, getString(R.string.connected_to, displayName), Toast.LENGTH_SHORT).show()

        val result = Intent()
            .putExtra(IntentKeys.EXTRA_REMEMBER, rememberCheck.isChecked)
            .putExtra(IntentKeys.EXTRA_BASE_URL, info.address.baseUrl)
            .putExtra(IntentKeys.EXTRA_STATION_NAME, displayName)
            .putExtra(IntentKeys.EXTRA_FIRMWARE, info.firmware)
        finishWithSelection(result)
    }

    private fun finishWithSelection(result: Intent) {
        if (fromMain) {
            setResult(RESULT_OK, result)
            finish()
        } else {
            result.setClass(this, MainActivity::class.java)
            startActivity(result)
            finish()
        }
    }

    private fun searchBluetooth() {
        if (probing || isFinishing || isDestroyed) return
        when {
            btScanner.getAdapter() == null ->
                Toast.makeText(this, R.string.setup_bt_off, Toast.LENGTH_LONG).show()
            !BluetoothStationClient.hasPermissions(this) ->
                requestPermissions(BluetoothStationClient.requiredPermissions(), REQ_BT_PERM)
            !btScanner.isAdapterEnabled() -> try {
                startActivityForResult(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE), REQ_BT_ENABLE)
            } catch (_: ActivityNotFoundException) {
                Toast.makeText(this, R.string.setup_bt_off, Toast.LENGTH_LONG).show()
            } catch (_: SecurityException) {
                explainBluetoothAccess { resumeBluetooth = true }
            }
            else -> {
                stopAllDiscovery()
                discover()
            }
        }
    }

    private fun discover() {
        if (discovering || probing) return
        val id = ++discoveryId
        val includeBluetooth = BluetoothStationClient.hasPermissions(this) && btScanner.isAdapterEnabled()
        discoveredCount = 0
        seenDiscoveredKeys.clear()
        discoveredSection.visibility = View.VISIBLE
        discoveredEmpty.visibility = View.VISIBLE
        discoveredEmpty.setText(if (includeBluetooth) R.string.start_network else R.string.setup_wifi_search)
        discoveredList.removeAllViews()
        statusText.visibility = View.GONE
        hideKeyboard()
        showBusy(true, discovering = true)
        if (includeBluetooth) {
            // Wi-Fi discovery may fail immediately while the station has no network.
            // Keep the BLE window alive independently until its own deadline.
            btScanner.startDiscovery()
            discoverButton.postDelayed(discoveryTimeout, 10_000L)
        }
        mdns = MdnsDiscovery(
            context = this,
            onFound = { if (id == discoveryId) onDiscoveredLan(it) },
            onFinished = {
                if (id == discoveryId && !includeBluetooth && !isFinishing && !isDestroyed && discovering) {
                    finishDiscovery()
                }
            },
        ).also { it.start() }
    }

    private fun stopAllDiscovery() {
        discoveryId++
        discovering = false
        discoverButton.removeCallbacks(discoveryTimeout)
        btScanner.stopDiscovery()
        mdns?.stop()
        mdns = null
    }

    private fun onDiscoveredBluetooth(bt: BluetoothStationClient.DiscoveredBtStation) {
        if (!discovering) return
        val key = "bt:${bt.address}"
        if (!seenDiscoveredKeys.add(key)) return
        discoveredCount += 1
        discoveredEmpty.visibility = View.GONE

        val plat = BluetoothRpcFraming.inferStationPlatform(bt.name)
        val row = LayoutInflater.from(this).inflate(R.layout.item_station, discoveredList, false)
        row.findViewById<TextView>(R.id.stationName).text = bt.name
        row.findViewById<TextView>(R.id.stationAddress).text = bt.address
        row.findViewById<TextView>(R.id.stationMeta).text =
            stationSource(plat, "Bluetooth", bt.hasOpenStationService)
        row.findViewById<View>(R.id.statusDot).setBackgroundResource(R.drawable.bg_dot_ok)
        row.findViewById<ImageButton>(R.id.deleteButton).visibility = View.GONE
        row.findViewById<ImageView>(R.id.arrowIcon).visibility = View.VISIBLE
        row.setOnClickListener {
            if (!probing) selectBluetoothStation(bt.address, bt.name)
        }

        val params = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT,
            LinearLayout.LayoutParams.WRAP_CONTENT
        ).apply { bottomMargin = dp(8) }
        discoveredList.addView(row, 0, params)
    }

    private fun onDiscoveredLan(discovered: MdnsDiscovery.DiscoveredStation) {
        if (!discovering) return
        val key = "lan:${discovered.host}:${discovered.port}"
        if (!seenDiscoveredKeys.add(key)) return
        discoveredCount += 1
        discoveredEmpty.visibility = View.GONE

        val plat = BluetoothRpcFraming.inferStationPlatform("${discovered.name} ${discovered.host}")
        val row = LayoutInflater.from(this).inflate(R.layout.item_station, discoveredList, false)
        row.findViewById<TextView>(R.id.stationName).text = discovered.name
        row.findViewById<TextView>(R.id.stationAddress).text =
            buildString {
                if (discovered.host.contains(':')) append('[').append(discovered.host).append(']')
                else append(discovered.host)
                append(':').append(discovered.port)
            }
        row.findViewById<TextView>(R.id.stationMeta).text = stationSource(plat, "Wi-Fi")
        row.findViewById<View>(R.id.statusDot).setBackgroundResource(R.drawable.bg_dot_ok)
        row.findViewById<ImageButton>(R.id.deleteButton).visibility = View.GONE
        row.findViewById<ImageView>(R.id.arrowIcon).visibility = View.VISIBLE
        row.setOnClickListener {
            if (probing) return@setOnClickListener
            hostInput.setText(hostForInput(discovered.host))
            portInput.setText(discovered.port.toString())
            connect()
        }

        val params = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT,
            LinearLayout.LayoutParams.WRAP_CONTENT
        ).apply { bottomMargin = dp(8) }
        discoveredList.addView(row, params)
    }

    private fun finishDiscovery() {
        stopAllDiscovery()
        showBusy(false, discovering = false)
        discoveredEmpty.visibility = if (discoveredCount == 0) View.VISIBLE else View.GONE
        discoveredEmpty.setText(R.string.setup_search_none)
    }

    private fun renderSaved() {
        savedList.removeAllViews()
        val stations = store.all()
        savedSection.visibility = if (stations.isEmpty()) View.GONE else View.VISIBLE

        stations.forEach { station ->
            val row = LayoutInflater.from(this).inflate(R.layout.item_station, savedList, false)
            row.findViewById<TextView>(R.id.stationName).text = station.displayName
            row.findViewById<TextView>(R.id.stationAddress).text = station.displaySubtitle
            row.findViewById<TextView>(R.id.stationMeta).text = stationMeta(station)
            row.findViewById<View>(R.id.statusDot).setBackgroundResource(R.drawable.bg_dot_idle)
            val remove = row.findViewById<ImageButton>(R.id.deleteButton)
            remove.contentDescription = getString(R.string.setup_remove_named, station.displayName)
            remove.setOnClickListener {
                confirmForget(station)
            }
            row.setOnClickListener {
                if (probing) return@setOnClickListener
                val addr = station.address
                if (addr != null && station.btAddress.isBlank()) {
                    hostInput.setText("${addr.scheme}://${addr.authority}")
                    portInput.setText(addr.port.toString())
                    connect()
                } else {
                    stopAllDiscovery()
                    store.setCurrent(station.key)
                    val res = Intent()
                        .putExtra(IntentKeys.EXTRA_STATION_NAME, station.displayName)
                        .apply {
                            if (station.baseUrl.isNotBlank()) putExtra(IntentKeys.EXTRA_BASE_URL, station.baseUrl)
                            if (station.btAddress.isNotBlank()) putExtra(IntentKeys.EXTRA_BT_ADDRESS, station.btAddress)
                        }
                    finishWithSelection(res)
                }
            }

            val params = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { bottomMargin = dp(8) }
            savedList.addView(row, params)
        }
    }

    private fun stationSource(platform: String?, transport: String, ready: Boolean = false): String {
        val tags = mutableListOf(transport)
        if (platform == "one" || platform == "midi") tags += getString(R.string.setup_beta)
        if (ready) tags += getString(R.string.setup_ble_ready)
        return tags.joinToString(" · ")
    }

    private fun stationMeta(station: Station): String {
        if (station.firmware.isNotBlank()) {
            return getString(R.string.firmware_format, station.firmware)
        }
        if (station.lastSeen > 0) {
            val format = DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.SHORT)
            return getString(R.string.last_seen_format, format.format(Date(station.lastSeen)))
        }
        return getString(R.string.unknown_device)
    }

    private fun confirmForget(station: Station) {
        AlertDialog.Builder(this)
            .setTitle(R.string.delete_confirm_title)
            .setMessage(getString(R.string.delete_confirm_message, station.displayName))
            .setPositiveButton(R.string.delete) { _, _ ->
                store.forget(station.key)
                renderSaved()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
            .getButton(AlertDialog.BUTTON_POSITIVE)
            .setTextColor(stationColor(R.attr.stationDanger))
    }

    private fun showBusy(busy: Boolean, discovering: Boolean) {
        probing = busy && !discovering
        this.discovering = discovering
        connectButton.isEnabled = !probing
        discoverButton.isEnabled = !busy
        hostInput.isEnabled = !probing
        portInput.isEnabled = !probing
        rememberCheck.isEnabled = !probing
        connectProgress.visibility = if (busy) View.VISIBLE else View.GONE
        bluetoothButton.visibility = if (BluetoothStationClient.hasPermissions(this) &&
            btScanner.isAdapterEnabled()) View.GONE else View.VISIBLE
        bluetoothButton.isEnabled = !probing
        discoverButton.alpha = if (busy) 0.6f else 1f
        connectButton.text = if (probing) getString(R.string.connecting) else getString(R.string.connect)
        discoverButton.setText(if (discovering) R.string.discovering else R.string.setup_refresh)
    }

    private fun showError(message: String) {
        statusText.text = message
        statusText.setTextColor(stationColor(R.attr.stationDanger))
        statusText.post { statusText.requestRectangleOnScreen(android.graphics.Rect(0, 0, statusText.width, statusText.height)) }
        statusText.visibility = View.VISIBLE
    }

    private fun probeErrorMessage(error: ProbeException): String =
        when (error.kind) {
            ProbeException.Kind.TIMEOUT -> getString(R.string.error_timeout)
            ProbeException.Kind.REFUSED -> getString(R.string.error_refused)
            ProbeException.Kind.UNKNOWN_HOST -> getString(R.string.error_unknown_host)
            ProbeException.Kind.SSL -> getString(R.string.error_ssl)
            ProbeException.Kind.UNAUTHORIZED -> getString(R.string.error_unauthorized)
            ProbeException.Kind.NOT_OPENSTATION -> getString(R.string.error_not_openstation)
            ProbeException.Kind.HTTP -> getString(R.string.error_http, error.httpCode)
            ProbeException.Kind.EMPTY, ProbeException.Kind.INVALID -> getString(R.string.error_host_required)
            else -> getString(R.string.error_connect)
        }

    private fun hostForInput(host: String): String =
        if (host.contains(':') && !host.startsWith("[")) "[$host]" else host

    private fun dp(value: Int): Int =
        (value * resources.displayMetrics.density).toInt()

    private fun hideKeyboard() {
        try {
            val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager
            imm.hideSoftInputFromWindow(hostInput.windowToken, 0)
        } catch (_: Exception) {}
    }

    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray,
    ) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == REQ_BT_PERM && grantResults.isNotEmpty()) {
            if (BluetoothStationClient.hasPermissions(this)) searchBluetooth()
            else explainBluetoothAccess { resumeBluetooth = true }
        }
    }

    override fun onResume() {
        super.onResume()
        if (resumeBluetooth) {
            resumeBluetooth = false
            if (BluetoothStationClient.hasPermissions(this)) searchBluetooth()
        }
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        if (requestCode == REQ_BT_ENABLE) {
            if (resultCode == RESULT_OK && btScanner.isAdapterEnabled()) searchBluetooth()
            return
        }
        if (requestCode == MobileUpdater.REQUEST_UNKNOWN_APP_SOURCES) {
            MobileUpdater.onInstallPermissionResult(this)
            return
        }
        super.onActivityResult(requestCode, resultCode, data)
    }

    override fun onDestroy() {
        MobileUpdater.dismissDialogs(this)
        stopAllDiscovery()
        executor.shutdownNow()
        super.onDestroy()
    }

    companion object {
        private const val REQ_BT_PERM = 2001
        private const val REQ_BT_ENABLE = 2002
    }
}
