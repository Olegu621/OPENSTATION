package com.openstation.launcher

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.os.StatFs
import android.provider.Settings
import android.text.InputType
import android.text.TextUtils
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.openstation.launcher.market.CatalogSource
import com.openstation.launcher.market.InstallStageEvent
import com.openstation.launcher.market.InstalledAppEntry
import com.openstation.launcher.market.MarketApp
import com.openstation.launcher.market.MarketCatalog
import com.openstation.launcher.market.MarketImageLoader
import com.openstation.launcher.market.MarketInstaller
import com.openstation.launcher.market.MarketPrefs
import com.openstation.launcher.market.MarketRepository
import com.openstation.launcher.market.MarketUiKit
import com.openstation.launcher.market.MarketUiKit.BadgeStyle
import com.openstation.launcher.market.MarketUiKit.PillStyle
import java.io.File
import java.util.Locale
import java.util.WeakHashMap
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import kotlin.concurrent.thread

class MarketActivity : Activity() {

    enum class MarketTab {
        CATALOG,
        UPDATES,
        INSTALLED,
        LOCAL_APK,
        SETTINGS
    }

    companion object {
        private const val REQ_STORAGE_PERM = 4021
        internal const val VPN_CATALOG = "com.openstation.launcher.VPN_CATALOG"
        private const val VPN_CATEGORY = "VPN и сеть"
    }

    private val mainHandler = Handler(Looper.getMainLooper())
    private val inspectExecutor = Executors.newFixedThreadPool(2)

    private lateinit var rootFrame: FrameLayout
    private lateinit var tvDaemonPill: TextView
    private lateinit var tvCatalogSourceHint: TextView
    private val tabButtons = LinkedHashMap<MarketTab, TextView>()
    private lateinit var mainContentCol: LinearLayout
    private lateinit var tabStage: FrameLayout
    private lateinit var categoryTab: TextView
    private lateinit var searchTab: TextView
    private lateinit var footer: LinearLayout
    private var catalogQuery = ""
    private var catalogSelection: String? = null
    private var focusCatalogOnLoad = true

    // Overlays
    private lateinit var modalScrim: FrameLayout
    private var lastModalAnchor: View? = null
    private var activeTaskCancel: AtomicBoolean? = null
    private var modalTaskCancel: AtomicBoolean? = null
    private var activeTaskRunning = false
    private var activeTaskStage = ""
    private var pendingTabRefresh = false
    private var pendingReinstallApp: MarketApp? = null
    private var pendingReinstallAnchor: View? = null

    // State
    private var currentTab = MarketTab.CATALOG
    private var lastRenderedTab: MarketTab? = null
    private var selectedCategory = "Все"
    private var fromVpnSettings = false
    private var showSystemInstalled = false
    private var daemonRootAlive = false
    private var catalog: MarketCatalog? = null
    private var installed: MarketRepository.InstalledSnapshot? = null
    private val extraIcons = HashMap<String, Drawable?>()
    private var currentBrowseDir: File = resolveDefaultApkDir()
    private val installedRefreshSeq = AtomicInteger(0)
    private val catalogLoadSeq = AtomicInteger(0)
    private val viewFocusKeys = WeakHashMap<View, String>()
    private val currentTabFocusMap = HashMap<String, View>()

    private fun registerFocusKey(view: View, key: String) {
        viewFocusKeys[view] = key
        currentTabFocusMap[key] = view
    }

    private fun isDescendantOf(child: View?, ancestor: View): Boolean {
        var cur = child
        while (cur != null) {
            if (cur === ancestor) return true
            cur = cur.parent as? View
        }
        return false
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        ModernTlsCompat.installGlobal(this)
        window.setBackgroundDrawable(null)
        StationAudioService.ensureStarted(this)
        buildRootUi()
        fromVpnSettings = intent.action == VPN_CATALOG
        if (fromVpnSettings) selectedCategory = VPN_CATEGORY
        switchTab(MarketTab.CATALOG)
        activeHeader()?.requestFocus()
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        if (intent?.action == VPN_CATALOG) filterCatalog(category = VPN_CATEGORY, fromVpn = true)
    }

    override fun onResume() {
        super.onResume()
        StationAudioService.ensureStarted(this)
        if (catalogLoadSeq.get() == 0) {
            probeDaemonAndLoadCatalog(forceNetwork = MarketPrefs.getAutoCheckUpdates(this), showLocalFirst = true)
        } else {
            refreshInstalledListAsync()
        }
        if (currentTab == MarketTab.LOCAL_APK || currentTab == MarketTab.SETTINGS) {
            renderActiveTabIfNoModal()
        }
        val pending = pendingReinstallApp
        if (pending != null) {
            val anchor = pendingReinstallAnchor
            pendingReinstallApp = null
            pendingReinstallAnchor = null
            val checkAndInstall = {
                if (!isFinishing && !isDestroyed) {
                    if (MarketRepository.getInstalledVersionCode(packageManager, pending.packageName) < 0L) {
                        startCatalogInstall(pending, anchor)
                    } else {
                        Toast.makeText(this, "Удаление ${pending.name} не подтверждено", Toast.LENGTH_SHORT).show()
                        refreshInstalledListAsync()
                    }
                }
            }
            if (MarketRepository.getInstalledVersionCode(packageManager, pending.packageName) < 0L) {
                startCatalogInstall(pending, anchor)
            } else {
                // System uninstall dialog may finish slightly before PackageManager commits removal.
                mainHandler.postDelayed({ checkAndInstall() }, 450L)
            }
        }
    }

