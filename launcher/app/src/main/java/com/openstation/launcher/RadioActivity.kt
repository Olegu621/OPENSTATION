package com.openstation.launcher

import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import org.json.JSONArray
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.util.Locale
import kotlin.math.roundToInt
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException

class RadioActivity : Activity() {

    companion object {
        private const val API_BASE = "http://127.0.0.1:8080"
    }

    private data class StationItem(
        val id: String,
        val name: String,
        val genre: String,
        val url: String,
        val codec: String,
        val bitrate: Int,
        val custom: Boolean,
        val favorite: Boolean,
        val country: String = ""
    )

    private val handler = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private val tabs = linkedMapOf<String, TextView>()
    private val rows = ArrayList<StationRow>()
    private lateinit var genre: TextView
    private lateinit var stationName: TextView
    private lateinit var streamInfo: TextView
    private lateinit var subtitle: TextView
    private lateinit var dial: RadioDial
    private lateinit var footer: TextView
    private lateinit var pages: TextView
    private lateinit var browser: LinearLayout
    private lateinit var controls: LinearLayout
    private lateinit var addForm: LinearLayout
    private lateinit var searchBar: LinearLayout
    private lateinit var etOnlineSearch: EditText
    private lateinit var tvListStatus: TextView
    private lateinit var playButton: StationRow
    private lateinit var favoriteButton: StationRow

    private var activeFilter = "all"
    private var activeTab = "all"
    private var cursor = 0
    private var initialFocus = true
    private var queryId = 0
    private val pageSize get() = if (activeFilter == "online") 5 else 6
    private var allStations: List<StationItem> = emptyList()
    private var onlineStations: List<StationItem> = emptyList()
    private var visibleStations: List<StationItem> = emptyList()
    private var lastSnapshot = YmPlayerSnapshot()

