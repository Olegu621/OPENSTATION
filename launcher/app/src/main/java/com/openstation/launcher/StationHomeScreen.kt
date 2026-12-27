package com.openstation.launcher

import android.app.Activity
import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.LinearLayout.LayoutParams as Box
import android.widget.TextView
import org.json.JSONObject
import kotlin.math.roundToInt

internal data class HomeScene(val id: String, val name: String, val revision: Long?) {
    val source get() = if (revision == null) "Яндекс" else "OpenStation"

    companion object {
        fun from(status: JSONObject): List<HomeScene> = buildList {
            val cloud = status.optJSONArray("yandexScenes")
            if (cloud != null) for (i in 0 until cloud.length()) {
                val scene = cloud.optJSONObject(i) ?: continue
                val id = scene.optString("id")
                val name = scene.optString("name")
                if (id.isNotBlank() && name.isNotBlank()) add(HomeScene(id, name, null))
            }
            val local = status.optJSONObject("home") ?: return@buildList
            val rev = local.optLong("rev", -1)
            val rules = local.optJSONArray("rules") ?: return@buildList
            if (rev >= 0) for (i in 0 until rules.length()) {
                val rule = rules.optJSONObject(i) ?: continue
                if (rule.optString("trigger") != "manual" || !rule.optBoolean("enabled")) continue
                val id = rule.optString("id")
                val name = rule.optString("name")
                if (id.isNotBlank() && name.isNotBlank()) add(HomeScene(id, name, rev))
            }
        }
    }
}

