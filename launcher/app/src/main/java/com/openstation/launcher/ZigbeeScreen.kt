package com.openstation.launcher

import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Handler
import android.os.Looper
import android.text.SpannableString
import android.text.Spanned
import android.text.TextUtils
import android.text.style.ForegroundColorSpan
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.LinearLayout.LayoutParams as RowParams
import android.widget.ScrollView
import android.widget.TextView
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.util.Locale
import kotlin.concurrent.thread
import kotlin.math.roundToInt

/** Native TV controls for Zigbee and Yandex devices. Only OK sends a command. */
class ZigbeeScreen(context: Context, private val onClose: () -> Unit) : FrameLayout(context) {
    private val ui = Handler(Looper.getMainLooper())
    private val poll = Runnable { request() }
    private var generation = 0
    private var reading = false
    private var sending = false
    private val rows = linkedMapOf<String, TextView>()
    private var devices = emptyList<ZigbeeTvDevice>()
    private var selected: ZigbeeTvDevice? = null

    private val network = label("Подключаемся…", 14)
    private val message = label("", 13)
    private val refresh = button("Обновить") { request() }
    private val close = button("К обзору") { returnHome() }
    private val list = column()
    private val deviceList = ScrollView(context).apply {
        isFocusable = false
        isVerticalScrollBarEnabled = false
        visibility = GONE
        addView(list)
    }
    private val panel = column()
    private val title = label("Устройства", 19, true)
    private val state = label("", 14)
    private val power = button("") { selected?.let { send(it.powerCommand) } }
    private val editor = ZigbeeTvEditor()
    private val brightness = button("") { send("brightness", editor.brightness) }
    private val hue = button("") { send("color", rgb = previewColor()) }
    private val saturation = button("") { send("color", rgb = previewColor()) }
    private val temperature = button("") { send("color_temp", ZigbeeTvDevice.mireds(editor.kelvin)) }
    private val palette = LinearLayout(context)
    private val colors = linkedMapOf(
        "#FF0000" to "Красный", "#FF8000" to "Оранжевый", "#FFDF00" to "Жёлтый",
        "#00FF00" to "Зелёный", "#00DFFF" to "Голубой", "#0000FF" to "Синий",
        "#8000FF" to "Фиолетовый", "#FF0090" to "Розовый", "#FFFFFF" to "Белый"
    )
    private val swatches = colors.map { (color, name) ->
        button("") { send("color", rgb = color) }.apply {
            contentDescription = name
            setCompoundDrawables(null, dot(color, 24), null, null)
            setPadding(0, dp(7), 0, 0)
        }
    }
    private val controls = listOf(listOf(power), listOf(brightness), swatches,
        listOf(hue), listOf(saturation), listOf(temperature))

    private val editorRoot = column()
    private var lastActions = emptyList<HomeScene>()
    private var webAddress: String? = null
    private val overview = StationHomeScreen(context, ::editDevice, { request() }, ::runScene)

    private fun editDevice(device: ZigbeeTvDevice) {
        if (devices.none { it.ieee == device.ieee }) return
        overview.visibility = GONE
        editorRoot.visibility = VISIBLE
        rows[device.ieee]?.requestFocus()
        showDevice(device)
        (controls.firstOrNull { it.first().isShown }?.first() ?: rows[device.ieee] ?: close).requestFocus()
    }

    private fun returnHome() {
        editorRoot.visibility = GONE
        overview.visibility = VISIBLE
        overview.focusFirst()
    }

    private fun runScene(scene: HomeScene) {
        if (sending || scene !in lastActions) return
        val body = if (scene.revision == null) JSONObject().put("scenarioId", scene.id)
        else JSONObject().put("op", "run").put("id", scene.id).put("rev", scene.revision)
        overview.notice("Запускаем сценарий…")
        request(body)
    }