    private val stateReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            val raw = intent?.getStringExtra(YandexMusicPlayer.EXTRA_SNAPSHOT_JSON) ?: return
            try {
                val snap = YmPlayerSnapshot.fromJson(JSONObject(raw))
                renderSnapshot(snap)
            } catch (_: Throwable) {}
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        StationAudioService.ensureStarted(this)
        buildUi()
        routeTab(intent)
        try {
            registerReceiverCompat(stateReceiver, IntentFilter(YandexMusicPlayer.ACTION_MUSIC_STATE), exported = false)
        } catch (_: Throwable) {}
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        routeTab(intent)
    }

    private fun routeTab(intent: Intent?) {
        when (val tab = intent?.getStringExtra("radio_tab")) {
            "all", "fav", "online" -> selectFilter(tab)
            "add", "player" -> { showTab(tab); focusContent() }
        }
    }

    override fun onResume() {
        super.onResume()
        val svc = StationAudioService.instance
        if (svc != null && svc.radioPlayer.isActiveOwner()) {
            renderSnapshot(svc.radioPlayer.getSnapshot())
        }
        loadRadioState()
    }

    override fun onDestroy() {
        handler.removeCallbacksAndMessages(null)
        try { unregisterReceiver(stateReceiver) } catch (_: Throwable) {}
        worker.shutdownNow()
        super.onDestroy()
    }

    private fun submitIo(block: () -> Unit) {
        if (isFinishing || isDestroyed) return
        try {
            worker.execute { block() }
        } catch (_: RejectedExecutionException) {}
    }

    // The reference canvas is 960 x 540 dp. Scale the typography and the controls
    // together when the HDMI density is overridden in station settings.
    private val unit by lazy {
        with(resources.displayMetrics) { minOf(widthPixels / 960f, heightPixels / 540f) }
    }
    private fun px(value: Int) = (value * unit).roundToInt()

    private fun label(size: Int, color: Int = TvStage.WHITE, weight: Boolean = false) =
        TextView(this).apply {
            setTextSize(TypedValue.COMPLEX_UNIT_PX, size * unit)
            setTextColor(color)
            if (weight) typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            includeFontPadding = false
            gravity = Gravity.CENTER_VERTICAL
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }

    private fun column() = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    private fun line() = LinearLayout(this).apply { gravity = Gravity.CENTER_VERTICAL }
    private fun space() = LinearLayout.LayoutParams(0, -1, 1f)

    private fun buildUi() {
        val root = column().apply { setPadding(px(54), 0, px(54), 0) }
        TvStage.backdrop(root, TvStage.Style.RADIO)
        val header = line().apply { setPadding(0, px(6), 0, 0) }
        val radio = label(24, weight = true).apply {
            text = "Радио ▾"
            contentDescription = "Радио. Выбрать основной плеер"
            isFocusable = true
            setPadding(px(7), 0, px(7), 0)
            TvStage.tab(this, false)
            setTextColor(TvStage.colors(TvStage.WHITE))
            setOnClickListener {
                showMusicProviderPicker("radio")
            }
        }
        header.addView(radio, LinearLayout.LayoutParams(-2, px(42)).apply { marginStart = -px(7) })
        header.addView(View(this), space())
        fun tab(key: String, title: String, action: () -> Unit) {
            val button = actionButton(title, action)
            button.setOnKeyListener { _, code, event ->
                if (code != KeyEvent.KEYCODE_DPAD_DOWN) false
                else {
                    if (event.action == KeyEvent.ACTION_DOWN) focusContent()
                    true
                }
            }
            tabs[key] = button
            header.addView(button, LinearLayout.LayoutParams(-2, px(42)).apply { marginStart = px(3) })
        }
        tab("all", "Все") { selectFilter("all") }
        tab("fav", "Избранное") { selectFilter("fav") }
        tab("genres", "Жанры") { chooseGenre() }
        tab("online", "Поиск") { selectFilter("online") }
        tab("player", "Плеер") { showTab("player"); focusContent() }
        tab("add", "Добавить") { showTab("add"); focusContent() }
        root.addView(header, -1, px(90))

        val body = line()
        val left = column().apply { setPadding(px(4), px(34), px(43), 0) }
        genre = label(16, TvStage.GOLD, true)
        stationName = label(40, weight = true).apply {
            text = "Радио"
            maxLines = 2
            gravity = Gravity.BOTTOM
            letterSpacing = -.025f
            if (android.os.Build.VERSION.SDK_INT >= 26) {
                setAutoSizeTextTypeUniformWithConfiguration(px(22), px(40), 2, TypedValue.COMPLEX_UNIT_PX)
            }
        }
        streamInfo = label(17, TvStage.MUTED)
        dial = RadioDial(this)
        subtitle = label(15).apply { maxLines = 2 }
        left.addView(genre, -1, px(34))
        left.addView(stationName, -1, px(102))
        left.addView(streamInfo, -1, px(44))
        left.addView(subtitle, -1, px(39))
        left.addView(dial, -1, px(106))
        body.addView(left, space())

        val right = FrameLayout(this)
        browser = column()
        searchBar = line()
        etOnlineSearch = field("Станция или жанр").apply {
            imeOptions = EditorInfo.IME_ACTION_SEARCH
            setOnEditorActionListener { _, action, event ->
                if (action == EditorInfo.IME_ACTION_SEARCH ||
                    (event?.keyCode == KeyEvent.KEYCODE_ENTER && event.action == KeyEvent.ACTION_UP)
                ) {
                    runOnlineSearch()
                    true
                } else false
            }
        }
        searchBar.addView(etOnlineSearch, LinearLayout.LayoutParams(0, px(48), 1f))
        searchBar.addView(actionButton("Найти") { runOnlineSearch() }, -2, px(44))
        browser.addView(searchBar, -1, px(63))
        tvListStatus = label(18, TvStage.MUTED).apply {
            text = "Загружаем станции…"
            maxLines = 3
        }
        tvListStatus.visibility = View.GONE
        browser.addView(tvListStatus, LinearLayout.LayoutParams(-1, 0, 1f))
        repeat(6) { slot ->
            val row = StationRow()
            rows.add(row)
            row.setOnClickListener {
                row.item?.let { station ->
                    if (isCurrent(station)) sendRadioCommand("toggle") else playStationItem(station)
                }
            }
            row.setOnLongClickListener {
                row.item?.let { st -> changeFavorite(st) }
                true
            }
            row.setOnFocusChangeListener { _, focused ->
                row.highlight(focused)
                if (focused && row.item != null) {
                    cursor = row.position
                    showPreview()
                }
            }
            row.setOnKeyListener { _, code, event -> navigateRows(slot, code, event) }
            browser.addView(row, LinearLayout.LayoutParams(-1, 0, 1f))
        }
        controls = playerControls()
        addForm = stationForm()
        listOf(browser, controls, addForm).forEach { right.addView(it, -1, -1) }
        body.addView(right, px(404), -1)
        root.addView(body, LinearLayout.LayoutParams(-1, 0, 1f).apply { topMargin = px(12) })

        val bottom = line()
        footer = label(14, TvStage.MUTED)
        pages = label(15, TvStage.MUTED)
        bottom.addView(footer, space())
        bottom.addView(pages, -2, -1)
        root.addView(bottom, -1, px(60))
        setContentView(root)
        showTab("all")
        tabs["all"]?.requestFocus()
    }

    private fun actionButton(title: String, action: () -> Unit) = label(16, weight = true).apply {
        text = title
        gravity = Gravity.CENTER
        setPadding(px(13), 0, px(13), 0)
        isFocusable = true
        TvStage.tab(this, false)
        setOnClickListener {
            initialFocus = false
            action()
        }
    }

    private fun field(hintText: String) = EditText(this).apply {
        hint = hintText
        contentDescription = hintText
        isSingleLine = true
        setTextSize(TypedValue.COMPLEX_UNIT_PX, 16 * unit)
        setPadding(px(14), 0, px(12), 0)
        setHintTextColor(TvStage.MUTED)
        setTextColor(TvStage.WHITE)
        background = GradientDrawable().apply {
            cornerRadius = px(11).toFloat()
            setColor(0x20ffffff)
        }
        setOnFocusChangeListener { _, focused ->
            (background as GradientDrawable).setStroke(px(2), if (focused) TvStage.WHITE else Color.TRANSPARENT)
        }
    }

    private fun focusContent() {
        when (activeTab) {
            "player" -> playButton.requestFocus()
            "add" -> addForm.getChildAt(1).requestFocus()
            "online" -> etOnlineSearch.requestFocus()
            else -> rows.getOrNull(cursor % pageSize)?.requestFocus()
        }
    }

    private fun chooseGenre() {
        val choices = (allStations.map { it.genre }.filter { it.isNotBlank() } + "Свои").distinct()
        tvOptionPicker("Жанры", "Выберите любимое направление или свои станции",
            choices, choices.indexOf(activeFilter)) { selectFilter(choices[it]) }.show()
    }

    private fun showTab(key: String) {
        activeTab = key
        for ((k, tab) in tabs) TvStage.tab(tab, k == key)
        controls.visibility = if (key == "player") View.VISIBLE else View.GONE
        addForm.visibility = if (key == "add") View.VISIBLE else View.GONE
        browser.visibility = if (key == "player" || key == "add") View.GONE else View.VISIBLE
        searchBar.visibility = if (key == "online") View.VISIBLE else View.GONE
        pages.visibility = browser.visibility
        footer.text = when (key) {
            "player" -> "Назад, чтобы вернуться к станциям"
            "add" -> "Добавленную станцию можно найти в избранном"
            else -> "Удерживайте ОК, чтобы изменить избранное"
        }
        bindPage()
    }

    override fun onBackPressed() {
        if (activeTab == "player" || activeTab == "add") {
            showTab(filterTab())
            focusContent()
        } else super.onBackPressed()
    }

    private fun filterTab() = if (activeFilter in listOf("all", "fav", "online")) activeFilter else "genres"

    private fun selectFilter(key: String) {
        activeFilter = key
        cursor = 0
        showTab(filterTab())
        refreshVisibleStations(reset = true)
        if (key == "online" && onlineStations.isEmpty()) runOnlineSearch()
        focusContent()
    }

    private fun navigateRows(slot: Int, code: Int, event: KeyEvent): Boolean {
        val delta = when (code) {
            KeyEvent.KEYCODE_DPAD_DOWN -> 1
            KeyEvent.KEYCODE_DPAD_UP -> -1
            KeyEvent.KEYCODE_PAGE_DOWN -> pageSize
            KeyEvent.KEYCODE_PAGE_UP -> -pageSize
            else -> return false
        }
        if (event.action != KeyEvent.ACTION_DOWN) return true
        val next = rows[slot].position + delta
        if (next < 0) {
            if (activeTab == "online") etOnlineSearch.requestFocus()
            else tabs[activeTab]?.requestFocus()
        } else if (next < visibleStations.size) {
            val changePage = next / pageSize != cursor / pageSize
            cursor = next
            if (changePage) bindPage()
            rows[next % pageSize].requestFocus()
        }
        return true
    }

    private fun refreshVisibleStations(reset: Boolean = false) {
        val anchor = if (reset) null else visibleStations.getOrNull(cursor)
        val hadFocus = rows.any { it.hasFocus() }
        visibleStations = when (activeFilter) {
            "all" -> allStations
            "fav" -> allStations.filter { it.favorite }
            "Свои" -> allStations.filter { it.custom || it.genre.equals("Свои", ignoreCase = true) }
            "online" -> onlineStations.map { item -> allStations.firstOrNull { it.url == item.url } ?: item }
            else -> allStations.filter { it.genre.equals(activeFilter, ignoreCase = true) }
        }
        val index = visibleStations.indexOfFirst { it.url == anchor?.url }
        cursor = if (index >= 0) index else cursor.coerceIn(0, visibleStations.lastIndex.coerceAtLeast(0))
        tvListStatus.text = when (activeFilter) {
            "online" -> "Станций не найдено. Попробуйте другое название."
            "fav" -> "Выберите станцию в разделе «Все» и удерживайте ОК, чтобы добавить её в избранное."
            "Свои" -> "Откройте «Добавить», чтобы сохранить свою станцию."
            else -> "В этой категории пока нет станций"
        }
        bindPage()
        if (browser.visibility == View.VISIBLE && (hadFocus || initialFocus && tabs["all"]?.hasFocus() == true)) {
            if (visibleStations.isEmpty()) tabs[activeTab]?.requestFocus()
            else rows[cursor % pageSize].requestFocus()
        }
        initialFocus = false
    }

    private fun bindPage() {
        val start = cursor / pageSize * pageSize
        val size = visibleStations.size
        val total = (size + pageSize - 1) / pageSize
        pages.text = if (size == 0) "" else "${start / pageSize + 1}  /  $total"
        tvListStatus.visibility = if (size == 0) View.VISIBLE else View.GONE
        rows.forEachIndexed { index, row ->
            val item = visibleStations.getOrNull(start + index)
            row.position = start + index
            row.item = item
            row.visibility = when {
                index >= pageSize || size == 0 -> View.GONE
                item == null -> View.INVISIBLE
                else -> View.VISIBLE
            }
            if (item != null) {
                val current = isCurrent(item)
                val playing = current && lastSnapshot.playing
                row.bind(item.name, R.drawable.ic_sp_antenna, item.favorite, playing)
                row.contentDescription = item.name + (if (item.favorite) ". В избранном" else "") +
                    (if (playing) ". В эфире" else "")
            }
        }
        showPreview()
    }

    private fun isCurrent(item: StationItem) =
        lastSnapshot.currentTrack?.id == "radio:${item.id}"

    private fun showPreview() {
        val player = activeTab == "player"
        val adding = activeTab == "add"
        val snap = lastSnapshot
        val track = snap.currentTrack
        val station = when {
            adding -> null
            player && track != null -> (allStations + onlineStations).firstOrNull { isCurrent(it) }
            else -> visibleStations.getOrNull(cursor)
        }
        val current = !adding && (player && track != null || station != null && isCurrent(station))
        val status = when {
            !current -> ""
            snap.lastError.isNotBlank() -> "Ошибка"
            snap.buffering -> "Подключаемся…"
            snap.playing -> "В эфире"
            snap.paused -> "Пауза"
            else -> ""
        }
        val category = if (adding) "Свои станции" else station?.genre.orEmpty().ifBlank {
            if (current) snap.waveMood else ""
        }
        genre.text = listOf(category, status).filter { it.isNotBlank() }.joinToString("  ·  ").uppercase(Locale.ROOT)
        stationName.text = when {
            adding -> "Новая станция"
            station != null -> station.name
            current -> snap.sourceLabel
            else -> tabs[activeTab]?.text ?: "Радио"
        }
        streamInfo.text = when {
            adding -> "Укажите прямую ссылку на аудиопоток"
            station != null -> listOf(station.codec.uppercase(Locale.ROOT),
                if (station.bitrate > 0) "${station.bitrate} кбит/с" else "",
                station.country).filter { it.isNotBlank() }.joinToString("  ·  ")
            current -> snap.codecLabel
            else -> ""
        }
        subtitle.text = when {
            !current -> ""
            snap.lastError.isNotBlank() -> snap.lastError
            track != null && !track.title.startsWith("Прямой эфир") ->
                listOf(track.artists.takeUnless { it == snap.sourceLabel }.orEmpty(), track.title)
                    .filter { it.isNotBlank() }.joinToString(" — ")
            else -> ""
        }
        val dialIndex = if (player && station != null) allStations.indexOf(station).coerceAtLeast(0) else cursor
        dial.tune(dialIndex, if (player) allStations.size else visibleStations.size, current && snap.playing)
    }

    private inner class StationRow : LinearLayout(this@RadioActivity) {
        var item: StationItem? = null
        var position = -1
        private val icon = ImageView(context)
        private val title = label(19, weight = true)
        private val heart = ImageView(context)
        private val indicator = ImageView(context)
        private var live = false
        private val face = GradientDrawable().apply { cornerRadius = px(13).toFloat() }

        init {
            gravity = Gravity.CENTER_VERTICAL
            isFocusable = true
            isClickable = true
            background = android.graphics.drawable.InsetDrawable(face, 0, px(3), 0, px(3))
            setPadding(px(17), 0, px(13), 0)
            SpatialUiKit.disableSystemHighlight(this)
            addView(icon, px(24), px(24))
            addView(title, space().apply { marginStart = px(14); marginEnd = px(7) })
            heart.setImageResource(R.drawable.ic_heart_filled)
            addView(heart, px(18), px(18))
            addView(indicator, LinearLayout.LayoutParams(px(18), px(18)).apply { marginStart = px(6) })
            setOnFocusChangeListener { _, focused -> highlight(focused) }
        }

        fun bind(name: String, image: Int, liked: Boolean = false, playing: Boolean = false) {
            title.text = name
            icon.setImageResource(image)
            live = playing
            heart.visibility = if (liked) View.VISIBLE else View.GONE
            indicator.setImageResource(if (playing) R.drawable.ic_pause else R.drawable.ic_play)
            highlight(hasFocus())
        }

        fun highlight(focused: Boolean) {
            face.setColor(if (focused) TvStage.WHITE else Color.TRANSPARENT)
            title.setTextColor(if (focused) TvStage.INK else if (live) TvStage.GOLD else TvStage.WHITE)
            icon.setColorFilter(if (focused) TvStage.DEEP_BLUE else TvStage.BLUE)
            heart.setColorFilter(if (focused) 0xffa26319.toInt() else TvStage.GOLD)
            indicator.setColorFilter(if (focused) TvStage.INK else TvStage.GOLD)
            indicator.visibility = if (item != null && (live || focused)) View.VISIBLE else View.INVISIBLE
            (parent as? View)?.postInvalidateOnAnimation()
        }
    }

    private fun playerControls() = column().apply {
        fun action(title: String, image: Int, click: () -> Unit): StationRow {
            val row = StationRow()
            row.bind(title, image)
            row.setOnClickListener { click() }
            addView(row, LinearLayout.LayoutParams(-1, 0, 1f))
            return row
        }
        playButton = action("Слушать", R.drawable.ic_play) {
            if (lastSnapshot.currentTrack != null) sendRadioCommand("toggle")
            else visibleStations.getOrNull(cursor)?.let { playStationItem(it) } ?: selectFilter("all")
        }
        action("Предыдущая станция", R.drawable.ic_prev) { sendRadioCommand("prev") }
        action("Следующая станция", R.drawable.ic_next) { sendRadioCommand("next") }
        favoriteButton = action("В избранное", R.drawable.ic_heart_outline) {
            if (lastSnapshot.currentTrack == null) visibleStations.getOrNull(cursor)?.let { changeFavorite(it) }
            else toggleActiveFavorite()
        }
        action("Остановить", R.drawable.ic_sp_cross) { sendRadioCommand("stop") }
        action("На главный экран", R.drawable.ic_home) { finish() }
    }

    private fun stationForm() = column().apply {
        gravity = Gravity.CENTER_VERTICAL
        val title = field("Название станции")
        val address = field("https://").apply {
            inputType = android.text.InputType.TYPE_CLASS_TEXT or android.text.InputType.TYPE_TEXT_VARIATION_URI
            contentDescription = "Ссылка на аудиопоток"
        }
        addView(label(15, TvStage.MUTED).apply { text = "Название" }, -1, px(36))
        addView(title, -1, px(52))
        addView(label(15, TvStage.MUTED).apply { text = "Ссылка на поток" }, -1, px(42))
        addView(address, -1, px(52))
        val save = actionButton("Добавить в избранное") {
            val name = title.text.toString().trim()
            val url = address.text.toString().trim()
            if (name.isBlank()) {
                title.requestFocus()
                title.error = "Введите название"
            } else if (runCatching { URL(url).let { it.protocol in setOf("http", "https") && it.host.isNotBlank() } }.getOrDefault(false)) {
                val item = StationItem("", name, "Свои", url, "", 0, custom = true, favorite = false)
                toggleFavoriteStation(item, addIfOnline = true) {
                    title.setText("")
                    address.setText("")
                    if (activeTab == "add") selectFilter("Свои")
                }
            } else {
                address.requestFocus()
                address.error = "Введите ссылку HTTP или HTTPS"
            }
        }
        addView(save, LinearLayout.LayoutParams(-2, px(48)).apply { topMargin = px(22) })
        val hint = label(14, TvStage.MUTED).apply { maxLines = 2 }
        addView(hint, -1, px(62))
        submitIo {
            val ip = LocalNetworkAddress.find(this@RadioActivity).ifBlank { "${StationCapabilities.defaultHostname}.local" }
            this@RadioActivity.handler.post {
                if (!isFinishing && !isDestroyed) hint.text = "С телефона откройте раздел «Радио»\nhttp://$ip:8080"
            }
        }
    }

    private fun parseStationsArray(arr: JSONArray?): List<StationItem> {
        if (arr == null) return emptyList()
        val list = ArrayList<StationItem>(arr.length())
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val url = o.optString("url", "")
            val name = o.optString("name", "")
            if (url.isBlank() || name.isBlank()) continue
            list.add(
                StationItem(
                    id = o.optString("id", ""),
                    name = name,
                    genre = o.optString("genre", "Эфир"),
                    url = url,
                    codec = o.optString("codec", "STREAM"),
                    bitrate = o.optInt("bitrate", 0),
                    custom = o.optBoolean("custom", false),
                    favorite = o.optBoolean("favorite", false),
                    country = o.optString("country", "")
                )
            )
        }
        return list
    }

    private fun loadRadioState() {
        submitIo {
            try {
                val resp = httpJson("$API_BASE/api/radio/state", method = "GET", body = null)
                val list = parseStationsArray(resp.optJSONArray("stations"))
                val musicObj = resp.optJSONObject("music")
                handler.post {
                    if (isFinishing || isDestroyed) return@post
                    allStations = list
                    if (musicObj != null && musicObj.optString("sourceType") == "radio") {
                        renderSnapshot(YmPlayerSnapshot.fromJson(musicObj))
                    }
                    refreshVisibleStations()
                }
            } catch (t: Throwable) {
                handler.post {
                    if (!isFinishing && !isDestroyed) {
                        tvListStatus.text = "Нет связи с сервисом радио"
                    }
                }
            }
        }
    }

    private fun runOnlineSearch() {
        val q = etOnlineSearch.text.toString().trim()
        cursor = 0
        val request = ++queryId
        tvListStatus.text = "Ищем станции…"
        if (visibleStations.isEmpty()) tvListStatus.visibility = View.VISIBLE
        submitIo {
            try {
                val enc = URLEncoder.encode(q, "UTF-8")
                val resp = httpJson("$API_BASE/api/radio/search?q=$enc&limit=30", method = "GET", body = null)
                val list = parseStationsArray(resp.optJSONArray("stations"))
                handler.post {
                    if (isFinishing || isDestroyed) return@post
                    if (request != queryId) return@post
                    onlineStations = list
                    if (activeFilter == "online") {
                        refreshVisibleStations(reset = true)
                        if (browser.hasFocus() && list.isNotEmpty()) rows.first().requestFocus()
                    }
                }
            } catch (t: Throwable) {
                handler.post {
                    if (!isFinishing && !isDestroyed) {
                        if (request != queryId || activeFilter != "online") return@post
                        if (visibleStations.isEmpty()) tvListStatus.text = "Не удалось выполнить поиск. Попробуйте ещё раз."
                        else Toast.makeText(this, "Не удалось выполнить поиск", Toast.LENGTH_SHORT).show()
                    }
                }
            }
        }
    }

    private fun playStationItem(st: StationItem) {
        val payload = JSONObject()
            .put("id", st.id)
            .put("url", st.url)
            .put("name", st.name)
            .put("genre", st.genre)
        submitIo {
            try {
                httpJson("$API_BASE/api/radio/play", method = "POST", body = payload.toString())
            } catch (t: Throwable) {
                handler.post {
                    if (!isFinishing && !isDestroyed) {
                        Toast.makeText(this, "Не удалось запустить радио: ${t.message}", Toast.LENGTH_SHORT).show()
                    }
                }
            }
        }
    }

    private fun sendRadioCommand(action: String) {
        submitIo {
            try {
                httpJson("$API_BASE/api/radio/command", method = "POST", body = JSONObject().put("action", action).toString())
            } catch (_: Throwable) {}
        }
    }

    private fun toggleFavoriteStation(st: StationItem, addIfOnline: Boolean, onSaved: (() -> Unit)? = null) {
        submitIo {
            try {
                val body = if (addIfOnline) {
                    JSONObject()
                        .put("action", "add")
                        .put("name", st.name)
                        .put("url", st.url)
                        .put("genre", st.genre)
                        .put("codec", st.codec)
                        .put("bitrate", st.bitrate)
                        .put("favorite", true)
                } else {
                    JSONObject()
                        .put("action", "favorite")
                        .put("id", st.id)
                        .put("favorite", !st.favorite)
                }
                val resp = httpJson("$API_BASE/api/radio/stations", method = "POST", body = body.toString())
                val updated = parseStationsArray(resp.optJSONArray("stations"))
                val nextFav = if (addIfOnline) true else !st.favorite
                StationAudioService.instance?.radioPlayer?.updateFavoriteState(st.id, nextFav)
                handler.post {
                    if (isFinishing || isDestroyed) return@post
                    allStations = updated
                    refreshVisibleStations()
                    onSaved?.invoke()
                    Toast.makeText(
                        this,
                        if (nextFav) "Добавлено в избранное: ${st.name}" else "Убрано из избранного",
                        Toast.LENGTH_SHORT
                    ).show()
                }
            } catch (t: Throwable) {
                handler.post {
                    if (!isFinishing && !isDestroyed) {
                        Toast.makeText(this, "Ошибка: ${t.message}", Toast.LENGTH_SHORT).show()
                    }
                }
            }
        }
    }

    private fun toggleActiveFavorite() {
        val tid = lastSnapshot.currentTrack?.id ?: ""
        val sid = if (tid.startsWith("radio:")) tid.removePrefix("radio:") else ""
        val st = allStations.firstOrNull { it.id == sid } ?: onlineStations.firstOrNull { it.id == sid }
        if (st != null) {
            toggleFavoriteStation(st, addIfOnline = !allStations.any { it.id == st.id })
        } else if (sid.isNotBlank()) {
            val nextFav = !(lastSnapshot.currentTrack?.liked == true)
            submitIo {
                try {
                    val body = JSONObject()
                        .put("action", "favorite")
                        .put("id", sid)
                        .put("favorite", nextFav)
                    val resp = httpJson("$API_BASE/api/radio/stations", method = "POST", body = body.toString())
                    val updated = parseStationsArray(resp.optJSONArray("stations"))
                    StationAudioService.instance?.radioPlayer?.updateFavoriteState(sid, nextFav)
                    handler.post {
                        if (isFinishing || isDestroyed) return@post
                        if (updated.isNotEmpty()) allStations = updated
                        if (activeFilter != "online") refreshVisibleStations()
                        Toast.makeText(
                            this,
                            if (nextFav) "Добавлено в избранное" else "Убрано из избранного",
                            Toast.LENGTH_SHORT
                        ).show()
                    }
                } catch (t: Throwable) {
                    handler.post {
                        if (!isFinishing && !isDestroyed) {
                            Toast.makeText(this, "Ошибка: ${t.message}", Toast.LENGTH_SHORT).show()
                        }
                    }
                }
            }
        } else {
            Toast.makeText(this, "Сначала выберите радиостанцию", Toast.LENGTH_SHORT).show()
        }
    }

    private fun changeFavorite(st: StationItem) {
        val known = allStations.firstOrNull { it.id == st.id || it.url == st.url }
        toggleFavoriteStation(known ?: st, addIfOnline = known == null)
    }

    private fun renderSnapshot(snap: YmPlayerSnapshot) {
        if (snap.sourceType != "radio") return
        val old = lastSnapshot
        lastSnapshot = snap
        val changed = old.currentTrack?.id != snap.currentTrack?.id || old.playing != snap.playing ||
            old.buffering != snap.buffering || old.currentTrack?.liked != snap.currentTrack?.liked
        if (changed) {
            playButton.bind(
                if (snap.playing || snap.buffering) "Пауза" else "Слушать",
                if (snap.playing || snap.buffering) R.drawable.ic_pause else R.drawable.ic_play
            )
            favoriteButton.bind(
                if (snap.currentTrack?.liked == true) "Убрать из избранного" else "В избранное",
                if (snap.currentTrack?.liked == true) R.drawable.ic_heart_filled else R.drawable.ic_heart_outline
            )
            bindPage()
        } else if (old.lastError != snap.lastError || old.paused != snap.paused || old.currentTrack != snap.currentTrack) {
            showPreview()
        }
    }

    private fun httpJson(urlStr: String, method: String, body: String?): JSONObject {
        val conn = (URL(urlStr).openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = 4000
            readTimeout = 8000
            if (body != null) {
                doOutput = true
                setRequestProperty("Content-Type", "application/json")
            }
        }
        try {
            if (body != null) {
                conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
            }
            val stream = if (conn.responseCode in 200..299) conn.inputStream else conn.errorStream
            val txt = stream?.bufferedReader()?.use { it.readText() } ?: "{}"
            val response = JSONObject(txt)
            if (conn.responseCode !in 200..299 || !response.optBoolean("ok", true))
                throw java.io.IOException(response.optString("error", "Сервис радио не ответил"))
            return response
        } finally {
            conn.disconnect()
        }
    }
}