/** Browse rooms and device categories without issuing control requests. */
internal class StationHomeScreen(
    context: Context,
    private val openDevice: (ZigbeeTvDevice) -> Unit,
    private val refresh: () -> Unit,
    private val runScene: (HomeScene) -> Unit,
) : LinearLayout(context) {
    private enum class Tab(val title: String) {
        HOME("Обзор"), ROOMS("Комнаты"), DEVICES("Устройства"), GROUPS("Группы"),
        SCENES("Сценарии"), UPDATE("Обновить")
    }

    private data class Item(
        val key: String, val name: String, val kind: String, val icon: Int, val caption: String,
        val status: String, val detail: String, val lit: Boolean = false, val sensor: Boolean = false,
        val device: ZigbeeTvDevice? = null, val scene: HomeScene? = null
    )

    private val scale = with(resources.displayMetrics) { minOf(widthPixels / 960f, heightPixels / 540f) }
    private fun px(v: Int) = (v * scale).roundToInt()
    private fun label(size: Int, tint: Int = TvStage.WHITE, medium: Boolean = false) =
        TextView(context).apply {
            setTextSize(TypedValue.COMPLEX_UNIT_PX, size * scale)
            setTextColor(tint)
            gravity = Gravity.CENTER_VERTICAL
            includeFontPadding = false
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            if (medium) typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        }

    private val category = label(14, TvStage.GOLD, true)
    private val heading = label(30, medium = true)
    private val summary = label(16, TvStage.MUTED).apply { maxLines = 3 }
    private val pages = label(14, TvStage.MUTED)
    private val tip = label(14, TvStage.MUTED)
    private val tabs = linkedMapOf<Tab, TextView>()
    private val grid = LinearLayout(context)
    private val tiles = ArrayList<Tile>()
    private val setup = LinearLayout(context)
    private val emptyTitle = label(24, medium = true)
    private val emptyInfo = label(17, TvStage.MUTED).apply { maxLines = 4 }
    private val code = ImageView(context)
    private val address = label(16, TvStage.BLUE)
    private var currentUrl: String? = null
    private var current = Tab.HOME
    private var directory: String? = null
    private var savedCursor = 0
    private var cursor = 0
    private var items = emptyList<Item>()
    private var devices = emptyList<ZigbeeTvDevice>()
    private var scenes = emptyList<HomeScene>()
    private var first = true
    private var connected = true
    private var loaded = false

    init {
        orientation = VERTICAL
        setPadding(px(55), 0, px(55), 0)
        TvStage.backdrop(this, TvStage.Style.HOUSE)
        val header = LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, px(6), 0, 0)
            addView(label(24, medium = true).apply { text = "Дом" }, Box(0, -1, 1f))
        }
        for (tab in Tab.values()) {
            val button = label(16, medium = true).apply {
                text = tab.title
                gravity = Gravity.CENTER
                isFocusable = true
                setPadding(px(13), 0, px(13), 0)
                setOnClickListener {
                    first = false
                    if (tab == Tab.UPDATE) {
                        tip.text = "Обновляем…"
                        refresh()
                    } else {
                        current = tab
                        directory = null
                        cursor = 0
                        redraw()
                        focusFirst()
                    }
                }
                setOnKeyListener { _, key, event ->
                    if (key != KeyEvent.KEYCODE_DPAD_DOWN) false else {
                        if (event.action == KeyEvent.ACTION_DOWN) focusFirst()
                        true
                    }
                }
            }
            tabs[tab] = button
            header.addView(button, Box(-2, px(42)).apply { marginStart = px(3) })
        }
        addView(header, -1, px(90))
        val body = LinearLayout(context)
        val left = LinearLayout(context).apply {
            orientation = VERTICAL
            setPadding(0, 0, px(26), 0)
            addView(StationHouseArt(context), Box(-1, 0, 1f))
            addView(category, -1, px(34))
            addView(heading, -1, px(49))
            addView(summary, -1, px(76))
        }
        body.addView(left, Box(0, -1, .37f))
        val right = android.widget.FrameLayout(context)
        grid.orientation = VERTICAL
        repeat(3) { row ->
            val line = LinearLayout(context)
            repeat(2) { col ->
                val tile = Tile(tiles.size)
                tiles.add(tile)
                line.addView(tile, Box(0, -1, 1f).apply { if (col > 0) marginStart = px(14) })
            }
            grid.addView(line, Box(-1, 0, 1f).apply { if (row > 0) topMargin = px(12) })
        }
        setup.apply {
            orientation = VERTICAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(px(33), px(18), px(32), px(18))
            background = TvStage.face(0xc5202a3a.toInt(), px(18).toFloat())
            addView(emptyTitle, -1, px(47))
            addView(emptyInfo, Box(-1, -2).apply { topMargin = px(9); bottomMargin = px(18) })
            val web = LinearLayout(context).apply { gravity = Gravity.CENTER_VERTICAL }
            code.background = TvStage.face(Color.WHITE, px(9).toFloat())
            code.setPadding(px(4), px(4), px(4), px(4))
            web.addView(code, px(123), px(123))
            web.addView(address, Box(0, -2, 1f).apply { marginStart = px(18) })
            addView(web)
        }
        right.addView(setup, -1, -1)
        right.addView(grid, -1, -1)
        body.addView(right, Box(0, -1, .63f))
        addView(body, Box(-1, 0, 1f).apply { topMargin = px(12) })
        val footer = LinearLayout(context).apply {
            addView(tip, Box(0, -1, 1f))
            addView(pages, -2, -1)
        }
        addView(footer, -1, px(64))
        redraw()
    }

    private inner class Tile(private val slot: Int) : LinearLayout(this@StationHomeScreen.context) {
        private val icon = ImageView(context)
        private val reading = label(16, medium = true)
        private val name = label(19, medium = true)
        private val caption = label(15)
        private var value: Item? = null

        init {
            orientation = VERTICAL
            isFocusable = true
            SpatialUiKit.disableSystemHighlight(this)
            setPadding(px(17), px(12), px(17), px(9))
            val line = LinearLayout(context).apply { gravity = Gravity.CENTER_VERTICAL }
            line.addView(icon, px(24), px(24))
            reading.gravity = Gravity.END or Gravity.CENTER_VERTICAL
            line.addView(reading, Box(0, -1, 1f).apply { marginStart = px(5) })
            addView(line, -1, px(31))
            addView(name, Box(-1, 0, 1f).apply { topMargin = px(5) })
            addView(caption, -1, px(26))
            setOnFocusChangeListener { _, focus ->
                paint(focus)
                if (focus) {
                    cursor = cursor / 6 * 6 + slot
                    preview()
                }
            }
            setOnClickListener {
                val item = value ?: return@setOnClickListener
                when {
                    item.device != null -> openDevice(item.device)
                    item.scene != null -> confirm(item.scene)
                    else -> {
                        directory = item.key
                        savedCursor = cursor
                        cursor = 0
                        redraw()
                        focusFirst()
                    }
                }
            }
            setOnKeyListener { _, key, event -> move(key, event) }
        }

        fun bind(item: Item?) {
            value = item
            visibility = if (item == null) INVISIBLE else VISIBLE
            if (item == null) return
            icon.setImageResource(item.icon)
            name.text = item.name
            reading.text = item.status
            caption.text = item.caption
            contentDescription = listOf(item.name, item.caption, item.status).filter { it.isNotBlank() }.joinToString(". ")
            paint(hasFocus())
        }

        private fun paint(focus: Boolean) {
            val item = value ?: return
            val tint = when {
                focus && item.sensor -> TvStage.DEEP_BLUE
                focus -> 0xff8c5218.toInt()
                item.lit -> TvStage.GOLD
                item.sensor -> TvStage.BLUE
                else -> TvStage.MUTED
            }
            background = TvStage.face(when {
                focus -> TvStage.WHITE
                item.lit -> 0xff383235.toInt()
                else -> 0xff202936.toInt()
            }, px(16).toFloat())
            name.setTextColor(if (focus) TvStage.INK else TvStage.WHITE)
            caption.setTextColor(if (focus) 0xff3f4755.toInt() else TvStage.MUTED)
            icon.setColorFilter(tint)
            reading.setTextColor(tint)
            (parent as? View)?.postInvalidateOnAnimation()
        }
    }

    private fun move(key: Int, event: KeyEvent): Boolean {
        val delta = when (key) {
            KeyEvent.KEYCODE_DPAD_LEFT -> -1
            KeyEvent.KEYCODE_DPAD_RIGHT -> 1
            KeyEvent.KEYCODE_DPAD_DOWN -> 2
            KeyEvent.KEYCODE_DPAD_UP -> -2
            KeyEvent.KEYCODE_PAGE_UP -> -6
            KeyEvent.KEYCODE_PAGE_DOWN -> 6
            else -> return false
        }
        if (event.action != KeyEvent.ACTION_DOWN) return true
        if (delta == -2 && cursor <= 1) tabs[current]?.requestFocus()
        else if (items.isNotEmpty()) {
            val old = cursor / 6
            cursor = (cursor + delta).coerceIn(0, items.lastIndex)
            if (old != cursor / 6) redraw()
            focusFirst()
        }
        return true
    }

    fun focusFirst() {
        if (items.isNotEmpty()) tiles[cursor % 6].requestFocus()
        else tabs[Tab.UPDATE]?.requestFocus()
    }

    fun upOneLevel(): Boolean {
        if (directory == null) return false
        directory = null
        cursor = savedCursor
        redraw()
        focusFirst()
        return true
    }

    private fun confirm(scene: HomeScene) {
        val host = context as? Activity ?: return
        val message = if (scene.revision == null)
            "Сценарий Яндекса может управлять и устройствами, скрытыми на станции."
        else "Будут выполнены действия, заданные в веб-панели."
        host.tvOptionPicker(scene.name, message, listOf("Отмена", "Запустить сценарий"), 0) {
            if (it == 1 && scene in scenes) runScene(scene)
        }.show()
    }

    fun update(fresh: List<ZigbeeTvDevice>, actions: List<HomeScene>, url: String?, available: Boolean) {
        val changed = !loaded || connected != available || fresh != devices || actions != scenes
        connected = available
        loaded = true
        val urlChanged = url != currentUrl
        if (urlChanged) {
            currentUrl = url
            val bitmap = url?.let { QrGenerator.generateBitmap(it, px(123)) }
            code.setImageBitmap(bitmap)
            code.visibility = if (bitmap == null) GONE else VISIBLE
            address.text = url.orEmpty()
        }
        if (!changed && !urlChanged) {
            updateTip()
            return
        }
        val anchor = items.getOrNull(cursor)?.key
        val restore = grid.hasFocus() || first
        devices = fresh
        scenes = actions
        redraw(anchor)
        if (restore && isShown) focusFirst()
        first = false
    }

    fun notice(message: String) {
        tip.text = message
    }

    private fun updateTip() {
        tip.text = when {
            !connected -> "Нет связи со станцией. Повторяем запрос…"
            directory != null -> "Назад, чтобы вернуться к списку"
            items.size > 6 -> "Листайте страницы стрелками пульта"
            else -> ""
        }
    }

    private fun devicesLabel(size: Int) = when {
        size % 100 in 11..14 -> "$size устройств"
        size % 10 == 1 -> "$size устройство"
        size % 10 in 2..4 -> "$size устройства"
        else -> "$size устройств"
    }

    private fun ZigbeeTvDevice.group() = when (category) {
        "light" -> "Освещение"
        "plug" -> "Розетки"
        "switch" -> "Выключатели"
        "climate" -> "Климат"
        "sensor", "motion", "contact" -> "Датчики"
        else -> "Другие устройства"
    }

    private fun ZigbeeTvDevice.card(): Item {
        val origin = if (ieee.startsWith("yiot:")) "Яндекс" else "Zigbee"
        val state = when {
            !online -> "Нет связи"
            on == true -> brightness?.let { "Включено  ·  $it %" } ?: "Включено"
            on == false -> "Выключено"
            readings.isNotBlank() -> readings
            else -> "В сети"
        }
        val symbol = when (category) {
            "light" -> R.drawable.ic_sp_weather_sun
            "plug" -> R.drawable.ic_sp_bolt
            "climate" -> R.drawable.ic_sp_weather_fog
            "switch" -> R.drawable.ic_sp_power
            else -> R.drawable.ic_sp_antenna
        }
        return Item("unit:$ieee", name, group(), symbol, room.ifBlank { origin }, state,
            listOf(room, state, readings.takeUnless { !online || state == readings }.orEmpty())
                .filter { it.isNotBlank() }.joinToString("  ·  "),
            lit = online && on == true, sensor = online && readings.isNotEmpty(), device = this)
    }

    private fun collection(key: String, name: String, entries: List<ZigbeeTvDevice>, room: Boolean): Item {
        val lit = entries.count { it.online && it.on == true }
        val offline = entries.count { !it.online }
        val temp = entries.firstOrNull { it.online && it.readings.contains("°C") }
            ?.readings?.split("·")?.firstOrNull { it.contains("°C") }?.trim().orEmpty()
        val caption = devicesLabel(entries.size)
        val overview = listOfNotNull(caption, if (lit > 0) "Включено $lit" else null,
            if (offline > 0) "Нет связи с $offline" else null).joinToString("  ·  ")
        return Item(key, name, if (room) "Комната" else "Группа",
            if (room) R.drawable.ic_home else R.drawable.ic_sp_folder,
            caption, temp, overview, sensor = temp.isNotBlank())
    }

    private fun redraw(anchor: String? = null) {
        val rooms = devices.filter { it.room.isNotBlank() }.groupBy { it.room }
        val groups = devices.groupBy { it.group() }
        val sections = linkedMapOf<String, List<ZigbeeTvDevice>>()
        val roomCards = rooms.map { (name, members) ->
            val key = "room:$name"
            sections[key] = members
            collection(key, name, members, true)
        }
        val groupCards = groups.map { (name, members) ->
            val key = "group:$name"
            sections[key] = members
            collection(key, name, members, false)
        }
        val sceneCards = scenes.map { action ->
            Item("scene:${action.source}:${action.id}", action.name, "Сценарий", R.drawable.ic_play,
                action.source, "", "Нажмите ОК для подтверждения запуска", scene = action)
        }
        val enabled = buildSet {
            add(Tab.HOME)
            if (roomCards.isNotEmpty()) add(Tab.ROOMS)
            if (devices.isNotEmpty()) add(Tab.DEVICES)
            if (groupCards.size > 1) add(Tab.GROUPS)
            if (sceneCards.isNotEmpty()) add(Tab.SCENES)
            add(Tab.UPDATE)
        }
        if (current !in enabled) current = Tab.HOME
        for ((key, button) in tabs) {
            button.visibility = if (key in enabled) VISIBLE else GONE
            TvStage.tab(button, current == key)
        }
        val selected = directory?.let { sections[it] }
        if (selected == null) directory = null
        items = selected?.map { it.card() } ?: when (current) {
            Tab.ROOMS -> roomCards
            Tab.GROUPS -> groupCards
            Tab.DEVICES -> devices.map { it.card() }
            Tab.SCENES -> sceneCards
            else -> roomCards + devices.map { it.card() } + sceneCards
        }
        val index = items.indexOfFirst { it.key == anchor }
        cursor = if (index >= 0) index else cursor.coerceIn(0, items.lastIndex.coerceAtLeast(0))
        grid.visibility = if (items.isEmpty()) GONE else VISIBLE
        setup.visibility = if (items.isEmpty()) VISIBLE else GONE
        pages.text = if (items.isEmpty()) "" else "${cursor / 6 + 1}  /  ${(items.size + 5) / 6}"
        tiles.forEachIndexed { slot, tile -> tile.bind(items.getOrNull(cursor / 6 * 6 + slot)) }
        preview()
        updateTip()
    }

    private fun preview() {
        val item = items.getOrNull(cursor)
        if (item != null) {
            category.text = item.kind.uppercase()
            heading.text = item.name
            summary.text = item.detail
            return
        }
        category.text = "УМНЫЙ ДОМ"
        heading.text = when {
            !loaded -> "Подключаемся…"
            !connected -> "Нет связи"
            else -> "Ваши устройства"
        }
        summary.text = when {
            !loaded -> ""
            !connected -> "Проверьте подключение станции"
            StationCapabilities.isStationOne -> "Подключите устройства Яндекса"
            else -> "Подключите устройства Zigbee или Яндекса"
        }
        emptyTitle.text = when {
            !loaded -> "Ищем устройства…"
            !connected -> "Повторите попытку"
            else -> "Настройка с телефона"
        }
        emptyInfo.text = when {
            !loaded -> ""
            !connected -> "Выберите «Обновить», чтобы запросить данные ещё раз."
            currentUrl == null -> "Подключите станцию к сети и откройте «Дом» в приложении OpenStation."
            else -> "Подключитесь к той же сети, отсканируйте код и откройте «Дом». Когда добавите устройства, выберите «Обновить»."
        }
        code.visibility = if (connected && currentUrl != null && code.drawable != null) VISIBLE else GONE
        address.visibility = if (connected && currentUrl != null) VISIBLE else GONE
    }
}