    init {
        addView(overview, LayoutParams(-1, -1))
        val root = editorRoot.apply {
            visibility = GONE
            setPadding(dp(42), dp(28), dp(42), dp(22))
        }
        TvStage.backdrop(root, TvStage.Style.HOUSE)
        addView(root, LayoutParams(-1, -1))
        root.addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(label("Умный дом", 23, true))
            addView(network, RowParams(0, -2, 1f).apply { marginStart = dp(18) })
            addView(refresh, RowParams(-2, dp(38)))
            addView(close, RowParams(-2, dp(38)).apply { marginStart = dp(8) })
        })
        root.addView(LinearLayout(context).apply {
            addView(deviceList, RowParams(dp(274), -1).apply { marginEnd = dp(14) })
            addView(ScrollView(context).apply {
                isFillViewport = true
                isFocusable = false
                addView(panel)
            }, RowParams(0, -1, 1f))
        }, RowParams(-1, 0, 1f).apply { topMargin = dp(14) })
        root.addView(message, RowParams(-1, dp(26)))
        UiTokens.surface(panel)
        panel.setPadding(dp(15), dp(12), dp(15), dp(12))
        panel.addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(title, RowParams(0, -2, 1f).apply { marginEnd = dp(8) })
            addView(power, RowParams(-2, dp(38)))
        }, RowParams(-1, dp(38)))
        panel.addView(state, RowParams(-1, -2).apply { topMargin = dp(3) })
        swatches.forEachIndexed { index, swatch ->
            palette.addView(swatch, RowParams(0, -1, 1f).apply { if (index > 0) marginStart = dp(5) })
        }
        for (row in listOf(brightness, palette, hue, saturation, temperature)) {
            row.minimumHeight = dp(39)
            panel.addView(row, RowParams(-1, if (row === palette) dp(39) else -2).apply { topMargin = dp(7) })
        }
        showDevice(null)
        state.text = "Получаем список устройств…"
    }

    override fun onWindowVisibilityChanged(visibility: Int) {
        super.onWindowVisibilityChanged(visibility)
        if (visibility == VISIBLE) request() else stopPolling()
    }

    override fun onDetachedFromWindow() {
        stopPolling()
        super.onDetachedFromWindow()
    }

    private fun stopPolling() {
        generation++
        reading = false
        sending = false
        ui.removeCallbacksAndMessages(null)
    }

    fun focusFirst() {
        if (overview.isShown) overview.focusFirst() else (rows.values.firstOrNull() ?: refresh).requestFocus()
    }

    fun backToDevices(): Boolean {
        if (overview.visibility == VISIBLE) return overview.upOneLevel()
        returnHome()
        return true
    }

    // Keep arrow navigation predictable even with nested ScrollViews.
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (overview.visibility == VISIBLE) return super.dispatchKeyEvent(event)
        val key = event.keyCode
        if (key !in KeyEvent.KEYCODE_DPAD_UP..KeyEvent.KEYCODE_DPAD_RIGHT) return super.dispatchKeyEvent(event)
        if (event.action != KeyEvent.ACTION_DOWN) return true
        val current = findFocus()
        if (current == null) {
            focusFirst()
            return true
        }
        val horizontal = key == KeyEvent.KEYCODE_DPAD_LEFT || key == KeyEvent.KEYCODE_DPAD_RIGHT
        val delta = if (key == KeyEvent.KEYCODE_DPAD_UP || key == KeyEvent.KEYCODE_DPAD_LEFT) -1 else 1
        val actions = controls.filter { it.first().isShown }
        val index = rows.values.indexOf(current)
        when {
            current == refresh || current == close -> when {
                horizontal -> (if (delta < 0) refresh else close).requestFocus()
                delta > 0 -> rows[selected?.ieee]?.requestFocus()
            }
            index >= 0 -> when {
                horizontal && delta > 0 -> actions.firstOrNull()?.first()?.requestFocus()
                !horizontal && index + delta < 0 -> refresh.requestFocus()
                !horizontal -> rows.values.elementAtOrNull(index + delta)?.requestFocus()
            }
            !horizontal -> {
                val next = actions.indexOfFirst { current in it } + delta
                if (next < 0) close.requestFocus()
                else actions.getOrNull(next)?.first()?.requestFocus()
            }
            current == power -> if (delta < 0) backToDevices()
            current in swatches -> {
                val next = swatches.indexOf(current) + delta
                if (next < 0) backToDevices() else swatches.getOrNull(next)?.requestFocus()
            }
            else -> adjust(current, delta, event.repeatCount)
        }
        return true
    }

    private fun adjust(current: View?, delta: Int, repeat: Int) {
        if (sending) return
        val control = when (current) {
            brightness -> ZigbeeTvEditor.Control.BRIGHTNESS
            temperature -> ZigbeeTvEditor.Control.TEMPERATURE
            hue -> ZigbeeTvEditor.Control.HUE
            saturation -> ZigbeeTvEditor.Control.SATURATION
            else -> return
        }
        editor.adjust(control, delta, repeat)
        drawPreview()
    }

    private fun previewColor(): String {
        val rgb = Color.HSVToColor(floatArrayOf(editor.hue.toFloat(), editor.saturation / 100f, 1f))
        return String.format(Locale.US, "#%06X", rgb and 0xffffff)
    }

    private fun drawPreview() {
        brightness.text = "Яркость     ‹   ${editor.brightness} %   ›"
        temperature.text = "Белый свет     ‹   ${editor.kelvin} К   ›"
        val rgb = previewColor()
        hue.text = "Оттенок     ‹   ${editor.hue}°   ›      $rgb"
        hue.setCompoundDrawables(dot(rgb, 21), null, null, null)
        saturation.text = "Насыщенность     ‹   ${editor.saturation} %   ›"
    }

    private fun showDevice(device: ZigbeeTvDevice?, reset: Boolean = true, confirmedCommand: String? = null) {
        selected = device
        rows.forEach { (id, row) ->
            row.isSelected = id == device?.ieee
            row.setTextColor(if (row.isSelected) UiTokens.ACCENT else UiTokens.TEXT_PRIMARY)
        }
        power.visibility = if (device?.canSwitch == true) VISIBLE else GONE
        brightness.visibility = if (device?.canDim == true) VISIBLE else GONE
        palette.visibility = if (device?.canSetRgb == true) VISIBLE else GONE
        hue.visibility = palette.visibility
        saturation.visibility = palette.visibility
        temperature.visibility = if (device?.canSetWhite == true) VISIBLE else GONE
        if (device == null) {
            title.text = "Нет устройств"
            panel.gravity = Gravity.CENTER_VERTICAL
            title.gravity = Gravity.CENTER
            state.gravity = Gravity.CENTER
            state.maxLines = 6
            return
        }
        panel.gravity = Gravity.TOP
        title.gravity = Gravity.START or Gravity.CENTER_VERTICAL
        state.gravity = Gravity.START
        title.text = device.name
        power.text = when (device.on) {
            true -> "Выключить"
            false -> "Включить"
            null -> "Переключить"
        }
        state.maxLines = if (device.canSetRgb) 2 else 8
        state.text = listOf(device.summary(), device.model, device.readings)
            .filter { it.isNotBlank() }.joinToString("   ·   ")
        swatches.forEachIndexed { i, swatch ->
            swatch.isSelected = colors.keys.elementAt(i) == device.activeColor
        }
        val hsv = FloatArray(3)
        Color.colorToHSV(Color.parseColor(device.color ?: "#FF0000"), hsv)
        editor.sync(device, hsv[0].roundToInt(), (hsv[1] * 100).roundToInt(), reset, confirmedCommand)
        drawPreview()
    }

    private fun ZigbeeTvDevice.summary(): String {
        if (!online) return "Нет связи"
        return listOfNotNull(
            on?.let { if (it) "Вкл" else "Выкл" },
            brightness?.takeIf { on != false }?.let { "$it %" },
            activeColor,
            activeTemperature?.let { "${ZigbeeTvDevice.kelvin(it)} К" }
        ).joinToString("   ·   ").ifEmpty { "В сети" }
    }

    private fun applyStatus(status: JSONObject, confirmed: JSONObject? = null) {
        val ready = status.optBoolean("ready")
        val array = status.optJSONArray("devices") ?: org.json.JSONArray()
        val zbList = (0 until array.length()).mapNotNull { index ->
            array.optJSONObject(index)?.let { parseDevice(it, ready) }
        }
        val yArr = status.optJSONArray("yandexDevices") ?: org.json.JSONArray()
        val yList = (0 until yArr.length()).mapNotNull { index ->
            yArr.optJSONObject(index)?.let { parseYandexDevice(it) }
        }
        devices = (zbList + yList)
            .filter { it.ieee.isNotBlank() }.distinctBy { it.ieee }
            .sortedWith(compareBy({ it.name.lowercase() }, { it.ieee }))
        if (status.has("home") || status.has("yandexScenes")) lastActions = HomeScene.from(status)
        overview.update(devices, lastActions, webAddress, true)
        val yCount = yList.size
        network.text = when {
            !status.optBoolean("hardwarePresent", ready) && yCount == 0 -> "Модуль Zigbee не найден"
            !ready && yCount == 0 -> "Модуль Zigbee недоступен"
            yCount > 0 && zbList.isEmpty() -> "Яндекс    ·    Устройств: $yCount"
            yCount > 0 -> "Zigbee ${zbList.count { it.online }}/${zbList.size}    ·    Яндекс: $yCount"
            else -> "Zigbee    ·    В сети ${devices.count { it.online }} из ${devices.size}"
        }
        val focused = findFocus()
        val previousId = selected?.ieee
        val current = devices.firstOrNull { it.ieee == previousId } ?: devices.firstOrNull()
        val rebuild = rows.keys.toList() != devices.map { it.ieee }
        val restore = (rebuild && list.hasFocus()) || (panel.hasFocus() && current?.ieee != previousId)
        deviceList.visibility = if (devices.isEmpty()) GONE else VISIBLE
        if (rebuild) {
            rows.clear()
            list.removeAllViews()
            devices.forEach { device ->
                val id = device.ieee
                val row = button("") {
                    rows[id]?.requestFocus()
                    if (selected?.ieee != id) showDevice(devices.firstOrNull { it.ieee == id })
                    controls.firstOrNull { it.first().isShown }?.first()?.requestFocus()
                }.apply {
                    gravity = Gravity.CENTER_VERTICAL
                    maxLines = 2
                    setOnFocusChangeListener { _, hasFocus ->
                        if (hasFocus) showDevice(devices.firstOrNull { it.ieee == id })
                        hint()
                    }
                }
                rows[id] = row
                list.addView(row, RowParams(-1, dp(59)).apply { bottomMargin = dp(7) })
            }
        }
        devices.forEach { d ->
            val row = rows.getValue(d.ieee)
            val name = d.name.take(28)
            val text = "$name\n${d.summary()}"
            if (row.text.toString() != text) {
                val statusColor = if (d.online && d.on == true) UiTokens.ACTIVE else UiTokens.TEXT_MUTED
                row.text = SpannableString(text).apply {
                    setSpan(ForegroundColorSpan(statusColor), name.length + 1, length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
                }
            }
        }
        showDevice(current, reset = previousId != current?.ieee,
            confirmedCommand = confirmed?.takeIf { it.optString("ieee") == current?.ieee }?.optString("command"))
        if (current == null) {
            state.text = when {
                StationCapabilities.isStationOne -> "Подключите устройства Яндекс в разделе «Умный дом» веб-панели. Затем выберите «Обновить»."
                !ready -> "Проверьте доступность Zigbee в разделе «Умный дом» веб-панели станции."
                else -> "Здесь появятся ваши устройства. Добавьте их в разделе «Умный дом» веб-панели и нажмите «Обновить»."
            }
        }
        if (editorRoot.visibility == VISIBLE) when {
            restore || focused?.isShown == false -> (rows[current?.ieee] ?: refresh).requestFocus()
            previousId == null && current != null && focused == refresh -> focusFirst()
        }
        hint()
    }

    private fun hint() {
        if (sending) return
        val focused = findFocus()
        message.text = when {
            focused in swatches -> "${focused?.contentDescription}    ·    ← →  Выбрать цвет    ·    OK  Применить    ·    Назад  К устройствам"
            focused == power -> "OK  ${power.text}    ·    Назад  К устройствам"
            panel.hasFocus() -> "← →  Изменить    ·    OK  Применить    ·    Назад  К устройствам"
            list.hasFocus() && controls.any { it.first().isShown } -> "↑ ↓  Выбрать устройство    ·    OK  Управление    ·    Назад  Закрыть"
            else -> "Данные обновляются автоматически    ·    Назад  К обзору"
        }
    }

    private fun send(command: String, value: Int? = null, rgb: String? = null) {
        val target = selected ?: return
        if (sending || !target.allows(command)) return
        val body = JSONObject().put("ieee", target.ieee).put("command", command)
        if (value != null) body.put("value", value)
        if (rgb != null) body.put("rgb", rgb)
        message.text = "Отправляем команду…"
        request(body)
    }

    // One POST at a time. A user command invalidates any older GET result already in flight.
    private fun request(body: JSONObject? = null) {
        if (sending || (reading && body == null) || !isAttachedToWindow) return
        ui.removeCallbacks(poll)
        reading = body == null
        sending = body != null
        val ticket = ++generation
        thread(isDaemon = true, name = "ZigbeeTV") {
            val result = runCatching { fetch(body) }.getOrNull()
            val address = runCatching { SetupAddress.webUrl(LocalNetworkAddress.find(context)) }.getOrNull()
            ui.post {
                if (ticket != generation || !isAttachedToWindow) return@post
                reading = false
                sending = false
                webAddress = address
                val scene = body?.has("scenarioId") == true || body?.optString("op") == "run"
                if (result != null && (result.has("devices") || result.has("yandexDevices") || result.has("home"))) {
                    applyStatus(result, body?.takeIf { result.optBoolean("ok") })
                } else {
                    network.text = "Нет связи со станцией"
                    overview.update(emptyList(), emptyList(), webAddress, false)
                    if (devices.isEmpty()) {
                        state.text = "Проверьте подключение и нажмите «Обновить»."
                    } else {
                        message.text = "Нет связи со станцией · повторяем опрос…"
                    }
                }
                if (body != null && result?.optBoolean("ok") != true) {
                    message.text = "Не удалось подтвердить команду. Проверьте состояние устройства."
                }
                if (scene) overview.notice(if (result?.optBoolean("ok") == true) "Сценарий запущен" else "Запуск не подтверждён. Проверьте устройства.")
                ui.postDelayed(poll, 5000L)
            }
        }
    }

    private fun fetch(body: JSONObject?): JSONObject {
        if (body != null && (body.has("scenarioId") || body.optString("op") == "run")) {
            val path = if (body.has("scenarioId")) "yandex-iot/action" else "home"
            val response = httpJson("http://127.0.0.1:8080/api/$path", body)
            return fetchMergedStatus().put("ok", response.optBoolean("ok", false))
        }
        if (body != null && body.optString("ieee").startsWith("yiot:")) {
            val devId = body.optString("ieee").removePrefix("yiot:")
            val cmd = body.optString("command")
            val yBody = JSONObject().put("deviceId", devId)
            when (cmd) {
                "on", "turn_on" -> yBody.put("type", "devices.capabilities.on_off").put("instance", "on").put("value", true)
                "off", "turn_off" -> yBody.put("type", "devices.capabilities.on_off").put("instance", "on").put("value", false)
                "toggle" -> {
                    val cur = selected?.on ?: false
                    yBody.put("type", "devices.capabilities.on_off").put("instance", "on").put("value", !cur)
                }
                "brightness" -> yBody.put("type", "devices.capabilities.range").put("instance", "brightness").put("value", body.optInt("value", 50).coerceIn(1, 100))
                else -> return JSONObject().put("ok", false)
            }
            val r = httpJson("http://127.0.0.1:8080/api/yandex-iot/action", yBody)
            val status = fetchMergedStatus()
            status.put("ok", r.optBoolean("ok", false))
            return status
        }
        if (body == null) {
            return fetchMergedStatus()
        }
        val r = httpJson("http://127.0.0.1:8080/api/zigbee/device/control", body)
        if (r.optJSONArray("yandexDevices") == null) {
            runCatching {
                val y = httpJson("http://127.0.0.1:8080/api/yandex-iot/status", null)
                if (y.optBoolean("ok") && y.optBoolean("enabled")) {
                    r.put("yandexDevices", y.optJSONArray("devices"))
                }
            }
        }
        return r
    }

    private fun fetchMergedStatus(): JSONObject {
        val zb = runCatching { httpJson("http://127.0.0.1:8080/api/zigbee/status", null) }.getOrNull() ?: JSONObject()
        runCatching {
            val y = httpJson("http://127.0.0.1:8080/api/yandex-iot/status", null)
            if (y.optBoolean("ok") && y.optBoolean("enabled")) {
                zb.put("yandexDevices", y.optJSONArray("devices"))
                zb.put("yandexScenes", y.optJSONArray("scenarios"))
            }
        }
        runCatching { zb.put("home", httpJson("http://127.0.0.1:8080/api/home", null)) }
        return zb
    }

    private fun httpJson(url: String, body: JSONObject?): JSONObject {
        val conn = URL(url).openConnection() as HttpURLConnection
        try {
            conn.instanceFollowRedirects = false
            conn.connectTimeout = 1500
            conn.readTimeout = 4000
            if (body != null) {
                val bytes = body.toString().toByteArray()
                conn.requestMethod = "POST"
                conn.doOutput = true
                conn.setFixedLengthStreamingMode(bytes.size)
                conn.setRequestProperty("Content-Type", "application/json")
                conn.outputStream.use { it.write(bytes) }
            }
            val stream = if (conn.responseCode in 200..299) conn.inputStream else conn.errorStream
            val txt = stream?.bufferedReader()?.use { it.readText() }.orEmpty()
            return if (txt.isNotBlank()) JSONObject(txt) else JSONObject()
        } finally {
            conn.disconnect()
        }
    }

    private fun parseYandexDevice(d: JSONObject): ZigbeeTvDevice {
        val id = d.optString("id")
        val supportsOnOff = d.optBoolean("supportsOnOff")
        val hasOn = d.optBoolean("hasOn")
        val supportsBr = d.optBoolean("supportsBrightness")
        val room = d.optString("room")
        return ZigbeeTvDevice(
            ieee = "yiot:$id",
            name = d.optString("name").trim().ifEmpty { id },
            model = if (room.isNotBlank()) "Яндекс · $room" else "Яндекс Умный дом",
            category = if (supportsBr) "light" else if (supportsOnOff) "switch" else "sensor",
            online = true,
            on = if (hasOn) d.optBoolean("on") else if (supportsOnOff) false else null,
            brightness = if (supportsBr) d.optInt("brightness", 0).coerceIn(0, 100) else null,
            supportsBrightness = supportsBr,
            supportsColor = false,
            supportsColorTemp = false,
            color = null,
            colorTemp = null,
            colorMode = "",
            readings = "", room = room
        )
    }

    private fun parseDevice(d: JSONObject, ready: Boolean): ZigbeeTvDevice {
        val id = d.optString("ieee")
        val s = d.optJSONObject("state") ?: JSONObject()
        val readings = buildList {
            fun number(key: String, unit: String) {
                (s.opt(key) as? Number)?.let { add("$it $unit") }
            }
            number("temperature", "°C")
            number("humidity", "%")
            number("pressure", "гПа")
            number("illuminance", "лк")
            number("power", "Вт")
            number("voltage", "В")
            (s.opt("targetTemperature") as? Number)?.let { add("Цель $it °C") }
            (s.opt("contact") as? Boolean)?.let { add(if (it) "Закрыто" else "Открыто") }
            (s.opt("occupancy") as? Boolean)?.let { add(if (it) "Движение" else "Нет движения") }
            (s.opt("alarm") as? Boolean)?.let { add(if (it) "Тревога" else "Норма") }
            (s.opt("battery") as? Number)?.let { add("Батарея $it %") }
        }
        return ZigbeeTvDevice(
            ieee = id, name = d.optString("name").trim().ifEmpty { id },
            model = d.optString("model"), category = d.optString("category"),
            online = ready && d.optBoolean("online"), on = s.opt("on") as? Boolean,
            brightness = (s.opt("brightness") as? Number)?.toInt()?.takeIf { it in 0..100 },
            supportsBrightness = d.optBoolean("supportsBrightness", s.opt("brightness") is Number),
            supportsColor = d.optBoolean("supportsColor"),
            supportsColorTemp = d.optBoolean("supportsColorTemp"),
            color = s.optString("color").uppercase().takeIf { it.matches(Regex("#[0-9A-F]{6}")) },
            colorTemp = s.optInt("colorTemp").takeIf { it in 153..500 },
            colorMode = s.optString("colorMode"), readings = readings.joinToString("   ·   "), room = d.optString("room")
        )
    }

    private fun dp(value: Int) = (value * resources.displayMetrics.density).roundToInt()
    private fun column() = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }

    private fun label(text: String, size: Int, bold: Boolean = false) = TextView(context).apply {
        this.text = text
        textSize = size.toFloat()
        maxLines = 1
        ellipsize = TextUtils.TruncateAt.END
        gravity = Gravity.CENTER_VERTICAL
        setTextColor(if (bold) UiTokens.TEXT_PRIMARY else UiTokens.TEXT_SECONDARY)
        if (bold) typeface = Typeface.DEFAULT_BOLD
    }

    private fun button(text: String, action: () -> Unit) = label(text, 14, true).apply {
        gravity = Gravity.CENTER
        setPadding(dp(13), 0, dp(13), 0)
        isFocusable = true
        setOnClickListener { action() }
        setOnFocusChangeListener { _, _ -> hint() }
        setBackgroundResource(R.drawable.bg_choice_tv)
        SpatialUiKit.disableSystemHighlight(this)
    }

    private fun dot(color: String, size: Int) = GradientDrawable().apply {
        shape = GradientDrawable.OVAL
        setColor(Color.parseColor(color))
        setStroke(dp(1), (UiTokens.TEXT_PRIMARY and 0x00FFFFFF) or 0x60000000)
        setBounds(0, 0, dp(size), dp(size))
    }
}
