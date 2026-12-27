package com.openstation.mobile

import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.graphics.Typeface
import android.text.InputType
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.ImageButton
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONArray
import org.json.JSONObject

/** Station-side Wi-Fi setup over the active LAN or Bluetooth transport. */
class WifiSetupDialog(
    private val activity: Activity,
    private val transport: StationTransportManager,
) {
    private var dialog: Dialog? = null
    private var networkPrompt: AlertDialog? = null
    private lateinit var currentStatusView: TextView
    private lateinit var progressView: ProgressBar
    private lateinit var scanHintView: TextView
    private lateinit var networksScroll: ScrollView
    private lateinit var listContainer: LinearLayout
    private lateinit var refreshBtn: Button
    private lateinit var hiddenBtn: Button
    private val requests = WifiDialogRequests()
    private lateinit var searchInfo: View
    private var timeout: Runnable? = null
    private val busy get() = requests.busy

    private data class WifiNet(
        val ssid: String,
        val rssi: Int,
        val signalPct: Int,
        val band: String,
        val security: String,
        val open: Boolean,
        val saved: Boolean,
        val networkId: Int,
        val connected: Boolean,
    )

    fun isShowing(): Boolean = dialog?.isShowing == true

    private fun cancelPending() {
        timeout?.let { progressView.removeCallbacks(it) }
        timeout = null
        requests.clear()
    }

    fun dismiss() {
        cancelPending()
        networkPrompt?.dismiss()
        networkPrompt = null
        try { dialog?.dismiss() } catch (_: Throwable) {}
        dialog = null
    }

    fun show() {
        if (activity.isFinishing || activity.isDestroyed) return
        dismiss()

        val theme = if (activity.usesPaperTheme) R.style.Theme_OpenStation_PaperDialog
            else R.style.Theme_OpenStation_Dialog
        val dlg = Dialog(activity, theme)
        dlg.requestWindowFeature(Window.FEATURE_NO_TITLE)

        val root = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(18), dp(9), dp(18), dp(14))
        }

        // Header row
        val headerRow = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val titleView = TextView(activity).apply {
            setText(R.string.wlan_title)
            setTextColor(activity.stationColor(R.attr.stationInk))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 19f)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val closeView = ImageButton(activity).apply {
            setImageResource(R.drawable.ic_close)
            setColorFilter(activity.stationColor(R.attr.stationInk))
            val ripple = TypedValue()
            activity.theme.resolveAttribute(android.R.attr.selectableItemBackgroundBorderless, ripple, true)
            setBackgroundResource(ripple.resourceId)
            setPadding(dp(12), dp(12), dp(12), dp(12))
            contentDescription = activity.getString(R.string.wlan_close)
            layoutParams = LinearLayout.LayoutParams(dp(48), dp(48))
            setOnClickListener { dismiss() }
        }
        headerRow.addView(titleView)
        headerRow.addView(closeView)
        root.addView(headerRow)

        currentStatusView = TextView(activity).apply {
            setTextColor(activity.stationColor(R.attr.stationAccent))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            setPadding(0, 0, 0, dp(8))
            visibility = View.GONE
        }

        val progressRow = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(2), 0, dp(8))
        }
        progressView = ProgressBar(activity, null, android.R.attr.progressBarStyleSmall).apply {
            indeterminateTintList = android.content.res.ColorStateList.valueOf(activity.stationColor(R.attr.stationAccent))
            layoutParams = LinearLayout.LayoutParams(dp(18), dp(18)).apply { marginEnd = dp(8) }
        }
        scanHintView = TextView(activity).apply {
            setTextColor(activity.stationColor(R.attr.stationSecondary))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
            accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
        }
        progressRow.addView(progressView)
        progressRow.addView(scanHintView)

        networksScroll = ScrollView(activity).apply {
            isFillViewport = false
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        listContainer = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
        }
        searchInfo = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, dp(10), 0, dp(8))
            addView(label(R.string.wlan_search_time, title = true))
            addView(label(R.string.wlan_search_tip))
        }
        // In landscape, long status messages must not consume the whole list.
        networksScroll.addView(LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            addView(currentStatusView)
            addView(progressRow)
            addView(searchInfo)
            addView(listContainer)
        })
        root.addView(networksScroll)

        // Footer actions
        val btnRow = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(12), 0, 0)
        }
        refreshBtn = Button(activity).apply {
            setText(R.string.wlan_refresh)
            minimumHeight = dp(48)
            stateListAnimator = null
            letterSpacing = 0f
            textSize = 14f
            setPadding(dp(4), dp(6), dp(4), dp(6))
            isAllCaps = false
            setTextColor(activity.stationColor(R.attr.stationInk))
            setBackgroundResource(R.drawable.bg_button_secondary)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(8) }
            setOnClickListener { scanNetworks(refresh = true) }
        }
        hiddenBtn = Button(activity).apply {
            setText(R.string.wlan_hidden)
            minimumHeight = dp(48)
            stateListAnimator = null
            letterSpacing = 0f
            textSize = 14f
            setPadding(dp(4), dp(6), dp(4), dp(6))
            isAllCaps = false
            setTextColor(activity.stationColor(R.attr.stationInk))
            setBackgroundResource(R.drawable.bg_button_secondary)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            setOnClickListener {
                if (requests.scanning) {
                    cancelPending()
                    setBusyState(false, activity.getString(R.string.wlan_repeat))
                }
                if (!busy) prompt(null)
            }
        }
        btnRow.addView(refreshBtn)
        btnRow.addView(hiddenBtn)
        root.addView(btnRow)

        dlg.setContentView(root)
        dialog = dlg
        dlg.setOnDismissListener {
            if (dialog === dlg) {
                cancelPending()
                dialog = null
            }
        }
        dlg.show()
        resize()
        scanNetworks(refresh = true)
    }

    fun resize() {
        val dlg = dialog?.takeIf { it.isShowing } ?: return
        val metrics = activity.resources.displayMetrics
        val compact = metrics.heightPixels < dp(440)
        // Keep retry and manual entry near the message. An empty list needn't
        // reserve the full results viewport, especially on tall phones.
        val maxHeight = when {
            listContainer.childCount > 0 -> dp(660)
            requests.scanning -> dp(344)
            else -> dp(235)
        }
        dlg.window?.setLayout(
            (metrics.widthPixels * 0.92f).toInt().coerceAtMost(dp(560)),
            (metrics.heightPixels * if (compact) 0.96f else 0.86f).toInt().coerceAtMost(maxHeight)
        )
    }

    private fun setBusyState(isBusy: Boolean, message: String) {
        if (isBusy) networksScroll.scrollTo(0, 0)
        progressView.visibility = if (isBusy) View.VISIBLE else View.GONE
        scanHintView.text = message
        scanHintView.visibility = if (message.isNotBlank()) View.VISIBLE else View.GONE
        searchInfo.visibility = if (requests.scanning && listContainer.childCount == 0) View.VISIBLE else View.GONE
        resize()
        refreshBtn.isEnabled = !isBusy
        refreshBtn.alpha = if (isBusy) 0.5f else 1f
        hiddenBtn.isEnabled = !isBusy || requests.scanning
    }

    private fun request(
        path: String, message: String, body: String? = null,
        result: (StationTransportManager.ApiResult) -> Unit,
    ) {
        val owner = dialog?.takeIf { it.isShowing } ?: return
        val ticket = requests.start(scan = body == null) ?: return
        setBusyState(true, message)
        fun finish(): Boolean {
            if (dialog !== owner || !requests.finish(ticket)) return false
            timeout?.let { progressView.removeCallbacks(it) }
            timeout = null
            return owner.isShowing && !activity.isFinishing && !activity.isDestroyed
        }
        timeout = Runnable {
            if (finish()) {
                setBusyState(false, if (ticket.scan)
                    activity.getString(R.string.wlan_timeout)
                else activity.getString(R.string.wlan_action_timeout))
            }
        }.also { progressView.postDelayed(it, if (ticket.scan) 26_000L else 40_000L) }
        transport.executeApiAsync(if (ticket.scan) "GET" else "POST", path, "application/json", body.orEmpty()) { res ->
            activity.runOnUiThread {
                if (finish()) result(res)
            }
        }
    }

    private fun scanNetworks(refresh: Boolean) {
        val path = if (refresh) "/api/wifi/scan?refresh=1" else "/api/wifi/scan?refresh=0"
        request(path, activity.getString(R.string.wlan_scan)) { res ->
            if (res.status != 200) {
                val reason = runCatching { JSONObject(res.body).optString("error") }.getOrNull()
                setBusyState(false, reason?.takeIf { it.isNotBlank() }
                    ?: activity.getString(R.string.wlan_failed))
                return@request
            }
            try {
                val j = JSONObject(res.body)
                if (!j.optBoolean("ok", false)) {
                    setBusyState(false, j.optString("error", activity.getString(R.string.wlan_failed)))
                    return@request
                }
                val connected = j.optBoolean("connected", false)
                val curSsid = j.optString("currentSsid", "")
                val ip = j.optString("ip", "")
                currentStatusView.visibility = View.VISIBLE
                currentStatusView.text = if (connected) {
                    listOf(activity.getString(R.string.wlan_online), curSsid, ip).filter { it.isNotBlank() }.joinToString(" · ")
                } else activity.getString(R.string.wlan_offline)
                currentStatusView.setTextColor(
                    activity.stationColor(if (connected) R.attr.stationSuccess else R.attr.stationWarning)
                )

                val arr = j.optJSONArray("networks") ?: JSONArray()
                val nets = ArrayList<WifiNet>(arr.length())
                for (i in 0 until arr.length()) {
                    val o = arr.optJSONObject(i) ?: continue
                    val ssid = o.optString("ssid")
                    if (ssid.isEmpty()) continue
                    nets.add(
                        WifiNet(
                            ssid = ssid,
                            rssi = o.optInt("rssi", -80),
                            signalPct = o.optInt("signalPct", 50).coerceIn(0, 100),
                            band = o.optString("band", "2.4 ГГц"),
                            security = o.optString("security", "WPA2"),
                            open = o.optBoolean("open", false),
                            saved = o.optBoolean("saved", false),
                            networkId = o.optInt("networkId", -1),
                            connected = o.optBoolean("connected", false),
                        )
                    )
                }
                renderNetworks(nets.sortedWith(
                    compareByDescending<WifiNet> { it.connected }.thenByDescending { it.saved }
                        .thenBy { unavailable(it) != null }.thenByDescending { it.signalPct }
                ))
                setBusyState(
                    false,
                    if (nets.isEmpty()) activity.getString(R.string.wlan_no_list)
                    else activity.getString(R.string.wlan_count, nets.size)
                )
            } catch (t: Throwable) {
                setBusyState(false, activity.getString(R.string.wlan_failed))
            }
        }
    }

    private fun renderNetworks(nets: List<WifiNet>) {
        listContainer.removeAllViews()
        for (net in nets) {
            val row = LinearLayout(activity).apply {
                orientation = LinearLayout.VERTICAL
                setBackgroundResource(R.drawable.bg_row)
                setPadding(0, dp(13), 0, dp(13))
                isClickable = true
                isFocusable = true
                setOnClickListener {
                    if (!busy) prompt(net)
                }
            }

            val topLine = LinearLayout(activity).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            val ssidView = TextView(activity).apply {
                text = net.ssid
                setTextColor(activity.stationColor(R.attr.stationInk))
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f)
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            val pctView = TextView(activity).apply {
                text = "${net.signalPct}%"
                contentDescription = activity.getString(R.string.wlan_band, net.signalPct)
                setPadding(dp(10), 0, 0, 0)
                setTextColor(activity.stationColor(if (net.connected) R.attr.stationSuccess else R.attr.stationSecondary))
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
                typeface = Typeface.MONOSPACE
            }
            topLine.addView(ssidView)
            topLine.addView(pctView)

            val metaParts = ArrayList<String>()
            val unsupported = unavailable(net) != null
            if (unsupported) metaParts.add(activity.getString(R.string.wlan_unavailable))
            else if (net.connected) metaParts.add(activity.getString(R.string.wlan_online))
            else if (net.saved) metaParts.add(activity.getString(R.string.wlan_saved))
            val unit = activity.getString(R.string.setup_ghz)
            metaParts.add(net.band.replace("ГГц", unit).replace("GHz", unit))
            metaParts.add(if (net.open) activity.getString(R.string.wlan_open) else net.security)

            val subView = TextView(activity).apply {
                text = metaParts.joinToString(" · ")
                setTextColor(
                    activity.stationColor(if (net.connected) R.attr.stationSuccess else if (unsupported) R.attr.stationWarning else R.attr.stationSecondary)
                )
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
                setPadding(0, dp(3), 0, 0)
            }

            row.addView(topLine)
            row.addView(subView)

            val lp = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
            listContainer.addView(row, lp)
        }
    }

    private fun unavailable(net: WifiNet): Int? =
        when (WifiForm.problem(net.ssid, "", net.security, net.saved, transport.snapshot().platform)) {
            WifiForm.Problem.ENTERPRISE -> R.string.wlan_enterprise
            WifiForm.Problem.WPA3 -> R.string.wlan_wpa3
            else -> null
        }

    private fun label(message: Int, title: Boolean = false) = TextView(activity).apply {
        setText(message)
        setTextColor(activity.stationColor(if (title) R.attr.stationInk else R.attr.stationSecondary))
        textSize = if (title) 16f else 14f
        if (title) typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setPadding(0, dp(4), 0, dp(8))
    }

    private fun input(placeholder: Int, secret: Boolean) = EditText(activity).apply {
        setHint(placeholder)
        inputType = InputType.TYPE_CLASS_TEXT or if (secret) InputType.TYPE_TEXT_VARIATION_PASSWORD
            else InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        setBackgroundResource(R.drawable.bg_input)
        setTextColor(activity.stationColor(R.attr.stationInk))
        setHintTextColor(activity.stationColor(R.attr.stationFaint))
        setPadding(dp(14), dp(12), dp(14), dp(12))
        setSingleLine(true)
        textSize = 16f
        minimumHeight = dp(50)
    }

    private fun check(label: Int) = CheckBox(activity).apply {
        setText(label)
        minimumHeight = dp(48)
        setTextColor(activity.stationColor(R.attr.stationInk))
        buttonTintList = activity.getColorStateList(R.color.checkbox_tint)
    }

    /** Hidden networks must be explicitly marked as open. Tapping a visible SSID
     * only opens this prompt and never silently switches the station to another AP. */
    private fun prompt(net: WifiNet?) {
        val box = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(12), dp(20), dp(4))
        }
        val name = input(R.string.wlan_new_name, false)
        val pass = input(R.string.wlan_pass, true)
        val open = check(R.string.wlan_unprotected)
        val reveal = check(R.string.wlan_show)
        val blocked = net?.let(::unavailable)
        if (net == null) {
            box.addView(name)
            box.addView(open)
        }
        if (net != null) {
            val info = when {
                blocked != null -> blocked
                net.open -> R.string.wlan_open_notice
                net.connected -> R.string.wlan_rejoin
                net.saved -> R.string.wlan_saved_pass
                else -> null
            }
            if (info != null) box.addView(label(info))
        }
        if (blocked == null && net?.open != true) {
            box.addView(pass)
            box.addView(reveal)
            open.setOnCheckedChangeListener { _, checked ->
                val visibility = if (checked) View.GONE else View.VISIBLE
                pass.visibility = visibility
                reveal.visibility = visibility
                if (checked) reveal.isChecked = false
            }
            reveal.setOnCheckedChangeListener { _, checked ->
                val index = pass.selectionEnd.coerceIn(0, pass.length())
                pass.transformationMethod = if (checked) null
                    else android.text.method.PasswordTransformationMethod.getInstance()
                pass.setSelection(index)
            }
        }
        if (net?.saved == true) {
            box.addView(Button(activity).apply {
                setText(R.string.wlan_forget)
                isAllCaps = false
                minimumHeight = dp(48)
                setTextColor(activity.stationColor(R.attr.stationDanger))
                setBackgroundResource(android.R.drawable.list_selector_background)
                setOnClickListener {
                    networkPrompt?.dismiss()
                    networkPrompt = AlertDialog.Builder(activity)
                        .setTitle(activity.getString(R.string.wlan_forget_title, net.ssid))
                        .setMessage(R.string.wlan_forget_notice)
                        .setNegativeButton(android.R.string.cancel, null)
                        .setPositiveButton(R.string.wlan_forget) { _, _ -> performForget(net) }
                        .show()
                    networkPrompt?.getButton(AlertDialog.BUTTON_POSITIVE)
                        ?.setTextColor(activity.stationColor(R.attr.stationDanger))
                }
            })
        }
        val canJoin = blocked == null && !(net?.open == true && net.connected)
        val builder = AlertDialog.Builder(activity)
            .setTitle(net?.ssid ?: activity.getString(R.string.wlan_hidden))
            .setView(ScrollView(activity).apply { addView(box) })
            .setNegativeButton(if (canJoin) android.R.string.cancel else R.string.wlan_close, null)
        if (canJoin) builder.setPositiveButton(
            if (net?.connected == true) R.string.wlan_replace else R.string.wlan_connect, null
        )
        val sheet = builder.create()
        @Suppress("DEPRECATION")
        sheet.window?.setSoftInputMode(android.view.WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
        sheet.show()
        networkPrompt = sheet
        sheet.getButton(AlertDialog.BUTTON_NEGATIVE).isAllCaps = false
        if (!canJoin) return
        val connect = sheet.getButton(AlertDialog.BUTTON_POSITIVE)
        connect.isAllCaps = false
        // Android dismisses dialogs even if validation fails in a builder callback.
        connect.setOnClickListener {
            val ssid = net?.ssid ?: name.text.toString()
            val sec = net?.security ?: if (open.isChecked) "OPEN" else "WPA2"
            val pw = if (net?.open == true || open.isChecked) "" else pass.text.toString()
            val useSaved = net?.saved == true && !net.connected
            val problem = WifiForm.problem(ssid, pw, sec, useSaved, transport.snapshot().platform)
            if (problem != null) {
                val field = if (problem == WifiForm.Problem.NAME && net == null) name else pass
                field.requestFocus()
                field.error = activity.getString(when (problem) {
                    WifiForm.Problem.NAME -> R.string.wlan_name_error
                    WifiForm.Problem.PASSWORD -> R.string.wlan_required
                    WifiForm.Problem.LENGTH -> R.string.wlan_length
                    WifiForm.Problem.ENTERPRISE -> R.string.wlan_enterprise
                    WifiForm.Problem.WPA3 -> R.string.wlan_wpa3
                })
                return@setOnClickListener
            }
            if (isShowing() && !busy) {
                sheet.dismiss()
                performConnect(ssid, pw, sec, net == null)
            }
        }
        pass.setOnEditorActionListener { _, action, _ ->
            if (action == android.view.inputmethod.EditorInfo.IME_ACTION_DONE) connect.performClick() else false
        }
    }

    private fun performConnect(ssid: String, password: String, security: String, hidden: Boolean) {
        if (busy) return
        val reqBody = JSONObject()
            .put("ssid", ssid)
            .put("password", password)
            .put("security", security)
            .put("hidden", hidden)
            .toString()

        request("/api/wifi/connect", activity.getString(R.string.wlan_joining, ssid), reqBody) { res ->
            val j = try { JSONObject(res.body) } catch (_: Throwable) { null }
            val ok = res.status == 200 && j?.optBoolean("ok", false) == true
            if (ok && j != null) {
                val ip = j.optString("ip", "")
                transport.onStationWifiConfigured(ssid, ip)
                val message = activity.getString(R.string.wlan_joined, ssid)
                Toast.makeText(activity, message, Toast.LENGTH_LONG).show()
                if (isShowing()) {
                    currentStatusView.visibility = View.VISIBLE
                    currentStatusView.text = message
                    currentStatusView.setTextColor(activity.stationColor(R.attr.stationSuccess))
                    setBusyState(false, "")
                    scanNetworks(refresh = false)
                }
            } else {
                val err = j?.optString("error")?.takeIf { it.isNotBlank() }
                    ?: activity.getString(R.string.wlan_join_failed, ssid)
                Toast.makeText(activity, err, Toast.LENGTH_LONG).show()
                setBusyState(false, err)
            }
        }
    }

    private fun performForget(net: WifiNet) {
        if (busy) return
        val body = JSONObject()
            .put("ssid", net.ssid)
            .put("networkId", net.networkId)
            .toString()
        request("/api/wifi/forget", activity.getString(R.string.wlan_forgetting, net.ssid), body) { res ->
            val result = runCatching { JSONObject(res.body) }.getOrNull()
            if (res.status !in 200..299 || result?.optBoolean("ok") != true) {
                val reason = result?.optString("error")?.takeIf { it.isNotBlank() }
                    ?: activity.getString(R.string.wlan_forget_failed, net.ssid)
                setBusyState(false, reason)
                Toast.makeText(activity, reason, Toast.LENGTH_LONG).show()
                return@request
            }
            setBusyState(false, "")
            transport.refreshWifiAndLanStateAsync()
            scanNetworks(refresh = false)
        }
    }

    private fun dp(v: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), activity.resources.displayMetrics).toInt()
}
