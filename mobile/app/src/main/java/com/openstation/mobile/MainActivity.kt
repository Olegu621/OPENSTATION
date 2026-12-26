package com.openstation.mobile

import android.Manifest
import android.annotation.SuppressLint
import android.app.Activity
import android.app.AlertDialog
import android.app.DownloadManager
import android.bluetooth.BluetoothAdapter
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.Color
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.util.Base64
import android.util.Log
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsetsController
import android.webkit.JavascriptInterface
import android.webkit.PermissionRequest
import android.webkit.ValueCallback
import android.webkit.WebChromeClient
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.Button
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONObject
import java.io.ByteArrayInputStream

class MainActivity : Activity(), StationTransportManager.Listener {

    private lateinit var transportDot: View
    private lateinit var transportTitle: TextView
    private lateinit var wifiQuickBtn: TextView
    private lateinit var stationsQuickBtn: TextView

    private lateinit var webView: WebView
    private lateinit var progress: ProgressBar
    private lateinit var errorOverlay: ScrollView
    private lateinit var overlaySpinner: ProgressBar
    private lateinit var errorTitle: TextView
    private lateinit var errorDetail: TextView
    private lateinit var errorUrl: TextView
    private lateinit var retryButton: Button
    private lateinit var changeButton: Button

    private lateinit var transport: StationTransportManager
    private var selection: Bundle? = null
    private var wifiDialog: WifiSetupDialog? = null

    private val panel = StationPanel()
    private var promptedWifiOnce = false
    private var promptedBtEnableOnce = false

    private var filePathCallback: ValueCallback<Array<Uri>>? = null
    private var pendingDownload: PendingDownload? = null

    private data class PendingDownload(
        val url: String,
        val userAgent: String?,
        val contentDisposition: String?,
        val mimeType: String?,
        val contentLength: Long,
    )

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        transport = StationTransportManager.get(this)

        bindViews()
        setupWebView()

