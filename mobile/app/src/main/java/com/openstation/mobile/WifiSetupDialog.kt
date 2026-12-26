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
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONArray
import org.json.JSONObject

/**
 * Native dark-glass Wi-Fi configurator for the station.
 * Works 100% over Bluetooth (even on a freshly flashed station with no internet/router setup)
 * as well as over LAN Wi-Fi.
 */
class WifiSetupDialog(
    private val activity: Activity,
    private val transport: StationTransportManager,
) {
    private var dialog: Dialog? = null
    private var networkPrompt: AlertDialog? = null
    private lateinit var currentStatusView: TextView
    private lateinit var progressView: ProgressBar
    private lateinit var scanHintView: TextView
    private lateinit var listContainer: LinearLayout
    private lateinit var refreshBtn: Button
    private lateinit var hiddenBtn: Button
    private var busy = false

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

    fun dismiss() {
        networkPrompt?.dismiss()
        networkPrompt = null
        try { dialog?.dismiss() } catch (_: Throwable) {}
        dialog = null
    }

    fun show() {
        if (activity.isFinishing || activity.isDestroyed) return
        dismiss()

        val dlg = Dialog(activity, R.style.Theme_OpenStation_Dialog)
        dlg.requestWindowFeature(Window.FEATURE_NO_TITLE)

        val root = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundResource(R.drawable.bg_dialog)
            setPadding(dp(18), dp(18), dp(18), dp(16))
        }

        // Header row
        val headerRow = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val titleView = TextView(activity).apply {
            text = "Настройка Wi-Fi станции"
            setTextColor(activity.getColor(R.color.text))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 19f)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val closeView = TextView(activity).apply {
            text = "✕"
            setTextColor(activity.getColor(R.color.text_dim))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f)
            setPadding(dp(10), dp(4), dp(6), dp(4))
            setOnClickListener { dismiss() }
        }
        headerRow.addView(titleView)
        headerRow.addView(closeView)
        root.addView(headerRow)

        currentStatusView = TextView(activity).apply {
            setTextColor(activity.getColor(R.color.accent))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            setPadding(0, dp(6), 0, dp(10))
            val snap = transport.snapshot()
            text = if (snap.wifiConnected && snap.wifiSsid.isNotBlank()) {
                "Подключено: ${snap.wifiSsid}" +
                    (if (snap.wifiIp.isNotBlank()) " · ${snap.wifiIp}" else "")
            } else if (snap.wifiIp.isNotBlank()) {
                "Подключено · IP ${snap.wifiIp}"
            } else {
                "Станция не подключена к Wi-Fi · выберите сеть ниже"
            }
        }
        root.addView(currentStatusView)

        val progressRow = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(2), 0, dp(8))
        }
        progressView = ProgressBar(activity, null, android.R.attr.progressBarStyleSmall).apply {
            indeterminateTintList = android.content.res.ColorStateList.valueOf(activity.getColor(R.color.accent))
            layoutParams = LinearLayout.LayoutParams(dp(18), dp(18)).apply { marginEnd = dp(8) }
        }
        scanHintView = TextView(activity).apply {
            text = "Сканируем сети 2.4 и 5 ГГц на станции…"
            setTextColor(activity.getColor(R.color.text_dim))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
        }
        progressRow.addView(progressView)
        progressRow.addView(scanHintView)
        root.addView(progressRow)

        val scroll = ScrollView(activity).apply {
            isFillViewport = false
            val maxH = (activity.resources.displayMetrics.heightPixels * 0.48f).toInt().coerceAtLeast(dp(220))
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                maxH
            )
        }
        listContainer = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
        }
        scroll.addView(listContainer)
        root.addView(scroll)

        // Footer actions
        val btnRow = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(12), 0, 0)
        }
        refreshBtn = Button(activity).apply {
            text = "Обновить"
            isAllCaps = false
            setTextColor(activity.getColor(R.color.text))
            setBackgroundResource(R.drawable.bg_button_secondary)
            layoutParams = LinearLayout.LayoutParams(0, dp(46), 1f).apply { marginEnd = dp(8) }
            setOnClickListener { scanNetworks(refresh = true) }
        }
        hiddenBtn = Button(activity).apply {
            text = "Скрытая сеть…"
            isAllCaps = false
            setTextColor(activity.getColor(R.color.text))
            setBackgroundResource(R.drawable.bg_button_secondary)
            layoutParams = LinearLayout.LayoutParams(0, dp(46), 1f)
            setOnClickListener { showHiddenNetworkPrompt() }
        }
        btnRow.addView(refreshBtn)
        btnRow.addView(hiddenBtn)
        root.addView(btnRow)

        dlg.setContentView(root)
        dlg.window?.setLayout(
            (activity.resources.displayMetrics.widthPixels * 0.92f).toInt(),
            ViewGroup.LayoutParams.WRAP_CONTENT
        )
        dialog = dlg
        dlg.show()

        scanNetworks(refresh = true)
    }

    private fun setBusyState(isBusy: Boolean, message: String) {
        busy = isBusy
        progressView.visibility = if (isBusy) View.VISIBLE else View.GONE
        scanHintView.text = message
        scanHintView.visibility = if (message.isNotBlank()) View.VISIBLE else View.GONE
        refreshBtn.isEnabled = !isBusy
        hiddenBtn.isEnabled = !isBusy
    }

    private fun scanNetworks(refresh: Boolean) {
        if (busy) return
        setBusyState(true, "Сканируем Wi-Fi сети вокруг станции…")
        val path = if (refresh) "/api/wifi/scan?refresh=1" else "/api/wifi/scan?refresh=0"
        transport.executeApiAsync("GET", path) { res ->
            activity.runOnUiThread {
                if (activity.isFinishing || activity.isDestroyed || dialog?.isShowing != true) return@runOnUiThread
                if (res.status != 200) {
                    setBusyState(false, "Не удалось получить список Wi-Fi сетей (${res.status})")
                    return@runOnUiThread
                }
                try {
                    val j = JSONObject(res.body)
                    if (!j.optBoolean("ok", false)) {
                        setBusyState(false, j.optString("error", "Ошибка сканирования Wi-Fi"))
                        return@runOnUiThread
                    }
                    val connected = j.optBoolean("connected", false)
                    val curSsid = j.optString("currentSsid", "")
                    val ip = j.optString("ip", "")
                    currentStatusView.text = when {
                        connected && curSsid.isNotBlank() && ip.isNotBlank() ->
                            "Подключено: $curSsid · $ip"
                        connected && curSsid.isNotBlank() ->
                            "Подключено: $curSsid"
                        else ->
                            "Станция не подключена к Wi-Fi · выберите сеть"
                    }
                    currentStatusView.setTextColor(
                        activity.getColor(if (connected) R.color.success else R.color.warning)
                    )

                    val arr = j.optJSONArray("networks") ?: JSONArray()
                    val nets = ArrayList<WifiNet>(arr.length())
                    for (i in 0 until arr.length()) {
                        val o = arr.optJSONObject(i) ?: continue
                        val ssid = o.optString("ssid").trim()
                        if (ssid.isEmpty()) continue
                        nets.add(
                            WifiNet(
                                ssid = ssid,
                                rssi = o.optInt("rssi", -80),
                                signalPct = o.optInt("signalPct", 50),
                                band = o.optString("band", "2.4 ГГц"),
                                security = o.optString("security", "WPA2"),
                                open = o.optBoolean("open", false),
                                saved = o.optBoolean("saved", false),
                                networkId = o.optInt("networkId", -1),
                                connected = o.optBoolean("connected", false),
                            )
                        )
                    }
                    renderNetworks(nets)
                    setBusyState(
                        false,
                        if (nets.isEmpty()) "Сети не найдены. Нажмите «Обновить» или укажите скрытую сеть."
                        else "Найдено сетей: ${nets.size} · нажмите для подключения"
                    )
                } catch (t: Throwable) {
                    setBusyState(false, "Ошибка разбора списка сетей")
                }
            }
        }
    }

    private fun renderNetworks(nets: List<WifiNet>) {
        listContainer.removeAllViews()
        for (net in nets) {
            val row = LinearLayout(activity).apply {
                orientation = LinearLayout.VERTICAL
                setBackgroundResource(R.drawable.bg_row)
                setPadding(dp(14), dp(11), dp(14), dp(11))
                isClickable = true
                isFocusable = true
                setOnClickListener {
                    if (!busy) onNetworkClicked(net)
                }
            }

            val topLine = LinearLayout(activity).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            val ssidView = TextView(activity).apply {
                text = net.ssid
                setTextColor(activity.getColor(R.color.text))
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 15.5f)
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            val pctView = TextView(activity).apply {
                text = "${net.signalPct}%"
                setTextColor(
                    activity.getColor(
                        when {
                            net.connected -> R.color.success
                            net.signalPct >= 55 -> R.color.accent
                            else -> R.color.text_dim
                        }
                    )
                )
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            }
            topLine.addView(ssidView)
            topLine.addView(pctView)

            val metaParts = ArrayList<String>()
            if (net.connected) metaParts.add("Подключено")
            else if (net.saved) metaParts.add("Сохранена")
            metaParts.add(net.band)
            metaParts.add(if (net.open) "Открытая" else net.security)

            val subView = TextView(activity).apply {
                text = metaParts.joinToString(" · ")
                setTextColor(
                    activity.getColor(if (net.connected) R.color.success else R.color.text_dim)
                )
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
                setPadding(0, dp(3), 0, 0)
            }

            row.addView(topLine)
            row.addView(subView)

            val lp = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { bottomMargin = dp(8) }
            listContainer.addView(row, lp)
        }
    }

    private fun onNetworkClicked(net: WifiNet) {
        if (net.open) {
            performConnect(ssid = net.ssid, password = "", security = "OPEN", hidden = false)
            return
        }

        val box = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(14), dp(20), dp(6))
        }
        val passInput = EditText(activity).apply {
            hint = if (net.saved) "Оставьте пустым для сохранённого пароля" else "Пароль от «${net.ssid}»"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
            setBackgroundResource(R.drawable.bg_input)
            setTextColor(activity.getColor(R.color.text))
            setHintTextColor(activity.getColor(R.color.text_faint))
            setPadding(dp(14), dp(12), dp(14), dp(12))
            setSingleLine(true)
        }
        val showCheck = CheckBox(activity).apply {
            text = "Показать пароль"
            setTextColor(activity.getColor(R.color.text_dim))
            buttonTintList = activity.getColorStateList(R.color.checkbox_tint)
            setOnCheckedChangeListener { _, checked ->
                val sel = passInput.selectionEnd.coerceAtLeast(0)
                passInput.inputType = if (checked) {
                    InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
                } else {
                    InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
                }
                passInput.setSelection(sel.coerceAtMost(passInput.text.length))
            }
        }
        box.addView(passInput)
        box.addView(
            showCheck,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(8) }
        )

        val builder = AlertDialog.Builder(activity)
            .setTitle(net.ssid)
            .setView(box)
            .setPositiveButton("Подключиться") { _, _ ->
                val pw = passInput.text.toString()
                if (!net.saved && pw.length < 8 && net.security != "WEP") {
                    Toast.makeText(activity, "Пароль Wi-Fi должен быть не короче 8 символов", Toast.LENGTH_LONG).show()
                    return@setPositiveButton
                }
                performConnect(ssid = net.ssid, password = pw, security = net.security, hidden = false)
            }
            .setNegativeButton("Отмена", null)

        if (net.saved) {
            builder.setNeutralButton("Забыть сеть") { _, _ ->
                performForget(net)
            }
        }
        networkPrompt = builder.show()
    }

    private fun showHiddenNetworkPrompt() {
        val box = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(14), dp(20), dp(6))
        }
        val ssidInput = EditText(activity).apply {
            hint = "Имя сети (SSID)"
            inputType = InputType.TYPE_CLASS_TEXT
            setBackgroundResource(R.drawable.bg_input)
            setTextColor(activity.getColor(R.color.text))
            setHintTextColor(activity.getColor(R.color.text_faint))
            setPadding(dp(14), dp(12), dp(14), dp(12))
            setSingleLine(true)
        }
        val passInput = EditText(activity).apply {
            hint = "Пароль (оставьте пустым для открытой сети)"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
            setBackgroundResource(R.drawable.bg_input)
            setTextColor(activity.getColor(R.color.text))
            setHintTextColor(activity.getColor(R.color.text_faint))
            setPadding(dp(14), dp(12), dp(14), dp(12))
            setSingleLine(true)
        }
        box.addView(ssidInput)
        box.addView(
            passInput,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(10) }
        )

        networkPrompt = AlertDialog.Builder(activity)
            .setTitle("Скрытая сеть Wi-Fi")
            .setView(box)
            .setPositiveButton("Подключиться") { _, _ ->
                val ssid = ssidInput.text.toString().trim()
                val pw = passInput.text.toString()
                if (ssid.isEmpty()) {
                    Toast.makeText(activity, "Введите имя сети (SSID)", Toast.LENGTH_SHORT).show()
                    return@setPositiveButton
                }
                val sec = if (pw.isEmpty()) "OPEN" else "WPA2"
                performConnect(ssid = ssid, password = pw, security = sec, hidden = true)
            }
            .setNegativeButton("Отмена", null)
            .show()
    }

    private fun performConnect(ssid: String, password: String, security: String, hidden: Boolean) {
        if (busy) return
        setBusyState(true, "Подключаем станцию к «$ssid»… (до 15 сек)")
        val reqBody = JSONObject()
            .put("ssid", ssid)
            .put("password", password)
            .put("security", security)
            .put("hidden", hidden)
            .toString()

        transport.executeApiAsync("POST", "/api/wifi/connect", "application/json", reqBody) { res ->
            activity.runOnUiThread {
                if (activity.isFinishing || activity.isDestroyed || dialog == null) return@runOnUiThread
                val j = try { JSONObject(res.body) } catch (_: Throwable) { null }
                val ok = res.status == 200 && j?.optBoolean("ok", false) == true
                if (ok && j != null) {
                    val ip = j.optString("ip", "")
                    transport.onStationWifiConfigured(ssid, ip)
                    val ipLabel = if (ip.isNotBlank()) " (IP: $ip)" else ""
                    Toast.makeText(
                        activity,
                        "Станция подключена к Wi-Fi «$ssid»$ipLabel!",
                        Toast.LENGTH_LONG
                    ).show()
                    if (dialog?.isShowing == true) {
                        currentStatusView.text = "Подключено: $ssid" + (if (ip.isNotBlank()) " · $ip" else "")
                        currentStatusView.setTextColor(activity.getColor(R.color.success))
                        setBusyState(false, "Готово! Станция в сети «$ssid»$ipLabel")
                        scanNetworks(refresh = false)
                    }
                } else {
                    val err = j?.optString("error")?.takeIf { it.isNotBlank() }
                        ?: "Не удалось подключиться к «$ssid»"
                    Toast.makeText(activity, err, Toast.LENGTH_LONG).show()
                    if (dialog?.isShowing == true) {
                        setBusyState(false, err)
                    }
                }
            }
        }
    }

    private fun performForget(net: WifiNet) {
        if (busy) return
        setBusyState(true, "Удаляем сохранённую сеть «${net.ssid}»…")
        val body = JSONObject()
            .put("ssid", net.ssid)
            .put("networkId", net.networkId)
            .toString()
        transport.executeApiAsync("POST", "/api/wifi/forget", "application/json", body) { res ->
            activity.runOnUiThread {
                if (activity.isFinishing || activity.isDestroyed || dialog?.isShowing != true) return@runOnUiThread
                val result = runCatching { JSONObject(res.body) }.getOrNull()
                if (res.status !in 200..299 || result?.optBoolean("ok") != true) {
                    val reason = result?.optString("error")?.takeIf { it.isNotBlank() }
                        ?: "Не удалось удалить сеть «${net.ssid}»"
                    setBusyState(false, reason)
                    Toast.makeText(activity, reason, Toast.LENGTH_LONG).show()
                    return@runOnUiThread
                }
                setBusyState(false, "")
                transport.refreshWifiAndLanStateAsync()
                scanNetworks(refresh = false)
            }
        }
    }

    private fun dp(v: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), activity.resources.displayMetrics).toInt()
}