    override fun onDestroy() {
        activeTaskCancel?.set(true)
        activeTaskRunning = false
        activeTaskCancel = null
        modalTaskCancel = null
        activeTaskStage = ""
        pendingReinstallApp = null
        pendingReinstallAnchor = null
        mainHandler.removeCallbacksAndMessages(null)
        inspectExecutor.shutdownNow()
        super.onDestroy()
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK || keyCode == KeyEvent.KEYCODE_ESCAPE) {
            if ((event?.repeatCount ?: 0) > 0) return true
            if (handleBackPressed()) return true
        }
        return super.onKeyDown(keyCode, event)
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        if (!handleBackPressed()) {
            super.onBackPressed()
        }
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == REQ_STORAGE_PERM && (currentTab == MarketTab.LOCAL_APK || currentTab == MarketTab.SETTINGS)) {
            renderActiveTabIfNoModal()
        }
    }

    private fun cancelOrCloseActiveTask() {
        val cancelFlag = activeTaskCancel
        if (!activeTaskRunning || cancelFlag == null) {
            modalTaskCancel = null
            closeModal()
            return
        }
        if (activeTaskStage == "install") {
            // Do not clear activeTaskRunning while pm/PackageInstaller is still installing in background.
            modalTaskCancel = null
            closeModal()
            Toast.makeText(this, "Установка продолжается в фоне...", Toast.LENGTH_SHORT).show()
            return
        }
        val alreadyCancelled = cancelFlag.getAndSet(true)
        if (alreadyCancelled) {
            modalTaskCancel = null
            closeModal()
        }
    }

    private fun handleBackPressed(): Boolean {
        if (modalScrim.visibility == View.VISIBLE) {
            if (activeTaskRunning) {
                cancelOrCloseActiveTask()
            } else {
                closeModal()
            }
            return true
        }
        if (!fromVpnSettings && currentTab == MarketTab.CATALOG && (catalogQuery.isNotBlank() || selectedCategory != "Все")) {
            filterCatalog()
            return true
        }
        if (currentTab == MarketTab.LOCAL_APK && canNavigateUpDir()) {
            currentBrowseDir = currentBrowseDir.parentFile ?: currentBrowseDir
            renderActiveTab()
            return true
        }
        finish()
        overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
        return true
    }

    private fun dp(v: Int): Int = MarketUiKit.dp(this, v)

    // -----------------------------------------------------------------------------------------
    // Screen layout
    // -----------------------------------------------------------------------------------------
    private fun buildRootUi() {
        rootFrame = FrameLayout(this)

        TvStage.backdrop(rootFrame, TvStage.Style.MARKET)

        val mainCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        mainContentCol = mainCol

        mainCol.addView(buildTopHeader())

        tabStage = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        mainCol.addView(tabStage)

        footer = buildBottomHintBar()
        mainCol.addView(footer)
        rootFrame.addView(mainCol)

        modalScrim = FrameLayout(this).apply {
            visibility = View.GONE
            setBackgroundColor(Color.parseColor("#DE101111"))
            isClickable = true
            isFocusable = false
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        rootFrame.addView(modalScrim)

        setContentView(rootFrame)
    }

    private fun buildTopHeader(): LinearLayout {
        val metrics = resources.displayMetrics
        val scale = minOf(metrics.widthPixels / 1920f, metrics.heightPixels / 1080f)
        fun scaled(size: Int) = (size * scale).toInt().coerceAtLeast(1)
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            val side = (metrics.widthPixels * .055f).toInt()
            setPadding(side, scaled(10), side, 0)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, scaled(180))
        }
        bar.addView(OpenStationMark(this), LinearLayout.LayoutParams(scaled(64), scaled(64)).apply {
            marginEnd = scaled(16)
        })
        bar.addView(TextView(this).apply {
            text = "Маркет"
            setTextColor(TvStage.WHITE)
            setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, 49f * scale)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            maxLines = 1
        }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            .apply { marginEnd = scaled(32) })

        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        fun tab(title: String, onSelect: () -> Unit): TextView {
            val item = TextView(this).apply {
                text = title
                setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, 33f * scale)
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                maxLines = 1
                gravity = Gravity.CENTER
                setPadding(scaled(26), 0, scaled(26), 0)
                isFocusable = true
                isClickable = true
                SpatialUiKit.disableSystemHighlight(this)
                setOnClickListener { onSelect() }
                setOnKeyListener { _, key, event ->
                    val stage = tabStage.getChildAt(0) as? MarketCatalogStage
                    if (stage != null && key == KeyEvent.KEYCODE_DPAD_DOWN) {
                        if (event.action == KeyEvent.ACTION_DOWN) stage.focusSelection()
                        true
                    } else false
                }
            }
            row.addView(item, LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, scaled(84)))
            return item
        }
        tabButtons[MarketTab.CATALOG] = tab("Все") { filterCatalog() }
        tabButtons[MarketTab.INSTALLED] = tab("На станции") { switchTab(MarketTab.INSTALLED) }
        tabButtons[MarketTab.UPDATES] = tab("Обновления") { switchTab(MarketTab.UPDATES) }
        categoryTab = tab("Категории") { openCategories() }
        searchTab = tab("Поиск") { openSearch() }
        val more = tab("Ещё") { openMore() }
        tabButtons[MarketTab.LOCAL_APK] = more
        tabButtons[MarketTab.SETTINGS] = more
        val scroll = HorizontalScrollView(this).apply {
            isFocusable = false
            isHorizontalScrollBarEnabled = false
            addView(row, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        }
        bar.addView(FrameLayout(this).apply {
            addView(scroll, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.END or Gravity.CENTER_VERTICAL))
        }, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f))
        return bar
    }

    private fun activeHeader(): TextView? = when {
        currentTab != MarketTab.CATALOG -> tabButtons[currentTab]
        catalogQuery.isNotEmpty() -> searchTab
        selectedCategory != "Все" -> categoryTab
        else -> tabButtons[MarketTab.CATALOG]
    }

    private fun paintTabs() {
        val current = activeHeader()
        for (button in (tabButtons.values + categoryTab + searchTab).distinct()) {
            TvStage.tab(button, button === current)
        }
    }

    private fun buildBottomHintBar(): LinearLayout {
        val bar = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(52), dp(6), dp(52), dp(17))
        }
        tvDaemonPill = TextView(this).apply {
            setTextColor(TvStage.MUTED)
            textSize = 13f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        tvCatalogSourceHint = TextView(this).apply {
            text = "Маркет · лаунчер ${BuildConfig.VERSION_NAME}"
            setTextColor(TvStage.MUTED)
            textSize = 13f
            maxLines = 1
            gravity = Gravity.END
            ellipsize = TextUtils.TruncateAt.END
        }
        bar.addView(tvDaemonPill, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        bar.addView(tvCatalogSourceHint, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        return bar
    }

    private fun menu(title: String) = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        addView(TextView(this@MarketActivity).apply {
            text = title
            setTextColor(TvStage.WHITE)
            textSize = 21f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(0, 0, 0, dp(12))
        })
    }

    private fun LinearLayout.choice(label: String, selected: Boolean = false, onSelect: () -> Unit) {
        addView(MarketUiKit.createPill(this@MarketActivity, label) {
            closeModal()
            onSelect()
        }.apply {
            textSize = 15f
            isSelected = selected
            TvStage.focus(this, if (selected) 0x273B9EE8 else 0x10FFFFFF, 10f)
            setTextColor(TvStage.colors(if (selected) TvStage.BLUE else TvStage.WHITE))
        }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            .apply { topMargin = dp(6) })
    }

    private fun openMore() {
        val menu = menu("Ещё")
        menu.choice("Файлы APK", currentTab == MarketTab.LOCAL_APK) { switchTab(MarketTab.LOCAL_APK) }
        menu.choice("Настройки и источник", currentTab == MarketTab.SETTINGS) { switchTab(MarketTab.SETTINGS) }
        menu.choice("Обновить каталог") {
            Toast.makeText(this, "Обновляю каталог…", Toast.LENGTH_SHORT).show()
            probeDaemonAndLoadCatalog(forceNetwork = true)
        }
        menu.choice("На главный экран") { finish() }
        menu.addView(TextView(this).apply {
            text = listOf(tvDaemonPill.text, tvCatalogSourceHint.text, "Лаунчер ${BuildConfig.VERSION_NAME}")
                .filter { it.isNotBlank() }.joinToString("  ·  ")
            setTextColor(TvStage.MUTED)
            textSize = 12f
            setPadding(0, dp(16), 0, 0)
        })
        showModal(menu, currentFocus, 410)
    }

    private fun openCategories() {
        val menu = menu("Категории")
        val categories = (listOf("Все") + catalog?.apps.orEmpty().map { it.category })
            .filter { it.isNotBlank() }.distinct()
        categories.forEach { category ->
            menu.choice(category, catalogQuery.isEmpty() && category == selectedCategory) {
                filterCatalog(category = category)
            }
        }
        showModal(menu, categoryTab, 430)
    }

    private fun openSearch() {
        val menu = menu("Поиск по каталогу")
        val field = EditText(this).apply {
            setText(catalogQuery)
            setSelection(text.length)
            hint = "Название или описание"
            setTextColor(TvStage.WHITE)
            setHintTextColor(TvStage.MUTED)
            textSize = 16f
            inputType = InputType.TYPE_CLASS_TEXT
            imeOptions = EditorInfo.IME_ACTION_SEARCH
            isSingleLine = true
            setPadding(dp(14), dp(12), dp(14), dp(12))
            UiTokens.surface(this)
        }
        fun submit() {
            val query = field.text.toString().trim()
            closeModal()
            filterCatalog(query = query)
        }
        field.setOnEditorActionListener { _, action, event ->
            when {
                action == EditorInfo.IME_ACTION_SEARCH || action == EditorInfo.IME_ACTION_DONE -> {
                    submit()
                    true
                }
                event?.keyCode == KeyEvent.KEYCODE_ENTER -> {
                    if (event.action == KeyEvent.ACTION_UP) submit()
                    true
                }
                else -> false
            }
        }
        menu.addView(field)
        menu.addView(MarketUiKit.createPill(this, "Найти", PillStyle.PRIMARY) {
            submit()
        }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            .apply { topMargin = dp(10) })
        if (catalogQuery.isNotEmpty()) menu.choice("Очистить поиск") { filterCatalog() }
        showModal(menu, searchTab, 480)
        field.post { if (field.isAttachedToWindow) field.requestFocus() }
    }

    private fun filterCatalog(category: String = "Все", query: String = "", fromVpn: Boolean = false) {
        if (category != selectedCategory || query != catalogQuery || fromVpn != fromVpnSettings) catalogSelection = null
        fromVpnSettings = fromVpn
        selectedCategory = category
        catalogQuery = query
        switchTab(MarketTab.CATALOG)
        if ((tabStage.getChildAt(0) as? MarketCatalogStage)?.focusSelection() != true) {
            activeHeader()?.requestFocus()
        }
    }

    private fun probeDaemonAndLoadCatalog(forceNetwork: Boolean, showLocalFirst: Boolean = false) {
        val customUrl = MarketPrefs.getCatalogUrl(this)
        val loadSeq = catalogLoadSeq.incrementAndGet()
        refreshInstalledListAsync()
        thread(name = "MarketBootstrap") {
            if (showLocalFirst && forceNetwork && customUrl.isNotEmpty()) {
                val local = MarketRepository.loadCatalog(applicationContext, customUrl, false)
                mainHandler.post {
                    if (isFinishing || isDestroyed || loadSeq != catalogLoadSeq.get()) return@post
                    catalog = local
                    updateHeaderBadges()
                    if (currentTab == MarketTab.CATALOG || currentTab == MarketTab.UPDATES) renderActiveTabIfNoModal()
                }
            }
            val cat = MarketRepository.loadCatalog(applicationContext, customUrl, forceNetwork)
            mainHandler.post {
                if (isFinishing || isDestroyed || loadSeq != catalogLoadSeq.get()) return@post
                catalog = cat
                updateHeaderBadges()
                // A background response must not recreate the URL editor while the user is typing.
                if (currentTab != MarketTab.SETTINGS && currentTab != MarketTab.LOCAL_APK) renderActiveTabIfNoModal()
            }
        }
    }

    private fun refreshInstalledListAsync() {
        val seq = installedRefreshSeq.incrementAndGet()
        val includeSys = showSystemInstalled
        thread(name = "MarketInstalledScan") {
            val apps = MarketRepository.queryInstalledApps(applicationContext, includeSys)
            val alive = MarketInstaller.checkDaemonOnline()
            mainHandler.post {
                if (isFinishing || isDestroyed || seq != installedRefreshSeq.get()) return@post
                installed = apps
                extraIcons.clear()
                daemonRootAlive = alive
                updateHeaderBadges()
                if (currentTab == MarketTab.INSTALLED ||
                    (catalog != null && (currentTab == MarketTab.CATALOG || currentTab == MarketTab.UPDATES))) {
                    renderActiveTabIfNoModal()
                }
            }
        }
    }

    private fun renderActiveTabIfNoModal() {
        if (::modalScrim.isInitialized && modalScrim.visibility == View.VISIBLE) {
            pendingTabRefresh = true
            return
        }
        pendingTabRefresh = false
        renderActiveTab()
    }

    private fun updateHeaderBadges() {
        val preferRoot = MarketPrefs.isPreferDaemonRoot(this)
        if (preferRoot && daemonRootAlive) {
            SpriteIcons.setBadge(tvDaemonPill, R.drawable.ic_sp_dot_ok, "Тихая установка", 9, 5)
            tvDaemonPill.setTextColor(UiTokens.ACTIVE)
        } else if (daemonRootAlive) {
            SpriteIcons.setBadge(tvDaemonPill, R.drawable.ic_sp_dot_ok, "Обычная установка", 9, 5)
            tvDaemonPill.setTextColor(UiTokens.ACCENT)
        } else {
            SpriteIcons.setBadge(tvDaemonPill, R.drawable.ic_sp_dot_idle, "Обычная установка", 9, 5)
            tvDaemonPill.setTextColor(UiTokens.TEXT_MUTED)
        }

        tabButtons[MarketTab.UPDATES]?.text = if (installed == null || catalog == null) "Обновления"
            else "Обновления · ${computeAvailableUpdates().size}"

        val cat = catalog
        tvCatalogSourceHint.text = when (cat?.source) {
            CatalogSource.NETWORK -> "Онлайн-каталог v${cat.catalogVersion} · ${cat.apps.size} прил."
            CatalogSource.CACHE -> "Кэш каталога · ${cat.apps.size} прил."
            else -> "Встроенный каталог · ${cat?.apps?.size ?: 0} прил."
        }
    }

    private fun computeAvailableUpdates(): List<MarketApp> {
        val cat = catalog ?: return emptyList()
        val versions = installed?.versions ?: return emptyList()
        return cat.apps.filter { app ->
            val cur = versions[app.packageName]?.code ?: return@filter false
            catalogState(app, cur) == "update"
        }
    }

    private fun catalogIcon(pkg: String): Drawable? {
        val snapshot = installed ?: return null
        if (pkg !in snapshot.versions) return null
        // Only a filtered system app or a failed icon load needs a separate lookup.
        // Keep misses too, and discard this cache on every successful package scan.
        val icon = snapshot.byPackage[pkg]?.icon ?: run {
            if (pkg !in extraIcons) extraIcons[pkg] = safePackageIcon(pkg)
            extraIcons[pkg] ?: return null
        }
        return icon.constantState?.newDrawable(resources)?.mutate() ?: icon
    }

    private fun catalogState(app: MarketApp, installedCode: Long) =
        PanelPolicy.state(installedCode, app.versionCode, app.minSdk, Build.VERSION.SDK_INT,
            app.packageName in MarketRepository.PROTECTED_PACKAGES)

    private fun switchTab(tab: MarketTab) {
        currentTab = tab
        paintTabs()
        renderActiveTab()
    }

    private fun renderActiveTab() {
        val sameTab = (lastRenderedTab == currentTab)
        val prevScrollY = if (sameTab) ((tabStage.getChildAt(0) as? ScrollView)?.scrollY ?: 0) else 0
        val focusedBefore = currentFocus
        val focusWasInStage = sameTab && isDescendantOf(focusedBefore, tabStage)
        val savedFocusKey = if (focusWasInStage && focusedBefore != null) viewFocusKeys[focusedBefore] else null

        currentTabFocusMap.clear()
        tabStage.removeAllViews()
        lastRenderedTab = currentTab
        val view = when (currentTab) {
            MarketTab.CATALOG -> buildCatalogTab()
            MarketTab.UPDATES -> buildUpdatesTab()
            MarketTab.INSTALLED -> buildInstalledTab()
            MarketTab.LOCAL_APK -> buildLocalApkTab()
            MarketTab.SETTINGS -> buildSettingsTab()
        }
        footer.visibility = if (currentTab == MarketTab.CATALOG) View.GONE else View.VISIBLE
        tabStage.addView(view)
        if (focusCatalogOnLoad && view is MarketCatalogStage && modalScrim.visibility != View.VISIBLE) {
            focusCatalogOnLoad = false
            if (currentFocus == null || currentFocus === tabButtons[MarketTab.CATALOG]) {
                view.focusSelection()
            }
        }

        if (sameTab && prevScrollY > 0 && view is ScrollView) {
            view.post {
                if (!isFinishing && !isDestroyed && view.isAttachedToWindow) {
                    view.scrollTo(0, prevScrollY)
                }
            }
        }
        if (focusWasInStage && (!::modalScrim.isInitialized || modalScrim.visibility != View.VISIBLE)) {
            val target = savedFocusKey?.let { currentTabFocusMap[it] }
            if (target != null && target.isFocusable) {
                target.post {
                    if (!isFinishing && !isDestroyed && target.isAttachedToWindow &&
                        (!::modalScrim.isInitialized || modalScrim.visibility != View.VISIBLE)
                    ) {
                        target.requestFocus()
                    }
                }
            } else {
                activeHeader()?.requestFocus()
            }
        }
    }

    private fun buildCatalogTab(): View {
        val cat = catalog ?: return buildCenteredGlassCard(
            "Загрузка каталога…", "Проверяем список приложений.", null, null
        )
        if (selectedCategory != "Все" && cat.apps.none { it.category == selectedCategory }) {
            selectedCategory = "Все"
            fromVpnSettings = false
            paintTabs()
        }
        val visibleApps = when {
            catalogQuery.isNotEmpty() -> cat.apps.filter { app ->
                app.name.contains(catalogQuery, ignoreCase = true) ||
                    app.description.contains(catalogQuery, ignoreCase = true) ||
                    app.packageName.contains(catalogQuery, ignoreCase = true)
            }
            fromVpnSettings && selectedCategory == VPN_CATEGORY -> cat.apps
                .filter { it.category == VPN_CATEGORY }
                .sortedBy { when (it.packageName) {
                    "llc.itdev.incy" -> 0
                    "su.happ.proxyutility" -> 1
                    else -> 2
                } }
            selectedCategory != "Все" -> cat.apps.filter { it.category == selectedCategory }
            else -> cat.apps
        }
        if (visibleApps.isEmpty()) {
            if (cat.apps.isEmpty()) {
                return buildCenteredGlassCard("Каталог пуст", cat.warning.ifBlank {
                    "Проверьте адрес каталога или выберите другой источник."
                }, "Настройки") { switchTab(MarketTab.SETTINGS) }
            }
            return buildCenteredGlassCard(
                "Ничего не найдено", "Попробуйте другой запрос или откройте весь каталог.", "Показать все"
            ) { filterCatalog() }
        }
        val section = when {
            catalogQuery.isNotEmpty() -> "Поиск «$catalogQuery»"
            selectedCategory != "Все" -> selectedCategory
            else -> "Каталог"
        }
        return MarketCatalogStage(
            context = this,
            apps = visibleApps,
            section = section,
            initialPackage = catalogSelection,
            warning = cat.warning,
            status = { app ->
                val code = installed?.versions?.get(app.packageName)?.code ?: -1L
                when (catalogState(app, code)) {
                    "blocked" -> "Недоступно"
                    "update" -> "Есть обновление"
                    else -> if (code >= 0L) "Установлено" else ""
                }
            },
            installedIcon = ::catalogIcon,
            onPreview = { app, slot ->
                catalogSelection = app.packageName
                registerFocusKey(slot, "catalog-selection")
            },
            onOpen = ::openAppDetailModal,
            onHeader = { activeHeader()?.requestFocus() }
        )
    }

    private fun buildUpdatesTab(): View {
        val scroll = ScrollView(this).apply {
            isFillViewport = true
            isVerticalScrollBarEnabled = false
            clipChildren = true
            clipToPadding = true
        }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(44), dp(8), dp(44), dp(28))
            layoutParams = ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        }
        val cat = catalog
        val versions = installed?.versions
        if (cat == null || versions == null) {
            col.addView(buildCenteredGlassCard("Загрузка каталога...", "Проверяем список приложений.", null, null))
            scroll.addView(col)
            return scroll
        }
        if (cat.warning.isNotEmpty()) col.addView(buildSlimBanner(cat.warning))
        val updates = computeAvailableUpdates()
        if (updates.isEmpty()) {
            col.addView(buildCenteredGlassCard(
                "Нет доступных обновлений",
                "В текущем каталоге нет более новых совместимых версий.",
                "Проверить снова"
            ) {
                probeDaemonAndLoadCatalog(forceNetwork = true)
            })
            scroll.addView(col)
            return scroll
        }

        val updateAllBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL or Gravity.END
            setPadding(0, 0, 0, dp(10))
        }
        var btnUpdateAll: View? = null
        btnUpdateAll = MarketUiKit.createPill(this, "Обновить всё (${updates.size})", PillStyle.PRIMARY) {
            startBatchUpdate(updates, btnUpdateAll)
        }
        registerFocusKey(btnUpdateAll, "upd_all")
        updateAllBar.addView(btnUpdateAll)
        col.addView(updateAllBar)

        for (app in updates) {
            val curName = versions[app.packageName]?.name.orEmpty()
            val refs = makeGlassListRowWithRefs(
                icon = catalogIcon(app.packageName) ?: MarketImageLoader.createMonogramDrawable(app.name, app.accentColorOrDefault(), resources.displayMetrics.density),
                title = app.name,
                subtitle = "${app.packageName} · v$curName → v${app.versionName} (${MarketRepository.formatBytes(app.sizeBytes)})",
                detail = app.changelog.ifEmpty { app.description },
                badgeText = "Обновить",
                badgeStyle = BadgeStyle.UPDATE,
                primaryLabel = "Обновить",
                primaryStyle = PillStyle.PRIMARY,
                onPrimary = { startCatalogInstall(app, rowAnchor = it) },
                secondaryLabel = "Подробнее",
                onSecondary = { openAppDetailModal(app, it) }
            )
            refs.priBtn?.let { registerFocusKey(it, "upd_pri:${app.packageName}") }
            refs.secBtn?.let { registerFocusKey(it, "upd_sec:${app.packageName}") }
            col.addView(refs.root)
        }
        scroll.addView(col)
        return scroll
    }

    // -----------------------------------------------------------------------------------------
    // TAB 3: INSTALLED APPS
    // -----------------------------------------------------------------------------------------
    private fun buildInstalledTab(): View {
        val installedApps = installed?.entries ?: return buildCenteredGlassCard(
            "На станции", "Проверяем список приложений.", null, null
        )
        val scroll = ScrollView(this).apply {
            isFillViewport = true
            isVerticalScrollBarEnabled = false
            clipChildren = true
            clipToPadding = true
        }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(44), dp(8), dp(44), dp(28))
            layoutParams = ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        }

        val toggleBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(12)
            }
        }
        val btnUser = makeFilterTogglePill("Пользовательские", !showSystemInstalled) {
            showSystemInstalled = false
            refreshInstalledListAsync()
        }
        registerFocusKey(btnUser, "inst_user")
        val btnAll = makeFilterTogglePill("Все", showSystemInstalled) {
            showSystemInstalled = true
            refreshInstalledListAsync()
        }
        registerFocusKey(btnAll, "inst_all")
        toggleBar.addView(btnUser)
        toggleBar.addView(btnAll)
        toggleBar.addView(TextView(this).apply {
            text = "Найдено: ${installedApps.size}"
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11.5f
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginStart = dp(10)
            }
        })
        col.addView(toggleBar)

        if (installedApps.isEmpty()) {
            col.addView(buildCenteredGlassCard(
                "Сторонних приложений не найдено",
                "Установите нужное приложение из Каталога или выберите APK-файл с диска.",
                "Открыть Каталог"
            ) { switchTab(MarketTab.CATALOG) })
            scroll.addView(col)
            return scroll
        }

        for (entry in installedApps) {
            val verLabel = if (entry.versionName.isNotEmpty()) "v${entry.versionName}" else "сборка ${entry.versionCode}"
            val badgeTxt = when {
                entry.isProtected -> "Система"
                entry.isTvApp -> "ТВ"
                else -> "Обычное"
            }

            val canLaunch = entry.launchIntent != null && entry.packageName != packageName
            val canDelete = !entry.isProtected
            val refs = makeGlassListRowWithRefs(
                icon = entry.icon ?: MarketImageLoader.createMonogramDrawable(entry.label, UiTokens.BORDER, resources.displayMetrics.density),
                title = entry.label,
                subtitle = "${entry.packageName} · $verLabel",
                detail = "",
                badgeText = badgeTxt,
                badgeStyle = BadgeStyle.STANDARD,
                primaryLabel = if (canLaunch) "Открыть" else null,
                primaryStyle = PillStyle.SECONDARY,
                onPrimary = {
                    val li = entry.launchIntent
                    if (li != null) {
                        try {
                            startActivity(li)
                        } catch (e: Throwable) {
                            Toast.makeText(this, "Не удалось открыть: ${e.message}", Toast.LENGTH_SHORT).show()
                        }
                    }
                },
                secondaryLabel = if (canDelete) "Удалить" else null,
                secondaryStyle = PillStyle.DANGER,
                onSecondary = { anchor -> confirmUninstallModal(entry, anchor) }
            )
            refs.priBtn?.let { registerFocusKey(it, "inst_pri:${entry.packageName}") }
            refs.secBtn?.let { registerFocusKey(it, "inst_sec:${entry.packageName}") }
            col.addView(refs.root)
        }
        scroll.addView(col)
        return scroll
    }

    // -----------------------------------------------------------------------------------------
    // TAB 4: LOCAL APK FILE BROWSER (Built-in replacement for missing Android TV DocumentsUI)
    // -----------------------------------------------------------------------------------------
    private fun buildLocalApkTab(): View {
        val scroll = ScrollView(this).apply {
            isFillViewport = true
            isVerticalScrollBarEnabled = false
            clipChildren = true
            clipToPadding = true
        }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(44), dp(8), dp(44), dp(28))
            layoutParams = ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        }

        if (!hasStorageReadPermission()) {
            col.addView(buildCenteredGlassCard(
                "Нужен доступ к файлам",
                "Чтобы показывать скачанные файлы из папки «Загрузки», выдайте разрешение.",
                "Разрешить"
            ) {
                requestPermissions(arrayOf(Manifest.permission.READ_EXTERNAL_STORAGE), REQ_STORAGE_PERM)
            }.apply {
                val targetCol = (this as? LinearLayout) ?: ((this as? ViewGroup)?.getChildAt(0) as? LinearLayout)
                targetCol?.addView(
                    MarketUiKit.createPill(this@MarketActivity, "Настройки приложения", PillStyle.STANDARD) {
                        openAppPermissionSettings()
                    }.apply {
                        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                            topMargin = dp(10)
                        }
                    }
                )
            })
            scroll.addView(col)
            return scroll
        }

        val dlDir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS)
        val sdRoot = Environment.getExternalStorageDirectory()
        if (!currentBrowseDir.exists() || !currentBrowseDir.isDirectory) {
            currentBrowseDir = resolveDefaultApkDir()
        }

        // Navigation Header Strip
        val navBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(14), dp(10), dp(14), dp(10))
            setBackgroundResource(R.drawable.bg_market_surface)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(12)
            }
        }
        val btnUp = MarketUiKit.createPill(this, "Вверх", PillStyle.STANDARD) {
            if (canNavigateUpDir()) {
                currentBrowseDir = currentBrowseDir.parentFile ?: currentBrowseDir
                renderActiveTab()
            }
        }.apply {
            SpriteIcons.setStart(this, R.drawable.ic_sp_arrow_up, 14, 5)
            alpha = if (canNavigateUpDir()) 1f else 0.45f
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(8)
            }
        }
        registerFocusKey(btnUp, "apk_up")
        val btnDl = MarketUiKit.createPill(this, "Загрузки", PillStyle.STANDARD) {
            currentBrowseDir = if (dlDir.isDirectory) dlDir else sdRoot
            renderActiveTab()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(8)
            }
        }
        registerFocusKey(btnDl, "apk_dl")
        val btnSd = MarketUiKit.createPill(this, "Память", PillStyle.STANDARD) {
            currentBrowseDir = sdRoot
            renderActiveTab()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(12)
            }
        }
        registerFocusKey(btnSd, "apk_sd")
            val tvPath = TextView(this).apply {
            text = currentBrowseDir.absolutePath
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 12.5f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.START
            typeface = Typeface.MONOSPACE
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        navBar.addView(btnUp)
        navBar.addView(btnDl)
        navBar.addView(btnSd)
        navBar.addView(tvPath)
        col.addView(navBar)

        val entries = currentBrowseDir.listFiles()
        val dirs = ArrayList<File>()
        val apks = ArrayList<File>()
        if (entries != null) {
            for (f in entries) {
                if (f.name.startsWith(".")) continue
                if (f.isDirectory) dirs.add(f)
                else if (f.isFile && f.name.lowercase(Locale.US).endsWith(".apk")) apks.add(f)
            }
        }
        dirs.sortBy { it.name.lowercase(Locale.getDefault()) }
        apks.sortBy { it.name.lowercase(Locale.getDefault()) }

        if (dirs.isEmpty() && apks.isEmpty()) {
            col.addView(buildCenteredGlassCard(
                "Файлы не найдены",
                "Положите установочный файл в папку «Загрузки» и нажмите «Обновить».",
                "Открыть Загрузки"
            ) {
                currentBrowseDir = if (dlDir.isDirectory) dlDir else sdRoot
                renderActiveTab()
            })
            scroll.addView(col)
            return scroll
        }

        for (dir in dirs) {
            val subCount = dir.listFiles()?.count { it.isFile && it.name.lowercase(Locale.US).endsWith(".apk") } ?: 0
            val subInfo = if (subCount > 0) "Файлов: $subCount" else "Пустая папка"
            val dirRefs = makeGlassListRowWithRefs(
                icon = getDrawable(R.drawable.ic_sp_folder)
                    ?: MarketImageLoader.createMonogramDrawable(dir.name, UiTokens.BORDER, resources.displayMetrics.density),
                title = dir.name,
                subtitle = subInfo,
                detail = "",
                badgeText = "Папка",
                badgeStyle = BadgeStyle.STANDARD,
                primaryLabel = "Открыть",
                primaryStyle = PillStyle.STANDARD,
                onPrimary = {
                    currentBrowseDir = dir
                    renderActiveTab()
                },
                secondaryLabel = null,
                onSecondary = {}
            )
            dirRefs.priBtn?.let { registerFocusKey(it, "apk_dir:${dir.absolutePath}") }
            col.addView(dirRefs.root)
        }

        for (apk in apks) {
            val rowHolder = makeGlassListRowWithRefs(
                icon = MarketImageLoader.createMonogramDrawable("A", UiTokens.BORDER, resources.displayMetrics.density),
                title = apk.name,
                subtitle = MarketRepository.formatBytes(apk.length()),
                detail = "",
                badgeText = "Файл",
                badgeStyle = BadgeStyle.STANDARD,
                primaryLabel = "Установить",
                primaryStyle = PillStyle.PRIMARY,
                onPrimary = { anchor -> inspectAndConfirmLocalApk(apk, anchor) },
                secondaryLabel = null,
                onSecondary = {}
            )
            rowHolder.priBtn?.let { registerFocusKey(it, "apk_file:${apk.absolutePath}") }
            col.addView(rowHolder.root)

            if (!inspectExecutor.isShutdown) {
                inspectExecutor.execute {
                    val info = MarketRepository.inspectLocalApk(applicationContext, apk)
                    if (info != null) {
                        mainHandler.post {
                            if (isFinishing || isDestroyed || !rowHolder.root.isAttachedToWindow) return@post
                            info.icon?.let { rowHolder.ivIcon.setImageDrawable(it) }
                            rowHolder.tvTitle.text = info.label
                            rowHolder.tvSub.text = "${info.packageName} · v${info.versionName} (${info.versionCode}) · ${MarketRepository.formatBytes(info.sizeBytes)}"
                        }
                    }
                }
            }
        }

        scroll.addView(col)
        return scroll
    }

    // -----------------------------------------------------------------------------------------
    // Settings
    // -----------------------------------------------------------------------------------------
    private fun buildSettingsTab(): View {
        val scroll = ScrollView(this).apply {
            isFillViewport = true
            isVerticalScrollBarEnabled = false
            clipChildren = true
            clipToPadding = true
        }
        val columns = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(44), dp(8), dp(44), dp(28))
            layoutParams = ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        }

        // LEFT CARD: Catalog source & install mode
        val leftCard = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(22), dp(20), dp(22), dp(20))
            setBackgroundResource(R.drawable.bg_market_surface)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.1f).apply {
                marginEnd = dp(16)
            }
        }
        leftCard.addView(TextView(this).apply {
            text = "Каталог приложений"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 17f
            typeface = Typeface.DEFAULT_BOLD
        })
        leftCard.addView(TextView(this).apply {
            text = "Адрес файла каталога. Оставьте пустым для встроенного списка."
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 12.5f
            setPadding(0, dp(4), 0, dp(12))
        })

        val editUrl = EditText(this).apply {
            setText(MarketPrefs.getCatalogUrl(this@MarketActivity))
            hint = MarketPrefs.DEFAULT_CATALOG_URL
            setHintTextColor(UiTokens.TEXT_MUTED)
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 13f
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
            imeOptions = EditorInfo.IME_ACTION_DONE
            isSingleLine = true
            setPadding(dp(14), dp(11), dp(14), dp(11))
            UiTokens.surface(this)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(14)
            }
        }
        registerFocusKey(editUrl, "set_url")
        leftCard.addView(editUrl)

        var autoCheck = MarketPrefs.getAutoCheckUpdates(this)
        var preferRoot = MarketPrefs.isPreferDaemonRoot(this)

        lateinit var pillAuto: TextView
        pillAuto = makeSettingToggleRow("Проверять обновления при запуске", autoCheck) {
            autoCheck = !autoCheck
            MarketPrefs.setAutoCheckUpdates(this, autoCheck)
            updateSettingToggleText(pillAuto, "Проверять обновления при запуске", autoCheck)
        }
        registerFocusKey(pillAuto, "set_auto")
        leftCard.addView(pillAuto)

        lateinit var pillRoot: TextView
        pillRoot = makeSettingToggleRow("Тихая установка без подтверждений", preferRoot) {
            preferRoot = !preferRoot
            MarketPrefs.setPreferDaemonRoot(this, preferRoot)
            updateSettingToggleText(pillRoot, "Тихая установка без подтверждений", preferRoot)
            updateHeaderBadges()
        }
        registerFocusKey(pillRoot, "set_root")
        leftCard.addView(pillRoot)

        leftCard.addView(TextView(this).apply {
            if (daemonRootAlive) {
                SpriteIcons.setBadge(this, R.drawable.ic_sp_dot_ok, "Служба станции доступна — ставится в фоне.", 9, 6)
            } else {
                SpriteIcons.setBadge(this, R.drawable.ic_sp_dot_idle, "Служба недоступна — откроется обычное окно установки.", 9, 6)
            }
            setTextColor(if (daemonRootAlive) UiTokens.ACTIVE else UiTokens.TEXT_SECONDARY)
            textSize = 12f
            setPadding(dp(2), dp(2), 0, dp(14))
        })

        val actionRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
        }
        val btnSave = MarketUiKit.createPill(this, "Сохранить", PillStyle.PRIMARY) {
            val u = editUrl.text.toString().trim()
            if (u.isNotEmpty() && !u.startsWith("https://") && !u.startsWith("http://")) {
                Toast.makeText(this, "Адрес должен начинаться с http:// или https://", Toast.LENGTH_LONG).show()
                return@createPill
            }
            if (u != MarketPrefs.getCatalogUrl(this)) catalog = null
            MarketPrefs.setCatalogUrl(this, u)
            Toast.makeText(this, "Сохранено, обновляю каталог", Toast.LENGTH_SHORT).show()
            probeDaemonAndLoadCatalog(forceNetwork = true)
            switchTab(MarketTab.CATALOG)
        }.apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = dp(10)
            }
        }
        registerFocusKey(btnSave, "set_save")
        val btnReset = MarketUiKit.createPill(this, "По умолчанию", PillStyle.STANDARD) {
            editUrl.setText(MarketPrefs.DEFAULT_CATALOG_URL)
            catalog = null
            MarketPrefs.setCatalogUrl(this, MarketPrefs.DEFAULT_CATALOG_URL)
            Toast.makeText(this, "Восстановлен стандартный адрес каталога", Toast.LENGTH_SHORT).show()
            probeDaemonAndLoadCatalog(forceNetwork = true)
        }.apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        registerFocusKey(btnReset, "set_reset")
        actionRow.addView(btnSave)
        actionRow.addView(btnReset)
        leftCard.addView(actionRow)

        // RIGHT CARD: Station Info & Permissions
        val rightCard = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(22), dp(20), dp(22), dp(20))
            setBackgroundResource(R.drawable.bg_market_surface)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f)
        }
        rightCard.addView(TextView(this).apply {
            text = "О станции"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 17f
            typeface = Typeface.DEFAULT_BOLD
        })

        val availGb = try {
            val avail = StatFs(filesDir.absolutePath).availableBytes
            MarketRepository.formatBytes(avail)
        } catch (_: Throwable) {
            "—"
        }
        val canUnknown = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            try { packageManager.canRequestPackageInstalls() } catch (_: Throwable) { false }
        } else true
        val hasStorage = hasStorageReadPermission()

        val sysBox = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(14), dp(12), dp(14), dp(12))
            background = MarketUiKit.surface(this@MarketActivity, UiTokens.BACKGROUND)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                topMargin = dp(12)
                bottomMargin = dp(12)
            }
        }
        sysBox.addView(TextView(this).apply {
            text = "Модель: ${Build.MODEL}\nAndroid ${Build.VERSION.RELEASE}\nСвободно: $availGb"
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 13f
            setLineSpacing(dp(4).toFloat(), 1f)
        })
        rightCard.addView(sysBox)

        val unknownLabel = if (canUnknown) "Сторонние приложения: можно" else "Разрешить сторонние приложения"
        val btnUnknown = MarketUiKit.createPill(this, unknownLabel, PillStyle.STANDARD) {
            openUnknownSourcesSettings()
        }.apply {
            maxLines = 2
            if (canUnknown) SpriteIcons.setStart(this, R.drawable.ic_sp_check, 14, 6)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(8)
            }
        }
        registerFocusKey(btnUnknown, "set_unknown")
        rightCard.addView(btnUnknown)

        val storageLabel = if (hasStorage) "Доступ к загрузкам: есть" else "Открыть доступ к загрузкам"
        val btnStorage = MarketUiKit.createPill(this, storageLabel, PillStyle.STANDARD) {
            if (!hasStorageReadPermission()) {
                requestPermissions(arrayOf(Manifest.permission.READ_EXTERNAL_STORAGE), REQ_STORAGE_PERM)
            } else {
                switchTab(MarketTab.LOCAL_APK)
            }
        }.apply {
            maxLines = 2
            if (hasStorage) SpriteIcons.setStart(this, R.drawable.ic_sp_check, 14, 6)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(12)
            }
        }
        registerFocusKey(btnStorage, "set_storage")
        rightCard.addView(btnStorage)

        rightCard.addView(TextView(this).apply {
            text = "Маркет входит в лаунчер ${BuildConfig.VERSION_NAME}. Перед установкой проверяются целостность, совместимость и подпись файла."
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 12f
            setLineSpacing(dp(2).toFloat(), 1f)
        })

        columns.addView(leftCard)
        columns.addView(rightCard)
        scroll.addView(columns)
        return scroll
    }

    // -----------------------------------------------------------------------------------------
    // Dialogs
    // -----------------------------------------------------------------------------------------
    private fun showModal(content: View, anchorView: View?, widthDp: Int = 620) {
        lastModalAnchor = anchorView ?: currentFocus
        if (::mainContentCol.isInitialized) {
            mainContentCol.clearFocus()
            mainContentCol.descendantFocusability = ViewGroup.FOCUS_BLOCK_DESCENDANTS
        }
        modalScrim.descendantFocusability = ViewGroup.FOCUS_AFTER_DESCENDANTS
        modalScrim.removeAllViews()
        val safeMaxW = (resources.displayMetrics.widthPixels - dp(96)).coerceAtLeast(dp(320))
        val card = FrameLayout(this).apply {
            UiTokens.surface(this, panel = true)
            setPadding(dp(24), dp(22), dp(24), dp(22))
            isClickable = true
            isFocusable = false
            clipChildren = false
            clipToPadding = false
            layoutParams = FrameLayout.LayoutParams(
                dp(widthDp).coerceAtMost(safeMaxW),
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        }
        val innerScroll = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            clipChildren = true
            clipToPadding = true
            addView(content)
        }
        card.addView(innerScroll)
        modalScrim.addView(card)
        modalScrim.visibility = View.VISIBLE
        modalScrim.alpha = 0f
        modalScrim.animate().alpha(1f).setDuration(140L).start()
        modalScrim.post {
            if (modalScrim.visibility != View.VISIBLE) return@post
            val cur = currentFocus
            var inModal = false
            var p = cur
            while (p != null) {
                if (p === modalScrim) {
                    inModal = true
                    break
                }
                p = p.parent as? View
            }
            if (!inModal) {
                if (!modalScrim.requestFocus()) {
                    card.isFocusable = true
                    card.requestFocus()
                }
            }
        }
    }

    private fun closeModal() {
        modalScrim.visibility = View.GONE
        modalScrim.removeAllViews()
        if (::mainContentCol.isInitialized) {
            mainContentCol.descendantFocusability = ViewGroup.FOCUS_AFTER_DESCENDANTS
        }
        val anchor = lastModalAnchor
        lastModalAnchor = null
        if (pendingTabRefresh) {
            pendingTabRefresh = false
            renderActiveTab()
        }
        if (anchor != null && anchor.isAttachedToWindow && anchor.isFocusable && anchor.requestFocus()) {
            return
        }
        if (anchor != null && viewFocusKeys[anchor] == "catalog-selection" &&
            (tabStage.getChildAt(0) as? MarketCatalogStage)?.focusSelection() == true
        ) return
        if (activeHeader()?.requestFocus() == true) {
            return
        }
        if (::mainContentCol.isInitialized) {
            mainContentCol.requestFocus()
        }
    }

    private fun openAppDetailModal(app: MarketApp, anchor: View) {
        val installedVer = MarketRepository.getInstalledVersionCode(packageManager, app.packageName)
        val installedName = MarketRepository.getInstalledVersionName(packageManager, app.packageName)
        val isInstalled = installedVer >= 0L
        val state = catalogState(app, installedVer)
        val hasUpdate = state == "update"
        val isProtected = MarketRepository.PROTECTED_PACKAGES.contains(app.packageName)

        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        // Header
        val head = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val iv = ImageView(this).apply {
            scaleType = ImageView.ScaleType.FIT_CENTER
            clipToOutline = true
            layoutParams = LinearLayout.LayoutParams(dp(64), dp(64)).apply { marginEnd = dp(16) }
        }
        val mono = MarketImageLoader.createMonogramDrawable(app.name, app.accentColorOrDefault(), resources.displayMetrics.density)
        MarketImageLoader.loadIcon(this, iv, app.iconUrl, safePackageIcon(app.packageName) ?: mono)

        val titleCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = dp(8)
            }
        }
        titleCol.addView(TextView(this).apply {
            text = app.name
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 20f
            typeface = Typeface.DEFAULT_BOLD
        })
        titleCol.addView(TextView(this).apply {
            text = "${app.packageName} · ${app.category}"
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 12f
        })
        head.addView(iv)
        head.addView(titleCol)
        root.addView(head)

        root.addView(MarketUiKit.makeHorizontalDivider(this))

        // Specs box
        val verSummary = when {
            isProtected -> "Защищённое приложение"
            state == "blocked" -> "Требуется Android SDK ${app.minSdk} или выше"
            installedVer > app.versionCode -> "Установлена более новая версия v$installedName"
            hasUpdate -> "Установлено v$installedName → Доступно v${app.versionName}"
            isInstalled -> "Установлено v$installedName (код $installedVer)"
            else -> "Версия v${app.versionName} (код ${app.versionCode})"
        }
        val shortSha = app.sha256.take(12) + "…" + app.sha256.takeLast(8)
        root.addView(TextView(this).apply {
            text = SpriteIcons.makeInlineText(
                this@MarketActivity,
                listOf(
                    0 to "$verSummary  ·  Размер: ${MarketRepository.formatBytes(app.sizeBytes)}  ·  Android SDK ${app.minSdk}+\n",
                    R.drawable.ic_sp_shield to " SHA-256 из каталога  $shortSha"
                ),
                13
            )
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 12f
            setLineSpacing(dp(2).toFloat(), 1f)
            setPadding(dp(12), dp(10), dp(12), dp(10))
            background = MarketUiKit.surface(this@MarketActivity, UiTokens.BACKGROUND)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(10)
            }
        })

        if (app.description.isNotEmpty()) {
            root.addView(TextView(this).apply {
                text = app.description
                setTextColor(UiTokens.TEXT_SECONDARY)
                textSize = 13f
                setLineSpacing(dp(2).toFloat(), 1f)
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = dp(8)
                }
            })
        }
        if (app.changelog.isNotEmpty()) {
            root.addView(TextView(this).apply {
                text = "Что нового: ${app.changelog}"
                setTextColor(UiTokens.ACCENT)
                textSize = 12f
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = dp(14)
                }
            })
        }

        // Actions
        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END or Gravity.CENTER_VERTICAL
        }
        val modalActionButtons = ArrayList<TextView>()
        val btnClose = MarketUiKit.createPill(this, "Закрыть", PillStyle.STANDARD) { closeModal() }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(10)
            }
        }
        modalActionButtons.add(btnClose)
        btnRow.addView(btnClose)

        if (isInstalled && !isProtected) {
            lateinit var btnDelete: TextView
            btnDelete = MarketUiKit.createPill(this, "Удалить", PillStyle.DANGER) {
                if (!btnDelete.isEnabled) return@createPill
                btnDelete.text = "Удаление..."
                modalActionButtons.forEach {
                    it.isEnabled = false
                    it.alpha = 0.5f
                }
                MarketInstaller.uninstallPackage(this, app.packageName, MarketPrefs.isPreferDaemonRoot(this)) { ok, msg ->
                    if (isFinishing || isDestroyed) return@uninstallPackage
                    Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
                    if (ok) {
                        closeModal()
                        refreshInstalledListAsync()
                    } else {
                        btnDelete.text = "Удалить"
                        modalActionButtons.forEach {
                            it.isEnabled = true
                            it.alpha = 1f
                        }
                    }
                }
            }.apply {
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    marginEnd = dp(10)
                }
            }
            modalActionButtons.add(btnDelete)
            btnRow.addView(btnDelete)
        }

        if (isInstalled && app.packageName != packageName) {
            val li = packageManager.getLeanbackLaunchIntentForPackage(app.packageName)
                ?: packageManager.getLaunchIntentForPackage(app.packageName)
            if (li != null) {
                val btnOpen = MarketUiKit.createPill(this, "Открыть", PillStyle.SECONDARY) {
                    closeModal()
                    try {
                        startActivity(li.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
                    } catch (_: Throwable) {
                        Toast.makeText(this, "Не удалось открыть ${app.name}", Toast.LENGTH_SHORT).show()
                    }
                }.apply {
                    layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        marginEnd = dp(10)
                    }
                }
                modalActionButtons.add(btnOpen)
                btnRow.addView(btnOpen)
            }
        }

        if (state == "blocked" || installedVer > app.versionCode) {
            root.addView(btnRow)
            showModal(root, anchor, 640)
            btnClose.requestFocus()
            return
        }
        val primaryText = when {
            hasUpdate -> "Обновить"
            isInstalled -> "Переустановить"
            else -> "Установить"
        }
        val primaryBtn = MarketUiKit.createPill(this, primaryText, PillStyle.PRIMARY) {
            startCatalogInstall(app, anchor)
        }
        modalActionButtons.add(primaryBtn)
        btnRow.addView(primaryBtn)
        root.addView(btnRow)

        showModal(root, anchor, 640)
        primaryBtn.requestFocus()
    }

    private fun inspectAndConfirmLocalApk(apkFile: File, anchor: View) {
        if (inspectExecutor.isShutdown) return
        Toast.makeText(this, "Проверяю APK ${apkFile.name}...", Toast.LENGTH_SHORT).show()
        inspectExecutor.execute {
            val info = MarketRepository.inspectLocalApk(applicationContext, apkFile)
            val curCode = if (info != null) MarketRepository.getInstalledVersionCode(packageManager, info.packageName) else -1L
            val curName = if (info != null) MarketRepository.getInstalledVersionName(packageManager, info.packageName) else ""
            val installedSigs = if (info != null && curCode >= 0L) {
                MarketRepository.getInstalledSignatureDigests(packageManager, info.packageName)
            } else {
                emptySet()
            }
            val sigMismatch = info != null && curCode >= 0L && !MarketRepository.doSignaturesOverlap(installedSigs, info.signatures)
            mainHandler.post {
                if (isFinishing || isDestroyed) return@post
                if (info == null) {
                    Toast.makeText(this, "Некорректный или повреждённый APK-файл", Toast.LENGTH_LONG).show()
                    return@post
                }
                showLocalApkConfirmModal(apkFile, info, curCode, curName, sigMismatch, anchor)
            }
        }
    }

    private fun showLocalApkConfirmModal(
        apkFile: File,
        info: com.openstation.launcher.market.ApkInspection,
        curCode: Long,
        curName: String,
        sigMismatch: Boolean,
        anchor: View
    ) {

        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val head = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        head.addView(ImageView(this).apply {
            setImageDrawable(info.icon ?: MarketImageLoader.createMonogramDrawable(info.label, UiTokens.BORDER, resources.displayMetrics.density))
            layoutParams = LinearLayout.LayoutParams(dp(56), dp(56)).apply { marginEnd = dp(14) }
        })
        val titleCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = dp(8)
            }
        }
        titleCol.addView(TextView(this).apply {
            text = info.label
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 18.5f
            typeface = Typeface.DEFAULT_BOLD
        })
        titleCol.addView(TextView(this).apply {
            text = "${info.packageName} · v${info.versionName} (${info.versionCode})"
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 12f
        })
        head.addView(titleCol)
        root.addView(head)
        root.addView(MarketUiKit.makeHorizontalDivider(this))

        val statusTxt = when {
            curCode < 0L -> "Новое приложение · ${MarketRepository.formatBytes(info.sizeBytes)} · SDK ${info.minSdk}+"
            info.versionCode > curCode -> "Обновление v$curName → v${info.versionName} · ${MarketRepository.formatBytes(info.sizeBytes)}"
            info.versionCode == curCode -> "Переустановка текущей версии v$curName"
            else -> "Даунгрейд v$curName → v${info.versionName} (поддерживается root-режимом)"
        }
        root.addView(TextView(this).apply {
            text = "$statusTxt\nФайл: ${apkFile.name}\nПримечание: для локальных файлов SHA-256 не сверяется с каталогом."
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 12.5f
            setLineSpacing(dp(2).toFloat(), 1f)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(12)
            }
        })

        if (sigMismatch) {
            root.addView(buildSlimBanner("Подпись этого APK отличается от установленной версии! Установка без удаления старой невозможна."))
        }

        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END
        }
        val btnCancel = MarketUiKit.createPill(this, "Отмена", PillStyle.STANDARD) { closeModal() }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(10)
            }
        }
        val btnInstall = MarketUiKit.createPill(this, "Установить APK", PillStyle.PRIMARY) {
            startLocalApkInstall(apkFile, info.label, anchor)
        }
        btnRow.addView(btnCancel)
        btnRow.addView(btnInstall)
        root.addView(btnRow)

        showModal(root, anchor, 580)
        if (!sigMismatch) btnInstall.requestFocus() else btnCancel.requestFocus()
    }

    private fun confirmUninstallModal(entry: InstalledAppEntry, anchor: View) {
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(TextView(this).apply {
            text = "Удалить ${entry.label}?"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 18.5f
            typeface = Typeface.DEFAULT_BOLD
        })
        root.addView(TextView(this).apply {
            text = "Пакет: ${entry.packageName}\nВсе данные приложения на станции будут удалены."
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 12.5f
            setPadding(0, dp(8), 0, dp(16))
        })
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END
        }
        val btnCancel = MarketUiKit.createPill(this, "Отмена", PillStyle.STANDARD) { closeModal() }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(10)
            }
        }
        val btnDel = MarketUiKit.createPill(this, "Удалить", PillStyle.DANGER) {
            closeModal()
            MarketInstaller.uninstallPackage(this, entry.packageName, MarketPrefs.isPreferDaemonRoot(this)) { ok, msg ->
                if (isFinishing || isDestroyed) return@uninstallPackage
                Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
                if (ok) refreshInstalledListAsync()
            }
        }
        row.addView(btnCancel)
        row.addView(btnDel)
        root.addView(row)
        showModal(root, anchor, 500)
        btnCancel.requestFocus()
    }

    private fun startCatalogInstall(app: MarketApp, rowAnchor: View?) {
        if (activeTaskRunning) {
            Toast.makeText(this, "Дождитесь завершения текущей установки", Toast.LENGTH_SHORT).show()
            return
        }
        val cancelFlag = AtomicBoolean(false)
        activeTaskCancel = cancelFlag
        modalTaskCancel = cancelFlag
        activeTaskRunning = true
        activeTaskStage = "download"

        val (uiRoot, tvTitle, tvStage, pb, tvStats, btnAction) = buildProgressModalViews(app.name, cancelFlag)
        showModal(uiRoot, rowAnchor, 540)
        btnAction.requestFocus()

        MarketInstaller.installFromCatalog(
            context = this,
            app = app,
            preferDaemonRoot = MarketPrefs.isPreferDaemonRoot(this),
            cancelled = cancelFlag,
            listener = object : MarketInstaller.TaskListener {
                override fun onStage(event: InstallStageEvent) {
                    if (isFinishing || isDestroyed || activeTaskCancel !== cancelFlag) return
                    activeTaskStage = event.stage
                    if (modalTaskCancel !== cancelFlag || modalScrim.visibility != View.VISIBLE) return
                    when (event.stage) {
                        "download" -> {
                            tvStage.text = "Шаг 1/3 · Загрузка APK..."
                            pb.isIndeterminate = event.totalBytes <= 0L
                            if (!pb.isIndeterminate) pb.progress = event.progressPct
                            val speed = if (event.bytesPerSec > 0L) " · ${MarketRepository.formatBytes(event.bytesPerSec)}/с" else ""
                            tvStats.text = "${MarketRepository.formatBytes(event.downloadedBytes)} / ${MarketRepository.formatBytes(event.totalBytes)}$speed"
                        }
                        "verify" -> {
                            tvStage.text = "Шаг 2/3 · Проверка SHA-256 и подписи..."
                            pb.isIndeterminate = true
                            tvStats.text = "Проверка целостности файла..."
                        }
                        "install" -> {
                            tvStage.text = if (daemonRootAlive && MarketPrefs.isPreferDaemonRoot(this@MarketActivity)) {
                                "Шаг 3/3 · Установка на станцию (root)..."
                            } else {
                                "Шаг 3/3 · Запуск системного установщика..."
                            }
                            pb.isIndeterminate = true
                            tvStats.text = "Пожалуйста, подождите..."
                        }
                    }
                }

                override fun onSuccess(message: String) {
                    if (activeTaskCancel === cancelFlag) {
                        activeTaskRunning = false
                        activeTaskStage = ""
                        activeTaskCancel = null
                    }
                    if (isFinishing || isDestroyed) return
                    refreshInstalledListAsync()
                    if (modalTaskCancel !== cancelFlag || modalScrim.visibility != View.VISIBLE) {
                        Toast.makeText(this@MarketActivity, "${app.name}: $message", Toast.LENGTH_LONG).show()
                        return
                    }
                    modalTaskCancel = null
                    pb.isIndeterminate = false
                    pb.progress = 100
                    tvTitle.text = "${app.name} — Готово"
                    SpriteIcons.setBadge(tvStage, R.drawable.ic_sp_check, message, 15, 6)
                    tvStage.setTextColor(UiTokens.ACTIVE)
                    tvStats.text = "Версия v${app.versionName} установлена"
                    btnAction.text = "Закрыть"
                }

                override fun onError(message: String, needsUnknownSourcesPermission: Boolean) {
                    if (activeTaskCancel === cancelFlag) {
                        activeTaskRunning = false
                        activeTaskStage = ""
                        activeTaskCancel = null
                    }
                    if (isFinishing || isDestroyed) return
                    if (modalTaskCancel !== cancelFlag || modalScrim.visibility != View.VISIBLE) {
                        Toast.makeText(this@MarketActivity, "${app.name}: $message", Toast.LENGTH_LONG).show()
                        return
                    }
                    modalTaskCancel = null
                    pb.isIndeterminate = false
                    tvTitle.text = "${app.name} — Ошибка"
                    SpriteIcons.setBadge(tvStage, R.drawable.ic_sp_cross, message, 15, 6)
                    tvStage.setTextColor(Color.parseColor("#FF968A"))
                    tvStats.text = if (needsUnknownSourcesPermission) {
                        "Разрешите установку из неизвестных источников или включите openstationd."
                    } else {
                        "Установка не выполнена."
                    }
                    btnAction.text = if (needsUnknownSourcesPermission) "Открыть настройки" else "Закрыть"
                    if (needsUnknownSourcesPermission) {
                        btnAction.setOnClickListener {
                            closeModal()
                            openUnknownSourcesSettings()
                        }
                    } else if (MarketInstaller.isSignatureConflict(message) &&
                        MarketRepository.getInstalledVersionCode(packageManager, app.packageName) >= 0L
                    ) {
                        // Catalog moved to the developer's official build (e.g. from a re-signed YaOS copy):
                        // Android only accepts it after removing the old copy.
                        tvStats.text = "Новая версия подписана другим ключом разработчика. Обновиться можно только " +
                            "переустановкой — настройки и данные приложения будут удалены. Нажмите «Назад», чтобы отменить."
                        btnAction.text = "Переустановить"
                        btnAction.setOnClickListener { reinstallCatalogApp(app, rowAnchor) }
                    }
                }
            }
        )
    }

    private fun reinstallCatalogApp(app: MarketApp, rowAnchor: View?) {
        closeModal()
        Toast.makeText(this, "Удаляю старую версию ${app.name}...", Toast.LENGTH_SHORT).show()
        MarketInstaller.uninstallPackageDetailed(this, app.packageName, MarketPrefs.isPreferDaemonRoot(this)) { ok, msg, pendingUserDialog ->
            if (isFinishing || isDestroyed) return@uninstallPackageDetailed
            if (!ok) {
                Toast.makeText(this, "Не удалось удалить ${app.name}: $msg", Toast.LENGTH_LONG).show()
                refreshInstalledListAsync()
            } else if (pendingUserDialog) {
                pendingReinstallApp = app
                pendingReinstallAnchor = rowAnchor
                Toast.makeText(
                    this,
                    "Подтвердите удаление старой версии ${app.name}, после этого начнётся установка",
                    Toast.LENGTH_LONG
                ).show()
            } else {
                startCatalogInstall(app, rowAnchor)
            }
        }
    }

    private fun startBatchUpdate(apps: List<MarketApp>, anchor: View?) {
        if (apps.isEmpty()) return
        if (activeTaskRunning) {
            Toast.makeText(this, "Дождитесь завершения текущей установки", Toast.LENGTH_SHORT).show()
            return
        }
        val cancelFlag = AtomicBoolean(false)
        activeTaskCancel = cancelFlag
        modalTaskCancel = cancelFlag
        activeTaskRunning = true
        activeTaskStage = "download"
        val v = buildProgressModalViews("Обновление приложений", cancelFlag)
        showModal(v.root, anchor, 540)
        v.btnAction.requestFocus()

        val updated = mutableListOf<String>()
        val needReinstall = mutableListOf<String>()
        val failed = mutableListOf<String>()
        var permissionBlocked = false

        fun finish() {
            if (activeTaskCancel === cancelFlag) {
                activeTaskRunning = false
                activeTaskStage = ""
                activeTaskCancel = null
            }
            if (isFinishing || isDestroyed) return
            refreshInstalledListAsync()
            if (modalTaskCancel !== cancelFlag || modalScrim.visibility != View.VISIBLE) {
                Toast.makeText(this@MarketActivity, "Обновлено: ${updated.size} из ${apps.size}", Toast.LENGTH_LONG).show()
                return
            }
            modalTaskCancel = null
            v.pb.isIndeterminate = false
            v.pb.progress = 100
            v.tvTitle.text = when {
                permissionBlocked -> "Требуется разрешение"
                cancelFlag.get() -> "Обновление остановлено"
                else -> "Обновление завершено"
            }
            val ok = failed.isEmpty() && needReinstall.isEmpty() && !permissionBlocked
            v.tvStage.setTextColor(if (ok) UiTokens.ACTIVE else UiTokens.ACCENT)
            v.tvStage.text = "Обновлено: ${updated.size} из ${apps.size}"
            val lines = mutableListOf<String>()
            if (permissionBlocked) {
                lines += "Разрешите установку из неизвестных источников или включите openstationd, затем повторите обновление."
            }
            if (needReinstall.isNotEmpty()) {
                lines += "Нужна переустановка (другая подпись): ${needReinstall.joinToString()} — " +
                    "обновите их по одному на вкладке «Обновления»."
            }
            if (failed.isNotEmpty()) lines += "Ошибки: ${failed.joinToString("; ")}"
            v.tvStats.text = lines.joinToString("\n")
            if (permissionBlocked) {
                v.btnAction.text = "Открыть настройки"
                v.btnAction.setOnClickListener {
                    closeModal()
                    openUnknownSourcesSettings()
                }
            } else {
                v.btnAction.text = "Закрыть"
            }
        }

        fun next(i: Int) {
            if (isFinishing || isDestroyed || activeTaskCancel !== cancelFlag) {
                if (activeTaskCancel === cancelFlag) {
                    activeTaskRunning = false
                    activeTaskStage = ""
                    activeTaskCancel = null
                }
                return
            }
            if (i >= apps.size || cancelFlag.get()) {
                finish()
                return
            }
            val app = apps[i]
            activeTaskStage = "download"
            if (modalTaskCancel === cancelFlag && modalScrim.visibility == View.VISIBLE) {
                v.tvTitle.text = "Обновление ${i + 1} из ${apps.size}: ${app.name}"
                v.pb.isIndeterminate = true
                v.tvStats.text = "v${MarketRepository.getInstalledVersionName(packageManager, app.packageName)} → v${app.versionName}"
            }
            MarketInstaller.installFromCatalog(
                context = this,
                app = app,
                preferDaemonRoot = MarketPrefs.isPreferDaemonRoot(this),
                cancelled = cancelFlag,
                listener = object : MarketInstaller.TaskListener {
                    override fun onStage(event: InstallStageEvent) {
                        if (isFinishing || isDestroyed || activeTaskCancel !== cancelFlag) return
                        activeTaskStage = event.stage
                        if (modalTaskCancel !== cancelFlag || modalScrim.visibility != View.VISIBLE) return
                        when (event.stage) {
                            "download" -> {
                                v.tvStage.text = "Загрузка APK..."
                                v.pb.isIndeterminate = event.totalBytes <= 0L
                                if (!v.pb.isIndeterminate) v.pb.progress = event.progressPct
                            }
                            "verify" -> {
                                v.tvStage.text = "Проверка SHA-256..."
                                v.pb.isIndeterminate = true
                            }
                            "install" -> {
                                v.tvStage.text = "Установка и выдача разрешений..."
                                v.pb.isIndeterminate = true
                            }
                        }
                    }

                    override fun onSuccess(message: String) {
                        if (activeTaskCancel !== cancelFlag) return
                        updated += app.name
                        next(i + 1)
                    }

                    override fun onError(message: String, needsUnknownSourcesPermission: Boolean) {
                        if (activeTaskCancel !== cancelFlag) return
                        if (needsUnknownSourcesPermission) {
                            permissionBlocked = true
                            failed += "${app.name}: $message"
                            finish()
                            return
                        }
                        if (MarketInstaller.isSignatureConflict(message)) {
                            needReinstall += app.name
                        } else {
                            failed += "${app.name}: $message"
                        }
                        next(i + 1)
                    }
                }
            )
        }

        next(0)
    }

    private fun startLocalApkInstall(apkFile: File, label: String, anchor: View?) {
        if (activeTaskRunning) {
            Toast.makeText(this, "Дождитесь завершения текущей установки", Toast.LENGTH_SHORT).show()
            return
        }
        val cancelFlag = AtomicBoolean(false)
        activeTaskCancel = cancelFlag
        modalTaskCancel = cancelFlag
        activeTaskRunning = true
        activeTaskStage = "install"

        val (uiRoot, tvTitle, tvStage, pb, tvStats, btnAction) = buildProgressModalViews(label, cancelFlag)
        btnAction.text = "Закрыть"
        btnAction.setOnClickListener { cancelOrCloseActiveTask() }
        showModal(uiRoot, anchor, 540)
        btnAction.requestFocus()

        MarketInstaller.installLocalApk(
            context = this,
            apkFile = apkFile,
            preferDaemonRoot = MarketPrefs.isPreferDaemonRoot(this),
            cancelled = cancelFlag,
            listener = object : MarketInstaller.TaskListener {
                override fun onStage(event: InstallStageEvent) {
                    if (isFinishing || isDestroyed || activeTaskCancel !== cancelFlag) return
                    activeTaskStage = event.stage
                    if (modalTaskCancel !== cancelFlag || modalScrim.visibility != View.VISIBLE) return
                    tvStage.text = if (daemonRootAlive && MarketPrefs.isPreferDaemonRoot(this@MarketActivity)) {
                        "Установка APK на станцию (root)..."
                    } else {
                        "Подготовка системного установщика..."
                    }
                    pb.isIndeterminate = true
                    tvStats.text = apkFile.name
                }

                override fun onSuccess(message: String) {
                    if (activeTaskCancel === cancelFlag) {
                        activeTaskRunning = false
                        activeTaskStage = ""
                        activeTaskCancel = null
                    }
                    if (isFinishing || isDestroyed) return
                    refreshInstalledListAsync()
                    if (modalTaskCancel !== cancelFlag || modalScrim.visibility != View.VISIBLE) {
                        Toast.makeText(this@MarketActivity, "$label: $message", Toast.LENGTH_LONG).show()
                        return
                    }
                    modalTaskCancel = null
                    pb.isIndeterminate = false
                    pb.progress = 100
                    tvTitle.text = "$label — Готово"
                    SpriteIcons.setBadge(tvStage, R.drawable.ic_sp_check, message, 15, 6)
                    tvStage.setTextColor(UiTokens.ACTIVE)
                    btnAction.text = "Закрыть"
                }

                override fun onError(message: String, needsUnknownSourcesPermission: Boolean) {
                    if (activeTaskCancel === cancelFlag) {
                        activeTaskRunning = false
                        activeTaskStage = ""
                        activeTaskCancel = null
                    }
                    if (isFinishing || isDestroyed) return
                    if (modalTaskCancel !== cancelFlag || modalScrim.visibility != View.VISIBLE) {
                        Toast.makeText(this@MarketActivity, "$label: $message", Toast.LENGTH_LONG).show()
                        return
                    }
                    modalTaskCancel = null
                    pb.isIndeterminate = false
                    tvTitle.text = "$label — Ошибка"
                    SpriteIcons.setBadge(tvStage, R.drawable.ic_sp_cross, message, 15, 6)
                    tvStage.setTextColor(Color.parseColor("#FF968A"))
                    btnAction.text = if (needsUnknownSourcesPermission) "Открыть настройки" else "Закрыть"
                    if (needsUnknownSourcesPermission) {
                        btnAction.setOnClickListener {
                            closeModal()
                            openUnknownSourcesSettings()
                        }
                    }
                }
            }
        )
    }

    private data class ProgressModalViews(
        val root: LinearLayout,
        val tvTitle: TextView,
        val tvStage: TextView,
        val pb: ProgressBar,
        val tvStats: TextView,
        val btnAction: TextView
    )

    private fun buildProgressModalViews(appName: String, cancelFlag: AtomicBoolean): ProgressModalViews {
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val tvTitle = TextView(this).apply {
            text = appName
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 18.5f
            typeface = Typeface.DEFAULT_BOLD
        }
        val tvStage = TextView(this).apply {
            text = "Подготовка..."
            setTextColor(UiTokens.ACCENT)
            textSize = 13f
            setPadding(0, dp(6), 0, dp(12))
        }
        val pb = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 100
            progress = 0
            progressDrawable = getDrawable(R.drawable.bg_market_progress)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(8)).apply {
                bottomMargin = dp(10)
            }
        }
        val tvStats = TextView(this).apply {
            text = ""
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11.5f
            setPadding(0, 0, 0, dp(4))
        }
        val maxStatsH = dp(160)
        val statsScroll = object : ScrollView(this) {
            override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
                val cappedH = MeasureSpec.makeMeasureSpec(maxStatsH, MeasureSpec.AT_MOST)
                super.onMeasure(widthMeasureSpec, cappedH)
            }
        }.apply {
            isVerticalScrollBarEnabled = true
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(12)
            }
            addView(tvStats, ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        }
        val btnAction = MarketUiKit.createPill(this, "Отменить", PillStyle.STANDARD) {
            if (activeTaskRunning && modalTaskCancel === cancelFlag) {
                if (activeTaskStage != "install") tvStage.text = "Отмена..."
                cancelOrCloseActiveTask()
            } else {
                closeModal()
            }
        }
        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END
            addView(btnAction)
        }
        root.addView(tvTitle)
        root.addView(tvStage)
        root.addView(pb)
        root.addView(statsScroll)
        root.addView(btnRow)
        return ProgressModalViews(root, tvTitle, tvStage, pb, tvStats, btnAction)
    }

    // -----------------------------------------------------------------------------------------
    // List rows
    // -----------------------------------------------------------------------------------------
    private data class GlassRowRefs(
        val root: LinearLayout,
        val ivIcon: ImageView,
        val tvTitle: TextView,
        val tvSub: TextView,
        val priBtn: TextView?,
        val secBtn: TextView?
    )

    private fun makeGlassListRow(
        icon: Drawable,
        title: String,
        subtitle: String,
        detail: String,
        badgeText: String,
        badgeStyle: BadgeStyle,
        primaryLabel: String?,
        primaryStyle: PillStyle = PillStyle.PRIMARY,
        onPrimary: (View) -> Unit,
        secondaryLabel: String?,
        secondaryStyle: PillStyle = PillStyle.STANDARD,
        onSecondary: (View) -> Unit
    ): LinearLayout {
        return makeGlassListRowWithRefs(
            icon, title, subtitle, detail, badgeText, badgeStyle,
            primaryLabel, primaryStyle, onPrimary, secondaryLabel, secondaryStyle, onSecondary
        ).root
    }

    private fun makeGlassListRowWithRefs(
        icon: Drawable,
        title: String,
        subtitle: String,
        detail: String,
        badgeText: String,
        badgeStyle: BadgeStyle,
        primaryLabel: String?,
        primaryStyle: PillStyle = PillStyle.PRIMARY,
        onPrimary: (View) -> Unit,
        secondaryLabel: String?,
        secondaryStyle: PillStyle = PillStyle.STANDARD,
        onSecondary: (View) -> Unit
    ): GlassRowRefs {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(16), dp(12), dp(16), dp(12))
            setBackgroundResource(R.drawable.bg_market_surface)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(8)
            }
        }

        val iv = ImageView(this).apply {
            setImageDrawable(icon)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(dp(44), dp(44)).apply { marginEnd = dp(14) }
        }
        val textCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(12) }
        }
        val tvTitle = TextView(this).apply {
            text = title
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 14.5f
            typeface = Typeface.DEFAULT_BOLD
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        val tvSub = TextView(this).apply {
            text = subtitle
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11.5f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(2), 0, 0)
        }
        textCol.addView(tvTitle)
        textCol.addView(tvSub)
        if (detail.isNotEmpty()) {
            textCol.addView(TextView(this).apply {
                text = detail
                setTextColor(UiTokens.TEXT_SECONDARY)
                textSize = 11.5f
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
                setPadding(0, dp(3), 0, 0)
            })
        }

        val badge = MarketUiKit.createBadgeChip(this, badgeText, badgeStyle).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(12)
            }
        }

        row.addView(iv)
        row.addView(textCol)
        row.addView(badge)

        var secBtnRef: TextView? = null
        if (secondaryLabel != null) {
            val secBtn = MarketUiKit.createPill(this, secondaryLabel, secondaryStyle) { }
            secBtn.setOnClickListener { onSecondary(secBtn) }
            secBtn.layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                if (primaryLabel != null) marginEnd = dp(8)
            }
            secBtnRef = secBtn
            row.addView(secBtn)
        }
        var priBtnRef: TextView? = null
        if (primaryLabel != null) {
            val priBtn = MarketUiKit.createPill(this, primaryLabel, primaryStyle) { }
            priBtn.setOnClickListener { onPrimary(priBtn) }
            priBtnRef = priBtn
            row.addView(priBtn)
        }

        return GlassRowRefs(row, iv, tvTitle, tvSub, priBtnRef, secBtnRef)
    }

    private fun buildCenteredGlassCard(title: String, body: String, ctaLabel: String?, onCta: (() -> Unit)?): View {
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(28), dp(28), dp(28), dp(28))
            setBackgroundResource(R.drawable.bg_market_surface)
            layoutParams = FrameLayout.LayoutParams(dp(520), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL).apply {
                topMargin = dp(40)
            }
        }
        card.addView(TextView(this).apply {
            text = title
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 18f
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
        })
        card.addView(TextView(this).apply {
            text = body
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 13f
            gravity = Gravity.CENTER
            setPadding(0, dp(8), 0, dp(16))
        })
        if (ctaLabel != null && onCta != null) {
            card.addView(MarketUiKit.createPill(this, ctaLabel, PillStyle.PRIMARY) { onCta() })
        }
        val wrapper = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            addView(card)
        }
        return wrapper
    }

    private fun buildSlimBanner(msg: String): View {
        return TextView(this).apply {
            SpriteIcons.setBadge(this, R.drawable.ic_sp_warn, msg, 15, 6)
            setTextColor(UiTokens.ACCENT)
            textSize = 11.5f
            setPadding(dp(14), dp(8), dp(14), dp(8))
            background = MarketUiKit.surface(this@MarketActivity, UiTokens.SELECTED)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(10)
            }
        }
    }

    private fun makeFilterTogglePill(label: String, selected: Boolean, onClick: () -> Unit): TextView {
        return TextView(this).apply {
            contentDescription = label
            text = label
            textSize = 12f
            isSelected = selected
            setTextColor(if (selected) UiTokens.ACCENT else UiTokens.TEXT_SECONDARY)
            typeface = if (selected) Typeface.DEFAULT_BOLD else Typeface.create("sans-serif-medium", Typeface.NORMAL)
            setPadding(dp(14), dp(6), dp(14), dp(6))
            setBackgroundResource(R.drawable.bg_choice_tv)
            isFocusable = true
            isClickable = true
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(8)
            }
            SpatialUiKit.disableSystemHighlight(this)
            setOnClickListener { onClick() }
        }
    }

    private fun makeSettingToggleRow(label: String, enabled: Boolean, onClick: () -> Unit): TextView {
        return TextView(this).apply {
            textSize = 12.5f
            isFocusable = true
            isClickable = true
            setPadding(dp(14), dp(10), dp(14), dp(10))
            UiTokens.surface(this)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(8)
            }
            updateSettingToggleText(this, label, enabled)
            setOnClickListener { onClick() }
        }
    }

    private fun updateSettingToggleText(tv: TextView, label: String, enabled: Boolean) {
        SpriteIcons.setBadge(tv, if (enabled) R.drawable.ic_sp_check else R.drawable.ic_sp_dot_idle, if (enabled) "$label: ВКЛ" else "$label: ВЫКЛ", 14, 6)
        tv.setTextColor(if (enabled) UiTokens.ACTIVE else UiTokens.TEXT_SECONDARY)
    }

    // -----------------------------------------------------------------------------------------
    // System / Permission / Package Helpers
    // -----------------------------------------------------------------------------------------
    private fun safePackageIcon(pkg: String): Drawable? {
        return try {
            packageManager.getApplicationIcon(pkg)
        } catch (_: Throwable) {
            null
        }
    }

    private fun hasStorageReadPermission(): Boolean {
        return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED
    }

    private fun resolveDefaultApkDir(): File {
        val dl = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS)
        if (dl.isDirectory) return dl
        val sd = Environment.getExternalStorageDirectory()
        if (sd.isDirectory) return sd
        return File("/sdcard")
    }

    private fun canNavigateUpDir(): Boolean {
        val sd = Environment.getExternalStorageDirectory()
        return try {
            val cur = currentBrowseDir.canonicalPath
            val root = sd.canonicalPath
            cur != root && cur.startsWith(root) && currentBrowseDir.parentFile != null
        } catch (_: Throwable) {
            currentBrowseDir.parentFile != null
        }
    }

    private fun openUnknownSourcesSettings() {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                startActivity(Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:$packageName")).apply {
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                })
                return
            }
        } catch (_: Throwable) {
        }
        openAppPermissionSettings()
    }

    private fun openAppPermissionSettings() {
        try {
            startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:$packageName")).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            })
        } catch (_: Throwable) {
            Toast.makeText(this, "Не удалось открыть настройки Android", Toast.LENGTH_SHORT).show()
        }
    }
}