        ensurePermissionsAndStartConnect(savedInstanceState?.getBundle(STATE_SELECTION) ?: intent.extras)
        PlaybackService.start(this)
        window.decorView.postDelayed({
            if (!isFinishing && !isDestroyed) MobileUpdater.checkForUpdate(this, manual = false)
        }, 1800L)
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        selectStation(intent?.extras)
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putBundle(STATE_SELECTION, selection)
    }

    private fun selectStation(choice: Bundle?): Boolean {
        if (choice == null) return false
        val url = choice.getString(IntentKeys.EXTRA_BASE_URL)
        val bt = choice.getString(IntentKeys.EXTRA_BT_ADDRESS)
        if (url.isNullOrBlank() && bt.isNullOrBlank()) return false
        val name = choice.getString(IntentKeys.EXTRA_STATION_NAME)
        val remember = choice.getBoolean(IntentKeys.EXTRA_REMEMBER, true)
        selection = Bundle().apply {
            putString(IntentKeys.EXTRA_BASE_URL, url)
            putString(IntentKeys.EXTRA_BT_ADDRESS, bt)
            putString(IntentKeys.EXTRA_STATION_NAME, name)
            putBoolean(IntentKeys.EXTRA_REMEMBER, remember)
        }

        promptedWifiOnce = false
        wifiDialog?.dismiss()
        wifiDialog = null
        if (panel.current != null) {
            // Both stations share a virtual origin. Discard history, running scripts and
            // the old bridge before the transport can point at the new station.
            panel.detach()
            filePathCallback?.onReceiveValue(null)
            filePathCallback = null
            pendingDownload = null
            val old = webView
            val parent = old.parent as ViewGroup
            val index = parent.indexOfChild(old)
            old.stopLoading()
            parent.removeView(old)
            webView = WebView(this).apply { id = R.id.webView }
            parent.addView(webView, index, old.layoutParams)
            old.destroy()
            setupWebView()
            errorOverlay.visibility = View.VISIBLE
            progress.visibility = View.GONE
        }
        transport.connectToExplicitStation(url, bt, name, remember)
        return true
    }

    private fun bindViews() {
        transportDot = findViewById(R.id.transportDot)
        transportTitle = findViewById(R.id.transportTitle)
        wifiQuickBtn = findViewById(R.id.wifiQuickBtn)
        stationsQuickBtn = findViewById(R.id.stationsQuickBtn)

        webView = findViewById(R.id.webView)
        progress = findViewById(R.id.progress)
        errorOverlay = findViewById(R.id.errorOverlay)
        overlaySpinner = findViewById(R.id.overlaySpinner)
        errorTitle = findViewById(R.id.errorTitle)
        errorDetail = findViewById(R.id.errorDetail)
        errorUrl = findViewById(R.id.errorUrl)
        retryButton = findViewById(R.id.retryButton)
        changeButton = findViewById(R.id.changeButton)

        wifiQuickBtn.setOnClickListener { openWifiConfigurator() }
        stationsQuickBtn.setOnClickListener { changeStation() }
        retryButton.setOnClickListener { onRetryClicked() }
        changeButton.setOnClickListener { changeStation() }
    }

    private fun ensurePermissionsAndStartConnect(choice: Bundle?) {
        val needed = ArrayList<String>()
        for (p in BluetoothStationClient.requiredPermissions()) {
            if (checkSelfPermission(p) != PackageManager.PERMISSION_GRANTED) {
                needed.add(p)
            }
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            needed.add(Manifest.permission.POST_NOTIFICATIONS)
        }
        if (needed.isNotEmpty()) {
            requestPermissions(needed.toTypedArray(), REQUEST_BT_PERMISSIONS)
        } else {
            maybePromptEnableBluetooth()
        }

        if (!selectStation(choice)) transport.startAutoConnect()
    }

    @SuppressLint("MissingPermission")
    private fun maybePromptEnableBluetooth() {
        if (promptedBtEnableOnce) return
        if (!BluetoothStationClient.hasPermissions(this)) return
        val adapter = transport.btClient.getAdapter() ?: return
        if (!adapter.isEnabled) {
            promptedBtEnableOnce = true
            try {
                startActivityForResult(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE), REQUEST_ENABLE_BT)
            } catch (_: Throwable) {}
        }
    }

    private fun onRetryClicked() {
        if (!BluetoothStationClient.hasPermissions(this)) {
            requestPermissions(BluetoothStationClient.requiredPermissions(), REQUEST_BT_PERMISSIONS)
            return
        }
        val adapter = transport.btClient.getAdapter()
        if (adapter != null && !adapter.isEnabled) {
            promptedBtEnableOnce = false
            maybePromptEnableBluetooth()
            return
        }
        transport.startAutoConnect()
    }

    private fun openWifiConfigurator() {
        val snap = transport.snapshot()
        if (!snap.isConnected) {
            Toast.makeText(this, "Дождитесь подключения к станции по Bluetooth или Wi-Fi", Toast.LENGTH_SHORT).show()
            onRetryClicked()
            return
        }
        if (wifiDialog == null) {
            wifiDialog = WifiSetupDialog(this, transport)
        }
        wifiDialog?.show()
    }

    // --- StationTransportManager.Listener ------------------------------------

    override fun onTransportStateChanged(snapshot: StationTransportManager.ConnectionSnapshot) {
        if (isFinishing || isDestroyed) return

        // Update top bar dot, per-station edition title (Max / Midi [БЕТА] / One [БЕТА]), and Wi-Fi quick button
        val titlePrefix = snapshot.displayTitle
        when (snapshot.mode) {
            StationTransportManager.TransportMode.BLUETOOTH_AND_WIFI -> {
                transportDot.setBackgroundResource(R.drawable.bg_dot_ok)
                val ipShort = snapshot.wifiIp.ifBlank { snapshot.lanBaseUrl.removePrefix("http://") }
                transportTitle.text = "$titlePrefix · BT + Wi-Fi ($ipShort)"
            }
            StationTransportManager.TransportMode.WIFI -> {
                transportDot.setBackgroundResource(R.drawable.bg_dot_ok)
                val ipShort = snapshot.wifiIp.ifBlank { snapshot.lanBaseUrl.removePrefix("http://") }
                transportTitle.text = "$titlePrefix · Wi-Fi ($ipShort)"
            }
            StationTransportManager.TransportMode.BLUETOOTH -> {
                transportDot.setBackgroundResource(R.drawable.bg_dot_ok)
                transportTitle.text = "$titlePrefix · Bluetooth"
            }
            StationTransportManager.TransportMode.SEARCHING -> {
                transportDot.setBackgroundResource(R.drawable.bg_dot_warn)
                transportTitle.text = getString(R.string.searching_station_short)
            }
            StationTransportManager.TransportMode.DISCONNECTED -> {
                transportDot.setBackgroundResource(R.drawable.bg_dot_idle)
                transportTitle.text = getString(R.string.no_connection_title)
            }
        }
        transportTitle.setTextColor(
            getColor(
                when (snapshot.platform) {
                    "midi" -> R.color.success
                    "one" -> R.color.warning
                    else -> R.color.text
                }
            )
        )

        if (snapshot.isConnected && !snapshot.wifiConnected && snapshot.mode == StationTransportManager.TransportMode.BLUETOOTH) {
            wifiQuickBtn.text = getString(R.string.wifi_setup_needed_label)
            wifiQuickBtn.setTextColor(getColor(R.color.warning))
        } else if (snapshot.wifiSsid.isNotBlank()) {
            wifiQuickBtn.text = "Wi-Fi: ${snapshot.wifiSsid.take(12)}"
            wifiQuickBtn.setTextColor(getColor(R.color.accent))
        } else {
            wifiQuickBtn.text = getString(R.string.wifi_button_label)
            wifiQuickBtn.setTextColor(getColor(R.color.accent))
        }

        if (snapshot.isConnected) {
            errorOverlay.visibility = View.GONE
            panel.openIfNeeded()?.let { loadVirtualStationUi(it) }
            pushNativeStationProfileToWeb(snapshot)
            PlaybackService.start(this)

            // Freshly flashed station connected over Bluetooth with NO Wi-Fi:
            // automatically open the Wi-Fi setup sheet once so the user can pick their router right away!
            if (!promptedWifiOnce &&
                snapshot.mode == StationTransportManager.TransportMode.BLUETOOTH &&
                !snapshot.wifiConnected &&
                snapshot.wifiIp.isBlank()
            ) {
                promptedWifiOnce = true
                val page = panel.current
                webView.postDelayed({
                    if (page === panel.current && !isFinishing && !isDestroyed && !transport.snapshot().wifiConnected) {
                        openWifiConfigurator()
                    }
                }, 700L)
            }
        } else if (panel.current == null) {
            errorOverlay.visibility = View.VISIBLE
            val searching = snapshot.mode == StationTransportManager.TransportMode.SEARCHING
            overlaySpinner.visibility = if (searching) View.VISIBLE else View.GONE
            errorTitle.text = getString(
                if (searching) R.string.auto_connect_title else R.string.no_connection_title
            )
            errorDetail.text = snapshot.statusHint
            errorUrl.text = if (!BluetoothStationClient.hasPermissions(this)) {
                "Требуется разрешение Bluetooth"
            } else if (!transport.btClient.isAdapterEnabled()) {
                "Bluetooth на телефоне выключен"
            } else {
                "Автопоиск BLE / Classic BT + mDNS"
            }
        }
    }

    override fun onTelemetryMessage(rawWsJson: String) {
        val page = panel.current ?: return
        if (isFinishing || isDestroyed) return
        // Bound queue size if WebView is backgrounded
        while (page.telemetry.size >= 16) {
            page.telemetry.poll()
        }
        page.telemetry.offer(rawWsJson)
        runOnUiThread {
            if (panel.isCurrent(page) && !isFinishing && !isDestroyed && this::webView.isInitialized) {
                webView.evaluateJavascript("window.__osmFlushWs && window.__osmFlushWs();", null)
            }
        }
    }

    // --- Virtual Origin WebView + Native JS Bridge ---------------------------

    inner class NativeJsBridge internal constructor(private val page: StationPanel.Page) {
        // JavaScript invokes the bridge on its own thread. Serialize the ownership
        // check and dispatch with station selection on the main thread.
        private fun onCurrentPage(action: () -> Unit) {
            runOnUiThread {
                if (panel.isCurrent(page) && !isFinishing && !isDestroyed) action()
            }
        }

        @JavascriptInterface
        fun apiRequest(
            reqId: Int,
            method: String,
            pathWithQuery: String,
            contentType: String,
            body: String,
            isBase64: Boolean,
        ) = onCurrentPage {
            transport.executeApiAsync(method, pathWithQuery, contentType, body, isBase64) { res ->
                val packed = JSONObject()
                    .put("s", res.status)
                    .put("ct", res.contentType)
                    .put("b", res.body)
                    .put("b64", res.isBase64)
                    .toString()
                onCurrentPage {
                    page.responses[reqId] = packed
                    webView.evaluateJavascript(
                        "window.__osmNotifyApi && window.__osmNotifyApi($reqId);",
                        null
                    )
                }
            }
        }

        @JavascriptInterface
        fun takeResponse(reqId: Int): String =
            page.responses.remove(reqId).orEmpty()

        @JavascriptInterface
        fun wsOpen(@Suppress("UNUSED_PARAMETER") wsId: Int) = onCurrentPage {
            // Force an immediate status refresh when the Web UI opens /ws
            transport.executeApiAsync("GET", "/api/status") { res ->
                if (res.status == 200 && res.body.startsWith("{")) {
                    try {
                        val env = JSONObject()
                            .put("type", "telemetry")
                            .put("data", JSONObject(res.body))
                            .toString()
                        onCurrentPage { onTelemetryMessage(env) }
                    } catch (_: Throwable) {}
                }
            }
        }

        @JavascriptInterface
        fun wsSend(@Suppress("UNUSED_PARAMETER") wsId: Int, data: String) = onCurrentPage {
            transport.sendWsText(data)
        }

        @JavascriptInterface
        fun wsClose(@Suppress("UNUSED_PARAMETER") wsId: Int) = Unit

        @JavascriptInterface
        fun takeWsMessage(): String =
            page.telemetry.poll().orEmpty()

        @JavascriptInterface
        fun openWifiSetup() {
            onCurrentPage { openWifiConfigurator() }
        }

        @JavascriptInterface
        fun openStationPicker() {
            onCurrentPage { changeStation() }
        }

        @JavascriptInterface
        fun setTheme(theme: String) {
            val light = theme.equals("light", ignoreCase = true)
            onCurrentPage { applySystemBarTheme(light) }
        }
    }

    @Suppress("DEPRECATION")
    private fun applySystemBarTheme(light: Boolean) {
        if (isFinishing || isDestroyed) return
        val bg = if (light) Color.parseColor("#F4F6FB") else Color.parseColor("#070B14")
        try {
            window.statusBarColor = bg
            window.navigationBarColor = bg
            if (this::webView.isInitialized) {
                webView.setBackgroundColor(bg)
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                val mask = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS or
                    WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS
                window.insetsController?.setSystemBarsAppearance(if (light) mask else 0, mask)
            } else {
                var flags = window.decorView.systemUiVisibility
                flags = if (light) {
                    flags or View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR
                } else {
                    flags and View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR.inv()
                }
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    flags = if (light) {
                        flags or View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR
                    } else {
                        flags and View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR.inv()
                    }
                }
                window.decorView.systemUiVisibility = flags
            }
        } catch (_: Throwable) {}
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun setupWebView() {
        val settings = webView.settings
        settings.javaScriptEnabled = true
        settings.domStorageEnabled = true
        settings.databaseEnabled = true
        settings.loadsImagesAutomatically = true
        settings.javaScriptCanOpenWindowsAutomatically = true
        settings.setSupportMultipleWindows(false)
        settings.mediaPlaybackRequiresUserGesture = true
        settings.useWideViewPort = true
        settings.loadWithOverviewMode = true
        settings.setSupportZoom(false)
        settings.builtInZoomControls = false
        settings.displayZoomControls = false
        settings.setTextZoom(100)
        settings.defaultTextEncodingName = "UTF-8"
        settings.cacheMode = WebSettings.LOAD_NO_CACHE
        settings.mixedContentMode = WebSettings.MIXED_CONTENT_COMPATIBILITY_MODE
        settings.allowFileAccess = false
        settings.allowContentAccess = true
        settings.userAgentString = settings.userAgentString +
            " OpenStationMobile/" + BuildConfig.VERSION_NAME

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            @Suppress("DEPRECATION")
            settings.setForceDark(WebSettings.FORCE_DARK_OFF)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            settings.setAlgorithmicDarkeningAllowed(false)
        }

        webView.setBackgroundColor(getColor(R.color.bg))
        webView.overScrollMode = View.OVER_SCROLL_NEVER
        webView.isScrollbarFadingEnabled = true

        webView.webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(
                view: WebView?,
                request: WebResourceRequest?,
            ): WebResourceResponse? {
                val uri = request?.url ?: return null
                val host = uri.host?.lowercase().orEmpty()
                if (host != VIRTUAL_HOST) return null
                return serveVirtualResource(uri)
            }

            override fun onPageStarted(view: WebView?, url: String?, favicon: Bitmap?) {
                progress.visibility = View.VISIBLE
                progress.progress = 0
            }

            override fun onPageFinished(view: WebView?, url: String?) {
                progress.visibility = View.GONE
                injectEnhancements(view)
            }

            override fun shouldOverrideUrlLoading(
                view: WebView?,
                request: WebResourceRequest?,
            ): Boolean {
                if (request?.isForMainFrame != true) return false
                return handleUrl(request.url?.toString().orEmpty())
            }
        }

        webView.webChromeClient = object : WebChromeClient() {
            override fun onProgressChanged(view: WebView?, newProgress: Int) {
                progress.progress = newProgress
                if (newProgress >= 100) {
                    progress.visibility = View.GONE
                }
            }

            override fun onShowFileChooser(
                webView: WebView?,
                filePathCallback: ValueCallback<Array<Uri>>?,
                fileChooserParams: FileChooserParams?,
            ): Boolean {
                this@MainActivity.filePathCallback?.onReceiveValue(null)
                this@MainActivity.filePathCallback = filePathCallback
                val intent = try { fileChooserParams?.createIntent() } catch (_: Exception) { null }
                if (intent == null) {
                    this@MainActivity.filePathCallback = null
                    return false
                }
                return try {
                    startActivityForResult(intent, REQUEST_FILE)
                    true
                } catch (_: Exception) {
                    this@MainActivity.filePathCallback = null
                    false
                }
            }

            override fun onPermissionRequest(request: PermissionRequest?) {
                request?.deny()
            }

            override fun onConsoleMessage(consoleMessage: android.webkit.ConsoleMessage?): Boolean {
                Log.d("OpenStationWeb", "${consoleMessage?.message()} @${consoleMessage?.lineNumber()}")
                return true
            }
        }

        webView.setDownloadListener { url, userAgent, contentDisposition, mimeType, contentLength ->
            onDownloadRequested(url.orEmpty(), userAgent, contentDisposition, mimeType, contentLength)
        }
    }

    private fun loadVirtualStationUi(page: StationPanel.Page) {
        webView.addJavascriptInterface(NativeJsBridge(page), "OpenStationNative")
        progress.visibility = View.VISIBLE
        progress.progress = 0
        webView.loadUrl(VIRTUAL_ORIGIN)
    }

    private fun serveVirtualResource(uri: Uri): WebResourceResponse {
        val rawPath = uri.path.orEmpty().ifEmpty { "/" }
        if (rawPath == "/__osm_bridge.js") {
            return WebResourceResponse(
                "application/javascript",
                "UTF-8",
                ByteArrayInputStream(WebBridgeJs.SCRIPT.toByteArray(Charsets.UTF_8))
            )
        }

        // Direct GET /api/... resources (e.g. <img src="/api/...">)
        if (rawPath.startsWith("/api/")) {
            val pq = rawPath + (uri.encodedQuery?.let { "?$it" } ?: "")
            val res = transport.executeApi("GET", pq)
            val bytes = if (res.isBase64) {
                Base64.decode(res.body, Base64.DEFAULT)
            } else {
                res.body.toByteArray(Charsets.UTF_8)
            }
            val mime = res.contentType.substringBefore(';').trim().ifEmpty { "application/json" }
            return WebResourceResponse(
                mime,
                if (res.isBase64) null else "UTF-8",
                res.status.coerceIn(200, 599),
                if (res.status in 200..299) "OK" else "ERR",
                mapOf("Cache-Control" to "no-store"),
                ByteArrayInputStream(bytes)
            )
        }

        val normalized = when (rawPath) {
            "/", "" -> "index.html"
            else -> rawPath.trimStart('/')
        }
        val mime = guessMimeType(normalized)

        // Prefer live LAN static file when LAN is active (picks up future OTA Web UI changes),
        // with instant fallback to the bundled `assets/web_ui/` copy (works offline over Bluetooth!).
        val rawBytes: ByteArray = transport.fetchLanStaticAsset("/$normalized")?.second
            ?: readBundledWebAsset(normalized)
            ?: return WebResourceResponse(
                "text/plain",
                "UTF-8",
                404,
                "Not Found",
                emptyMap(),
                ByteArrayInputStream("Not found: $normalized".toByteArray(Charsets.UTF_8))
            )

        val finalBytes = if (mime == "text/html") {
            injectBridgeScriptTag(rawBytes)
        } else {
            rawBytes
        }
        return WebResourceResponse(
            mime,
            if (mime.startsWith("text/") || mime.contains("javascript") || mime.contains("json") || mime.contains("svg")) "UTF-8" else null,
            200,
            "OK",
            mapOf("Cache-Control" to "no-cache"),
            ByteArrayInputStream(finalBytes)
        )
    }

    private fun readBundledWebAsset(relPath: String): ByteArray? {
        if (relPath.contains("..")) return null
        return try {
            assets.open("web_ui/$relPath").use { it.readBytes() }
        } catch (_: Throwable) {
            null
        }
    }

    private fun injectBridgeScriptTag(htmlBytes: ByteArray): ByteArray {
        val html = String(htmlBytes, Charsets.UTF_8)
        if (html.contains("/__osm_bridge.js")) return htmlBytes
        val tag = """<script src="/__osm_bridge.js"></script>"""
        val headIdx = html.indexOf("<head>", ignoreCase = true)
        val patched = if (headIdx >= 0) {
            val insertAt = headIdx + "<head>".length
            html.substring(0, insertAt) + tag + html.substring(insertAt)
        } else {
            tag + html
        }
        return patched.toByteArray(Charsets.UTF_8)
    }

    private fun guessMimeType(path: String): String {
        val lower = path.lowercase()
        return when {
            lower.endsWith(".html") || lower.endsWith(".htm") -> "text/html"
            lower.endsWith(".js") || lower.endsWith(".mjs") -> "application/javascript"
            lower.endsWith(".css") -> "text/css"
            lower.endsWith(".svg") -> "image/svg+xml"
            lower.endsWith(".png") -> "image/png"
            lower.endsWith(".jpg") || lower.endsWith(".jpeg") -> "image/jpeg"
            lower.endsWith(".webp") -> "image/webp"
            lower.endsWith(".ico") -> "image/x-icon"
            lower.endsWith(".json") -> "application/json"
            else -> "application/octet-stream"
        }
    }

    private fun pushNativeStationProfileToWeb(snapshot: StationTransportManager.ConnectionSnapshot) {
        if (!this::webView.isInitialized || panel.current == null || snapshot.platform.isBlank()) return
        val meta = JSONObject()
            .put("platform", snapshot.platform)
            .put("edition", snapshot.edition)
            .put("isBeta", snapshot.isBeta)
            .put("hasAndroid", snapshot.hasAndroid)
            .put("hasHdmi", snapshot.hasHdmi)
            .put("hasLedMatrix", snapshot.hasLedMatrix)
            .put("hasZigbee", snapshot.hasZigbee)
            .put("hasRotaryVolume", snapshot.hasRotaryVolume)
            .toString()
        webView.evaluateJavascript("window.__osmApplyStationProfile && window.__osmApplyStationProfile($meta);", null)
    }

    private fun injectEnhancements(view: WebView?) {
        val raw = try {
            assets.open("mobile-enhancements.js").bufferedReader(Charsets.UTF_8).use { it.readText() }
        } catch (e: Throwable) {
            Log.w("OpenStationMobile", "mobile-enhancements.js missing", e)
            return
        }
        val js = raw.replace("__OPENSTATION_MOBILE_VERSION__", BuildConfig.VERSION_NAME)
        view?.evaluateJavascript(js) {
            pushNativeStationProfileToWeb(transport.snapshot())
        }
    }

    private fun handleUrl(url: String): Boolean {
        if (url.isBlank()) return false
        if (url.startsWith("http://$VIRTUAL_HOST") || url.startsWith("https://$VIRTUAL_HOST")) {
            return false
        }
        if (url.startsWith("about:") || url.startsWith("javascript:")) {
            return false
        }
        return try {
            startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
            true
        } catch (_: Exception) {
            Toast.makeText(this, R.string.external_link_error, Toast.LENGTH_SHORT).show()
            true
        }
    }

    private fun changeStation() {
        val snap = transport.snapshot()
        val address = try {
            if (snap.lanBaseUrl.isNotBlank()) StationAddress.parse(snap.lanBaseUrl, null) else null
        } catch (_: Exception) {
            null
        }
        val intent = Intent(this, SetupActivity::class.java)
            .putExtra(IntentKeys.EXTRA_FROM_MAIN, true)
        if (address != null) {
            intent.putExtra(
                IntentKeys.EXTRA_PREFILL_HOST,
                if (address.host.contains(':')) "[${address.host}]" else address.host
            )
            intent.putExtra(IntentKeys.EXTRA_PREFILL_PORT, address.port)
        }
        startActivityForResult(intent, REQUEST_CHANGE)
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        if (requestCode == REQUEST_FILE) {
            val callback = filePathCallback
            filePathCallback = null
            callback?.onReceiveValue(WebChromeClient.FileChooserParams.parseResult(resultCode, data))
            return
        }
        if (requestCode == MobileUpdater.REQUEST_UNKNOWN_APP_SOURCES) {
            MobileUpdater.onInstallPermissionResult(this)
            return
        }
        if (requestCode == REQUEST_ENABLE_BT) {
            transport.startAutoConnect()
            return
        }
        if (requestCode == REQUEST_CHANGE && resultCode == RESULT_OK) {
            selectStation(data?.extras)
            return
        }
        super.onActivityResult(requestCode, resultCode, data)
    }

    private fun onDownloadRequested(
        url: String,
        userAgent: String?,
        contentDisposition: String?,
        mimeType: String?,
        contentLength: Long,
    ) {
        val realUrl = if (url.startsWith("http://$VIRTUAL_HOST") && transport.snapshot().lanBaseUrl.isNotBlank()) {
            transport.snapshot().lanBaseUrl + url.removePrefix("http://$VIRTUAL_HOST")
        } else {
            url
        }
        if (!realUrl.startsWith("http://") && !realUrl.startsWith("https://")) {
            Toast.makeText(this, R.string.download_failed, Toast.LENGTH_SHORT).show()
            return
        }
        val download = PendingDownload(realUrl, userAgent, contentDisposition, mimeType, contentLength)
        if (Build.VERSION.SDK_INT in 23..28 &&
            checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED
        ) {
            pendingDownload = download
            requestPermissions(arrayOf(Manifest.permission.WRITE_EXTERNAL_STORAGE), REQUEST_STORAGE)
            return
        }
        enqueueDownload(download)
    }

    private fun enqueueDownload(download: PendingDownload) {
        try {
            val fileName = android.webkit.URLUtil.guessFileName(
                download.url,
                download.contentDisposition,
                download.mimeType ?: "application/octet-stream"
            )
            val request = DownloadManager.Request(Uri.parse(download.url))
                .setTitle(fileName)
                .setDescription(getString(R.string.downloading, fileName))
                .setNotificationVisibility(DownloadManager.Request.VISIBILITY_VISIBLE_NOTIFY_COMPLETED)
                .setDestinationInExternalPublicDir(Environment.DIRECTORY_DOWNLOADS, fileName)
                .setMimeType(download.mimeType ?: "application/octet-stream")
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
                request.setAllowedOverMetered(true)
            }
            request.setAllowedOverRoaming(true)
            if (!download.userAgent.isNullOrBlank()) {
                request.addRequestHeader("User-Agent", download.userAgent)
            }
            val manager = getSystemService(Context.DOWNLOAD_SERVICE) as DownloadManager
            manager.enqueue(request)
            Toast.makeText(this, R.string.download_started, Toast.LENGTH_SHORT).show()
        } catch (_: Exception) {
            Toast.makeText(this, R.string.download_failed, Toast.LENGTH_SHORT).show()
        } finally {
            pendingDownload = null
        }
    }

    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray,
    ) {
        if (requestCode == REQUEST_BT_PERMISSIONS) {
            maybePromptEnableBluetooth()
            transport.startAutoConnect()
            return
        }
        if (requestCode == REQUEST_STORAGE) {
            val download = pendingDownload
            if (grantResults.isNotEmpty() &&
                grantResults[0] == PackageManager.PERMISSION_GRANTED &&
                download != null
            ) {
                enqueueDownload(download)
            } else {
                pendingDownload = null
                Toast.makeText(this, R.string.permission_denied, Toast.LENGTH_SHORT).show()
            }
            return
        }
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if ((keyCode == KeyEvent.KEYCODE_VOLUME_UP || keyCode == KeyEvent.KEYCODE_VOLUME_DOWN) &&
            transport.snapshot().isConnected
        ) {
            val action = if (keyCode == KeyEvent.KEYCODE_VOLUME_UP) "vol_up" else "vol_down"
            transport.sendRemoteKey(action)
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onBackPressed() {
        if (this::webView.isInitialized && webView.canGoBack()) {
            webView.goBack()
            return
        }
        AlertDialog.Builder(this)
            .setTitle(R.string.back_dialog_title)
            .setMessage(R.string.back_dialog_message)
            .setPositiveButton(R.string.wifi_setup_menu) { _, _ -> openWifiConfigurator() }
            .setNeutralButton(R.string.change_station) { _, _ -> changeStation() }
            .setNegativeButton(R.string.exit) { _, _ -> finish() }
            .show()
    }

    override fun onStart() {
        super.onStart()
        transport.addListener(this)
    }

    override fun onStop() {
        transport.removeListener(this)
        super.onStop()
    }

    override fun onResume() {
        super.onResume()
        if (this::webView.isInitialized) {
            webView.onResume()
        }
        if (!transport.snapshot().isConnected) {
            transport.startAutoConnect()
        }
    }

    override fun onPause() {
        if (this::webView.isInitialized) {
            webView.onPause()
        }
        super.onPause()
    }

    override fun onDestroy() {
        panel.detach()
        MobileUpdater.dismissDialogs(this)
        wifiDialog?.dismiss()
        wifiDialog = null
        if (this::webView.isInitialized) {
            webView.stopLoading()
            webView.destroy()
        }
        super.onDestroy()
    }

    companion object {
        private const val STATE_SELECTION = "station_selection"
        private const val VIRTUAL_HOST = "openstation.local"
        private const val VIRTUAL_ORIGIN = "http://openstation.local/"
        private const val REQUEST_CHANGE = 1001
        private const val REQUEST_FILE = 1002
        private const val REQUEST_STORAGE = 1003
        private const val REQUEST_BT_PERMISSIONS = 1005
        private const val REQUEST_ENABLE_BT = 1006
    }
}
