package com.openstation.launcher

import android.Manifest
import android.os.Build
import android.animation.Animator
import android.animation.AnimatorListenerAdapter
import android.animation.ValueAnimator
import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ApplicationInfo
import android.content.pm.PackageManager
import com.openstation.launcher.market.MarketInstaller
import com.openstation.launcher.market.MarketPrefs
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Outline
import android.graphics.Paint
import android.graphics.PorterDuff
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.Settings
import android.text.TextUtils
import android.util.TypedValue
import android.view.FocusFinder
import android.view.GestureDetector
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.ViewOutlineProvider
import android.view.animation.PathInterpolator
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.GridLayout
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONArray
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.TimeZone
import java.util.concurrent.Executors
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import kotlin.concurrent.thread
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.roundToInt

class MainActivity : Activity() {

    companion object {
        // Local steps cannot collide with the positive identifiers sent by openstationd.
        private val localStepId = AtomicLong(0)
        private const val PKG_OPENSTATION_APPS = StationAppsPolicy.PKG_OPENSTATION_APPS
        private const val PKG_YANDEX_MUSIC = StationAppsPolicy.PKG_YANDEX_MUSIC
        private const val PKG_RADIO = StationAppsPolicy.PKG_RADIO
        private const val APP_GRID_COLUMNS = 6
        private const val STATION_GRID_COLUMNS = 4
        private const val STATION_APPS_WEIGHT = 0.64f
        private const val SETTINGS_TILE_HEIGHT = 54

        @Volatile
        private var activeInstance: java.lang.ref.WeakReference<MainActivity>? = null

        fun showWeatherOverlay(temp: Int, condition: String, conditionText: String, city: String) {
            val act = activeInstance?.get() ?: return
            act.runOnUiThread {
                act.weatherOverlay.showWeather(temp, condition, conditionText, city)
            }
        }

        fun refreshRenderFromService() {
            activeInstance?.get()?.let { a -> a.runOnUiThread { a.pollDaemonStatus() } }
        }

        fun refreshPanelFromService(theme: String) {
            val act = activeInstance?.get() ?: return
            act.runOnUiThread {
                if (act.isDestroyed || act.isFinishing) return@runOnUiThread
                if (act.homeCustomOpen) act.closeHomeCustomizationMenu(immediate = true)
                if (act.reorderingPkg != null) act.exitReorderMode(showToast = false)
                if (theme != LiquidGlassKit.currentThemeId) act.applyWallpaperTheme(theme, persist = false)
                act.applyWidgetsVisibility()
                act.syncHomeWidgetsUi()
                act.handler.removeCallbacks(act.widgetEqTickRunnable)
                act.handler.post(act.widgetEqTickRunnable)
                act.loadAndRenderApps()
            }
        }

        fun refreshAppsFromService() {
            val act = activeInstance?.get() ?: return
            act.runOnUiThread {
                act.loadAndRenderApps()
            }
        }

        fun triggerStartupShow() {
            val act = activeInstance?.get() ?: return
            act.runOnUiThread {
                act.runStartupShow()
            }
        }

        fun refreshWallpaperFromService() {
            val act = activeInstance?.get() ?: return
            act.runOnUiThread {
                if (act.isDestroyed || act.isFinishing) return@runOnUiThread
                act.refreshWallpaperViews()
            }
        }

        internal fun refreshCompanionMode() {
            activeInstance?.get()?.let { activity ->
                if (!activity.isDestroyed && !activity.isFinishing) {
                    activity.syncCompanion()
                    if (activity::screensaverOverlay.isInitialized) activity.screensaverOverlay.refreshSleeper()
                }
            }
        }

        fun applyNewYearFromService(enabled: Boolean, snowCount: Int, garland: Boolean) {
            val act = activeInstance?.get() ?: return
            act.runOnUiThread {
                if (act.isDestroyed || act.isFinishing || !act::newYearOverlay.isInitialized) return@runOnUiThread
                act.newYearOverlay.configure(enabled, snowCount, garland)
            }
        }

        fun notifyVolumeFromService(percent: Int) {
            val act = activeInstance?.get() ?: return
            val clamped = percent.coerceIn(0, 100)
            act.runOnUiThread {
                if (act.isDestroyed || act.isFinishing) return@runOnUiThread
                if (act.volumePct == clamped && act.daemonOnline) return@runOnUiThread
                act.volumePct = clamped
                if (!act.daemonOnline || act.daemonAvailability.showWarning || act.settingsReadFailed ||
                    !act::tvStatusLine.isInitialized) return@runOnUiThread
                val statusStr = if (act.micMuted) {
                    "Громкость $clamped% · Мик выкл"
                } else {
                    "Громкость $clamped%"
                }
                val statusKey = "1:$statusStr"
                if (statusKey != act.lastStatusLineText) {
                    act.lastStatusLineText = statusKey
                    SpriteIcons.setBadge(act.tvStatusLine, R.drawable.ic_sp_dot_ok, statusStr, 10, 5)
                }
            }
        }
    }

    private data class AppEntry(
        val pkg: String,
        val label: String,
        val icon: Drawable,
        val intent: Intent,
        val leanback: Boolean,
        val isVirtual: Boolean = false,
        val subtitle: String? = null
    )

    private lateinit var musicAmbientLayer: FrameLayout
    private lateinit var stationBackdrop: View

    private data class HwTileViews(
        val root: LinearLayout,
        val icon: ImageView,
        val label: TextView
    )

    private data class IconBtnViews(
        val root: FrameLayout,
        val icon: ImageView
    )

    private data class SysItem(
        val iconRes: Int,
        val isSprite: Boolean,
        val label: String,
        val onClick: () -> Unit
    )

    private val handler = Handler(Looper.getMainLooper())
    private var tvStart = 0L
    private var hdmiKnown = false
    private var reconnectTv = false

    private fun maybeOpenMusicTv(s: YmPlayerSnapshot) {
        if (!launcherResumed || !hdmiKnown || !physicalDisplay || !s.playing || s.buffering) return
        val player = StationAudioService.instance?.musicPlayer ?: return
        val serial = player.tvStarts.get()
        if (!reconnectTv && serial == tvStart) return
        val local = player.getSnapshot()
        if (!local.playing || local.buffering || local.currentTrack == null ||
            local.currentTrack.stableId != s.currentTrack?.stableId) return
        val open = TvNavigation.mayOpen(
            enabled = getSharedPreferences("music_tv", MODE_PRIVATE).getBoolean("auto", true),
            home = hasWindowFocus() && currentPage == 0,
            overlay = homeCustomOpen || appsDrawerOpen || appContextOpen || appInfoOpen ||
                weatherOverlay.visibility == View.VISIBLE,
            displayOn = window.decorView.display?.state == android.view.Display.STATE_ON,
            hdmi = physicalDisplay, newSession = serial != tvStart, reconnect = reconnectTv
        )
        val slide = !reconnectTv && !screensaverOverlay.isOpen
        reconnectTv = false
        tvStart = serial
        if (!open || getSharedPreferences("music_tv", MODE_PRIVATE).getBoolean("classic",false)) return
        if (StationAudioService.instance?.launchedByVoice("yandex") == true) return
        if (screensaverOverlay.isOpen) {
            screensaverOverlay.close()
            syncCompanion()
        }
        openMusicPlayer(provider = "yandex", slide = slide)
    }

    init { System.loadLibrary("openstation_setup") }
    private var physicalDisplay = true
    private external fun updateLease(requested: Long, ttl: Long, now: Long): Boolean
    private external fun shouldDraw(physical: Boolean, now: Long): Boolean
    private external fun nextCheck(now: Long): Long
    private external fun homeWindow(decor: View, focused: Boolean)

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        homeWindow(window.decorView, hasFocus)
    }

    private val expireRender = Runnable { syncRendering() }

    private fun onRenderLease(requested: Long, ttl: Long) {
        val now = SystemClock.elapsedRealtime()
        if (updateLease(requested, ttl, now)) syncRendering() else scheduleRenderExpiry()
    }

    private fun scheduleRenderExpiry() {
        handler.removeCallbacks(expireRender)
        val delay = nextCheck(SystemClock.elapsedRealtime())
        if (delay > 0) handler.postDelayed(expireRender, delay)
    }

    private var hdmiRenderAllowed = true
    private val hdmiRenderMonitor by lazy {
        HdmiRenderMonitor(this, handler, ::applyHdmiRendering)
    }

    // Keep the existing D-pad hierarchy available to an active Android reader
    // even when there is no TV. Animation/power policy still follows HDMI alone.
    private val menuAccessibility by lazy {
        getSystemService(android.view.accessibility.AccessibilityManager::class.java)
    }
    private val menuAccessListener =
        android.view.accessibility.AccessibilityManager.AccessibilityStateChangeListener {
            if (launcherResumed) syncMenuVisibility()
        }

    internal fun syncMenuVisibility() {
        if (::narratorTile.isInitialized) {
            narratorTile.label.text = if (MenuNarrator.enabled) "Включена" else "Выключена"
            narratorTile.root.contentDescription = "Озвучка меню. ${narratorTile.label.text}"
        }
        val showMenu = hdmiRenderAllowed || menuAccessibility?.isEnabled == true || MenuNarrator.enabled
        rootFrame.visibility = if (showMenu) View.VISIBLE else View.INVISIBLE
        if (!showMenu) return
        rootFrame.post {
            if (!launcherResumed || !rootFrame.isShown || rootFrame.hasFocus()) return@post
            if (screensaverOverlay.isOpen || weatherOverlay.visibility == View.VISIBLE) return@post
            focusPageControlDirect(currentPage)
        }
    }

    private fun applyHdmiRendering(allowed: Boolean) {
        hdmiKnown = true
        reconnectTv = allowed && !physicalDisplay
        physicalDisplay = allowed
        syncRendering()
    }

    private fun syncRendering() {
        if (!hdmiKnown || !launcherResumed) return
        scheduleRenderExpiry()
        val allowed = shouldDraw(physicalDisplay, SystemClock.elapsedRealtime())
        hdmiRenderAllowed = allowed
        syncMenuVisibility()
        AnimatedSpriteHelper.syncAll(windowActive = allowed)
        syncCompanion()
        handler.removeCallbacks(widgetEqTickRunnable)
        if (allowed) {
            screensaverOverlay.onHostResume()
            updateClock(force = true)
            refreshMusicSnapshotFromService()
            companionStage.refresh()
            handler.post(widgetEqTickRunnable)
            scheduleScreensaver()
        } else {
            screensaverOverlay.onHostPause()
            handler.removeCallbacks(saverIdleRunnable)
        }
        if (::newYearOverlay.isInitialized) newYearOverlay.setHostActive(allowed && launcherResumed)
        android.util.Log.i("HdmiRender", "Main UI rendering=" + allowed)
    }

    private val saverIdleRunnable = Runnable {
        if (::screensaverOverlay.isInitialized && !screensaverOverlay.isOpen) {
            if (appsDrawerOpen || homeCustomOpen || appContextOpen || appInfoOpen ||
                LiveOrbState.assistantState in setOf("connecting", "listening", "thinking", "speaking") ||
                (::weatherOverlay.isInitialized && weatherOverlay.visibility == View.VISIBLE)) scheduleScreensaver()
            else openScreensaver()
        }
    }

    private val musicSaver = Runnable {
        val prefs = getSharedPreferences("music_tv", MODE_PRIVATE)
        val s = StationAudioService.instance?.musicPlayer?.getSnapshot()
        if (launcherResumed && hdmiKnown && hdmiRenderAllowed && hasWindowFocus() &&
            currentPage==0 && !homeCustomOpen && !appsDrawerOpen && !appContextOpen && !appInfoOpen &&
            weatherOverlay.visibility!=View.VISIBLE && !screensaverOverlay.isOpen &&
            window.decorView.display?.state==android.view.Display.STATE_ON &&
            s?.playing==true && s.currentTrack!=null && s.currentTrack.stableId==latestMusicSnap.currentTrack?.stableId &&
            !prefs.getBoolean("classic",false) && prefs.getBoolean("saver",true) &&
            LiveOrbState.assistantState !in setOf("connecting","listening","thinking","speaking")) {
            openScreensaver()
        }
    }

    private fun scheduleScreensaver() {
        handler.removeCallbacks(musicSaver)
        if(launcherResumed && hdmiRenderAllowed) handler.postDelayed(musicSaver,60000L)
        handler.removeCallbacks(saverIdleRunnable)
        if (!hdmiRenderAllowed) return
        val minutes = getSharedPreferences("openstation_ui", MODE_PRIVATE).getInt("screensaver_idle_minutes", ScreensaverIdlePolicy.DEFAULT_MINUTES)
        ScreensaverIdlePolicy.delayMillis(minutes)?.let { handler.postDelayed(saverIdleRunnable, it) }
    }

    private fun openScreensaver() {
        if (!hdmiRenderAllowed || isFinishing || isDestroyed) return
        if (currentPage != 0) setPage(0, animate = true)
        prepareSaverDetails()
        handler.removeCallbacks(widgetEqTickRunnable)
        screensaverOverlay.open()
        syncCompanion()
        handler.removeCallbacks(saverIdleRunnable)
    }
    private val easeOutCubic = PathInterpolator(0.22f, 1f, 0.36f, 1f)

    // Root stage & multi-screen morph architecture
    private lateinit var rootFrame: FrameLayout
    private lateinit var screensaverOverlay: SpatialScreensaverOverlay
    private lateinit var ivBg: ImageView
    private lateinit var bgLayerHost: FrameLayout
    private lateinit var scrimView: View
    private lateinit var shellCol: LinearLayout
    private lateinit var blurCurtainHost: FrameLayout
    private lateinit var ivBlurCurtain: ImageView
    private lateinit var topBar: FrameLayout
    private lateinit var pagesStage: FrameLayout
    private lateinit var page0View: FrameLayout
    private lateinit var page1Scroll: ScrollView
    private lateinit var page2Scroll: ScrollView

    private lateinit var companionStage: CompanionStage
    private lateinit var homeTimepiece: HomeTimepiece
    private lateinit var clockButton: FrameLayout
    private var demoStage: CompanionStage? = null
    private lateinit var tvHeroMicroHint: TextView
    private lateinit var homeDock: HomeAppDock
    private var drawerFromDock = false
    private val appPrefs by lazy { getSharedPreferences("openstation_apps_prefs", MODE_PRIVATE) }

    // Screen 0: Modular Liquid Glass Home Widgets (OFF by default)
    private lateinit var wLeftCol: LinearLayout
    private lateinit var wRightCol: LinearLayout
    private lateinit var eqWidgetController: HomeEqWidgetController
    private lateinit var wBtCard: LinearLayout
    private lateinit var tvWidgetBtState: TextView
    private lateinit var vWidgetBtDotBg: GradientDrawable
    private lateinit var wWeatherCard: LinearLayout
    private lateinit var tvWidgetWeatherTemp: TextView
    private lateinit var tvWidgetWeatherCity: TextView
    private lateinit var tvWidgetWeatherDesc: TextView
    private lateinit var wRemoteCard: LinearLayout
    private lateinit var tvWidgetRemoteState: TextView
    private var btEnabledState = false
    private var btDiscoverableState = false
    private var startupShowActive = false
    @Volatile private var bootRevealStarted = false
    @Volatile private var returningFromExternalApp = false

    // Overlays: Apps Drawer (DPAD_DOWN), Home Customization (Long-press OK), Anchored App Menu & Info
    private lateinit var appsDrawerOverlay: FrameLayout
    private lateinit var drawerScrollView: ScrollView
    private lateinit var drawerAppsGrid: GridLayout
    private lateinit var tvDrawerStatusPill: TextView
    private lateinit var homeCustomOverlay: FrameLayout
    private lateinit var appContextOverlay: FrameLayout
    private lateinit var appInfoOverlay: FrameLayout
    private var appsDrawerOpen = false
    private var homeCustomOpen = false
    // Control that opened the overlay modal; focus goes back to it on close.
    private var overlayReturnFocus: View? = null
    private var appContextOpen = false
    private var appInfoOpen = false
    private var activeAppEntries: List<AppEntry> = emptyList()
    private val drawerTileViews = LinkedHashMap<String, View>()
    private val screen1TileViews = LinkedHashMap<String, View>()
    private var reorderingPkg: String? = null
    private var okLongPressFired = false
    private var okLongPressAnchor: View? = null
    private val okLongPressRunnable = Runnable {
        okLongPressFired = true
        handleOkLongPress(okLongPressAnchor)
    }

    private var currentPage = 0
    private var currentPagePos = 1f
    private var pageAnimator: ValueAnimator? = null
    private lateinit var swipeDetector: GestureDetector

    // Top bar status & clock
    private lateinit var tvTopClock: TextView
    private lateinit var tvTopDate: TextView
    private lateinit var tvTopWeather: TextView
    private lateinit var tvStatusLine: TextView
    private val pageTabViews = HashMap<Int, TextView>()
    private lateinit var btnStationSettings: LinearLayout
    private lateinit var btnSmartHome: LinearLayout
    private var openStationSettingsPanel: StationSettingsPage? = null
    private var settingsSubpage = false
    private var pluginsList: LinearLayout? = null
    private val pluginItemsById = HashMap<String, PluginItem>()
    private var displayedPlugins: List<PluginItem>? = null
    private var pluginsOffline = false
    private var pluginsFetching = false
    private var pluginsReloadPending = false
    private lateinit var weatherOverlay: WeatherOverlayView
    private lateinit var newYearOverlay: NewYearOverlayView

    // Screen 2: Duo Clock, QR & BORK Station 3D visual
    private lateinit var stationCardTop: FrameLayout
    private lateinit var qrColCard: LinearLayout
    private lateinit var tvIpLine: TextView
    private lateinit var tvStationTelemetry: TextView
    private lateinit var ivQr: ImageView
    private lateinit var btnOtaUpdate: TextView
    @Volatile private var otaLatestJson: JSONObject? = null
    private var otaInstallRequested = false
    private var otaDialog: AlertDialog? = null
    private val activeDialogs = LinkedHashSet<Dialog>()
    private var otaDialogStatusTv: TextView? = null
    private var otaDialogChangelogTv: TextView? = null
    private var otaDialogInstallBtn: android.widget.Button? = null
    private var otaTracks: LinearLayout? = null
    private var otaTrackPending = false
    private var lastOtaBtnKey = ""
    private var saverPreviewRunnable: Runnable? = null
    private var pendingLaunchRunnable: Runnable? = null
    private var consumedQuickSwitchKeyCode: Int = KeyEvent.KEYCODE_UNKNOWN
    private val pollInFlight = AtomicBoolean(false)
    private val appLoadSeq = AtomicLong(0L)
    private val configWrites = Executors.newSingleThreadExecutor { task ->
        Thread(task, "LauncherConfig").apply { isDaemon = true }
    }
    private val pollExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "MainDaemonPoll").apply { isDaemon = true }
    }
    private val appLoadExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "MainAppsLoader").apply { isDaemon = true }
    }

    // Hardware quick-control tiles (Screen 2)
    private lateinit var tileRing: HwTileViews
    private lateinit var tileMute: HwTileViews
    private lateinit var narratorTile: HwTileViews
    private lateinit var tileRoute: HwTileViews
    private lateinit var tileEq: HwTileViews
    private lateinit var tileVis: HwTileViews
    private lateinit var tileCec: HwTileViews

    // Quick service strip & modal state (Screen 2)
    private lateinit var btnServicePersona: LinearLayout
    private lateinit var tvServicePersona: TextView
    private lateinit var btnServiceTimers: LinearLayout
    private lateinit var tvServiceRemote: TextView
    private lateinit var tvServiceTimers: TextView
    private var assistantNameState = "Алиса"
    private var assistantWakePhraseState = "alisa"
    private var assistantWakeAvailablePhrases: Set<String> = emptySet()
    private var assistantVoiceState = "Aoede"
    /** Active backend ("gemini" / "openai"): selects the voice/key config keys. */
    private var assistantProviderState = AssistantPersonalities.PROVIDER_GEMINI
    /** `assistant.voices[]` of the last status (empty = daemon published no catalogue). */
    private var assistantVoiceOptions: List<VoiceOption> = emptyList()
    private var assistantVoiceGenderState = ""
    private var assistantPromptState = ""
    private var lastTimersJson: JSONArray? = null
    private var lastAlarmsJson: JSONArray? = null
    private var lastRingingAlarmJson: JSONObject? = null
    private var lastTimersFetchedMs: Long = 0L
    private var timersScreenRef: TimersScreen? = null
    private var astEchoGuardState = true
    private var astVoiceBargeInMode = "commands"
    private lateinit var echoGuardTile: HwTileViews
    private lateinit var bargeInTile: HwTileViews
    private val bargeOptions = linkedMapOf(
        "commands" to "По имени и командам",
        "full" to "Любой фразой (бета)",
        "off" to "Не прерывать"
    )
    private val savingConversation = mutableSetOf<String>()
    @Volatile private var conversationRevision = 0L
    private var remoteShortState = "assistant"
    private var remoteDoubleState = "play_pause"
    private var actionLongState = "setup_wizard"
    private var remoteLongState = "setup_wizard"
    private var remoteLeftLongState = "prev"
    private var remoteRightLongState = "next"
    private var remoteBackLongState = "stop_alarm"
    private var remotePlayDoubleState = "next"

    // Screen 1: Apps grid & Native Yandex Music Vinyl Hero card
    private lateinit var appsGrid: GridLayout
    private lateinit var ivHomeCover: ImageView
    private lateinit var ivMusicBackdrop: ImageView
    private lateinit var viewHomeCoverBorder: View
    private lateinit var tvHomeSourceBadge: TextView
    private lateinit var tvHomeCodecBadge: TextView
    private lateinit var tvHomeAuthBadge: TextView
    private lateinit var tvHomeTrackTitle: TextView
    private lateinit var tvHomeTrackArtist: TextView
    private lateinit var pbHomeTrack: ProgressBar
    private lateinit var tvHomeTrackTime: TextView
    private lateinit var btnHomeWave: LinearLayout
    private lateinit var btnHomePrev: IconBtnViews
    private lateinit var btnHomePlayPause: IconBtnViews
    private lateinit var btnHomeNext: IconBtnViews
    private lateinit var btnHomeLike: IconBtnViews
    private lateinit var btnHomeShuffle: IconBtnViews
    private lateinit var btnHomeOpen: LinearLayout
    private var lastHomeCoverUrl = ""
    private var homeCoverBitmap: Bitmap? = null
    private var stationHeroBitmap: Bitmap? = null
    private var stationDeviceIv: ImageView? = null
    private var homeCoverLoading = false
    private var homeCoverGeneration = 0
    private var homeCoverRetryAfterMs = 0L
    private val homeArtworkApi by lazy { YandexMusicApi(applicationContext) }
    private val homeCoverExecutor = ThreadPoolExecutor(1, 1, 0L, TimeUnit.MILLISECONDS, LinkedBlockingQueue<Runnable>()) { work ->
        Thread(work, "music-artwork").apply { isDaemon = true }
    }
    private var latestMusicSnap = YmPlayerSnapshot()
    private var preferredMusicProvider: String = StationAudioService.preferredMusicProvider
    private var spotifyLinkedState: Boolean = false
    private var lastRenderedQuickProvider: String = ""
    private lateinit var quickMixRow: LinearLayout

    // Live daemon state
    private var fwVer = BuildConfig.VERSION_NAME
    private var ringMode = "music"
    @Volatile private var micMuted = false
    @Volatile private var micHardwareMuted = false
    @Volatile private var outputRoute = "speakers"
    private var muteSaving = false
    private var routeSaving = false
    private var eqPreset = "balanced"
    private var eqBandsSynced = FloatArray(10)
    private var bassBoostSynced = 20
    private var assistantState = "idle"
    private var assistantEnabled = true
    private var volumePct = 50
    @Volatile private var daemonOnline = false
    private val daemonAvailability = DaemonAvailability()
    private var settingsReadFailed = false
    @Volatile private var cachedAppsJson = ""
    @Volatile private var lastQrIp: String? = null
    private var setupCompletedState: Boolean? = null
    private var wizardAutoOpenedThisRun = false
    private var shownUpdateVersion = ""
    private var launcherResumed = false
    private var stalePostOtaDismissedThisRun = false

    // Cached formatters & diff keys to eliminate redundant main-thread allocations/relayouts
    private val ruLocale = Locale("ru")
    private val timeFmt by lazy { SimpleDateFormat("HH:mm", Locale.getDefault()) }
    private val fullDateFmt by lazy { SimpleDateFormat("EEEE, d MMMM yyyy", ruLocale) }
    private val shortDateFmt by lazy { SimpleDateFormat("EEE, d MMM", ruLocale) }
    private val clockDate = Date()
    private var lastClockStr = ""
    private var lastShortDateStr = ""
    @Volatile private var cachedLocalIp = "127.0.0.1"
    @Volatile private var lastIpDetectMs = 0L
    private var lastIpLineStr = ""
    private var lastStatusLineText = ""
    private var lastTelemetryText = ""
    private var lastPillsKey = ""
    private var lastRenderedMicMuted: Boolean? = null
    private var lastMusicChipStr = ""
    private var lastTrackLiked: Boolean? = null
    private var lastTrackShuffle: Boolean? = null
    private var lastPlayPauseIconKey = ""

    private val pkgReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (intent?.action == Intent.ACTION_PACKAGE_REMOVED &&
                !intent.getBooleanExtra(Intent.EXTRA_REPLACING, false)) {
                intent.data?.schemeSpecificPart?.let { forgetFavorite(it) }
            }
            loadAndRenderApps()
        }
    }

    private val musicStateReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            val raw = intent?.getStringExtra(YandexMusicPlayer.EXTRA_SNAPSHOT_JSON) ?: return
            try {
                val snap = YmPlayerSnapshot.fromJson(JSONObject(raw))
                resolveAndRenderMusic(snap)
            } catch (_: Throwable) {}
        }
    }

    private val musicProviderReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            val prov = MusicHomeDisplayPolicy.normalizeProvider(
                intent?.getStringExtra(StationAudioService.EXTRA_PROVIDER)
            )
            if (prov != preferredMusicProvider) {
                preferredMusicProvider = prov
                val localSnap = StationAudioService.instance?.activeMusicSnapshot() ?: YmPlayerSnapshot()
                resolveAndRenderMusic(localSnap, forceViews = true)
            }
        }
    }

    private val externalMediaReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (intent?.hasExtra(StationAudioService.EXTRA_SPOTIFY_LINKED) == true) {
                spotifyLinkedState = intent.getBooleanExtra(StationAudioService.EXTRA_SPOTIFY_LINKED, false)
            }
            // The service committed the event before this notification. Read its
            // latest view even if several broadcasts were waiting on the UI.
            val localSnap = StationAudioService.instance?.activeMusicSnapshot() ?: YmPlayerSnapshot()
            resolveAndRenderMusic(localSnap)
        }
    }

    private val clockRunnable = object : Runnable {
        override fun run() {
            updateClock()
            val delayMs = if (LiveOrbState.clockStyle == "seconds") 1_000L else 10_000L
            handler.postDelayed(this, delayMs)
        }
    }

    private val clockReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            updateClock(force = true)
        }
    }

    private val pollRunnable = object : Runnable {
        override fun run() {
            pollDaemonStatus()
            val active = (assistantState != "idle") || (LiveOrbState.assistantState != "idle") ||
                latestMusicSnap.playing || (currentPage == 2)
            handler.postDelayed(this, if (active) 2000L else if (!daemonOnline) 1500L else 5000L)
        }
    }

    private val widgetEqTickRunnable = object : Runnable {
        override fun run() {
            if (!hdmiRenderAllowed) return
            if (::screensaverOverlay.isInitialized && screensaverOverlay.isOpen) return
            if (::eqWidgetController.isInitialized && eqWidgetController.rootCard.visibility == View.VISIBLE && currentPage == 0) {
                val live = LiveOrbState.musicPlaying || LiveOrbState.assistantState != "idle"
                eqWidgetController.updateLiveSpectrum(LiveOrbState.rawBands, live)
                val delay = if (live) 45L else 220L
                handler.postDelayed(this, delay)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        ModernTlsCompat.installGlobal(this)
        activeInstance = java.lang.ref.WeakReference(this)
        window.setBackgroundDrawable(null)
        homeWindow(window.decorView, true)
        LiquidGlassKit.ensureInitialized(this)

        val requiredPermissions = mutableListOf(Manifest.permission.RECORD_AUDIO)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            requiredPermissions.add(Manifest.permission.BLUETOOTH_CONNECT)
            requiredPermissions.add(Manifest.permission.BLUETOOTH_SCAN)
        }
        val missing = requiredPermissions.filter { checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }
        if (missing.isNotEmpty()) requestPermissions(missing.toTypedArray(), 101)
        StationAudioService.ensureStarted(this)

        swipeDetector = GestureDetector(this, object : GestureDetector.SimpleOnGestureListener() {
            override fun onFling(
                e1: MotionEvent?,
                e2: MotionEvent,
                velocityX: Float,
                velocityY: Float
            ): Boolean {
                if (e1 == null || homeCustomOpen || appsDrawerOpen || appContextOpen || appInfoOpen ||
                    weatherOverlay.visibility == View.VISIBLE || screensaverOverlay.isOpen) return false
                val dx = e2.x - e1.x
                val dy = e2.y - e1.y
                if (abs(dx) > dp(72) && abs(dx) > abs(dy) * 1.35f && abs(velocityX) > 250f) {
                    val next = HomePageOrder.adjacent(currentPage, if (dx < 0) 1 else -1)
                    if (next != null) {
                        setPage(next, animate = true)
                        return true
                    }
                }
                return false
            }
        })

        buildUi()
        loadAndRenderApps()
        updateNetworkHeader()
        updateClock()
        refreshMusicSnapshotFromService()
        startBootRevealFlow()

        val pf = IntentFilter().apply {
            addAction(Intent.ACTION_PACKAGE_ADDED)
            addAction(Intent.ACTION_PACKAGE_REMOVED)
            addAction(Intent.ACTION_PACKAGE_CHANGED)
            addDataScheme("package")
        }
        registerReceiverCompat(pkgReceiver, pf, exported = true)
        try {
            registerReceiverCompat(musicStateReceiver, IntentFilter(YandexMusicPlayer.ACTION_MUSIC_STATE), exported = false)
            registerReceiverCompat(musicProviderReceiver, IntentFilter(StationAudioService.ACTION_MUSIC_PROVIDER_CHANGED), exported = false)
            registerReceiverCompat(externalMediaReceiver, IntentFilter(StationAudioService.ACTION_EXTERNAL_MEDIA_STATE), exported = false)
        } catch (_: Throwable) {}
        try {
            val tf = IntentFilter().apply {
                addAction(Intent.ACTION_TIME_TICK)
                addAction(Intent.ACTION_TIME_CHANGED)
                addAction(Intent.ACTION_TIMEZONE_CHANGED)
            }
            registerReceiverCompat(clockReceiver, tf, exported = true)
        } catch (_: Throwable) {}
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        settingsAction?.finish()
        setIntent(intent)
        if (consumeStationSettings(intent)) return
        if (intent == null || intent.getBooleanExtra("go_home", false) || intent.hasCategory(Intent.CATEGORY_HOME)) {
            intent?.removeExtra("go_home")
            if (reorderingPkg != null) exitReorderMode(showToast = false)
            closeAllOverlays(immediate = true)
            if (::weatherOverlay.isInitialized && weatherOverlay.visibility == View.VISIBLE) {
                weatherOverlay.dismiss()
            }
            if (::page0View.isInitialized) {
                setPage(0, animate = true)
                settleFromExternalAppIfNeeded()
                clockButton.post {
                    if (currentPage == 0 && !appsDrawerOpen && !homeCustomOpen && !appContextOpen && !appInfoOpen) {
                        clockButton.requestFocus()
                    }
                }
            }
        }
    }

    // A settings request may arrive on the current instance or as a cold launch.
    private fun consumeStationSettings(request: Intent?): Boolean {
        if (request?.getBooleanExtra("open_station_settings", false) != true) return false
        if (!launcherResumed) return true
        request.removeExtra("open_station_settings")
        openSettingsWithAssistant()
        return true
    }

    private var settingsAction: SettingsAction? = null

    private fun openSettingsWithAssistant() {
        if (!launcherResumed || isFinishing || isDestroyed || settingsAction != null) return
        if (homeCustomOpen && openStationSettingsPanel?.parent === homeCustomOverlay) return
        if (reorderingPkg != null) exitReorderMode(showToast = false)
        closeAllOverlays(immediate = true)
        if (weatherOverlay.visibility == View.VISIBLE) weatherOverlay.dismiss()
        val action = SettingsAction()
        settingsAction = action
        action.start()
    }

    /** The system helper follows the actual button. Remote input always takes precedence. */
    private inner class SettingsAction : Runnable {
        private val live = StationActions.live
        private val button = btnStationSettings
        private val bounds = android.graphics.Rect()
        private val startMs = SystemClock.elapsedRealtime()
        private var id = localStepId.decrementAndGet()
        private var pressAt = 0L
        private var targetX = 0f
        private var targetY = 0f

        fun start() {
            if (currentPage != 2) {
                live.begin(StationStep(id, "open_tab station", "Открыть экран станции",
                    PixelCast.Role.SYSTEM, startMs))
                companionStage.refresh()
            }
            setPage(2, animate = true)
            rootFrame.postOnAnimation(this)
        }

        fun finish(failed: Boolean? = null) {
            if (settingsAction !== this) return
            settingsAction = null
            rootFrame.removeCallbacks(this)
            if (failed == null) live.cancel(id) else live.finish(id, SystemClock.elapsedRealtime(), failed)
            companionStage.refresh()
        }

        override fun run() {
            if (settingsAction !== this) return
            val now = SystemClock.elapsedRealtime()
            if (!launcherResumed || isFinishing || isDestroyed || currentPage != 2 ||
                homeCustomOpen || appsDrawerOpen || appContextOpen || appInfoOpen ||
                screensaverOverlay.isOpen || !hdmiRenderAllowed) return finish()
            if (now - startMs > 3500L) return finish(failed = true)
            if (!hasWindowFocus() || !hdmiKnown || pageAnimator?.isRunning == true ||
                weatherOverlay.visibility == View.VISIBLE || shellCol.alpha < .99f ||
                !button.isLaidOut || !button.isShown || !button.isEnabled ||
                !button.getGlobalVisibleRect(bounds) || bounds.width() < button.width * .9f) {
                if (pressAt != 0L) return finish()
                rootFrame.postOnAnimation(this)
                return
            }
            if (pressAt == 0L) {
                // A voice request can follow a touchscreen gesture without a D-pad event.
                if (!button.requestFocusFromTouch()) return finish(failed = true)
                live.finish(id, now, failed = false)
                id = localStepId.decrementAndGet()
                targetX = bounds.exactCenterX()
                targetY = bounds.exactCenterY()
                val scale = minOf(rootFrame.width / 960f, rootFrame.height / 540f)
                val x = .5f + (targetX - rootFrame.width * .5f) / (960f * scale)
                val y = .5f + (targetY - rootFrame.height * .5f) / (540f * scale)
                live.begin(StationStep(id, "press station.settings", "Открыть настройки",
                    PixelCast.Role.SYSTEM, now, x, y))
                companionStage.refresh()
                // Reach the target after entering the scene, then press on the contact frame.
                pressAt = if (!companionMode().helpers ||
                    (Build.VERSION.SDK_INT >= 26 && !ValueAnimator.areAnimatorsEnabled())) now
                    else max(live.began + 735L, now + 320L) + 120L
            }
            if (!button.isFocused || abs(bounds.exactCenterX() - targetX) > dp(5) ||
                abs(bounds.exactCenterY() - targetY) > dp(5) || live.visible(now)?.id != id) return finish()
            if (now < pressAt) {
                rootFrame.postOnAnimation(this)
                return
            }
            // This programmatic action must not add an extra click sound to the voice response.
            val sound = button.isSoundEffectsEnabled
            button.isSoundEffectsEnabled = false
            val clicked = try { button.performClick() } finally { button.isSoundEffectsEnabled = sound }
            finish(failed = !clicked || !homeCustomOpen || openStationSettingsPanel?.parent !== homeCustomOverlay)
        }
    }

    override fun onResume() {
        super.onResume()
        tvStart = StationAudioService.instance?.musicPlayer?.tvStarts?.get() ?: 0L
        hdmiKnown = false
        launcherResumed = true
        if (setupCompletedState == false) wizardAutoOpenedThisRun = false
        scheduleScreensaver()
        AnimatedSpriteHelper.syncAll(windowActive = hdmiRenderAllowed)
        if (hdmiRenderAllowed && ::screensaverOverlay.isInitialized) screensaverOverlay.onHostResume()
        if (::newYearOverlay.isInitialized) {
            val uiPrefs = getSharedPreferences("openstation_ui", Context.MODE_PRIVATE)
            newYearOverlay.configure(
                uiPrefs.getBoolean("ny_enabled", false),
                uiPrefs.getInt("ny_snow_count", 70),
                uiPrefs.getBoolean("ny_garland", true)
            )
            newYearOverlay.setHostActive(hdmiRenderAllowed)
        }
        StationAudioService.setLauncherForegroundState(true)
        StationAudioService.ensureStarted(this)
        val savedWall = LiquidGlassKit.loadSavedThemeId(this)
        if (savedWall != LiquidGlassKit.currentThemeId && !LiquidGlassKit.customBgUseOnHome) {
            applyWallpaperTheme(savedWall, persist = false)
        } else {
            refreshWallpaperViews()
        }
        if (intent?.getBooleanExtra("go_home", false) == true) {
            intent.removeExtra("go_home")
            closeAllOverlays(immediate = true)
            setPage(0, animate = false)
        }
        settleFromExternalAppIfNeeded()
        updateNetworkHeader()
        refreshMusicSnapshotFromService()
        syncHomeWidgetsUi()
        consumeStationSettings(intent)
        syncCompanion()
        handler.removeCallbacks(clockRunnable)
        handler.removeCallbacks(pollRunnable)
        handler.removeCallbacks(widgetEqTickRunnable)
        clockRunnable.run()
        handler.post(pollRunnable)
        handler.post(widgetEqTickRunnable)
        menuAccessibility?.addAccessibilityStateChangeListener(menuAccessListener)
        syncMenuVisibility()
        hdmiRenderMonitor.start()
    }

    override fun onPause() {
        launcherResumed = false
        settingsAction?.finish()
        handler.removeCallbacks(musicSaver)
        menuAccessibility?.removeAccessibilityStateChangeListener(menuAccessListener)
        hdmiRenderMonitor.stop()
        handler.removeCallbacks(expireRender)
        handler.removeCallbacks(saverIdleRunnable)
        handler.removeCallbacks(otaDialogPollRunnable)
        saverPreviewRunnable?.let { handler.removeCallbacks(it) }
        saverPreviewRunnable = null
        pendingLaunchRunnable?.let { handler.removeCallbacks(it) }
        pendingLaunchRunnable = null
        launchTimeoutRunnable?.let { handler.removeCallbacks(it) }
        launchTimeoutRunnable = null
        AnimatedSpriteHelper.syncAll(windowActive = false)
        syncCompanion()
        if (::screensaverOverlay.isInitialized) screensaverOverlay.onHostPause()
        if (::newYearOverlay.isInitialized) newYearOverlay.setHostActive(false)
        handler.removeCallbacks(okLongPressRunnable)
        StationAudioService.setLauncherForegroundState(false)
        handler.removeCallbacks(clockRunnable)
        handler.removeCallbacks(pollRunnable)
        handler.removeCallbacks(widgetEqTickRunnable)
        super.onPause()
    }

    override fun onDestroy() {
        hdmiRenderMonitor.stop()
        if (::screensaverOverlay.isInitialized) screensaverOverlay.release()
        if (::eqWidgetController.isInitialized) eqWidgetController.release()
        if (activeInstance?.get() === this) activeInstance = null
        handler.removeCallbacksAndMessages(null)
        pageAnimator?.cancel()
        homeCoverGeneration++
        homeCoverExecutor.shutdownNow()
        pollExecutor.shutdownNow()
        configWrites.shutdown()
        appLoadExecutor.shutdownNow()
        homeCoverBitmap = null
        stationDeviceIv?.setImageDrawable(null)
        stationDeviceIv = null
        stationHeroBitmap?.recycle()
        stationHeroBitmap = null
        try { otaDialog?.dismiss() } catch (_: Throwable) {}
        otaDialog = null
        for (d in activeDialogs.toList()) {
            try { d.dismiss() } catch (_: Throwable) {}
        }
        activeDialogs.clear()
        try { unregisterReceiver(pkgReceiver) } catch (_: Throwable) {}
        try { unregisterReceiver(musicStateReceiver) } catch (_: Throwable) {}
        try { unregisterReceiver(musicProviderReceiver) } catch (_: Throwable) {}
        try { unregisterReceiver(externalMediaReceiver) } catch (_: Throwable) {}
        try { unregisterReceiver(clockReceiver) } catch (_: Throwable) {}
        super.onDestroy()
    }

    override fun onBackPressed() {
        if (weatherOverlay.visibility == View.VISIBLE) {
            weatherOverlay.dismiss()
            return
        }
        if (handleOverlayBackPressed()) return
        if (currentPage != 0) {
            setPage(0, animate = true)
        }
    }

    override fun dispatchTouchEvent(ev: MotionEvent?): Boolean {
        if (::screensaverOverlay.isInitialized && screensaverOverlay.isOpen && ev != null) {
            if (ev.actionMasked == MotionEvent.ACTION_UP) screensaverOverlay.dismiss()
            return true
        }
        if (ev?.action == MotionEvent.ACTION_DOWN) {
            settingsAction?.finish()
            scheduleScreensaver()
        }
        if (ev != null && swipeDetector.onTouchEvent(ev)) {
            return true
        }
        return super.dispatchTouchEvent(ev)
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (MenuNarrator.key(event, hasWindowFocus() && currentPage == 0 &&
                !homeCustomOpen && !appsDrawerOpen && !appContextOpen && !appInfoOpen &&
                ::weatherOverlay.isInitialized && ::screensaverOverlay.isInitialized &&
                weatherOverlay.visibility != View.VISIBLE && !screensaverOverlay.isOpen)) return true
        if (event.action == KeyEvent.ACTION_DOWN) {
            settingsAction?.finish()
            scheduleScreensaver()
        }
        if (::screensaverOverlay.isInitialized && screensaverOverlay.handleKeyEvent(event)) return true
        if (event.keyCode == KeyEvent.KEYCODE_HOME) {
            if (event.action == KeyEvent.ACTION_DOWN) {
                handler.removeCallbacks(okLongPressRunnable)
                if (reorderingPkg != null) exitReorderMode(showToast = false)
                closeAllOverlays(immediate = false)
                if (::weatherOverlay.isInitialized && weatherOverlay.visibility == View.VISIBLE) {
                    weatherOverlay.dismiss()
                }
                setPage(0, animate = true)
                clockButton.post {
                    if (currentPage == 0 && !appsDrawerOpen && !homeCustomOpen && !appContextOpen && !appInfoOpen) {
                        clockButton.requestFocus()
                    }
                }
            }
            return true
        }

        // The weather card owns the remote, including while fading out. Pass volume/media keys through.
        if (weatherOverlay.visibility == View.VISIBLE) {
            val passthrough = when (event.keyCode) {
                KeyEvent.KEYCODE_VOLUME_UP,
                KeyEvent.KEYCODE_VOLUME_DOWN,
                KeyEvent.KEYCODE_VOLUME_MUTE,
                KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE,
                KeyEvent.KEYCODE_MEDIA_PLAY,
                KeyEvent.KEYCODE_MEDIA_PAUSE,
                KeyEvent.KEYCODE_MEDIA_NEXT,
                KeyEvent.KEYCODE_MEDIA_PREVIOUS,
                KeyEvent.KEYCODE_MEDIA_STOP -> true
                else -> false
            }
            if (passthrough) return super.dispatchKeyEvent(event)
            handler.removeCallbacks(okLongPressRunnable)
            if (event.action == KeyEvent.ACTION_DOWN) weatherOverlay.dismiss()
            return true
        }

        if (event.action == KeyEvent.ACTION_UP &&
            consumedQuickSwitchKeyCode != KeyEvent.KEYCODE_UNKNOWN &&
            event.keyCode == consumedQuickSwitchKeyCode
        ) {
            consumedQuickSwitchKeyCode = KeyEvent.KEYCODE_UNKNOWN
            return true
        }

        // Long-press OK handler (works identically on Station BLE remote, CEC remote & ADB keyevent)
        if (event.keyCode == KeyEvent.KEYCODE_DPAD_CENTER || event.keyCode == KeyEvent.KEYCODE_ENTER) {
            if (event.action == KeyEvent.ACTION_DOWN) {
                if (reorderingPkg != null) {
                    finishReorderMode()
                    okLongPressFired = true
                    return true
                }
                if (event.repeatCount == 0) {
                    handler.removeCallbacks(okLongPressRunnable)
                    okLongPressFired = false
                    if (shouldArmOkLongPress(currentFocus)) {
                        okLongPressAnchor = currentFocus
                        handler.postDelayed(okLongPressRunnable, 460L)
                    } else {
                        okLongPressAnchor = null
                    }
                } else {
                    if (okLongPressFired) return true
                    if ((event.flags and KeyEvent.FLAG_LONG_PRESS) != 0 && shouldArmOkLongPress(currentFocus)) {
                        handler.removeCallbacks(okLongPressRunnable)
                        okLongPressFired = true
                        handleOkLongPress(currentFocus)
                        return true
                    }
                }
            } else if (event.action == KeyEvent.ACTION_UP) {
                handler.removeCallbacks(okLongPressRunnable)
                if (okLongPressFired) {
                    okLongPressFired = false
                    return true
                }
            }
        } else if (event.action == KeyEvent.ACTION_DOWN) {
            handler.removeCallbacks(okLongPressRunnable)
        }

        if (event.action == KeyEvent.ACTION_DOWN) {
            // 1. Topmost modals & App Reordering interception
            if (appInfoOpen || (::appInfoOverlay.isInitialized && appInfoOverlay.visibility == View.VISIBLE)) {
                if (event.keyCode == KeyEvent.KEYCODE_BACK) {
                    closeAppInfoModal()
                    return true
                }
                return super.dispatchKeyEvent(event)
            }
            if (appContextOpen) {
                if (event.keyCode == KeyEvent.KEYCODE_BACK) {
                    closeAnchoredAppMenu()
                    return true
                }
                return super.dispatchKeyEvent(event)
            }
            if (homeCustomOpen) {
                if (event.keyCode == KeyEvent.KEYCODE_BACK) {
                    if (demoStage != null) {
                        showClockPicker()
                        return true
                    }
                    if (super.dispatchKeyEvent(event)) return true
                    closeHomeCustomizationMenu()
                    return true
                }
                return super.dispatchKeyEvent(event)
            }
            if (reorderingPkg != null) {
                when (event.keyCode) {
                    KeyEvent.KEYCODE_DPAD_LEFT -> { moveReorderingApp(-1); return true }
                    KeyEvent.KEYCODE_DPAD_RIGHT -> { moveReorderingApp(+1); return true }
                    KeyEvent.KEYCODE_DPAD_UP -> { moveReorderingApp(-visibleGridColumns()); return true }
                    KeyEvent.KEYCODE_DPAD_DOWN -> { moveReorderingApp(+visibleGridColumns()); return true }
                    KeyEvent.KEYCODE_BACK -> { finishReorderMode(); return true }
                }
            }
            if (appsDrawerOpen) {
                when (event.keyCode) {
                    KeyEvent.KEYCODE_BACK -> {
                        closeAppsDrawer()
                        return true
                    }
                    KeyEvent.KEYCODE_DPAD_UP -> {
                        val cur = currentFocus
                        val idx = activeAppEntries.indexOfFirst { drawerTileViews[it.pkg] === cur }
                        if (idx in 0 until APP_GRID_COLUMNS && (!::drawerScrollView.isInitialized || drawerScrollView.scrollY <= dp(8))) {
                            closeAppsDrawer()
                            return true
                        }
                    }
                }
                return super.dispatchKeyEvent(event)
            }

            // 2. Main 3-screen ergonomic navigation
            if (currentPage == 0 && homeDock.hasFocus()) {
                when (event.keyCode) {
                    KeyEvent.KEYCODE_BACK, KeyEvent.KEYCODE_DPAD_UP -> {
                        clockButton.requestFocus()
                        return true
                    }
                    KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_RIGHT -> {
                        homeDock.move(if (event.keyCode == KeyEvent.KEYCODE_DPAD_LEFT) -1 else 1)
                        return true
                    }
                    KeyEvent.KEYCODE_DPAD_DOWN -> return true
                }
            }
            if (currentPage == 0 && ::eqWidgetController.isInitialized && eqWidgetController.handleKeyEvent(event, currentFocus)) {
                return true
            }
            val quickPage = HomePageOrder.quickSwitchPage(
                currentPage,
                event.keyCode,
                event.scanCode,
                event.isShiftPressed
            )
            val isQuickEdgeKey = when (event.keyCode) {
                KeyEvent.KEYCODE_TV_INPUT,
                KeyEvent.KEYCODE_TV,
                KeyEvent.KEYCODE_APP_SWITCH,
                KeyEvent.KEYCODE_CHANNEL_UP,
                KeyEvent.KEYCODE_CHANNEL_DOWN,
                KeyEvent.KEYCODE_PAGE_UP,
                KeyEvent.KEYCODE_PAGE_DOWN,
                KeyEvent.KEYCODE_BUTTON_L1,
                KeyEvent.KEYCODE_BUTTON_R1 -> true
                else -> false
            }
            if (quickPage != null || isQuickEdgeKey) {
                consumedQuickSwitchKeyCode = event.keyCode
                if (quickPage != null && quickPage != currentPage) setPage(quickPage, animate = true)
                return true
            }
            when (event.keyCode) {
                KeyEvent.KEYCODE_BACK -> {
                    if (currentPage != 0) {
                        setPage(0, animate = true)
                        return true
                    }
                }
                else -> {
                    val cur = currentFocus
                    when (event.keyCode) {
                        KeyEvent.KEYCODE_DPAD_DOWN -> {
                            if (currentPage == 0) {
                                val inWidget = cur != null && (
                                    (::eqWidgetController.isInitialized && eqWidgetController.isOwningFocus(cur)) ||
                                    (::wBtCard.isInitialized && cur === wBtCard) ||
                                    (::wWeatherCard.isInitialized && cur === wWeatherCard) ||
                                    (::wRemoteCard.isInitialized && cur === wRemoteCard)
                                )
                                if (inWidget) {
                                    val downWidget = FocusFinder.getInstance().findNextFocus(page0View, cur, View.FOCUS_DOWN)
                                    if (downWidget != null && downWidget !== clockButton) {
                                        downWidget.requestFocus()
                                    } else {
                                        clockButton.requestFocus()
                                    }
                                    return true
                                }
                                homeDock.enter()
                                return true
                            }
                        }
                        KeyEvent.KEYCODE_DPAD_UP -> {
                            if (currentPage == 0) {
                                if (cur === clockButton || cur == null) {
                                    openScreensaver()
                                    return true
                                }
                            } else if (currentPage == 1 || currentPage == 2) {
                                val scrollRoot = if (currentPage == 1) page1Scroll else page2Scroll
                                val atTopHero = (currentPage == 1 && (
                                    cur === btnHomeOpen ||
                                    (::btnHomePrev.isInitialized && cur === btnHomePrev.root) ||
                                    (::btnHomePlayPause.isInitialized && cur === btnHomePlayPause.root) ||
                                    (::btnHomeNext.isInitialized && cur === btnHomeNext.root) ||
                                    (::btnHomeLike.isInitialized && cur === btnHomeLike.root) ||
                                    (::btnHomeShuffle.isInitialized && cur === btnHomeShuffle.root)
                                ))
                                val upNext = if (cur == null || atTopHero || cur === tvStatusLine || cur === tvTopWeather) {
                                    null
                                } else {
                                    nextPageFocus(scrollRoot, cur, View.FOCUS_UP)
                                }
                                if (upNext == null) return true
                            }
                        }
                        KeyEvent.KEYCODE_DPAD_RIGHT -> {
                            if (currentPage == 0) {
                                if (::wBtCard.isInitialized && cur === wBtCard) {
                                    clockButton.requestFocus()
                                    return true
                                }
                                if (::eqWidgetController.isInitialized && eqWidgetController.isOwningFocus(cur)) {
                                    clockButton.requestFocus()
                                    return true
                                }
                                if ((cur === clockButton || cur == null) &&
                                    ::wRightCol.isInitialized && wRightCol.visibility == View.VISIBLE
                                ) {
                                    if (::wWeatherCard.isInitialized && wWeatherCard.visibility == View.VISIBLE) {
                                        wWeatherCard.requestFocus()
                                        return true
                                    }
                                    if (::wRemoteCard.isInitialized && wRemoteCard.visibility == View.VISIBLE) {
                                        wRemoteCard.requestFocus()
                                        return true
                                    }
                                }
                                switchToPage(2)
                                return true
                            }
                            if (currentPage == 1) {
                                val next = if (cur == null || cur === tvStatusLine || cur === tvTopWeather ||
                                    (::btnHomeOpen.isInitialized && cur === btnHomeOpen)
                                ) {
                                    null
                                } else {
                                    nextPageFocus(page1Scroll, cur, View.FOCUS_RIGHT)
                                }
                                if (next == null) {
                                    switchToPage(0)
                                    return true
                                }
                            }
                        }
                        KeyEvent.KEYCODE_DPAD_LEFT -> {
                            if (currentPage == 0) {
                                if ((::wWeatherCard.isInitialized && cur === wWeatherCard) ||
                                    (::wRemoteCard.isInitialized && cur === wRemoteCard)
                                ) {
                                    clockButton.requestFocus()
                                    return true
                                }
                                if (::eqWidgetController.isInitialized && eqWidgetController.isOwningFocus(cur)) {
                                    switchToPage(1)
                                    return true
                                }
                                if ((cur === clockButton || cur == null) &&
                                    ::wLeftCol.isInitialized && wLeftCol.visibility == View.VISIBLE
                                ) {
                                    if (::eqWidgetController.isInitialized && eqWidgetController.rootCard.visibility == View.VISIBLE) {
                                        eqWidgetController.focusDefault()
                                        return true
                                    }
                                    if (::wBtCard.isInitialized && wBtCard.visibility == View.VISIBLE) {
                                        wBtCard.requestFocus()
                                        return true
                                    }
                                }
                                switchToPage(1)
                                return true
                            }
                            if (currentPage == 2) {
                                val next = if (cur == null || cur === tvStatusLine || cur === tvTopWeather) {
                                    null
                                } else {
                                    nextPageFocus(page2Scroll, cur, View.FOCUS_LEFT)
                                }
                                if (next == null) {
                                    switchToPage(0)
                                    return true
                                }
                            } else if (currentPage == 1) {
                                val next = if (cur == null || cur === tvStatusLine || cur === tvTopWeather ||
                                    (::btnHomeWave.isInitialized && cur === btnHomeWave)
                                ) {
                                    null
                                } else {
                                    nextPageFocus(page1Scroll, cur, View.FOCUS_LEFT)
                                }
                                if (next == null) {
                                    return true
                                }
                            }
                        }
                    }
                }
            }
        }
        return super.dispatchKeyEvent(event)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_MENU || keyCode == KeyEvent.KEYCODE_INFO) {
            loadAndRenderApps()
            Toast.makeText(this, "Список приложений обновлён", Toast.LENGTH_SHORT).show()
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    private fun dp(v: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), resources.displayMetrics).toInt()


    private fun buildUi() {
        rootFrame = FrameLayout(this)

        // 0. Atmospheric Dynamic Wallpaper Backdrop + Obsidian Gradient Scrim
        bgLayerHost = FrameLayout(this).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        ivBg = ImageView(this).apply {
            val wall = LiquidGlassKit.sharpWallpaper
            if (wall != null && !wall.isRecycled) {
                setImageBitmap(wall)
            } else {
                setImageResource(R.drawable.wall_alpine_twilight)
            }
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        scrimView = View(this).apply {
            background = GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                intArrayOf(
                    Color.parseColor("#54050811"),
                    Color.parseColor("#18050811"),
                    Color.parseColor("#78050811")
                )
            )
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        bgLayerHost.addView(ivBg)
        bgLayerHost.addView(scrimView)
        // Music screen: full-screen wash of the current cover, faded in while that page is shown.
        musicAmbientLayer = FrameLayout(this).apply {
            alpha = 0f
            visibility = View.INVISIBLE
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        ivMusicBackdrop = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            alpha = 0f
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        musicAmbientLayer.addView(ivMusicBackdrop)
        musicAmbientLayer.addView(View(this).apply {
            background = GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                intArrayOf(0xA6060A14.toInt(), 0x80060A14.toInt(), 0xEB060A14.toInt())
            )
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        })
        bgLayerHost.addView(musicAmbientLayer)
        stationBackdrop = View(this).apply {
            TvStage.backdrop(this, TvStage.Style.STATION)
            visibility = View.INVISIBLE
        }
        bgLayerHost.addView(stationBackdrop, FrameLayout.LayoutParams(-1, -1))
        rootFrame.addView(bgLayerHost)

        // Main vertical container: Top Bar + 3-Screen Morphing Stage
        shellCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }

        // ===== 1. MINIMAL TOP HEADER & SCREEN TABS =====
        topBar = FrameLayout(this).apply {
            setPadding(dp(26), dp(6), dp(26), dp(2))
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                dp(46)
            )
        }

        // Left: Minimal Clock + Date + Edition
        val topLeft = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.START or Gravity.CENTER_VERTICAL
            )
        }
        tvTopClock = TextView(this).apply {
            text = "--:--"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 19f
            maxLines = 1
            includeFontPadding = false
            typeface = Typeface.create("sans-serif-light", Typeface.BOLD)
            letterSpacing = 0.03f
        }
        tvTopDate = TextView(this).apply {
            text = ""
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11.5f
            maxLines = 1
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginStart = dp(10)
            }
        }
        tvTopWeather = TextView(this).apply {
            text = ""
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 11.5f
            maxLines = 1
            SpatialUiKit.disableSystemHighlight(this)
            setPadding(dp(10), dp(3), dp(10), dp(3))
            UiTokens.surface(this)
            visibility = View.GONE
            setOnClickListener { showStationWeather() }
            isFocusable = false
            isFocusableInTouchMode = false
            isClickable = true
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginStart = dp(10)
            }
        }
        topLeft.addView(tvTopClock)
        topLeft.addView(tvTopDate)
        topLeft.addView(tvTopWeather)

        // Right: Compact Status Pill (Optical Spatial Glass)
        tvStatusLine = TextView(this).apply {
            SpriteIcons.setBadge(this, R.drawable.ic_sp_dot_idle, "Подключение...", 10, 5)
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 11f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(5), 0, dp(5))
            isFocusable = false
            isClickable = false
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.END or Gravity.CENTER_VERTICAL
            )
        }

        // Centre: which of the three screens is shown (order matches left/right navigation)
        val pageTabs = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        }
        val pageNames = mapOf(1 to "Музыка", 0 to "Алиса", 2 to "Станция")
        for (pos in 0 until 3) {
            val page = (0..2).first { HomePageOrder.position(it) == pos }
            val tab = TextView(this).apply {
                text = pageNames[page]
                textSize = 14f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setPadding(dp(13), dp(6), dp(13), dp(6))
                isFocusable = false
                isClickable = true
                setOnClickListener { if (currentPage != page) setPage(page, animate = true) }
            }
            pageTabViews[page] = tab
            pageTabs.addView(tab)
        }
        updatePageTabs(currentPage)

        topBar.addView(topLeft)
        topBar.addView(pageTabs)
        topBar.addView(tvStatusLine)
        shellCol.addView(topBar)

        // ===== 2. MULTI-SCREEN PAGES STAGE =====
        pagesStage = FrameLayout(this).apply {
            clipChildren = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                0,
                1f
            )
        }

        page0View = buildScreen0Hero()
        page1Scroll = buildScreen1MediaApps()
        page2Scroll = buildScreen2StationSettings()
        page1Scroll.setOnScrollChangeListener { _, _, _, _, _ -> LiquidGlassKit.refreshGlassTree(page1Scroll) }
        page2Scroll.setOnScrollChangeListener { _, _, _, _, _ -> LiquidGlassKit.refreshGlassTree(page2Scroll) }

        pagesStage.addView(page0View)
        pagesStage.addView(page1Scroll)
        pagesStage.addView(page2Scroll)
        shellCol.addView(pagesStage)
        rootFrame.addView(shellCol)

        rootFrame.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ ->
            applyPageVisuals(currentPagePos)
        }

        // ===== 5. BLURRED TRANSITION CURTAIN + FLAGSHIP OVERLAYS =====
        blurCurtainHost = FrameLayout(this).apply {
            visibility = View.GONE
            alpha = 0f
            elevation = dp(24).toFloat()
            isClickable = false
            isFocusable = false
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        ivBlurCurtain = ImageView(this).apply {
            LiquidGlassKit.blurredWallpaper?.let { setImageBitmap(it) }
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        val blurScrim = View(this).apply {
            setBackgroundColor(Color.parseColor("#66040812"))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        blurCurtainHost.addView(ivBlurCurtain)
        blurCurtainHost.addView(blurScrim)
        rootFrame.addView(blurCurtainHost)

        appsDrawerOverlay = buildAppsDrawerOverlay().apply {
            visibility = View.GONE
            alpha = 0f
            elevation = dp(26).toFloat()
        }
        rootFrame.addView(appsDrawerOverlay)

        homeCustomOverlay = FrameLayout(this).apply {
            visibility = View.GONE
            alpha = 0f
            elevation = dp(28).toFloat()
            isClickable = true
            isFocusable = false
            setOnClickListener { closeHomeCustomizationMenu() }
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        rootFrame.addView(homeCustomOverlay)

        appContextOverlay = FrameLayout(this).apply {
            visibility = View.GONE
            alpha = 0f
            elevation = dp(30).toFloat()
            isClickable = true
            isFocusable = false
            setOnClickListener { closeAnchoredAppMenu() }
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        rootFrame.addView(appContextOverlay)

        appInfoOverlay = FrameLayout(this).apply {
            visibility = View.GONE
            alpha = 0f
            elevation = dp(31).toFloat()
            isClickable = true
            isFocusable = false
            setOnClickListener { closeAppInfoModal() }
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        rootFrame.addView(appInfoOverlay)

        weatherOverlay = WeatherOverlayView(this).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
            elevation = dp(34).toFloat()
        }
        rootFrame.addView(weatherOverlay)

        newYearOverlay = NewYearOverlayView(this).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
            elevation = dp(40).toFloat()
            val uiPrefs = getSharedPreferences("openstation_ui", Context.MODE_PRIVATE)
            configure(
                uiPrefs.getBoolean("ny_enabled", false),
                uiPrefs.getInt("ny_snow_count", 70),
                uiPrefs.getBoolean("ny_garland", true)
            )
        }
        rootFrame.addView(newYearOverlay)

        companionStage = CompanionStage(this).apply {
            shortcuts = homeDock
            isFocusable = false
            isClickable = false
            elevation = dp(42).toFloat()
            outlineProvider = null
        }
        rootFrame.addView(companionStage, FrameLayout.LayoutParams(-1, -1))
        screensaverOverlay = SpatialScreensaverOverlay(
            this, rootFrame, bgLayerHost, clockButton, homeTimepiece, topBar,
            wLeftCol, wRightCol, homeDock, tvHeroMicroHint, companionStage, newYearOverlay,
            showAlice = { companionMode().patrol },
            onPatrolChanged = { syncCompanion() },
            onDismissRequested = {
                screensaverOverlay.close()
                if (!page0View.hasFocus()) focusPageControlDirect(currentPage)
                scheduleScreensaver()
            },
            prepareDetails = ::prepareSaverDetails,
            onRestored = {
                if (launcherResumed && !isDestroyed && !isFinishing) {
                    handler.removeCallbacks(widgetEqTickRunnable)
                    handler.post(widgetEqTickRunnable)
                }
            }
        )
        rootFrame.viewTreeObserver.addOnGlobalLayoutListener { syncCompanion() }
        setContentView(rootFrame)
        rootFrame.post { StationWaveCover.preload(applicationContext) }

        syncLayerFocusability()
        setPage(0, animate = false)
        clockButton.post {
            if (currentPage == 0 && !appsDrawerOpen && !homeCustomOpen && !appContextOpen && !appInfoOpen) {
                clockButton.requestFocus()
            }
        }
    }

    private fun prepareSaverDetails() {
        screensaverOverlay.updateWeather()
        screensaverOverlay.updateMusic(latestMusicSnap, homeCoverBitmap?.takeIf { !it.isRecycled })
    }

    // -----------------------------------------------------------------------------------------
    // SCREEN 0: Main clock and shortcuts
    // -----------------------------------------------------------------------------------------
    private fun buildScreen0Hero(): FrameLayout {
        val page = FrameLayout(this).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }

        homeTimepiece = HomeTimepiece(this)
        clockButton = FrameLayout(this).apply {
            contentDescription = "Часы. Нажмите ОК для вызова ассистента, удерживайте для выбора часов"
            SpatialUiKit.disableSystemHighlight(this)
            addView(homeTimepiece, FrameLayout.LayoutParams(-1, -1))
            isFocusable = true
            isClickable = true
            setOnFocusChangeListener { _, focused ->
                homeTimepiece.animate().alpha(if (focused) 1f else .68f).setDuration(150L).start()
            }
            setOnClickListener { triggerAlice() }
            setOnLongClickListener {
                handler.removeCallbacks(okLongPressRunnable)
                val alreadyFired = okLongPressFired
                okLongPressFired = true
                if (!alreadyFired && !homeCustomOpen) showClockPicker()
                true
            }
            layoutParams = FrameLayout.LayoutParams(dp(480), dp(272), Gravity.CENTER_HORIZONTAL or Gravity.TOP)
                .apply { topMargin = dp(18) }
        }
        page.addView(clockButton)

        // Keep space for widgets on either side of the clock.
        wLeftCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = FrameLayout.LayoutParams(
                dp(284),
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.START or Gravity.TOP
            ).apply {
                marginStart = dp(20)
                topMargin = dp(22)
            }
        }

        // Widget 1: Interactive Home Equalizer Console (Preset + Bass + 5 Frequency Bands)
        eqWidgetController = HomeEqWidgetController(
            context = this,
            onCyclePreset = { cycleEqPreset() },
            onBandsCommitted = { presetName, bands10, bass ->
                eqPreset = presetName
                eqBandsSynced = bands10.copyOf()
                bassBoostSynced = bass
                syncPills()
                val body = JSONObject()
                    .put("preset", presetName)
                    .put("bassBoost", bass)
                    .put("bands", JSONArray().apply { bands10.forEach { put(it.toDouble()) } })
                    .toString()
                postAsync("http://127.0.0.1:8080/api/audio/eq", body)
            },
            onNavigateOutUpOrDown = { dir ->
                if (dir > 0) {
                    if (::wBtCard.isInitialized && wBtCard.visibility == View.VISIBLE) {
                        wBtCard.requestFocus()
                    } else {
                        clockButton.requestFocus()
                    }
                    true
                } else {
                    clockButton.requestFocus()
                    true
                }
            }
        )
        val eqCard = eqWidgetController.buildView().apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(10)
            }
        }
        wLeftCol.addView(eqCard)

        // Widget 2: Bluetooth Speaker Quick Card
        wBtCard = makeWidgetCard { toggleBtFromWidget() }
        val btHeader = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        vWidgetBtDotBg = GradientDrawable().apply {
            shape = GradientDrawable.OVAL
            setColor(UiTokens.TEXT_MUTED)
        }
        val btDot = View(this).apply {
            background = vWidgetBtDotBg
            layoutParams = LinearLayout.LayoutParams(dp(8), dp(8)).apply { marginEnd = dp(8) }
        }
        val tvBtHead = TextView(this).apply {
            text = "BLUETOOTH КОЛОНКА"
            setTextColor(Color.parseColor("#C084FC"))
            textSize = 10f
            letterSpacing = 0.08f
            typeface = Typeface.DEFAULT_BOLD
            maxLines = 1
        }
        btHeader.addView(btDot)
        btHeader.addView(tvBtHead)
        tvWidgetBtState = TextView(this).apply {
            text = "Выключен · Нажмите для пары"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 11.5f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(4), 0, 0)
        }
        wBtCard.contentDescription = "Блютус"
        wBtCard.addView(btHeader)
        wBtCard.addView(tvWidgetBtState)
        wLeftCol.addView(wBtCard)
        page.addView(wLeftCol)

        wRightCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = FrameLayout.LayoutParams(
                dp(248),
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.END or Gravity.TOP
            ).apply {
                marginEnd = dp(20)
                topMargin = dp(22)
            }
        }

        // Widget 3: Weather Glass Card
        wWeatherCard = makeWidgetCard { showStationWeather() }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(10)
            }
        }
        tvWidgetWeatherCity = TextView(this).apply {
            text = "ПОГОДА СТАНЦИИ"
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 10f
            letterSpacing = 0.08f
            typeface = Typeface.DEFAULT_BOLD
            maxLines = 1
        }
        tvWidgetWeatherTemp = TextView(this).apply {
            text = "--°"
            setTextColor(Color.WHITE)
            textSize = 26f
            typeface = Typeface.create("sans-serif-light", Typeface.BOLD)
            setPadding(0, dp(2), 0, 0)
        }
        tvWidgetWeatherDesc = TextView(this).apply {
            text = "Синхронизация..."
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        wWeatherCard.contentDescription = "Погода"
        wWeatherCard.addView(tvWidgetWeatherCity)
        wWeatherCard.addView(tvWidgetWeatherTemp)
        wWeatherCard.addView(tvWidgetWeatherDesc)
        wRightCol.addView(wWeatherCard)

        // Widget 4: BLE Remote Finder Card
        wRemoteCard = makeWidgetCard {
            postAsync("http://127.0.0.1:8080/api/remote/find", "{}")
            Toast.makeText(this, "Отправлен BLE-сигнал поиска пульта", Toast.LENGTH_SHORT).show()
        }
        val tvRemHead = TextView(this).apply {
            text = "ПУЛЬТ YNDX · ПОИСК"
            setTextColor(Color.parseColor("#34D399"))
            textSize = 10f
            letterSpacing = 0.08f
            typeface = Typeface.DEFAULT_BOLD
            maxLines = 1
        }
        tvWidgetRemoteState = TextView(this).apply {
            text = "Нажмите — пульт запищит"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 11.5f
            maxLines = 1
            setPadding(0, dp(4), 0, 0)
        }
        wRemoteCard.contentDescription = "Найти пульт"
        wRemoteCard.addView(tvRemHead)
        wRemoteCard.addView(tvWidgetRemoteState)
        wRightCol.addView(wRemoteCard)
        page.addView(wRightCol)

        applyWidgetsVisibility()

        // Keep the walk along the bottom of the screen clear of the remote hints.
        tvHeroMicroHint = TextView(this).apply {
            text = SpriteIcons.makeInlineText(
                this@MainActivity,
                listOf(
                    R.drawable.ic_sp_arrow_left to " ",
                    R.drawable.ic_sp_arrow_right to "  экраны    ·    ↑  заставка    ·    ОК  Алиса    ·    удержать ОК  часы и обои"
                ),
                12
            )
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 12f
            letterSpacing = 0.04f
            setPadding(dp(10), dp(4), dp(10), dp(4))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#B3080F1D"))
                cornerRadius = dp(14).toFloat()
            }
            gravity = Gravity.CENTER
            isFocusable = false
            isClickable = false
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
            ).apply {
                bottomMargin = dp(121)
            }
        }
        page.addView(tvHeroMicroHint)

        homeDock = HomeAppDock(this,
            open = { pkg, key -> activeAppEntries.firstOrNull { it.pkg == pkg }?.let { launchApp(it, key) } },
            menu = { pkg, key ->
                handler.removeCallbacks(okLongPressRunnable)
                if (!appContextOpen && !okLongPressFired) {
                    okLongPressFired = true
                    activeAppEntries.firstOrNull { it.pkg == pkg }?.let { showAnchoredAppMenu(it, key) }
                }
            }
        )
        page.addView(homeDock, FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL))
        page.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> fitHomeDock() }

        return page
    }

    // -----------------------------------------------------------------------------------------
    // SCREEN 1: Media shortcuts for the classic player
    // -----------------------------------------------------------------------------------------
    private fun buildScreen1MediaApps(): ScrollView {
        val scroll = ScrollView(this).apply {
            isFillViewport = true
            isVerticalScrollBarEnabled = false
            clipToPadding = false
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        // The cover-art wash lives in the global background (musicAmbientLayer) so it also runs
        // under the header instead of ending in a hard seam below it.
        val stage = FrameLayout(this).apply {
            clipChildren = false
            clipToPadding = false
        }

        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(40), dp(6), dp(40), dp(18))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        stage.addView(col)

        // ===== Now playing: cover on the left, track + transport on the right =====
        val nowRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
        }
        val coverFrame = FrameLayout(this).apply {
            elevation = 0f
            outlineProvider = object : ViewOutlineProvider() {
                override fun getOutline(view: View, outline: Outline) {
                    outline.setRoundRect(0, 0, view.width, view.height, dp(22).toFloat())
                }
            }
            layoutParams = LinearLayout.LayoutParams(dp(236), dp(236)).apply { marginEnd = dp(34) }
        }
        ivHomeCover = ImageView(this).apply {
            setImageResource(R.drawable.cover_placeholder)
            scaleType = ImageView.ScaleType.FIT_XY
            SpatialUiKit.clipRounded(this, 22)
            layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        }
        viewHomeCoverBorder = View(this).apply {
            visibility = View.GONE
            background = GradientDrawable().apply {
                setColor(Color.TRANSPARENT)
                setStroke(dp(1), Color.parseColor("#33FFFFFF"))
                cornerRadius = dp(22).toFloat()
            }
            layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        }
        coverFrame.addView(ivHomeCover)
        coverFrame.addView(viewHomeCoverBorder)
        nowRow.addView(coverFrame)

        val metaCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val badgeRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        tvHomeSourceBadge = TextView(this).apply {
            text = "ЯНДЕКС МУЗЫКА"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 10.5f
            typeface = Typeface.DEFAULT_BOLD
            letterSpacing = 0.1f
            setPadding(dp(10), dp(3), dp(10), dp(3))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#26FFFFFF"))
                cornerRadius = dp(999).toFloat()
            }
        }
        tvHomeCodecBadge = TextView(this).apply {
            text = ""
            setTextColor(UiTokens.ACCENT)
            textSize = 10f
            typeface = Typeface.DEFAULT_BOLD
            visibility = View.GONE
            setPadding(dp(8), dp(3), dp(8), dp(3))
            background = GradientDrawable().apply {
                setColor(UiTokens.SELECTED)
                cornerRadius = dp(999).toFloat()
            }
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginStart = dp(6)
            }
        }
        tvHomeAuthBadge = TextView(this).apply {
            text = "Проверка входа..."
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginStart = dp(10)
            }
        }
        badgeRow.addView(tvHomeSourceBadge)
        badgeRow.addView(tvHomeCodecBadge)
        badgeRow.addView(tvHomeAuthBadge)
        metaCol.addView(badgeRow)

        tvHomeTrackTitle = TextView(this).apply {
            text = "Моя волна — поток музыки"
            setTextColor(Color.WHITE)
            textSize = 30f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(14), 0, 0)
        }
        tvHomeTrackArtist = TextView(this).apply {
            text = "Скажите «${LiveOrbState.effectiveName()}, включи музыку» или выберите подборку ниже"
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 14f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(6), 0, dp(16))
        }
        pbHomeTrack = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 1000
            progress = 0
            progressDrawable = getDrawable(R.drawable.bg_progress_gold)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(5))
        }
        tvHomeTrackTime = TextView(this).apply {
            text = "00:00 / 00:00"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 11f
            setShadowLayer(dp(4).toFloat(), 0f, dp(1).toFloat(), Color.parseColor("#CC000000"))
            setPadding(0, dp(5), 0, 0)
        }
        metaCol.addView(tvHomeTrackTitle)
        metaCol.addView(tvHomeTrackArtist)
        metaCol.addView(pbHomeTrack)
        metaCol.addView(tvHomeTrackTime)

        val ctrlRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(16) }
        }
        btnHomePrev = makeIconBtn(R.drawable.ic_prev, Color.WHITE) { sendMusicAction("PREV") }
        btnHomePlayPause = makeIconBtn(R.drawable.ic_play, Color.WHITE) { sendMusicAction("PLAY_PAUSE") }
        btnHomeNext = makeIconBtn(R.drawable.ic_next, Color.WHITE) { sendMusicAction("NEXT") }
        btnHomeLike = makeIconBtn(R.drawable.ic_heart_outline, null) { sendMusicAction("LIKE") }
        btnHomeShuffle = makeIconBtn(R.drawable.ic_shuffle, UiTokens.TEXT_SECONDARY) { sendMusicAction("SHUFFLE") }
        btnHomePrev.root.contentDescription = "Предыдущая запись"
        btnHomePlayPause.root.contentDescription = "Пауза или продолжить"
        btnHomeNext.root.contentDescription = "Следующая запись"
        btnHomeLike.root.contentDescription = "Мне нравится"
        btnHomeShuffle.root.contentDescription = "Перемешать"
        val transport = listOf(btnHomePrev to 52, btnHomePlayPause to 64, btnHomeNext to 52, btnHomeLike to 52, btnHomeShuffle to 52)
        for ((b, size) in transport) {
            b.root.layoutParams = LinearLayout.LayoutParams(dp(size), dp(size)).apply { marginEnd = dp(12) }
            (b.icon.layoutParams as? FrameLayout.LayoutParams)?.let {
                it.width = dp(if (size > 60) 26 else 20)
                it.height = it.width
            }
            ctrlRow.addView(b.root)
        }
        ctrlRow.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(0, 1, 1f) })
        btnHomeOpen = makeTextIconPill(R.drawable.ic_open_external, "Полный плеер", primary = false) {
            when (latestMusicSnap.sourceType) {
                "radio" -> launchRadio()
                "soundcloud" -> launchYandexMusic(provider = "soundcloud")
                "spotify" -> {
                    val tvSpotify = latestMusicSnap.currentTrack?.id?.startsWith("spotify_tv:") == true
                    if (tvSpotify && packageManager.appLaunchIntent("com.spotify.tv.android") != null) {
                        launchPackageName("com.spotify.tv.android")
                    } else {
                        launchYandexMusic(provider = "spotify")
                    }
                }
                "external" -> {
                    val pkg = latestMusicSnap.externalPackage
                    if (pkg.isNotBlank() && packageManager.appLaunchIntent(pkg) != null) {
                        launchPackageName(pkg)
                    } else {
                        launchYandexMusic()
                    }
                }
                else -> launchYandexMusic()
            }
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(40))
        }
        ctrlRow.addView(btnHomeOpen)
        metaCol.addView(ctrlRow)
        nowRow.addView(metaCol)
        col.addView(nowRow)

        // ===== Quick start: one-press mixes adapted to active/preferred provider =====
        col.addView(makeSectionTitle("Быстрый старт", R.drawable.ic_wave).apply {
            setPadding(dp(2), dp(30), 0, dp(10))
        })
        quickMixRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(76))
        }
        rebuildQuickMixRow(preferredMusicProvider)
        col.addView(quickMixRow)

        scroll.addView(stage)
        return scroll
    }

    private fun rebuildQuickMixRow(rawProvider: String) {
        if (!::quickMixRow.isInitialized) return
        val provider = MusicHomeDisplayPolicy.normalizeProvider(
            if (rawProvider == "external") preferredMusicProvider else rawProvider
        )
        if (provider == lastRenderedQuickProvider && quickMixRow.childCount > 0) return
        val focusedIdx = (0 until quickMixRow.childCount).indexOfFirst { quickMixRow.getChildAt(it).hasFocus() }
        lastRenderedQuickProvider = provider
        quickMixRow.removeAllViews()
        val player = { StationAudioService.instance?.musicPlayer }
        val quick = when (provider) {
            "spotify" -> listOf(
                QuickMix("Продолжить", "Spotify на станции", R.drawable.ic_play) {
                    StationAudioService.instance?.dispatchMusicAction("PLAY", service = "spotify")
                },
                QuickMix("Избранное", "Треки Spotify", R.drawable.ic_heart_filled) {
                    postAsync("http://127.0.0.1:8080/api/music/control", """{"action":"play_liked","service":"spotify","fromUi":true}""")
                },
                QuickMix("Каталог Spotify", "Полный плеер", R.drawable.ic_wave) {
                    launchYandexMusic(provider = "spotify")
                }
            )
            "soundcloud" -> listOf(
                QuickMix("Волна SC", "Подборка SoundCloud", R.drawable.ic_wave) {
                    postAsync("http://127.0.0.1:8080/api/music/soundcloud/command", """{"action":"play_wave"}""")
                },
                QuickMix("Лайки SC", "Ваши треки", R.drawable.ic_heart_filled) {
                    postAsync("http://127.0.0.1:8080/api/music/soundcloud/command", """{"action":"play_liked"}""")
                },
                QuickMix("SoundCloud", "Полный плеер", R.drawable.ic_chart) {
                    launchYandexMusic(provider = "soundcloud")
                }
            )
            "qobuz" -> listOf(
                QuickMix("Поток Qobuz", "Hi-Res подборка", R.drawable.ic_wave) {
                    postAsync("http://127.0.0.1:8080/api/music/qobuz/command", """{"action":"play_wave"}""")
                },
                QuickMix("Избранное", "Треки Qobuz", R.drawable.ic_heart_filled) {
                    postAsync("http://127.0.0.1:8080/api/music/qobuz/command", """{"action":"play_liked"}""")
                },
                QuickMix("Qobuz", "Полный плеер", R.drawable.ic_chart) {
                    launchYandexMusic(provider = "qobuz")
                }
            )
            "tidal" -> listOf(
                QuickMix("Поток Tidal", "Lossless подборка", R.drawable.ic_wave) {
                    postAsync("http://127.0.0.1:8080/api/music/tidal/command", """{"action":"play_wave"}""")
                },
                QuickMix("Избранное", "Треки Tidal", R.drawable.ic_heart_filled) {
                    postAsync("http://127.0.0.1:8080/api/music/tidal/command", """{"action":"play_liked"}""")
                },
                QuickMix("Tidal", "Полный плеер", R.drawable.ic_chart) {
                    launchYandexMusic(provider = "tidal")
                }
            )
            "radio" -> listOf(
                QuickMix("Включить радио", "Прямой эфир", R.drawable.ic_sp_antenna) {
                    postAsync("http://127.0.0.1:8080/api/radio/command", """{"action":"play"}""")
                },
                QuickMix("Поп", "Хиты и поп-музыка", R.drawable.ic_wave) {
                    postAsync("http://127.0.0.1:8080/api/radio/play", """{"genre":"Поп"}""")
                },
                QuickMix("Чилл", "Спокойный эфир", R.drawable.ic_chart) {
                    postAsync("http://127.0.0.1:8080/api/radio/play", """{"genre":"Чилл"}""")
                },
                QuickMix("Все станции", "Каталог радио", R.drawable.ic_open_external) { launchRadio() }
            )
            else -> listOf(
                QuickMix("Моя волна", "Под вас", R.drawable.ic_wave) { playWave("any") },
                QuickMix("Плейлист дня", "На сегодня", R.drawable.ic_chart) {
                    player()?.playExact("playlist_of_the_day", label = "Плейлист дня", openUiOnAuthNeeded = true) ?: launchYandexMusic()
                },
                QuickMix("Мне нравится", "Ваши лайки", R.drawable.ic_heart_filled) {
                    player()?.playLikedTracks() ?: launchYandexMusic()
                },
                QuickMix("Чарт", "Топ сейчас", R.drawable.ic_chart) {
                    player()?.playChartTracks() ?: launchYandexMusic()
                }
            )
        }
        quick.forEachIndexed { idx, q ->
            val tile = makeQuickMixTile(q)
            tile.layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f).apply {
                if (idx < quick.lastIndex) marginEnd = dp(10)
            }
            if (idx == 0) btnHomeWave = tile
            quickMixRow.addView(tile)
        }
        if (focusedIdx >= 0 && quickMixRow.childCount > 0) {
            quickMixRow.getChildAt(focusedIdx.coerceAtMost(quickMixRow.childCount - 1))?.requestFocus()
        }
    }

    private data class QuickMix(
        val title: String,
        val subtitle: String,
        val iconRes: Int,
        val onClick: () -> Unit
    )

    private fun playWave(mood: String) {
        val p = StationAudioService.instance?.musicPlayer
        if (p != null) {
            p.playMyWave(mood, "", openUiOnAuthNeeded = true)
        } else {
            sendMusicServiceCmd("play_my_wave")
        }
    }

    /** Coloured gradient tile for one-press mixes on the Music screen. */
    private fun makeQuickMixTile(q: QuickMix): LinearLayout {
        val tile = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(14), dp(8), dp(10), dp(8))
            UiTokens.surface(this)
            isFocusable = true
            isClickable = true
            SpatialUiKit.disableSystemHighlight(this)
            contentDescription = q.title
            setOnClickListener { q.onClick() }
        }
        tile.addView(ImageView(this).apply {
            val d = getDrawable(q.iconRes)?.mutate()
            d?.setTint(UiTokens.ACCENT)
            setImageDrawable(d)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(dp(18), dp(18))
        })
        tile.addView(TextView(this).apply {
            text = q.title
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 13f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(6), 0, 0)
        })
        tile.addView(TextView(this).apply {
            text = q.subtitle
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 10.5f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        })
        return tile
    }

    // -----------------------------------------------------------------------------------------
    // SCREEN 2: BORK × Duo Max Hardware Showcase + QR + Hardware Tiles + Android TV Settings
    // -----------------------------------------------------------------------------------------
    private fun buildScreen2StationSettings(): ScrollView {
        val scroll = object : ScrollView(this) {
            override fun computeScrollDeltaToGetChildRectOnScreen(rect: android.graphics.Rect): Int {
                val heroBottom = if (::stationCardTop.isInitialized) stationCardTop.bottom else dp(184)
                val firstRowFitsFromTop = rect.bottom + dp(8) <= height
                if (rect.top <= heroBottom + dp(68) && (rect.top <= heroBottom || firstRowFitsFromTop)) {
                    return -scrollY
                }
                // Keep the entire stroke above the TV edge, including while moving between rows.
                val padded = android.graphics.Rect(rect)
                if (rect.height() + dp(24) < height) {
                    padded.top = (rect.top - dp(8)).coerceAtLeast(0)
                    padded.bottom += dp(16)
                }
                return super.computeScrollDeltaToGetChildRectOnScreen(padded)
            }
        }.apply {
            isFillViewport = true
            isVerticalScrollBarEnabled = false
            clipChildren = true
            clipToPadding = true
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(26), dp(10), dp(26), dp(48))
        }

        stationCardTop = buildStationCard()
        col.addView(stationCardTop)

        // Below the card: applications on the left, plugins on the right
        val split = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        }
        val appsCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, STATION_APPS_WEIGHT).apply {
                marginEnd = dp(UiTokens.GAP)
            }
        }
        appsCol.addView(makeSectionTitle("Приложения", R.drawable.ic_yaos_apps).apply {
            setPadding(dp(2), dp(18), 0, dp(6))
        })
        appsGrid = GridLayout(this).apply {
            clipChildren = false
            clipToPadding = false
            columnCount = STATION_GRID_COLUMNS
            useDefaultMargins = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        }
        appsCol.addView(appsGrid)
        split.addView(appsCol)

        val pluginsCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f - STATION_APPS_WEIGHT)
        }
        pluginsCol.addView(makeSectionTitle("Плагины", R.drawable.ic_sp_bolt).apply {
            setPadding(dp(2), dp(12), 0, dp(4))
        })
        pluginsList = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            clipToPadding = false
        }
        pluginsCol.addView(pluginsList)
        split.addView(pluginsCol)
        col.addView(split)
        renderPluginsList(emptyList(), loading = true)
        refreshPluginsAsync()

        // Settings live in their own window; build the controls once so live state keeps updating.
        openStationSettingsPanel = buildOpenStationSettingsPanel()

        scroll.addView(col)
        return scroll
    }

    /** Station identity card: device render, live status, web-remote QR and the main actions. */
    private fun buildStationCard(): FrameLayout {
        val card = FrameLayout(this).apply {
            background = TvStage.face(0x0dffffff, dp(18).toFloat())
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(184))
        }
        card.outlineProvider = object : ViewOutlineProvider() {
            override fun getOutline(view: View, outline: Outline) {
                outline.setRoundRect(0, 0, view.width, view.height, dp(UiTokens.CARD_RADIUS.toInt()).toFloat())
            }
        }
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(14), dp(10), dp(20), dp(10))
        }
        card.addView(row, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        val deviceIv = ImageView(this).apply {
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(dp(136), ViewGroup.LayoutParams.MATCH_PARENT).apply {
                marginEnd = dp(14)
            }
        }
        stationDeviceIv = deviceIv
        row.addView(deviceIv)
        if (StationCapabilities.isStationOne) {
            deviceIv.setImageResource(R.drawable.sprite_alice_orb)
        } else thread(isDaemon = true) {
            val bmp = try {
                BitmapFactory.decodeResource(
                    resources,
                    R.drawable.sprite_station_hero,
                    BitmapFactory.Options().apply { inSampleSize = 2 }
                )
            } catch (_: Throwable) { null }
            if (bmp != null) {
                handler.post {
                    if (isFinishing || isDestroyed) {
                        bmp.recycle()
                        return@post
                    }
                    val old = stationHeroBitmap
                    stationHeroBitmap = bmp
                    deviceIv.setImageBitmap(bmp)
                    openStationSettingsPanel?.display(deviceIv.drawable, volumePct)
                    if (old != null && old !== bmp && !old.isRecycled) old.recycle()
                }
            }
        }

        val info = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
        }
        info.addView(TextView(this).apply {
            text = if (StationCapabilities.isStationOne) "Яндекс Станция" else "Яндекс Станция Макс"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 28f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        })
        tvStationTelemetry = TextView(this).apply {
            text = "Подключение…"
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 14f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(5), 0, 0)
        }
        info.addView(tvStationTelemetry)

        val actions = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(18) }
        }
        btnStationSettings = makeTextIconPill(R.drawable.ic_settings, "Настройки", primary = true, stationAction = true) {
            showOpenStationSettings()
        }.apply {
            id = View.generateViewId()
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(38)).apply {
                marginEnd = dp(10)
            }
        }
        btnStationSettings.contentDescription = "Настройки"
        actions.addView(btnStationSettings)
        btnSmartHome = makeTextIconPill(R.drawable.ic_home, "Умный дом", primary = false, stationAction = true) {
            startActivity(Intent(this, ZigbeeActivity::class.java))
        }.apply {
            id = View.generateViewId()
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(38)).apply {
                marginEnd = dp(10)
            }
        }
        actions.addView(btnSmartHome)
        btnOtaUpdate = TextView(this).apply {
            contentDescription = "Обновления"
            id = View.generateViewId()
            text = "Обновления"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 12f
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            setPadding(dp(14), 0, dp(14), 0)
            setBackgroundResource(R.drawable.bg_choice_tv)
            isFocusable = true
            isClickable = true
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(38))
            setOnClickListener { openOtaDialog() }
        }
        actions.addView(btnOtaUpdate)
        info.addView(actions)
        row.addView(info)

        // Web remote: big scannable QR with the address under it (clickable for a zoomed QR dialog)
        val qrCol = LinearLayout(this).apply {
            id = View.generateViewId()
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(8), dp(6), dp(8), dp(6))
            UiTokens.surface(this, clear = true)
            isFocusable = true
            isClickable = true
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            setOnClickListener { showWebRemoteQrModal() }
        }
        qrColCard = qrCol
        qrCol.contentDescription = "Подключить телефон"
        val qrFrame = FrameLayout(this).apply {
            setPadding(dp(6), dp(6), dp(6), dp(6))
            background = GradientDrawable().apply {
                setColor(UiTokens.TEXT_PRIMARY)
                cornerRadius = dp(14).toFloat()
            }
        }
        ivQr = ImageView(this).apply {
            layoutParams = FrameLayout.LayoutParams(dp(92), dp(92))
            scaleType = ImageView.ScaleType.FIT_CENTER
        }
        qrFrame.addView(ivQr)
        qrCol.addView(qrFrame)
        qrCol.addView(TextView(this).apply {
            text = "Веб-пульт"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 11.5f
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            setPadding(0, dp(5), 0, 0)
        })
        tvIpLine = TextView(this).apply {
            text = "127.0.0.1:8080"
            setTextColor(UiTokens.ACCENT)
            textSize = 10.5f
            gravity = Gravity.CENTER
            maxLines = 1
        }
        qrCol.addView(tvIpLine)
        row.addView(qrCol)

        btnStationSettings.nextFocusUpId = btnStationSettings.id
        btnStationSettings.nextFocusRightId = btnSmartHome.id
        btnSmartHome.nextFocusUpId = btnSmartHome.id
        btnSmartHome.nextFocusLeftId = btnStationSettings.id
        btnSmartHome.nextFocusRightId = btnOtaUpdate.id
        btnOtaUpdate.nextFocusUpId = btnOtaUpdate.id
        btnOtaUpdate.nextFocusLeftId = btnSmartHome.id
        btnOtaUpdate.nextFocusRightId = qrCol.id
        qrCol.nextFocusUpId = qrCol.id
        qrCol.nextFocusLeftId = btnOtaUpdate.id

        for (heroBtn in arrayOf<View>(btnStationSettings, btnSmartHome, btnOtaUpdate, qrCol)) {
            val prevFocusListener = heroBtn.onFocusChangeListener
            heroBtn.onFocusChangeListener = View.OnFocusChangeListener { v, hasFocus ->
                prevFocusListener?.onFocusChange(v, hasFocus)
                if (hasFocus && ::page2Scroll.isInitialized) {
                    page2Scroll.post { page2Scroll.smoothScrollTo(0, 0) }
                }
            }
        }
        return card
    }

    private fun showWebRemoteQrModal(settings: Boolean = false) {
        val ip = cachedLocalIp.takeIf { SetupAddress.isUsableIpv4(it) } ?: detectLocalIp(force = true)
        val suffix = if (settings) "/#settings" else ""
        val url = SetupAddress.webUrl(ip)?.plus(suffix)
        val panel = makeModalGlassPanel(440).apply {
            gravity = Gravity.CENTER_HORIZONTAL
        }
        panel.addView(TextView(this).apply {
            text = if (settings) "Настройки на телефоне" else "Веб-пульт OpenStation"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 20f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            gravity = Gravity.CENTER
        })
        panel.addView(TextView(this).apply {
            text = if (url != null) "Отсканируйте QR-код камерой телефона" else "Подключите станцию к Wi-Fi или Ethernet"
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 13f
            gravity = Gravity.CENTER
            setPadding(0, dp(4), 0, dp(16))
        })
        if (url != null) {
            val bigFrame = FrameLayout(this).apply {
                setPadding(dp(12), dp(12), dp(12), dp(12))
                background = GradientDrawable().apply {
                    setColor(UiTokens.TEXT_PRIMARY)
                    cornerRadius = dp(18).toFloat()
                }
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = dp(14)
                }
            }
            bigFrame.addView(ImageView(this).apply {
                layoutParams = FrameLayout.LayoutParams(dp(230), dp(230))
                scaleType = ImageView.ScaleType.FIT_CENTER
                setImageBitmap(QrGenerator.generateBitmap(url, 360))
            })
            panel.addView(bigFrame)
            panel.addView(TextView(this).apply {
                text = url
                setTextColor(UiTokens.ACCENT)
                textSize = 15.5f
                typeface = Typeface.DEFAULT_BOLD
                gravity = Gravity.CENTER
            })
            panel.addView(TextView(this).apply {
                text = "или http://${StationCapabilities.defaultHostname}.local:8080$suffix"
                setTextColor(UiTokens.TEXT_SECONDARY)
                textSize = 12f
                gravity = Gravity.CENTER
                setPadding(0, dp(3), 0, dp(16))
            })
        }
        val btnClose = makeTextIconPill(0, "Закрыть", primary = true) {
            closeHomeCustomizationMenu()
        }.apply {
            setPadding(dp(22), dp(8), dp(22), dp(8))
        }
        panel.addView(btnClose)
        presentOverlayModal(panel, btnClose)
    }

    private fun buildOpenStationSettingsPanel(): StationSettingsPage {
        val page = StationSettingsPage(this,
            onPhone = { showWebRemoteQrModal(settings = true) },
            onAndroid = { launchPackageName("com.android.tv.settings") },
        )
        fun entry(icon: Int, title: String, detail: String, value: String = "", click: () -> Unit): HwTileViews {
            val row = LinearLayout(this).apply {
                contentDescription = title
                isFocusable = true
                setOnClickListener { click() }
            }
            val image = ImageView(this).apply { setImageResource(icon) }
            val label = TextView(this).apply { text = value }
            page.addRow(row, image, label, detail)
            return HwTileViews(row, image, label)
        }
        tileRoute = entry(R.drawable.ic_hw_speaker, "Выход звука",
            if (StationCapabilities.isStationOne) "Динамики и HDMI" else "Динамики, HDMI и наушники") {
            val routes = StationCapabilities.audioRoutes
            val labels = mapOf("auto" to "Автоматически", "speakers" to "Динамики станции",
                "headphones" to "Наушники", "both" to "Динамики и наушники", "hdmi" to "Телевизор по HDMI")
            stationChoice("Выход звука", routes, labels, outputRoute) { applyOutputRoute(it) }
        }
        entry(R.drawable.ic_hw_wifi, "Подключить Wi-Fi", "Выбрать сеть или изменить подключение") {
            openSettingsIntent(Settings.ACTION_WIFI_SETTINGS, "com.android.tv.settings")
        }
        tileEq = entry(R.drawable.ic_hw_eq, "Эквалайзер", "Звучание музыки, фильмов и голоса") {
            val labels = mapOf("balanced" to "Баланс", "flat" to "Без обработки", "bass_boost" to "Больше баса",
                "vocal" to "Вокал", "night" to "Ночь", "rock" to "Рок", "electronic" to "Электронная музыка")
            stationChoice("Эквалайзер", StationCapabilities.eqPresets, labels, eqPreset) { applyEqPreset(it) }
        }
        val persona = entry(R.drawable.ic_sp_sparkle, "Имя и голос", "Обращение, голос и характер ассистента", LiveOrbState.effectiveName()) {
            showAssistantPersonaModal()
        }
        btnServicePersona = persona.root
        tvServicePersona = persona.label
        tileMute = entry(R.drawable.ic_hw_mic_on, "Микрофон", "Нажмите ОК, чтобы переключить микрофон") { toggleMute() }
        narratorTile = entry(R.drawable.ic_hw_speaker, "Озвучка меню",
            "Читает меню станции голосом Ирины. На главном экране нажмите «Назад» пять раз, чтобы включить или выключить озвучку.",
            if (MenuNarrator.enabled) "Включена" else "Выключена") { MenuNarrator.toggle() }
        echoGuardTile = entry(R.drawable.ic_sp_shield, "Защита от эха",
            "Помогает ассистенту не реагировать на собственный голос. ОК переключает защиту.") {
            saveConversation("echoGuard", !astEchoGuardState)
        }
        bargeInTile = entry(R.drawable.ic_wave, "Как прервать ответ",
            "На что ассистент реагирует, пока говорит") {
            if ("voiceBargeInMode" !in savingConversation) {
                stationChoice("Как прервать ответ", bargeOptions.keys.toList(), bargeOptions, astVoiceBargeInMode,
                    "В режиме «Любой фразой» разговоры на фоне могут прервать ответ.") {
                    saveConversation("voiceBargeInMode", it)
                }
            }
        }

        val remote = entry(R.drawable.ic_sp_gamepad, "Пульт", "Подключение и поиск пульта", remoteTileCaption()) {
            startActivity(Intent(this, RemoteSetupActivity::class.java))
        }
        tvServiceRemote = remote.label
        entry(R.drawable.ic_sp_dpad, "Жесты и кнопки", "Нажатия и удержания на пульте и станции") { showBlindControlsModal() }
        entry(R.drawable.ic_hw_tv, "Изображение на ТВ", "Границы картинки и частота экрана") {
            startActivity(Intent(this, DisplaySettingsActivity::class.java))
        }
        entry(R.drawable.ic_hw_wifi, "VPN", "Установленные клиенты, Маркет и настройки Android") {
            showVpnClients()
        }
        entry(R.drawable.ic_hw_keyboard, "Клавиатура", "Ввод текста с телефона") { showKeyboardModal() }
        entry(R.drawable.ic_hw_bluetooth, "Bluetooth", "Подключение аксессуаров к станции") { openTvAccessories() }
        entry(R.drawable.ic_home, "Главный экран", "Обои, виджеты и приложения") {
            settingsSubpage = true
            showHomeCustomizationMenu()
        }
        tileRing = entry(R.drawable.ic_hw_ring, "Подсветка", "Как светится кольцо станции") {
            val labels = mapOf("rainbow" to "Радуга", "solid" to "Один цвет", "breathe" to "Дыхание",
                "spinner" to "Круг", "spectrum" to "Спектр", "music" to "В такт музыке", "off" to "Выключить")
            stationChoice("Подсветка", StationCapabilities.ringModes, labels, ringMode) { applyRingMode(it) }
        }
        tileVis = entry(R.drawable.ic_wave, "Экран станции", "Рисунок на передней панели") {
            stationChoice("Экран станции", visualizerStyles.map { it.first }, visualizerStyles.toMap(),
                LiveOrbState.visualizerStyle) { setVisualizerStyle(it) }
        }
        if (!StationCapabilities.hasLedMatrix) page.removeLastRow()
        val timers = entry(R.drawable.ic_sp_timer, "Таймеры и будильники", "Добавление и управление", "Нет активных") {
            showTimersModal()
        }
        btnServiceTimers = timers.root
        tvServiceTimers = timers.label
        tileCec = entry(R.drawable.ic_hw_tv, "Телевизор", "Управление питанием по HDMI-CEC") {
            stationChoice("Телевизор", listOf("wake", "standby"),
                mapOf("wake" to "Включить телевизор", "standby" to "Выключить телевизор"), "",
                "Команда будет отправлена через HDMI-CEC") { sendCec(it) }
        }
        entry(R.drawable.ic_sp_download, "Обновления", "Проверка и установка прошивки") { openOtaDialog() }
        entry(R.drawable.ic_hw_info, "О станции", "Версия прошивки и приложения") {
            showTrackedDialog(AlertDialog.Builder(this).setTitle(StationCapabilities.editionName)
                .setMessage("Прошивка  $fwVer\nЛаунчер  ${BuildConfig.VERSION_NAME}\nГромкость  $volumePct%")
                .setPositiveButton("Закрыть", null))
        }
        entry(R.drawable.ic_sp_sparkle, "Мастер настройки", "Сеть, пульт, голос и музыка") { openSetupWizard(manual = true) }
        entry(R.drawable.ic_settings, "Сброс настроек", "Выберите разделы перед сбросом") { showSelectiveResetModal() }
        return page
    }

    private fun saveConversation(key: String, value: Any) {
        if (settingsReadFailed || !daemonOnline || configWrites.isShutdown) {
            Toast.makeText(this, "Подождите, пока станция загрузит настройки", Toast.LENGTH_SHORT).show()
            return
        }
        if (!savingConversation.add(key)) return
        syncConversation()
        val patch = JSONObject().put("assistant", JSONObject().put(key, value))
        configWrites.execute {
            val reply = postStationApi("/api/config", patch, timeoutMs = 4000)
            val saved = reply?.optJSONObject("config")?.optJSONObject("assistant")?.opt(key)
            handler.post {
                if (isFinishing || isDestroyed) return@post
                savingConversation.remove(key)
                conversationRevision++
                if (saved == value) {
                    if (key == "echoGuard") astEchoGuardState = saved == true
                    else astVoiceBargeInMode = saved.toString()
                } else {
                    Toast.makeText(this, "Станция не подтвердила настройку. Проверяем ещё раз.", Toast.LENGTH_SHORT).show()
                }
                syncConversation()
                pollDaemonStatus()
            }
        }
    }

    private fun syncConversation() {
        if (!::bargeInTile.isInitialized) return
        fun status(tile: HwTileViews, key: String, value: String) {
            val text = when {
                key in savingConversation -> "Сохраняем…"
                settingsReadFailed -> "Настройки недоступны"
                !daemonOnline -> "Подключение…"
                else -> value
            }
            if (tile.label.text != text) tile.label.text = text
        }
        status(echoGuardTile, "echoGuard", if (astEchoGuardState) "Включена" else "Выключена")
        status(bargeInTile, "voiceBargeInMode", bargeOptions[astVoiceBargeInMode].orEmpty())
    }

    private fun stationChoice(title: String, ids: List<String>, labels: Map<String, String>, current: String,
                              subtitle: String = "Выберите вариант кнопкой ОК", apply: (String) -> Unit) {
        if (ids.isEmpty() || isFinishing || isDestroyed) return
        val anchor = currentFocus
        val picker = tvOptionPicker(title, subtitle, ids.map { labels[it] ?: it }, ids.indexOf(current)) { index ->
            ids.getOrNull(index)?.takeIf { it != current }?.let(apply)
        }
        activeDialogs.add(picker)
        picker.setOnDismissListener {
            activeDialogs.remove(picker)
            if (!isFinishing && !isDestroyed && anchor?.isShown == true) anchor.requestFocus()
        }
        picker.show()
        MenuNarrator.dialog(picker)
    }

    private var vpnLoading = false

    private fun showVpnClients() {
        if (vpnLoading || isFinishing || isDestroyed) return
        val anchor = currentFocus
        vpnLoading = true
        appLoadExecutor.execute {
            val menu = VpnClients.inspect(applicationContext)
            runOnUiThread {
                vpnLoading = false
                if (!launcherResumed || isFinishing || isDestroyed || !hasWindowFocus() ||
                    (anchor != null && !anchor.isShown)) return@runOnUiThread
                stationChoice("VPN", menu.entries.keys.toList(), menu.entries, "", menu.description) { id ->
                    when (id) {
                        VpnClients.MARKET -> startActivity(Intent(this, MarketActivity::class.java)
                            .setAction(MarketActivity.VPN_CATALOG))
                        VpnClients.SETTINGS -> try {
                            startActivity(Intent(android.provider.Settings.ACTION_VPN_SETTINGS))
                        } catch (_: RuntimeException) {
                            Toast.makeText(this, "Настройки VPN недоступны на этом устройстве", Toast.LENGTH_SHORT).show()
                        }
                        else -> launchPackageName(id)
                    }
                }
            }
        }
    }

    private fun showSelectiveResetModal() {
        val panel = makeModalGlassPanel(720)
        panel.addView(TextView(this).apply {
            text = "СБРОС НАСТРОЕК ПО РАЗДЕЛАМ"
            setTextColor(Color.WHITE)
            textSize = 17.5f
            letterSpacing = 0.05f
            typeface = Typeface.DEFAULT_BOLD
        })
        panel.addView(TextView(this).apply {
            text = "Отметьте разделы, которые нужно вернуть к стандартным настройкам ${StationCapabilities.editionName}, не затрагивая остальные параметры."
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11.5f
            setPadding(0, dp(2), 0, dp(10))
        })

        val categories = listOf(
            "assistant" to "Ассистент и голос",
            "audio" to "Звук и микрофоны",
            "led_ring" to "LED-кольцо",
            "led_screen" to (if (StationCapabilities.hasLedMatrix) "Экранчик и ночь" else "Ночной режим"),
            "music" to "Музыка",
            "input" to "Кнопки и пульт",
            "alarms" to "Будильники и таймеры",
            "smart_home" to "Умный дом",
            "plugins" to "Плагины и персонажи",
            "network" to "Сеть и город"
        )
        val selected = LinkedHashSet<String>()
        val pillMap = LinkedHashMap<String, TextView>()
        var keepSecrets = true
        lateinit var keepPill: TextView
        lateinit var btnApply: LinearLayout
        lateinit var btnAll: LinearLayout
        var saving = false

        fun refreshPills() {
            pillMap.forEach { (id, tv) ->
                val on = selected.contains(id)
                tv.isSelected = on
                tv.text = (if (on) "✓ " else "○ ") + categories.first { it.first == id }.second
                tv.contentDescription = tv.text
                tv.setTextColor(Color.parseColor(if (on) "#90D1FF" else "#E2E8F0"))
            }
            keepPill.isSelected = keepSecrets
            keepPill.text = (if (keepSecrets) "✓ " else "") + "Сохранить API-ключи и вход в аккаунты"
            keepPill.setTextColor(Color.parseColor(if (keepSecrets) "#90D1FF" else "#E2E8F0"))
            keepPill.contentDescription = keepPill.text
            btnApply.isEnabled = !saving && selected.isNotEmpty()
            btnApply.isFocusable = btnApply.isEnabled
            btnApply.alpha = if (btnApply.isEnabled) 1f else 0.46f
            val allLabel = if (selected.size == categories.size) "Снять выбор" else "Выбрать все"
            (btnAll.getChildAt(btnAll.childCount - 1) as TextView).text = allLabel
            btnAll.contentDescription = allLabel
        }

        panel.addView(makeModalSubHeading("Категории для сброса"))
        val pills = ArrayList<TextView>()
        categories.forEach { (id, label) ->
            val pill = makeModalChoicePill("✓ $label", false) {
                if (saving) return@makeModalChoicePill
                if (selected.contains(id)) selected.remove(id) else selected.add(id)
                refreshPills()
            }
            pillMap[id] = pill
            pills.add(pill)
        }
        val rows = ArrayList<LinearLayout>()
        addWrappedModalPills(pills, dp(720) - dp(44), rows)
        rows.forEach { panel.addView(it) }

        panel.addView(makeModalSubHeading("Ключи и авторизация"))
        keepPill = makeModalChoicePill("Сохранить API-ключи и вход в аккаунты", true) {
            if (saving) return@makeModalChoicePill
            keepSecrets = !keepSecrets
            refreshPills()
        }
        panel.addView(LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(keepPill)
        })
        val footer = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(16) }
        }
        btnAll = makeTextIconPill(R.drawable.ic_sp_check, "Выбрать все", primary = false) {
            if (saving) return@makeTextIconPill
            if (selected.size == categories.size) selected.clear()
            else categories.forEach { selected.add(it.first) }
            refreshPills()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36)).apply {
                marginEnd = dp(10)
            }
        }
        btnApply = makeTextIconPill(R.drawable.ic_refresh, "Сбросить выбранное", primary = true) {
            if (selected.isEmpty() || saving) return@makeTextIconPill
            val requested = selected.toSet()
            val names = categories.filter { it.first in requested }.joinToString(", ") { it.second }
            val auth = if (keepSecrets) "Ключи и вход в аккаунты сохранятся."
                else "Ключи и данные входа выбранных разделов будут удалены."
            val payload = JSONObject().put("sections", JSONArray(requested)).put("keepSecrets", keepSecrets)
            val dialog = showTrackedDialog(
                AlertDialog.Builder(this)
                    .setTitle("Сбросить выбранные настройки?")
                    .setMessage("$names.\n\n$auth Отменить сброс нельзя.")
                    .setNegativeButton("Отмена", null)
                    .setPositiveButton("Сбросить") { _, _ ->
                        saving = true
                        refreshPills()
                        thread(name = "ResetSections", isDaemon = true) {
                            val result = postStationApi("/api/config/reset", payload)
                            val applied = result?.optJSONArray("resetSections") ?: JSONArray()
                            val ok = result?.optBoolean("ok") == true &&
                                (0 until applied.length()).map { applied.optString(it) }.toSet() == requested
                            handler.post {
                                if (isFinishing || isDestroyed) return@post
                                saving = false
                                val message = if (ok) "Настройки сброшены. Разделов — ${requested.size}."
                                    else "Станция не подтвердила сброс. Проверьте настройки перед повтором."
                                Toast.makeText(this, message, Toast.LENGTH_LONG).show()
                                if (panel.isShown) {
                                    if (ok) closeHomeCustomizationMenu() else refreshPills()
                                }
                            }
                        }
                    }
            )
            dialog?.getButton(AlertDialog.BUTTON_NEGATIVE)?.requestFocus()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36)).apply {
                marginEnd = dp(10)
            }
        }
        val btnBack = makeTextIconPill(R.drawable.ic_sp_arrow_left, "Назад", primary = false) {
            showOpenStationSettings()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36))
        }
        refreshPills()
        footer.addView(btnAll)
        footer.addView(btnApply)
        footer.addView(btnBack)
        panel.addView(footer)
        presentOverlayModal(panel, pills.firstOrNull() ?: btnApply)
    }

    private fun showOpenStationSettings() {
        val page = openStationSettingsPanel ?: return
        val returning = settingsSubpage
        val anchor = if (returning) page.anchor ?: tileRoute.root else tileRoute.root
        settingsSubpage = false
        timersScreenRef = null
        if (!homeCustomOpen) overlayReturnFocus = currentFocus
        homeCustomOverlay.animate().cancel()
        homeCustomOverlay.removeAllViews()
        homeCustomOverlay.addView(page, FrameLayout.LayoutParams(-1, -1))
        homeCustomOpen = true
        homeCustomOverlay.visibility = View.VISIBLE
        homeCustomOverlay.alpha = 1f
        syncLayerFocusability()
        syncServiceChips()
        syncPills()
        anchor.requestFocus()
        if (hdmiRenderAllowed) page.enter(returning)
        page.post { if (page.isShown && !page.hasFocus()) anchor.requestFocus() }
    }

    // -----------------------------------------------------------------------------------------
    // PLUGINS PANEL (Station screen, right column) — talks to openstationd /api/plugins
    // -----------------------------------------------------------------------------------------
    private data class PluginItem(
        val id: String,
        val name: String,
        val category: String,
        val description: String,
        val enabled: Boolean,
        val lastError: String,
        val actions: List<Pair<String, String>>
    )

    private fun refreshPluginsAsync(afterAction: Boolean = false) {
        if (pluginsFetching) {
            // A change made during the request needs a fresh result, rapid page switches don't.
            if (afterAction) pluginsReloadPending = true
            return
        }
        pluginsFetching = true
        thread(name = "PluginsFetch", isDaemon = true) {
            val items = try {
                val conn = (URL("http://127.0.0.1:8080/api/plugins").openConnection() as HttpURLConnection).apply {
                    connectTimeout = 1500
                    readTimeout = 4000
                }
                val body = try {
                    conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
                } finally {
                    conn.disconnect()
                }
                val arr = JSONObject(body).optJSONArray("plugins") ?: JSONArray()
                (0 until arr.length()).mapNotNull { i ->
                    val o = arr.optJSONObject(i) ?: return@mapNotNull null
                    val acts = o.optJSONArray("actions") ?: JSONArray()
                    PluginItem(
                        id = o.optString("id"),
                        name = o.optString("name", o.optString("id")),
                        category = o.optString("category"),
                        description = o.optString("description"),
                        enabled = o.optBoolean("enabled", false),
                        lastError = o.optString("lastError"),
                        actions = (0 until acts.length()).mapNotNull action@ { j ->
                            val a = acts.optJSONObject(j) ?: return@action null
                            a.optString("id") to a.optString("label", a.optString("id"))
                        }
                    )
                }.filter { it.id.isNotBlank() }
            } catch (_: Throwable) {
                null
            }
            handler.post {
                pluginsFetching = false
                if (isFinishing || isDestroyed) return@post
                if (pluginsReloadPending) {
                    pluginsReloadPending = false
                    refreshPluginsAsync()
                    return@post
                }
                if (items == null) renderPluginsList(emptyList(), loading = false, offline = true)
                else renderPluginsList(items, loading = false)
            }
        }
    }

    private fun renderPluginsList(items: List<PluginItem>, loading: Boolean, offline: Boolean = false) {
        val list = pluginsList ?: return
        if (!loading && displayedPlugins == items && pluginsOffline == offline) return
        displayedPlugins = if (loading) null else items
        pluginsOffline = offline
        pluginItemsById.clear()
        items.forEach { pluginItemsById[it.id] = it }
        val focusedId = (currentFocus?.tag as? String)?.removePrefix("plugin:")
        list.removeAllViews()
        if (items.isEmpty()) {
            list.addView(TextView(this).apply {
                text = when {
                    loading -> "Загрузка плагинов..."
                    offline -> "Служба openstationd недоступна"
                    else -> "Откройте «Дополнения» в веб-панели, чтобы установить плагин."
                }
                setTextColor(UiTokens.TEXT_MUTED)
                textSize = 11.5f
                setPadding(dp(16), dp(14), dp(16), dp(14))
                UiTokens.surface(this)
            })
            return
        }
        for ((idx, p) in items.withIndex()) {
            val row = makePluginRow(p)
            row.layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(50)).apply {
                bottomMargin = dp(6)
            }
            if (idx == 0) {
                row.nextFocusUpId = when {
                    ::qrColCard.isInitialized -> qrColCard.id
                    ::btnOtaUpdate.isInitialized -> btnOtaUpdate.id
                    else -> View.NO_ID
                }
            }
            list.addView(row)
            if (p.id == focusedId) row.requestFocus()
        }
        val enabled = items.count { it.enabled }
        list.addView(TextView(this).apply {
            text = "Включено $enabled из ${items.size}\n" +
                "OK — вкл/выкл · удерживайте OK — действия\n" +
                "Каталог плагинов — веб-пульт, раздел «Плагины»"
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 10.5f
            setLineSpacing(dp(2).toFloat(), 1f)
            setPadding(dp(4), dp(2), 0, dp(12))
        })
    }

    private fun makePluginRow(p: PluginItem): LinearLayout {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(10), dp(6), dp(12), dp(6))
            tag = "plugin:${p.id}"
            UiTokens.surface(this)
            isFocusable = true
            isClickable = true
            contentDescription = p.name
            setOnClickListener { togglePlugin(p) }
        }
        // Use the plugin category as a visual shortcut.
        row.addView(FrameLayout(this).apply {
            background = GradientDrawable().apply {
                setColor(if (p.enabled) Color.parseColor("#1F9CDBBF") else Color.parseColor("#10FFFFFF"))
                cornerRadius = dp(6).toFloat()
            }
            layoutParams = LinearLayout.LayoutParams(dp(32), dp(32)).apply { marginEnd = dp(10) }
            addView(ImageView(this@MainActivity).apply {
                setImageResource(when (p.category.lowercase()) {
                    "audio", "аудио" -> R.drawable.ic_hw_eq
                    "music", "музыка" -> R.drawable.ic_sp_note
                    "system", "система" -> R.drawable.ic_hw_chip
                    "ассистент", "assistant" -> R.drawable.ic_wave
                    "безопасность", "security" -> R.drawable.ic_sp_shield
                    "оформление", "display" -> R.drawable.ic_hw_display
                    else -> R.drawable.ic_sp_bolt
                })
                setColorFilter(if (p.enabled) UiTokens.ACTIVE else UiTokens.TEXT_MUTED, PorterDuff.Mode.SRC_IN)
                scaleType = ImageView.ScaleType.FIT_CENTER
                layoutParams = FrameLayout.LayoutParams(dp(16), dp(16), Gravity.CENTER)
            })
        })
        val textCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        textCol.addView(TextView(this).apply {
            text = p.name
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 12.5f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        })
        textCol.addView(TextView(this).apply {
            text = when {
                p.lastError.isNotBlank() -> "Ошибка: ${p.lastError}"
                p.category.equals("audio", ignoreCase = true) -> "Аудио"
                p.category.equals("music", ignoreCase = true) -> "Музыка"
                p.category.equals("system", ignoreCase = true) -> "Система"
                p.category.isNotBlank() -> p.category
                else -> "Плагин"
            }
            setTextColor(if (p.lastError.isNotBlank()) Color.parseColor("#FCA5A5") else UiTokens.TEXT_MUTED)
            textSize = 10.5f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(2), 0, 0)
        })
        row.addView(textCol)
        row.addView(TextView(this).apply {
            text = if (p.enabled) "Вкл" else "Выкл"
            setTextColor(if (p.enabled) UiTokens.ACTIVE else UiTokens.TEXT_MUTED)
            textSize = 11f
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            setPadding(dp(6), dp(4), dp(2), dp(4))
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginStart = dp(8)
            }
        })
        return row
    }

    private fun postStationApi(path: String, body: JSONObject, timeoutMs: Int = 30000): JSONObject? {
        return try {
            val conn = (URL("http://127.0.0.1:8080$path").openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                connectTimeout = 1500
                readTimeout = timeoutMs
                setRequestProperty("Content-Type", "application/json")
            }
            conn.outputStream.use { it.write(body.toString().toByteArray(Charsets.UTF_8)) }
            val stream = if (conn.responseCode in 200..299) conn.inputStream else conn.errorStream
            val text = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() }.orEmpty()
            conn.disconnect()
            JSONObject(text)
        } catch (_: Throwable) {
            null
        }
    }

    private fun togglePlugin(p: PluginItem) {
        thread(name = "PluginToggle", isDaemon = true) {
            val res = postStationApi("/api/plugins/toggle", JSONObject().put("id", p.id).put("enabled", !p.enabled))
            handler.post {
                if (res == null || !res.optBoolean("ok", false)) {
                    Toast.makeText(this, "Не удалось переключить «${p.name}»: ${res?.optString("error") ?: "нет связи"}", Toast.LENGTH_SHORT).show()
                } else {
                    Toast.makeText(this, "«${p.name}» ${if (!p.enabled) "включён" else "выключен"}", Toast.LENGTH_SHORT).show()
                }
                refreshPluginsAsync(afterAction = true)
            }
        }
    }

    private fun showPluginDetails(p: PluginItem) {
        val panel = makeModalGlassPanel(640)
        panel.addView(TextView(this).apply {
            text = p.name
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 19f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
        })
        if (p.description.isNotBlank()) {
            panel.addView(TextView(this).apply {
                text = p.description
                setTextColor(UiTokens.TEXT_MUTED)
                textSize = 11.5f
                setPadding(0, dp(4), 0, dp(10))
            })
        }
        var first: View? = null
        val toggle = makeModalChoicePill(if (p.enabled) "Выключить плагин" else "Включить плагин", !p.enabled) {
            closeHomeCustomizationMenu()
            togglePlugin(p)
        }
        panel.addView(toggle)
        first = toggle
        if (p.actions.isNotEmpty()) {
            panel.addView(makeModalSubHeading("Действия"))
            for ((aid, label) in p.actions) {
                panel.addView(makeModalChoicePill(label, false) {
                    closeHomeCustomizationMenu()
                    thread(name = "PluginAction", isDaemon = true) {
                        val res = postStationApi("/api/plugins/action", JSONObject().put("id", p.id).put("actionId", aid))
                        handler.post {
                            val ok = res?.optBoolean("ok", false) == true
                            val msg = res?.optString("message").takeUnless { it.isNullOrBlank() }
                                ?: res?.optString("error").takeUnless { it.isNullOrBlank() }
                                ?: if (ok) "Готово" else "Нет связи с openstationd"
                            Toast.makeText(this, "$label: $msg", Toast.LENGTH_LONG).show()
                            refreshPluginsAsync(afterAction = true)
                        }
                    }
                })
            }
        }
        presentOverlayModal(panel, first)
    }

    private fun switchToPage(targetPage: Int) {
        setPage(targetPage, animate = true)
    }

    private fun updatePageTabs(active: Int) {
        val secondary = if (active == 0) View.INVISIBLE else View.VISIBLE
        tvTopClock.visibility = secondary
        tvTopDate.visibility = secondary
        syncWeatherHeader()
        updateStatusVisibility()
        for ((page, tv) in pageTabViews) {
            TvStage.tab(tv, active == page)
        }
    }

    private fun updateStatusVisibility() {
        tvStatusLine.visibility = if (currentPage != 0 || daemonAvailability.showWarning || settingsReadFailed)
            View.VISIBLE else View.INVISIBLE
    }

    private fun setPage(targetIdx: Int, animate: Boolean) {
        if (targetIdx == 1 && currentPage == 0 && animate && launcherResumed &&
            !getSharedPreferences("music_tv", MODE_PRIVATE).getBoolean("classic",false)) {
            openMusicPlayer(slide = true)
            return
        }
        val clamped = targetIdx.coerceIn(0, 2)
        val prevPage = currentPage
        if (clamped != prevPage && reorderingPkg != null) {
            exitReorderMode(showToast = false)
        }
        currentPage = clamped
        updatePageTabs(clamped)
        companionStage.transition(clamped, when (clamped) {
            2 -> appsGrid.getChildAt(STATION_GRID_COLUMNS - 1) ?: appsGrid
            1 -> btnHomeOpen
            else -> tvHeroMicroHint
        })

        // Drop the old end-listener first: cancel() would fire it and snap to the new page mid-slide
        pageAnimator?.removeAllListeners()
        pageAnimator?.removeAllUpdateListeners()
        pageAnimator?.cancel()
        pageAnimator = null

        if (clamped == 1) {
            renderMusicSnapshot(latestMusicSnap, forceViews = true)
        } else if (clamped == 2) {
            if (::page2Scroll.isInitialized) page2Scroll.scrollTo(0, 0)
            refreshPluginsAsync()
            updateClock()
            updateNetworkHeader(cachedLocalIp)
            syncPills()
        }

        val startPos = currentPagePos
        val targetPos = HomePageOrder.position(clamped).toFloat()
        val slideMs = if (hdmiRenderAllowed && animate && TvStage.motionEnabled(rootFrame))
            TvMotion.slideDuration(startPos, targetPos) else 0L

        // Keep only pages crossed by this slide. A reversal can start between two pages.
        for (index in 0..2) {
            val page = pageView(index)
            if (index == clamped || slideMs > 0L &&
                TvMotion.crossesPage(HomePageOrder.position(index), startPos, targetPos)) {
                page.visibility = View.VISIBLE
            }
            page.descendantFocusability = if (index == clamped) ViewGroup.FOCUS_AFTER_DESCENDANTS
                else ViewGroup.FOCUS_BLOCK_DESCENDANTS
        }

        // Move focus before hiding the outgoing page.
        if (clamped != prevPage) {
            focusInitialControlOnPage(clamped, immediate = true)
        }

        if (slideMs == 0L) {
            currentPagePos = targetPos
            applyPageVisuals(currentPagePos)
            if (clamped == prevPage) focusInitialControlOnPage(clamped, immediate = true)
            finalizePageVisibility()
            return
        }

        pageAnimator = ValueAnimator.ofFloat(0f, 1f).apply {
            duration = slideMs
            interpolator = easeOutCubic
            addUpdateListener { anim ->
                currentPagePos = startPos + (targetPos - startPos) * anim.animatedFraction
                applyPageVisuals(currentPagePos)
            }
            addListener(object : AnimatorListenerAdapter() {
                override fun onAnimationEnd(animation: Animator) {
                    pageAnimator = null
                    currentPagePos = targetPos
                    applyPageVisuals(currentPagePos)
                    finalizePageVisibility()
                    // A second D-pad press may already have selected a different tile during the slide.
                    if (!pageView(currentPage).hasFocus() && !weatherOverlay.hasFocus()) {
                        focusInitialControlOnPage(currentPage, immediate = true)
                    }
                }
            })
        }
        pageAnimator?.start()
    }

    private fun pageView(page: Int): ViewGroup = when (page) {
        1 -> page1Scroll
        2 -> page2Scroll
        else -> page0View
    }

    private fun finalizePageVisibility() {
        for (idx in 0..2) {
            val v = pageView(idx)
            val active = (idx == currentPage)
            v.visibility = if (active) View.VISIBLE else View.INVISIBLE
            v.descendantFocusability = if (active) ViewGroup.FOCUS_AFTER_DESCENDANTS else ViewGroup.FOCUS_BLOCK_DESCENDANTS
        }
        syncLayerFocusability()
    }

    private fun focusPageControlDirect(idx: Int) {
        if (appsDrawerOpen || homeCustomOpen || appContextOpen || appInfoOpen) return
        when (idx) {
            0 -> if (::clockButton.isInitialized) clockButton.requestFocus()
            1 -> if (::btnHomePlayPause.isInitialized) btnHomePlayPause.root.requestFocus()
            2 -> {
                val firstApp = if (::appsGrid.isInitialized && appsGrid.childCount > 0) appsGrid.getChildAt(0) else null
                when {
                    firstApp != null -> firstApp.requestFocus()
                    ::btnStationSettings.isInitialized -> btnStationSettings.requestFocus()
                }
            }
        }
    }

    private fun focusInitialControlOnPage(idx: Int, immediate: Boolean = false) {
        if (immediate) {
            focusPageControlDirect(idx)
        } else {
            handler.post {
                focusPageControlDirect(idx)
            }
        }
    }

    private fun applyPageVisuals(pagePos: Float) {
        val w = (if (rootFrame.width > 0) rootFrame.width else resources.displayMetrics.widthPixels)
            .coerceAtLeast(1).toFloat()
        // One integer edge for both pages, including reversals. The parent clips the
        // translated backgrounds at the viewport; each pixel has just one backdrop.
        val shift = ((pagePos - 1f).coerceIn(0f, 1f) * w).roundToInt().toFloat()
        val edge = w - shift
        page0View.translationX = if (pagePos >= 1f) -shift else (1f - pagePos) * w
        page1Scroll.translationX = (0f - pagePos) * w
        page2Scroll.translationX = if (pagePos >= 1f) edge else (2f - pagePos) * w

        if (::musicAmbientLayer.isInitialized) {
            val ambient = (1f - pagePos).coerceIn(0f, 1f)
            musicAmbientLayer.alpha = ambient
            musicAmbientLayer.visibility = if (ambient > 0.005f) View.VISIBLE else View.INVISIBLE
        }
        stationBackdrop.translationX = edge
        stationBackdrop.visibility = if (shift > 0f) View.VISIBLE else View.INVISIBLE
        ivBg.translationX = -shift
        scrimView.translationX = -shift
        val wallpaper = if (edge > 0f) View.VISIBLE else View.INVISIBLE
        ivBg.visibility = wallpaper
        scrimView.visibility = wallpaper
    }

    // -----------------------------------------------------------------------------------------
    // REUSABLE UI FACTORIES
    // -----------------------------------------------------------------------------------------
    private fun makeSectionTitle(label: String, iconRes: Int): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(2), 0, 0, dp(8))
        val iv = ImageView(this@MainActivity).apply {
            val d = getDrawable(iconRes)?.mutate()
            d?.setTint(UiTokens.TEXT_SECTION)
            setImageDrawable(d)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(dp(14), dp(14)).apply {
                marginEnd = dp(8)
            }
        }
        val tv = TextView(this@MainActivity).apply {
            text = label.uppercase(Locale.getDefault())
            setTextColor(UiTokens.TEXT_SECTION)
            textSize = 11f
            letterSpacing = 0.1f
            typeface = Typeface.DEFAULT_BOLD
        }
        addView(iv)
        addView(tv)
    }

    private fun visibleGridColumns(): Int = if (appsDrawerOpen) APP_GRID_COLUMNS else STATION_GRID_COLUMNS

    private fun appsWord(n: Int): String {
        val m100 = n % 100
        val m10 = n % 10
        return when {
            m100 in 11..14 -> "приложений"
            m10 == 1 -> "приложение"
            m10 in 2..4 -> "приложения"
            else -> "приложений"
        }
    }

    private fun makeIconBtn(iconRes: Int, tintColor: Int?, onClick: () -> Unit): IconBtnViews {
        val box = FrameLayout(this).apply {
            UiTokens.surface(this)
            SpatialUiKit.disableSystemHighlight(this)
            isFocusable = true
            isClickable = true

            setOnClickListener { onClick() }
        }
        val iv = ImageView(this).apply {
            val d = getDrawable(iconRes)?.mutate()
            if (d != null && tintColor != null) d.setTint(tintColor)
            setImageDrawable(d)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = FrameLayout.LayoutParams(dp(18), dp(18), Gravity.CENTER)
        }
        box.addView(iv)
        return IconBtnViews(box, iv)
    }

    private fun makeTextIconPill(
        iconRes: Int, label: String, primary: Boolean, stationAction: Boolean = false, onClick: () -> Unit
    ): LinearLayout =
        LinearLayout(this).apply {
            contentDescription = label
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            setPadding(dp(12), dp(4), dp(14), dp(4))
            if (stationAction) TvStage.focus(this, 0x17ffffff, 22f)
            else setBackgroundResource(R.drawable.bg_choice_tv)
            SpatialUiKit.disableSystemHighlight(this)
            isFocusable = true
            isClickable = true

            setOnClickListener { onClick() }

            if (iconRes != 0) {
                val iv = ImageView(this@MainActivity).apply {
                    // Register duplicate state before addView so D-pad focus reaches the icon and label.
                    isDuplicateParentStateEnabled = stationAction
                    setImageResource(iconRes)
                    if (stationAction) imageTintList = TvStage.colors(TvStage.BLUE, TvStage.DEEP_BLUE)
                    else setColorFilter(if (primary) UiTokens.ACCENT else UiTokens.TEXT_SECONDARY)
                    scaleType = ImageView.ScaleType.FIT_CENTER
                    layoutParams = LinearLayout.LayoutParams(dp(14), dp(14)).apply {
                        marginEnd = dp(6)
                    }
                }
                addView(iv)
            }
            val tv = TextView(this@MainActivity).apply {
                text = label
                isDuplicateParentStateEnabled = stationAction
                if (stationAction) setTextColor(TvStage.colors(TvStage.WHITE))
                else setTextColor(UiTokens.TEXT_PRIMARY)
                textSize = if (stationAction) 13f else 11.5f
                typeface = if (primary) Typeface.DEFAULT_BOLD else Typeface.create("sans-serif-medium", Typeface.NORMAL)
                maxLines = 1
            }
            addView(tv)
        }

    // -----------------------------------------------------------------------------------------
    // APPS ORDER / HIDING PREFERENCES & SHARED GRID RENDERER
    // -----------------------------------------------------------------------------------------
    private fun favoritePackages(): Set<String> = appPrefs.getStringSet("home_favorites", null).orEmpty()

    private fun installedPackages() = activeAppEntries.filterNot { it.isVirtual }.map { it.pkg }

    private fun fitHomeDock() {
        if (!::homeDock.isInitialized || !::page0View.isInitialized) return
        homeDock.fit(page0View.width, page0View.height, rootFrame.height,
            wLeftCol.visibility == View.VISIBLE || wRightCol.visibility == View.VISIBLE, clockButton)
    }

    private fun refreshHomeDock() {
        val selected = HomeDockPolicy.visible(installedPackages(), favoritePackages())
        val shortcuts = selected.mapNotNull { pkg ->
            activeAppEntries.firstOrNull { it.pkg == pkg }?.let { HomeAppDock.Shortcut(it.pkg, it.label, it.icon) }
        }
        val focused = homeDock.hasFocus()
        homeDock.bind(shortcuts)
        tvHeroMicroHint.visibility = if (shortcuts.isEmpty()) View.VISIBLE else View.GONE
        fitHomeDock()
        if (focused && shortcuts.isEmpty()) clockButton.requestFocus()
    }

    private fun forgetFavorite(pkg: String) {
        val saved = favoritePackages()
        if (pkg !in saved) return
        appPrefs.edit().putStringSet("home_favorites", saved - pkg).apply()
        refreshHomeDock()
    }

    private fun toggleFavorite(pkg: String) {
        val updated = HomeDockPolicy.toggle(favoritePackages(), pkg, installedPackages())
        if (updated != null) {
            appPrefs.edit().putStringSet("home_favorites", updated).apply()
            refreshHomeDock()
        }
        val message = when {
            updated == null -> "В избранном уже ${HomeDockPolicy.LIMIT} приложений. Сначала уберите одно."
            pkg in updated -> "Приложение добавлено на главный экран"
            else -> "Приложение убрано с главного экрана"
        }
        Toast.makeText(this, message, Toast.LENGTH_SHORT).apply {
            setGravity(Gravity.TOP or Gravity.CENTER_HORIZONTAL, 0, dp(52))
        }.show()
        if (currentPage == 0 && !appsDrawerOpen) {
            if (!homeDock.enter()) clockButton.requestFocus()
        } else focusAppTileByPkg(pkg)
    }

    private fun getHiddenAppPackages(): MutableSet<String> {
        val prefs = getSharedPreferences("openstation_apps_prefs", MODE_PRIVATE)
        val raw = prefs.getStringSet("hidden_apps", emptySet()) ?: emptySet()
        return StationAppsPolicy.sanitizeHiddenPackages(raw)
    }

    private fun saveHiddenAppPackages(set: Set<String>) {
        val clean = StationAppsPolicy.sanitizeHiddenPackages(set)
        getSharedPreferences("openstation_apps_prefs", MODE_PRIVATE)
            .edit()
            .putStringSet("hidden_apps", clean)
            .apply()
    }

    private fun getSavedAppOrder(): MutableList<String> {
        val prefs = getSharedPreferences("openstation_apps_prefs", MODE_PRIVATE)
        val raw = prefs.getString("app_order", null) ?: return ArrayList()
        return try {
            val arr = JSONArray(raw)
            val list = ArrayList<String>(arr.length())
            for (i in 0 until arr.length()) {
                val p = arr.optString(i, "")
                if (p.isNotBlank()) list.add(p)
            }
            StationAppsPolicy.sanitizeSavedOrder(list)
        } catch (_: Throwable) {
            ArrayList()
        }
    }

    private fun saveAppOrder(order: List<String>) {
        val arr = JSONArray()
        StationAppsPolicy.sanitizeSavedOrder(order).forEach { arr.put(it) }
        getSharedPreferences("openstation_apps_prefs", MODE_PRIVATE)
            .edit()
            .putString("app_order", arr.toString())
            .apply()
    }

    private fun loadAndRenderApps(focusPkgAfter: String? = null) {
        val seq = appLoadSeq.incrementAndGet()
        val pm = packageManager
        val selfPkg = packageName
        try {
            appLoadExecutor.execute {
                val found = LinkedHashMap<String, AppEntry>()

                fun collect(category: String, isLeanback: Boolean) {
                    try {
                        val qi = Intent(Intent.ACTION_MAIN).addCategory(category)
                        val list = pm.queryIntentActivities(qi, 0)
                        for (ri in list) {
                            try {
                                val pkg = ri.activityInfo?.packageName ?: continue
                                val isSys = ((ri.activityInfo?.applicationInfo?.flags ?: 0) and android.content.pm.ApplicationInfo.FLAG_SYSTEM) != 0
                                if (StationAppsPolicy.shouldSkipDiscoveredPackage(pkg, selfPkg, isSys)) continue
                                val existing = found[pkg]
                                if (existing != null && existing.leanback) continue

                                val launch = if (isLeanback) {
                                    pm.getLeanbackLaunchIntentForPackage(pkg)
                                } else {
                                    pm.getLaunchIntentForPackage(pkg)
                                } ?: Intent(Intent.ACTION_MAIN).setComponent(ComponentName(pkg, ri.activityInfo.name))
                                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)

                                val lbl = try { ri.loadLabel(pm).toString() } catch (_: Throwable) { pkg }
                                val ico = try { ri.loadIcon(pm) } catch (_: Throwable) { applicationInfo.loadIcon(pm) }
                                found[pkg] = AppEntry(pkg, lbl, ico, launch, isLeanback)
                            } catch (_: Throwable) {
                            }
                        }
                    } catch (_: Throwable) {
                    }
                }

                collect(Intent.CATEGORY_LEANBACK_LAUNCHER, true)
                collect(Intent.CATEGORY_LAUNCHER, false)

                val baseEntries = found.values.sortedWith(
                    compareByDescending<AppEntry> { it.leanback }
                        .thenBy { it.label.lowercase(Locale.getDefault()) }
                )

                val arr = JSONArray()
                for (a in baseEntries) {
                    arr.put(
                        JSONObject()
                            .put("package", a.pkg)
                            .put("label", a.label)
                            .put("leanback", a.leanback)
                    )
                }
                val appsJson = arr.toString()
                cachedAppsJson = appsJson
                httpPostJson("http://127.0.0.1:8080/api/apps/cache", appsJson)

                handler.post {
                    if (isFinishing || isDestroyed || seq != appLoadSeq.get()) return@post
                    renderLoadedApps(baseEntries, focusPkgAfter)
                }
            }
        } catch (_: Throwable) {}
    }

    private fun renderLoadedApps(baseEntries: List<AppEntry>, focusPkgAfter: String? = null) {
        val pm = packageManager
        val appsEntry = AppEntry(
            pkg = PKG_OPENSTATION_APPS,
            label = StationAppsPolicy.MARKET_LABEL,
            icon = getDrawable(R.drawable.ic_market_app) ?: getDrawable(R.drawable.ic_launcher_open) ?: applicationInfo.loadIcon(pm),
            intent = Intent(this, MarketActivity::class.java),
            leanback = true,
            isVirtual = true,
            subtitle = StationAppsPolicy.MARKET_SUBTITLE
        )
        val ymEntry = AppEntry(
            pkg = PKG_YANDEX_MUSIC,
            label = "Музыка",
            icon = getDrawable(R.drawable.ic_music_app) ?: applicationInfo.loadIcon(pm),
            intent = Intent(this, YandexMusicActivity::class.java),
            leanback = true,
            isVirtual = true,
            subtitle = "Яндекс Музыка · Spotify"
        )
        val radioEntry = AppEntry(
            pkg = PKG_RADIO,
            label = "Радио",
            icon = getDrawable(R.drawable.ic_radio_app) ?: applicationInfo.loadIcon(pm),
            intent = Intent(this, RadioActivity::class.java),
            leanback = true,
            isVirtual = true,
            subtitle = "Онлайн-радиостанции"
        )

        val savedOrder = getSavedAppOrder()
        val hiddenSet = getHiddenAppPackages()
        val visible = StationAppsPolicy.buildVisibleEntries(
            marketEntry = appsEntry,
            extraPinnedAfterMarket = listOf(ymEntry, radioEntry),
            installedEntries = baseEntries,
            savedOrder = savedOrder,
            hiddenPackages = hiddenSet,
            pkgOf = { it.pkg }
        )
        val focusedApp = if (appsDrawerOpen || currentPage == 2) {
            focusPkgAfter ?: findAppForView(currentFocus)?.pkg
        } else null
        val restore = StationAppsPolicy.focusAfterRefresh(
            focusedApp, activeAppEntries.indexOfFirst { it.pkg == focusedApp }, visible.map { it.pkg }
        )
        if (reorderingPkg != null && visible.none { it.pkg == reorderingPkg }) reorderingPkg = null
        activeAppEntries = visible
        refreshHomeDock()

        drawerTileViews.clear()
        screen1TileViews.clear()
        appsGrid.removeAllViews()
        if (::drawerAppsGrid.isInitialized) {
            drawerAppsGrid.removeAllViews()
        }

        val tileMargin = dp(5)
        val screenW = resources.displayMetrics.widthPixels - dp(52)
        val colW = maxOf(dp(124), (screenW / APP_GRID_COLUMNS) - tileMargin * 2)

        val stationGridW = ((screenW - dp(UiTokens.GAP)) * STATION_APPS_WEIGHT).toInt()
        val stationColW = maxOf(dp(110), (stationGridW / STATION_GRID_COLUMNS) - tileMargin * 2)
        for (app in visible) {
            addAppTileToGrid(appsGrid, app, stationColW, tileMargin, screen1TileViews)
            if (::drawerAppsGrid.isInitialized) {
                addAppTileToGrid(drawerAppsGrid, app, colW, tileMargin, drawerTileViews)
            }
        }
        updateStationTileNavigation()
        if (restore != null) {
            val tiles = if (appsDrawerOpen) drawerTileViews else screen1TileViews
            tiles[restore]?.requestFocus()
        }

        if (::tvDrawerStatusPill.isInitialized) {
            tvDrawerStatusPill.text = when {
                reorderingPkg != null -> SpriteIcons.makeInlineText(
                    this,
                    listOf(
                        0 to "ПЕРЕМЕЩЕНИЕ · ",
                        R.drawable.ic_sp_arrow_left to "",
                        R.drawable.ic_sp_arrow_right to "",
                        R.drawable.ic_sp_arrow_up to "",
                        R.drawable.ic_sp_arrow_down to " сдвиг · OK готово"
                    ),
                    12
                )
                hiddenSet.isNotEmpty() -> "${visible.size} ${appsWord(visible.size)} · ${hiddenSet.size} скрыто"
                else -> "${visible.size} ${appsWord(visible.size)}"
            }
        }
    }


    private fun updateStationTileNavigation() {
        for (index in 0 until appsGrid.childCount) {
            appsGrid.getChildAt(index).nextFocusUpId = when {
                index >= STATION_GRID_COLUMNS -> View.NO_ID
                index < 2 -> btnStationSettings.id
                index == 2 -> btnSmartHome.id
                else -> btnOtaUpdate.id
            }
        }
    }

    private fun addAppTileToGrid(
        grid: GridLayout,
        app: AppEntry,
        colW: Int,
        tileMargin: Int,
        viewMap: MutableMap<String, View>
    ) {
        val isMoving = (reorderingPkg == app.pkg)

        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setPadding(dp(10), dp(12), dp(10), dp(10))
            tag = app.pkg
            contentDescription = app.label
            if (isMoving) UiTokens.surface(this, marked = true)
            else TvStage.focus(this, 0x12ffffff)
            isFocusable = true
            isClickable = true
            layoutParams = GridLayout.LayoutParams().apply {
                width = colW
                height = dp(100)
                setMargins(tileMargin, tileMargin, tileMargin, tileMargin)
            }
        }
        val iv = ImageView(this).apply {
            setImageDrawable(app.icon)
            scaleType = ImageView.ScaleType.FIT_CENTER
            outlineProvider = object : ViewOutlineProvider() {
                override fun getOutline(view: View, outline: Outline) {
                    outline.setRoundRect(0, 0, view.width, view.height, dp(11).toFloat())
                }
            }
            clipToOutline = true
            val iconSide = dp(if (isMoving) 34 else 48)
            layoutParams = LinearLayout.LayoutParams(iconSide, iconSide)
        }
        val tvName = TextView(this).apply {
            text = app.label
            isDuplicateParentStateEnabled = true
            if (isMoving) setTextColor(TvStage.WHITE) else setTextColor(TvStage.colors(TvStage.WHITE))
            textSize = 13f
            gravity = Gravity.CENTER
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = dp(if (isMoving) 4 else 8)
            }
        }
        card.addView(iv)
        card.addView(tvName)

        // Subtitles were clipped on 100dp tiles; keep only the reorder hint.
        if (isMoving) {
            val tvSub = TextView(this).apply {
                text = SpriteIcons.makeInlineText(
                    this@MainActivity,
                    listOf(
                        R.drawable.ic_sp_arrow_left to "",
                        R.drawable.ic_sp_arrow_right to "",
                        R.drawable.ic_sp_arrow_up to "",
                        R.drawable.ic_sp_arrow_down to " сдвиг"
                    ),
                    11
                )
                setTextColor(UiTokens.ACCENT)
                textSize = 9.5f
                gravity = Gravity.CENTER
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
            }
            card.addView(tvSub)
        }

        card.setOnClickListener { launchApp(app, card) }
        card.setOnLongClickListener {
            handler.removeCallbacks(okLongPressRunnable)
            val alreadyFired = okLongPressFired
            okLongPressFired = true
            if (!alreadyFired && !appContextOpen && reorderingPkg == null) {
                showAnchoredAppMenu(app, card)
            }
            true
        }
        viewMap[app.pkg] = card
        grid.addView(card)
    }

    private fun launchApp(app: AppEntry, sourceView: View? = null) {
        if (app.pkg == PKG_OPENSTATION_APPS) {
            launchMarket(sourceView)
            return
        }
        if (app.pkg == PKG_YANDEX_MUSIC) {
            launchYandexMusic(sourceView)
            return
        }
        if (app.pkg == PKG_RADIO) {
            launchRadio(sourceView)
            return
        }
        launchWithGlassTransition(sourceView) {
            try {
                app.intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                startActivity(app.intent)
                overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
            } catch (t: Throwable) {
                Toast.makeText(this, "Не удалось запустить ${app.label}: ${t.message}", Toast.LENGTH_SHORT).show()
            }
        }
    }

    private fun launchPackageName(pkg: String) {
        if (pkg == PKG_OPENSTATION_APPS) {
            launchMarket()
            return
        }
        if (pkg == PKG_YANDEX_MUSIC) {
            launchYandexMusic()
            return
        }
        if (pkg == PKG_RADIO) {
            launchRadio()
            return
        }
        launchWithGlassTransition(null) {
            try {
                val i = packageManager.appLaunchIntent(pkg)
                if (i != null) {
                    i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    startActivity(i)
                    overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
                    return@launchWithGlassTransition
                }
            } catch (_: Throwable) {}
            Toast.makeText(this, "Пакет $pkg недоступен", Toast.LENGTH_SHORT).show()
        }
    }

    private fun openTvSoundSettings() {
        val intents = listOf(
            Intent(Settings.ACTION_SOUND_SETTINGS).setPackage("com.android.tv.settings"),
            Intent(Settings.ACTION_SOUND_SETTINGS),
            Intent(Settings.ACTION_SETTINGS).setPackage("com.android.tv.settings")
        )
        for (intent in intents) {
            try {
                startActivity(intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
                return
            } catch (_: android.content.ActivityNotFoundException) {
            } catch (_: SecurityException) {
            }
        }
        Toast.makeText(this, "Настройки звука недоступны", Toast.LENGTH_SHORT).show()
    }

    private fun openSettingsIntent(action: String, fallbackPkg: String) {
        try {
            startActivity(Intent(action).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        } catch (_: Throwable) {
            launchPackageName(fallbackPkg)
        }
    }

    private fun openTvAccessories() {
        val intents = listOf(
            Intent("com.google.android.intent.action.CONNECT_INPUT"),
            Intent().setComponent(ComponentName("com.android.tv.settings", "com.android.tv.settings.accessories.AddAccessoryActivity")),
            Intent("android.bluetooth.devicepicker.action.LAUNCH"),
            Intent(Settings.ACTION_BLUETOOTH_SETTINGS),
            Intent().setComponent(ComponentName("com.android.tv.settings", "com.android.tv.settings.MainSettings"))
        )
        for (intent in intents) {
            try {
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                startActivity(intent)
                return
            } catch (_: Throwable) {}
        }
        launchPackageName("com.android.tv.settings")
    }

    // -----------------------------------------------------------------------------------------
    // CLOCK, NETWORK & DAEMON TELEMETRY
    // -----------------------------------------------------------------------------------------
    private fun updateClock(force: Boolean = false) {
        val tz = TimeZone.getDefault()
        timeFmt.timeZone = tz
        shortDateFmt.timeZone = tz
        fullDateFmt.timeZone = tz
        clockDate.time = System.currentTimeMillis()
        if (::screensaverOverlay.isInitialized && screensaverOverlay.isOpen) {
            screensaverOverlay.updateWeather()
        }

        val style = LiveOrbState.clockStyle
        val timeStr = when (style) {
            "seconds" -> {
                val secFmt = SimpleDateFormat("HH:mm:ss", ruLocale).apply { timeZone = tz }
                secFmt.format(clockDate)
            }
            "binary" -> {
                val cal = java.util.Calendar.getInstance(tz)
                val h = cal.get(java.util.Calendar.HOUR_OF_DAY)
                val m = cal.get(java.util.Calendar.MINUTE)
                Integer.toBinaryString(h).padStart(5, '0') + " : " + Integer.toBinaryString(m).padStart(6, '0')
            }
            else -> timeFmt.format(clockDate)
        }

        val shortDate = shortDateFmt.format(clockDate).replaceFirstChar { it.uppercase() }
        val fullDate = fullDateFmt.format(clockDate).replaceFirstChar { it.uppercase() }
        homeTimepiece.update(timeFmt.format(clockDate), fullDate)
        if (force || timeStr != lastClockStr) {
            lastClockStr = timeStr
            tvTopClock.text = timeStr
        }
        if (force || shortDate != lastShortDateStr) {
            lastShortDateStr = shortDate
            tvTopDate.text = shortDate
        }

        syncStationWeather()
    }

    private fun detectLocalIp(force: Boolean = false): String {
        val nowMs = SystemClock.elapsedRealtime()
        if (!force && cachedLocalIp != "127.0.0.1" && (nowMs - lastIpDetectMs) < 5_000L) {
            return cachedLocalIp
        }
        val result = LocalNetworkAddress.find(this).ifEmpty { "127.0.0.1" }
        cachedLocalIp = result
        lastIpDetectMs = nowMs
        return result
    }

    private fun updateNetworkHeader(ipOverride: String? = null, force: Boolean = false) {
        if (ipOverride == null) {
            try {
                appLoadExecutor.execute {
                    val detected = detectLocalIp(force)
                    val url = SetupAddress.webUrl(detected)
                    val qrAttempted = detected != lastQrIp && url != null
                    val qrBmp = if (qrAttempted) QrGenerator.generateBitmap(url!!, 180) else null
                    handler.post {
                        if (isFinishing || isDestroyed) return@post
                        applyNetworkHeaderOnUi(detected, url, qrBmp, force, qrAttempted)
                    }
                }
            } catch (_: Throwable) {}
            return
        }
        val url = SetupAddress.webUrl(ipOverride)
        if (ipOverride != lastQrIp && url != null) {
            try {
                appLoadExecutor.execute {
                    val qrBmp = QrGenerator.generateBitmap(url, 180)
                    handler.post {
                        if (isFinishing || isDestroyed) return@post
                        applyNetworkHeaderOnUi(ipOverride, url, qrBmp, force, qrAttempted = true)
                    }
                }
            } catch (_: Throwable) {}
        } else {
            applyNetworkHeaderOnUi(ipOverride, url, null, force, qrAttempted = false)
        }
    }

    private fun applyNetworkHeaderOnUi(
        ip: String,
        url: String?,
        qrBmp: Bitmap?,
        force: Boolean,
        qrAttempted: Boolean = false
    ) {
        val ipLine = if (url != null) "$ip:8080" else "Подключите станцию к сети"
        if (force || ipLine != lastIpLineStr) {
            lastIpLineStr = ipLine
            tvIpLine.text = ipLine
        }
        if (ip != lastQrIp) {
            if (url != null && qrBmp == null && !qrAttempted) {
                updateNetworkHeader(ipOverride = ip, force = force)
                return
            }
            lastQrIp = ip
            (ivQr.parent as? View)?.visibility = if (url == null || qrBmp == null) View.GONE else View.VISIBLE
            ivQr.setImageBitmap(if (url == null) null else qrBmp)
        }
    }

    private fun pollDaemonStatus() {
        if (!pollInFlight.compareAndSet(false, true)) return
        val mediaTicket = StationAudioService.remotePlayback.beginRead()
        try {
            pollExecutor.execute {
                val requestedAt = SystemClock.elapsedRealtime()
                val revision = conversationRevision
                val weatherRevision = StationWeather.shared.revision
                var conn: HttpURLConnection? = null
                try {
                    conn = (URL("http://127.0.0.1:8080/api/status").openConnection() as HttpURLConnection).apply {
                        connectTimeout = 800
                        readTimeout = 800
                    }
                    val code = conn.responseCode
                    if (code == 200) {
                        val txt = conn.inputStream.bufferedReader().use { it.readText() }
                        val root = JSONObject(txt)
                        val setupDone = WizardLaunchPolicy.confirmedSetup(root)
                        if (setupDone == null) {
                            markDaemonOffline(mediaTicket, readFailed = root.optBoolean("settingsReadFailed", false))
                            return@execute
                        }
                        StationCapabilities.syncFromDaemonOnce()
                        val cfg = root.optJSONObject("config")
                        val audio = root.optJSONObject("audio")
                        val ringCfg = cfg?.optJSONObject("ledRing")
                        val audioCfg = cfg?.optJSONObject("audio")
                        val ast = root.optJSONObject("assistant")
                        val astCfg = cfg?.optJSONObject("assistant")

                        val newFwVer = root.optString("firmwareVersion", fwVer).ifBlank { fwVer }
                        val postOtaPendingRaw = root.optBoolean("postOtaWizardPending", false)
                        val postOtaVer = root.optString("postOtaWizardVersion", "").trim()
                        val postOtaPending = setupDone && OtaUiGuard.shouldLaunchUpdateComplete(postOtaPendingRaw, postOtaVer, newFwVer)
                        val postOtaNotes = root.optString("postOtaChangelog", "").trim()
                        val currentUpdateTime = currentPackageUpdateTime()
                        val newRingMode = ringCfg?.optString("mode", ringMode) ?: ringMode
                        val newMicHwMuted = audio?.optBoolean("micHardwareMuted", false) == true
                        val newMicMuted = newMicHwMuted || (audioCfg?.optBoolean("micMuted", micMuted) ?: micMuted)
                        val newOutputRoute = audioCfg?.optString("outputRoute", outputRoute) ?: outputRoute
                        val newEqPreset = audioCfg?.optString("eqPreset", eqPreset) ?: eqPreset
                        val eqBandsJson = audioCfg?.optJSONArray("eqBands") ?: audio?.optJSONArray("eqBands")
                        val eqBassBoost: Int? = when {
                            audioCfg?.has("bassBoost") == true -> audioCfg.optInt("bassBoost")
                            audio?.has("bassBoost") == true -> audio.optInt("bassBoost")
                            else -> null
                        }
                        val newVolumePct = audio?.optInt("volumePercent", volumePct) ?: volumePct
                        val newAssistantState = ast?.optString("state", "idle") ?: "idle"
                        val newAssistantEnabled = astCfg?.optBoolean("enabled", true) ?: true
                        val pName = (astCfg?.optString("name", "") ?: "").trim().ifEmpty { "Алиса" }
                        val pProvider = AssistantPersonalities.providerOf(astCfg)
                        val pVoiceKey = AssistantPersonalities.voiceKey(pProvider)
                        val pVoice = (astCfg?.optString(pVoiceKey, "") ?: "").trim().ifEmpty {
                            if (AssistantPersonalities.isOpenAi(pProvider)) "marin" else "Aoede"
                        }
                        val pPrompt = astCfg?.optString("systemPrompt", "") ?: ""
                        val pVoiceOptions = AssistantPersonalities.voicesFromStatus(ast)
                        val pVoiceGender = ast?.optString("voiceGender", "") ?: ""
                        val newWakePhrase = astCfg?.optString("wakePhrase", "alisa") ?: "alisa"
                        val availArr = ast?.optJSONObject("wakeWord")?.optJSONArray("availablePhrases")
                        val availSet = LinkedHashSet<String>()
                        if (availArr != null) {
                            for (i in 0 until availArr.length()) {
                                val ph = availArr.optString(i, "").trim().lowercase()
                                if (ph.isNotEmpty()) availSet.add(ph)
                            }
                        }
                        val newVoiceGender = pVoiceOptions.firstOrNull { it.id == pVoice }?.gender ?: pVoiceGender
                        val newEchoGuard = astCfg?.optBoolean("echoGuard", true) ?: true
                        val newBargeIn = astCfg?.optString("voiceBargeInMode", "")
                            ?.takeIf { it in listOf("commands", "full", "off") }
                            ?: if (astCfg?.optBoolean("voiceBargeIn", true) == false) "off" else "commands"
                        val inpCfg = cfg?.optJSONObject("input")
                        LiveOrbState.updateAssistantProvider(pProvider)
                        LiveOrbState.updateAssistantPersona(pName, pVoice, newVoiceGender)

                        val timersArr = root.optJSONArray("timers")
                        val alarmsArr = root.optJSONArray("alarms")
                        val ringingObj = root.optJSONObject("ringingAlarm")
                        val fetchedNowMs = SystemClock.elapsedRealtime()

                        val wasOffline = !daemonOnline
                        daemonOnline = true
                        if (wasOffline && cachedAppsJson.isNotEmpty()) {
                            httpPostJson("http://127.0.0.1:8080/api/apps/cache", cachedAppsJson)
                        }
                        val daemonMusic = root.optJSONObject("music")
                        val remoteRecord = daemonMusic?.let { YmPlayerSnapshot.fromJson(it) }
                        val daemonOta = root.optJSONObject("ota")
                        cfg?.optJSONObject("ledScreen")?.optString(CompanionMode.KEY)?.takeIf { it.isNotEmpty() }?.let {
                            val mode = CompanionMode.parse(it)
                            if (companionMode() != mode) handler.post {
                                if (!isDestroyed && !isFinishing && !savingCompanionMode)
                                    StationAudioService.instance?.updateCompanionMode(mode)
                            }
                        }
                        val screenVisStyle = cfg?.optJSONObject("ledScreen")?.optString("visualizerStyle", "") ?: ""
                        if (screenVisStyle.isNotEmpty() && visualizerStyles.any { it.first == screenVisStyle }) {
                            LiveOrbState.updateStyles(null, screenVisStyle, null)
                        }
                        val btObj = root.optJSONObject("bluetooth")
                        StationWeather.shared.poll(root, weatherRevision, refresh = setupDone)

                        // Fallback reconciliation if UDP packet missed or first open after boot
                        if (ast != null) {
                            val nowElapsed = SystemClock.elapsedRealtime()
                            val staleVoiceState = (LiveOrbState.lastActiveAtMs == 0L && LiveOrbState.lastReplyAtMs == 0L) ||
                                (newAssistantState == "idle" && LiveOrbState.assistantState != "idle" &&
                                    (nowElapsed - LiveOrbState.lastActiveAtMs) > 3000L)
                            if (staleVoiceState) {
                                LiveOrbState.updateAssistantEvent(
                                    state = newAssistantState,
                                    liveUser = ast.optString("liveUserText", ""),
                                    liveModel = ast.optString("liveModelText", ""),
                                    lastModel = ast.optString("lastModelText", ""),
                                    error = ast.optString("lastError", "")
                                )
                            }
                        }

                        val ip = detectLocalIp()
                        val statusStr = if (newMicMuted) {
                            "Громкость $newVolumePct% · Мик выкл"
                        } else {
                            "Громкость $newVolumePct%"
                        }
                        val astTxt = if (newAssistantState != "idle") {
                            "${LiveOrbState.effectiveName()} ${LiveOrbState.activeWord()}"
                        } else {
                            "${LiveOrbState.effectiveName()} ${LiveOrbState.readyWord()}"
                        }
                        val telStr = "$astTxt · Прошивка $newFwVer"
                        val statusKey = "1:$statusStr"
                        val telKey = "1:$telStr"

                        handler.post {
                            if (isFinishing || isDestroyed) return@post
                            // Commit all mutable UI fields exclusively on the main thread
                            daemonAvailability.restored()
                            settingsReadFailed = false
                            updateStatusVisibility()
                            fwVer = newFwVer
                            if (setupDone && postOtaPendingRaw && !postOtaPending && !stalePostOtaDismissedThisRun) {
                                stalePostOtaDismissedThisRun = true
                                postAsync("http://127.0.0.1:8080/api/setup/dismiss_ota_wizard", "{}")
                            }
                            ringMode = newRingMode
                            micHardwareMuted = newMicHwMuted
                            micMuted = newMicMuted
                            outputRoute = newOutputRoute
                            eqPreset = newEqPreset
                            volumePct = newVolumePct
                            assistantState = newAssistantState
                            assistantEnabled = newAssistantEnabled
                            assistantProviderState = pProvider
                            assistantNameState = pName
                            assistantVoiceOptions = pVoiceOptions
                            assistantWakePhraseState = newWakePhrase
                            assistantWakeAvailablePhrases = availSet
                            assistantVoiceState = pVoice
                            assistantVoiceGenderState = newVoiceGender
                            assistantPromptState = pPrompt
                            // Never let an earlier poll overwrite an acknowledged setting.
                            if (conversationRevision == revision && astCfg != null) {
                                if ("echoGuard" !in savingConversation) astEchoGuardState = newEchoGuard
                                if ("voiceBargeInMode" !in savingConversation) astVoiceBargeInMode = newBargeIn
                            }
                            if (inpCfg != null) {
                                remoteShortState = inpCfg.optString("remoteShort", "assistant").ifBlank { "assistant" }
                                remoteDoubleState = inpCfg.optString("remoteDouble", "play_pause").ifBlank { "play_pause" }
                                actionLongState = inpCfg.optString("actionLong").ifBlank { "setup_wizard" }
                                remoteLongState = inpCfg.optString("remoteLong").ifBlank { "setup_wizard" }
                                remoteLeftLongState = inpCfg.optString("remoteLeftLong", "prev").ifBlank { "prev" }
                                remoteRightLongState = inpCfg.optString("remoteRightLong", "next").ifBlank { "next" }
                                remoteBackLongState = inpCfg.optString("remoteBackLong", "stop_alarm").ifBlank { "stop_alarm" }
                                remotePlayDoubleState = inpCfg.optString("remotePlayDouble", "next").ifBlank { "next" }
                            }
                            lastTimersJson = timersArr
                            lastAlarmsJson = alarmsArr
                            lastRingingAlarmJson = ringingObj
                            lastTimersFetchedMs = fetchedNowMs
                            if (btObj != null) {
                                btEnabledState = btObj.optBoolean("enabled", false)
                                btDiscoverableState = btObj.optBoolean("discoverable", false)
                            }

                            // A late poll must not open another wizard after the user left the launcher.
                            if (!launcherResumed || StationAudioService.remoteSetupOpening) return@post
                            val launcherPrefs = getSharedPreferences(SetupWizardActivity.PREFS_NAME, MODE_PRIVATE)
                            updateNetworkHeader(ip)
                            syncServiceChips()
                            timersScreenRef?.update(lastTimersJson, lastTimersFetchedMs, lastAlarmsJson, lastRingingAlarmJson)
                            if (statusKey != lastStatusLineText) {
                                lastStatusLineText = statusKey
                                SpriteIcons.setBadge(tvStatusLine, R.drawable.ic_sp_dot_ok, statusStr, 10, 5)
                            }
                            if (telKey != lastTelemetryText) {
                                lastTelemetryText = telKey
                                SpriteIcons.setBadge(tvStationTelemetry, R.drawable.ic_sp_dot_ok, telStr, 10, 5)
                            }
                            val media = StationAudioService.remotePlayback
                            if (daemonMusic != null && remoteRecord != null) {
                                if (media.status(mediaTicket, remoteRecord, fetchedNowMs)) {
                                    val pref = daemonMusic.optString("preferredProvider", "")
                                    if (pref.isNotBlank()) {
                                        preferredMusicProvider = MusicHomeDisplayPolicy.normalizeProvider(pref)
                                    }
                                    if (daemonMusic.has("spotifyLinked")) spotifyLinkedState = remoteRecord.spotifyLinked
                                }
                            } else {
                                media.failed(mediaTicket, fetchedNowMs)
                            }
                            val localSnap = StationAudioService.instance?.activeMusicSnapshot() ?: YmPlayerSnapshot()
                            val resolved = MusicHomeDisplayPolicy.resolveSnapshot(
                                localSnap, media.current.selected, preferredMusicProvider, spotifyLinkedState)
                            if (resolved != latestMusicSnap) renderMusicSnapshot(resolved)
                            if (setupDone) applyOtaUi(daemonOta)
                            syncPills()
                            if (::eqWidgetController.isInitialized) {
                                eqWidgetController.syncFromDaemon(eqPreset, eqBandsJson, eqBassBoost)
                            }
                            syncHomeWidgetsUi()

                            val seenUpdateTime = launcherPrefs.getLong(WizardLaunchPolicy.KEY_SEEN_UPDATE_TIME, 0L)
                            val forceSetupWizard = WizardLaunchPolicy.shouldForceSetupAfterInstall(
                                seenUpdateTime,
                                currentUpdateTime,
                                postOtaPending,
                                setupDone
                            )
                            if (currentUpdateTime > 0L && seenUpdateTime != currentUpdateTime) {
                                launcherPrefs.edit().putLong(WizardLaunchPolicy.KEY_SEEN_UPDATE_TIME, currentUpdateTime).apply()
                            }
                            // A failed dismissal can leave the notice pending. Don't reopen it on every poll.
                            if (postOtaPending) {
                                if (shownUpdateVersion != postOtaVer) {
                                    shownUpdateVersion = postOtaVer
                                    startActivity(Intent(this, UpdateCompleteActivity::class.java).apply {
                                        putExtra("version", postOtaVer)
                                        putExtra("changelog", postOtaNotes)
                                        putExtra("announce", assistantEnabled && assistantState == "idle" &&
                                            astCfg?.optBoolean(AssistantPersonalities.keySetField(pProvider), false) == true &&
                                            daemonMusic?.optBoolean("playing", false) != true)
                                    })
                                }
                                return@post
                            }
                            val afterUpdate = shownUpdateVersion
                            shownUpdateVersion = ""
                            val prevSetupDone = setupCompletedState
                            if (prevSetupDone == true && !setupDone) {
                                getSharedPreferences(SetupWizardActivity.PREFS_NAME, MODE_PRIVATE)
                                    .edit()
                                    .remove(SetupWizardActivity.KEY_WIZARD_DISMISSED_VER)
                                    .apply()
                                wizardAutoOpenedThisRun = false
                            }
                            setupCompletedState = setupDone
                            onRenderLease(requestedAt, root.optLong("renderLeaseMs", 0))
                            if (root.optBoolean("setupManual", false)) {
                                openSetupWizard(manual = false)
                            } else if (!wizardAutoOpenedThisRun) {
                                if (!setupDone || forceSetupWizard) {
                                    launcherPrefs.edit().remove(SetupWizardActivity.KEY_WIZARD_DISMISSED_VER).apply()
                                    wizardAutoOpenedThisRun = true
                                    openSetupWizard(manual = false, postOtaVer = afterUpdate)
                                } else {
                                    val dismissedVer = launcherPrefs.getInt(SetupWizardActivity.KEY_WIZARD_DISMISSED_VER, 0)
                                    if (WizardLaunchPolicy.shouldOpenWizard(dismissedVer, SetupWizardActivity.CURRENT_WIZARD_VER, postOtaPending, setupDone)) {
                                        wizardAutoOpenedThisRun = true
                                        openSetupWizard(manual = false, postOtaVer = afterUpdate)
                                    } else if (setupDone && dismissedVer == 0) {
                                        // A web setup or a cleared APK has no local wizard history.
                                        // Remember this version so a later design upgrade can still open once.
                                        launcherPrefs.edit().putInt(SetupWizardActivity.KEY_WIZARD_DISMISSED_VER,
                                            SetupWizardActivity.CURRENT_WIZARD_VER).apply()
                                    }
                                }
                            }
                        }
                    } else {
                        markDaemonOffline(mediaTicket)
                    }
                } catch (_: Throwable) {
                    markDaemonOffline(mediaTicket)
                } finally {
                    try { conn?.disconnect() } catch (_: Throwable) {}
                    pollInFlight.set(false)
                }
            }
        } catch (_: Throwable) {
            pollInFlight.set(false)
            markDaemonOffline(mediaTicket)
        }
    }

    private fun currentPackageUpdateTime(): Long = try {
        @Suppress("DEPRECATION")
        packageManager.getPackageInfo(packageName, 0).lastUpdateTime
    } catch (_: Throwable) {
        0L
    }

    private fun markDaemonOffline(mediaTicket: Long, readFailed: Boolean = false) {
        daemonOnline = false
        handler.post {
            if (isFinishing || isDestroyed || daemonOnline) return@post
            // An unreachable service cannot confirm first installation. Wait for
            // a complete status; the manual wizard remains available in settings.
            settingsReadFailed = readFailed
            val now = SystemClock.elapsedRealtime()
            if (readFailed) daemonAvailability.restored() else daemonAvailability.failed(now)
            val media = StationAudioService.remotePlayback
            media.failed(mediaTicket, now)
            if (media.current.selected == null && MusicHomeDisplayPolicy.isRemoteDaemonSource(latestMusicSnap.sourceType) &&
                (latestMusicSnap.playing || latestMusicSnap.paused || latestMusicSnap.buffering)) {
                resolveAndRenderMusic(StationAudioService.instance?.activeMusicSnapshot() ?: YmPlayerSnapshot())
            }
            val s = when {
                readFailed -> "Не удалось прочитать настройки"
                daemonAvailability.showWarning -> "Служба не отвечает"
                else -> "Подключение…"
            }
            val sKey = "0:$s"
            if (sKey != lastStatusLineText) {
                lastStatusLineText = sKey
                SpriteIcons.setBadge(tvStatusLine, R.drawable.ic_sp_dot_idle, s, 10, 5)
            }
            updateStatusVisibility()
            val t = when {
                readFailed -> "Настройки недоступны. Проверьте веб-панель."
                daemonAvailability.showWarning -> "Служба OpenStation не отвечает. Повторяем запрос…"
                else -> "Подключение…"
            }
            val tKey = "0:$t"
            if (tKey != lastTelemetryText) {
                lastTelemetryText = tKey
                SpriteIcons.setBadge(tvStationTelemetry, R.drawable.ic_sp_dot_idle, t, 10, 5)
            }
            syncPills()
        }
    }

    private fun syncPills() {
        if (homeCustomOpen) openStationSettingsPanel?.display(stationDeviceIv?.drawable, volumePct)
        if (homeCustomOpen) syncConversation()
        if (currentPage == 2 || homeCustomOpen) {
            val curVis = LiveOrbState.visualizerStyle
            val pillsKey = "$ringMode|$micMuted|$micHardwareMuted|$muteSaving|$outputRoute|$routeSaving|$eqPreset|$curVis"
            if (pillsKey != lastPillsKey) {
                lastPillsKey = pillsKey
                val ringLabel = when (ringMode) {
                    "rainbow" -> "Радуга"
                    "solid" -> "Свет"
                    "breathe" -> "Дыхание"
                    "spinner" -> "Круг"
                    "spectrum", "music" -> "Спектр"
                    "off" -> "Выкл"
                    else -> ringMode
                }
                tileRing.label.text = ringLabel
                tileMute.label.text = when {
                    micHardwareMuted -> "Выкл. кнопкой"
                    muteSaving -> "Сохраняю…"
                    micMuted -> "Выключен"
                    else -> "Включён"
                }
                if (lastRenderedMicMuted != micMuted) {
                    lastRenderedMicMuted = micMuted
                    tileMute.icon.setImageResource(if (micMuted) R.drawable.ic_hw_mic_off else R.drawable.ic_hw_mic_on)
                }
                tileMute.root.isSelected = micMuted

                tileRoute.label.text = if (routeSaving) "Сохраняю…" else when (outputRoute) {
                    "speakers" -> "Колонка"
                    "headphones" -> "Наушники"
                    "hdmi" -> "HDMI"
                    "both" -> "Вместе"
                    else -> "Авто"
                }
                tileEq.label.text = when (eqPreset) {
                    "bass_boost" -> "Бас+"
                    "vocal" -> "Вокал"
                    "night" -> "Ночь"
                    "rock" -> "Рок"
                    "electronic" -> "Клуб"
                    "flat" -> "Обычный"
                    "custom" -> "Кастом"
                    else -> "Баланс"
                }
                tileVis.label.text = visualizerLabel(LiveOrbState.visualizerStyle)
            }

        }
    }

    // -----------------------------------------------------------------------------------------
    // MUSIC SNAPSHOT SYNC
    // -----------------------------------------------------------------------------------------
    private fun resolveAndRenderMusic(localSnap: YmPlayerSnapshot, forceViews: Boolean = false) {
        val daemonSnap = StationAudioService.lastDaemonMediaSnap
        val resolved = MusicHomeDisplayPolicy.resolveSnapshot(
            localSnap,
            daemonSnap,
            preferredMusicProvider,
            spotifyLinkedState
        )
        renderMusicSnapshot(resolved, forceViews = forceViews)
    }

    private fun refreshMusicSnapshotFromService() {
        val svc = StationAudioService.instance
        if (svc != null) {
            preferredMusicProvider = StationAudioService.preferredMusicProvider
            // The full-screen player returns to page 0. Keep the snapshot and
            // cover current, but bind the classic controls only on their page.
            resolveAndRenderMusic(svc.activeMusicSnapshot())
        } else {
            handler.postDelayed({
                if (isFinishing || isDestroyed) return@postDelayed
                StationAudioService.instance?.let {
                    preferredMusicProvider = StationAudioService.preferredMusicProvider
                    resolveAndRenderMusic(it.activeMusicSnapshot())
                }
            }, 350L)
        }
    }

    private fun setHomeCoverArt(bmp: android.graphics.Bitmap?) {
        homeCoverBitmap = bmp
        // Ambient page wash: a 16px copy of the cover stretched with filtering reads as a soft blur.
        val wash = try {
            bmp?.let { android.graphics.Bitmap.createScaledBitmap(it, 16, 16, true) }
        } catch (_: Throwable) { null }
        ivMusicBackdrop.setImageBitmap(wash)
        ivMusicBackdrop.animate().alpha(if (wash != null) ambientWashAlpha(wash) else 0f).setDuration(450).start()
        // Real covers float with a shadow; the transparent placeholder emblem must not cast a square one.
        (ivHomeCover.parent as? View)?.elevation = if (bmp != null) dp(18).toFloat() else 0f
        if (bmp != null) {
            ivHomeCover.scaleType = ImageView.ScaleType.CENTER_CROP
            ivHomeCover.background = GradientDrawable().apply {
                setColor(UiTokens.SURFACE)
                cornerRadius = dp(22).toFloat()
            }
            ivHomeCover.setImageBitmap(bmp)
            viewHomeCoverBorder.visibility = View.VISIBLE
        } else {
            val radio = latestMusicSnap.sourceType == "radio"
            ivHomeCover.scaleType = if (radio) ImageView.ScaleType.FIT_CENTER else ImageView.ScaleType.FIT_XY
            ivHomeCover.background = null
            ivHomeCover.setImageResource(if (radio) R.drawable.ic_radio_app else R.drawable.cover_placeholder)
            viewHomeCoverBorder.visibility = View.GONE
        }
        if (::screensaverOverlay.isInitialized && screensaverOverlay.isOpen) {
            screensaverOverlay.updateMusic(latestMusicSnap, bmp)
        }
    }

    /**
     * Bright covers washed the page out (white title on near-white); keep the effective
     * brightness of the wash roughly constant whatever the artwork.
     */
    private fun ambientWashAlpha(wash: android.graphics.Bitmap): Float {
        var sum = 0.0
        var n = 0
        for (y in 0 until wash.height) for (x in 0 until wash.width) {
            val c = wash.getPixel(x, y)
            sum += (0.2126 * Color.red(c) + 0.7152 * Color.green(c) + 0.0722 * Color.blue(c)) / 255.0
            n++
        }
        val luma = if (n > 0) (sum / n).toFloat() else 0.5f
        return (0.24f / luma.coerceAtLeast(0.05f)).coerceIn(0.3f, 0.9f)
    }

    private fun updateMusicArtwork(track: YmTrack?) {
        if (isFinishing || isDestroyed) return
        val url = track?.coverUrl(400).orEmpty()
        if (url != lastHomeCoverUrl) {
            lastHomeCoverUrl = url
            homeCoverGeneration++
            homeCoverExecutor.queue.clear()
            homeCoverLoading = false
            homeCoverRetryAfterMs = 0L
            setHomeCoverArt(null)
        }
        if (url.isEmpty() || homeCoverBitmap != null || homeCoverLoading ||
            SystemClock.elapsedRealtime() < homeCoverRetryAfterMs) return
        val api = StationAudioService.instance?.musicPlayer?.api ?: homeArtworkApi
        val generation = homeCoverGeneration
        homeCoverLoading = true
        homeCoverExecutor.execute {
            val bmp = api.loadCoverBitmap(url, 400)
            handler.post {
                if (isFinishing || isDestroyed || generation != homeCoverGeneration) return@post
                homeCoverLoading = false
                if (bmp != null) setHomeCoverArt(bmp)
                else {
                    homeCoverRetryAfterMs = SystemClock.elapsedRealtime() + 15_000L
                    handler.postDelayed({
                        if (!isFinishing && !isDestroyed && generation == homeCoverGeneration)
                            updateMusicArtwork(latestMusicSnap.currentTrack)
                    }, 15_100L)
                }
            }
        }
    }

    private fun renderMusicSnapshot(snap: YmPlayerSnapshot, forceViews: Boolean = false) {
        latestMusicSnap = snap
        maybeOpenMusicTv(snap)
        updateMusicArtwork(snap.currentTrack)
        if (::screensaverOverlay.isInitialized && screensaverOverlay.isOpen) {
            screensaverOverlay.updateMusic(snap, homeCoverBitmap?.takeIf { !it.isRecycled })
        }
        LiveOrbState.musicPlaying = snap.playing

        val tr = snap.currentTrack
        if (currentPage == 1 || forceViews) {
            if (homeCoverBitmap == null) {
                val radio = snap.sourceType == "radio"
                ivHomeCover.scaleType = if (radio) ImageView.ScaleType.FIT_CENTER else ImageView.ScaleType.FIT_XY
                ivHomeCover.setImageResource(if (radio) R.drawable.ic_radio_app else R.drawable.cover_placeholder)
            }
            val srcNorm = MusicHomeDisplayPolicy.normalizeProvider(snap.sourceType)
            tvHomeSourceBadge.text = snap.sourceLabel.ifBlank { MusicHomeDisplayPolicy.sourceLabel(srcNorm) }.uppercase(Locale.getDefault())
            val (badgeBg, badgeFg) = when (srcNorm) {
                "spotify" -> Color.parseColor("#2E1DB954") to UiTokens.ACTIVE
                "soundcloud" -> Color.parseColor("#2EFF5500") to Color.parseColor("#FDBA74")
                "radio" -> UiTokens.SELECTED to UiTokens.ACCENT
                else -> Color.parseColor("#26FFFFFF") to UiTokens.TEXT_PRIMARY
            }
            (tvHomeSourceBadge.background as? GradientDrawable)?.setColor(badgeBg)
            tvHomeSourceBadge.setTextColor(badgeFg)
            rebuildQuickMixRow(if (srcNorm == "external") preferredMusicProvider else srcNorm)

            tvHomeCodecBadge.visibility = View.GONE

            val err = snap.lastError
            val errClean = err.removePrefix("AUTH_REQUIRED:").trim()
            when {
                err.isNotBlank() -> {
                    SpriteIcons.setBadge(tvHomeAuthBadge, R.drawable.ic_sp_warn, errClean, 13, 5)
                    tvHomeAuthBadge.setTextColor(Color.parseColor("#FCA5A5"))
                }
                snap.buffering -> {
                    SpriteIcons.setBadge(tvHomeAuthBadge, 0, "Загрузка потока...")
                    tvHomeAuthBadge.setTextColor(UiTokens.TEXT_SECONDARY)
                }
                srcNorm == "spotify" -> {
                    val spLbl = when {
                        snap.playing -> "SPOTIFY · ИГРАЕТ"
                        snap.paused -> "SPOTIFY · ПАУЗА"
                        snap.spotifyLinked -> "SPOTIFY · ПОДКЛЮЧЁН"
                        else -> "SPOTIFY CONNECT · ГОТОВ"
                    }
                    SpriteIcons.setBadge(tvHomeAuthBadge, R.drawable.ic_sp_dot_ok, spLbl, 10, 5)
                    tvHomeAuthBadge.setTextColor(UiTokens.ACTIVE)
                }
                srcNorm == "external" -> {
                    val extName = snap.sourceLabel.ifBlank { "ПЛЕЕР" }.uppercase(Locale.getDefault())
                    val extLbl = when {
                        snap.buffering -> "$extName · ЗАГРУЗКА"
                        snap.playing -> "$extName · ИГРАЕТ"
                        snap.paused -> "$extName · ПАУЗА"
                        else -> extName
                    }
                    SpriteIcons.setBadge(tvHomeAuthBadge, R.drawable.ic_sp_dot_ok, extLbl, 10, 5)
                    tvHomeAuthBadge.setTextColor(UiTokens.TEXT_SECONDARY)
                }
                srcNorm == "radio" -> {
                    val liveLbl = when {
                        snap.buffering -> "РАДИО · ЗАГРУЗКА"
                        snap.playing -> "РАДИО · В ЭФИРЕ"
                        snap.paused -> "РАДИО · ПАУЗА"
                        else -> "РАДИО"
                    }
                    SpriteIcons.setBadge(tvHomeAuthBadge, R.drawable.ic_sp_dot_ok, liveLbl, 10, 5)
                    tvHomeAuthBadge.setTextColor(UiTokens.ACCENT)
                }
                srcNorm == "soundcloud" -> {
                    val scLbl = when {
                        snap.playing -> "SOUNDCLOUD · ИГРАЕТ"
                        snap.paused -> "SOUNDCLOUD · ПАУЗА"
                        else -> "SOUNDCLOUD · ПОТОК"
                    }
                    SpriteIcons.setBadge(tvHomeAuthBadge, R.drawable.ic_sp_dot_ok, scLbl, 10, 5)
                    tvHomeAuthBadge.setTextColor(Color.parseColor("#FDBA74"))
                }
                snap.account.loggedIn -> {
                    val nm = snap.account.login.ifBlank { snap.account.fullName.ifBlank { "OK" } }
                    val plus = if (snap.account.hasPlus) " · Плюс" else ""
                    SpriteIcons.setBadge(tvHomeAuthBadge, R.drawable.ic_sp_dot_ok, "$nm$plus", 10, 5)
                    tvHomeAuthBadge.setTextColor(UiTokens.ACTIVE)
                }
                else -> {
                    SpriteIcons.setBadge(tvHomeAuthBadge, 0, "Нужен вход · нажмите «Плеер»")
                    tvHomeAuthBadge.setTextColor(UiTokens.TEXT_MUTED)
                }
            }

            // Progress and timer only make sense with a track; keep their space so the card doesn't jump.
            val progressVis = if (tr != null) View.VISIBLE else View.INVISIBLE
            pbHomeTrack.visibility = progressVis
            tvHomeTrackTime.visibility = progressVis

            if (tr != null) {
                tvHomeTrackTitle.text = tr.title
                tvHomeTrackArtist.text = when {
                    tr.artists.isNotBlank() && tr.album.isNotBlank() -> "${tr.artists}  ·  ${tr.album}"
                    tr.artists.isNotBlank() -> tr.artists
                    tr.album.isNotBlank() -> tr.album
                    else -> snap.sourceLabel
                }
                if (srcNorm == "radio") {
                    pbHomeTrack.progress = if (snap.playing) 1000 else 0
                    tvHomeTrackTime.text = if (snap.codecLabel.isNotBlank()) {
                        "ПРЯМОЙ ЭФИР · ${snap.codecLabel}"
                    } else {
                        "ПРЯМОЙ ЭФИР"
                    }
                } else {
                    val dur = maxOf(snap.durationMs, tr.durationMs)
                    val pos = snap.positionMs.coerceAtLeast(0L)
                    pbHomeTrack.progress = if (dur > 0L) ((pos * 1000L) / dur).toInt().coerceIn(0, 1000) else if (snap.playing) 1000 else 0
                    tvHomeTrackTime.text = if (dur > 0L) {
                        "${formatTimeMs(pos)} / ${formatTimeMs(dur)}"
                    } else if (pos > 0L) {
                        formatTimeMs(pos)
                    } else {
                        snap.sourceLabel
                    }
                }

                if (forceViews || lastTrackLiked != tr.liked) {
                    lastTrackLiked = tr.liked
                    btnHomeLike.icon.setImageDrawable(
                        getDrawable(if (tr.liked) R.drawable.ic_heart_filled else R.drawable.ic_heart_outline)
                    )
                }

            } else {
                tvHomeTrackTitle.text = MusicHomeDisplayPolicy.idleTitle(srcNorm)
                tvHomeTrackArtist.text = MusicHomeDisplayPolicy.idleSubtitle(srcNorm, LiveOrbState.effectiveName())
                pbHomeTrack.progress = 0
                tvHomeTrackTime.text = "00:00 / 00:00"
                if (forceViews || lastTrackLiked != false) {
                    lastTrackLiked = false
                    btnHomeLike.icon.setImageDrawable(getDrawable(R.drawable.ic_heart_outline))
                }
            }

            val ppKey = "${snap.buffering}|${snap.playing}"
            if (forceViews || ppKey != lastPlayPauseIconKey) {
                lastPlayPauseIconKey = ppKey
                val ppIcon = getDrawable(
                    when {
                        snap.buffering -> R.drawable.ic_refresh
                        snap.playing -> R.drawable.ic_pause
                        else -> R.drawable.ic_play
                    }
                )?.mutate()?.apply {
                    setTint(Color.WHITE)
                }
                btnHomePlayPause.icon.setImageDrawable(ppIcon)
            }
            val hideLike = (srcNorm == "external")
            val hideShuffle = (srcNorm == "radio" || srcNorm == "soundcloud" || srcNorm == "spotify" || srcNorm == "external")
            if ((hideLike && btnHomeLike.root.hasFocus()) || (hideShuffle && btnHomeShuffle.root.hasFocus())) {
                btnHomePlayPause.root.requestFocus()
            }
            btnHomeLike.root.visibility = if (hideLike) View.GONE else View.VISIBLE
            btnHomeShuffle.root.visibility = if (hideShuffle) View.GONE else View.VISIBLE
            (btnHomeOpen.getChildAt(btnHomeOpen.childCount - 1) as? TextView)?.text =
                if (srcNorm == "external") "Открыть плеер" else "Полный плеер"
            if (forceViews || lastTrackShuffle != snap.shuffle) {
                lastTrackShuffle = snap.shuffle
                btnHomeShuffle.root.isSelected = snap.shuffle
                val shIcon = getDrawable(R.drawable.ic_shuffle)?.mutate()?.apply {
                    setTint(Color.parseColor(if (snap.shuffle) "#90D1FF" else "#DBE3F0"))
                }
                btnHomeShuffle.icon.setImageDrawable(shIcon)
            }
        }
    }

    private fun formatTimeMs(ms: Long): String {
        val secTotal = (ms / 1000L).coerceAtLeast(0L)
        val m = secTotal / 60L
        val s = secTotal % 60L
        return String.format(Locale.US, "%02d:%02d", m, s)
    }

    private fun sendMusicServiceCmd(cmd: String, extraAction: String = "") {
        val p = StationAudioService.instance?.musicPlayer
        if (p != null) {
            when (cmd) {
                "play_my_wave" -> p.playMyWave("any", "", openUiOnAuthNeeded = true)
                "action" -> sendMusicAction(extraAction)
            }
            return
        }
        try {
            startForegroundServiceCompat(Intent(this, StationAudioService::class.java).apply {
                action = StationAudioService.ACTION_MUSIC_CMD
                putExtra("cmd", cmd)
                if (extraAction.isNotEmpty()) putExtra("action", extraAction)
            })
        } catch (t: Throwable) {
            Toast.makeText(this, "Ошибка музыки: ${t.message}", Toast.LENGTH_SHORT).show()
        }
    }

    private fun sendMusicAction(action: String) {
        val svc = StationAudioService.instance
        val targetSvc = MusicHomeDisplayPolicy.resolveTransportService(latestMusicSnap, preferredMusicProvider)
        if (svc != null) {
            svc.dispatchMusicAction(action, service = targetSvc, externalPackage = latestMusicSnap.externalPackage)
            return
        }
        sendMusicServiceCmd("action", action)
    }

    private fun launchRadio(sourceView: View? = null) {
        launchWithGlassTransition(sourceView) {
            try {
                val i = Intent(this, RadioActivity::class.java).apply {
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                }
                startActivity(i)
                overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
            } catch (t: Throwable) {
                Toast.makeText(this, "Не удалось открыть Радио: ${t.message}", Toast.LENGTH_SHORT).show()
            }
        }
    }

    private fun openMusicPlayer(provider: String? = null, slide: Boolean = false) {
        val motion = getSharedPreferences("music_tv", MODE_PRIVATE).getInt("motion", 0)
        val animate = slide && motion == 0 && hdmiRenderAllowed &&
            (Build.VERSION.SDK_INT < 26 || ValueAnimator.areAnimatorsEnabled())
        val player = Intent(this, MusicTvActivity::class.java).apply {
            if (!provider.isNullOrBlank()) putExtra("provider", provider)
            if (animate) putExtra("home_slide", true)
        }
        try {
            startActivity(player)
            if (animate) overridePendingTransition(R.anim.music_in, R.anim.home_out)
            else if (motion == 2) overridePendingTransition(0, 0)
        } catch (_: RuntimeException) {
            Toast.makeText(this, "Не удалось открыть плеер", Toast.LENGTH_SHORT).show()
        }
    }

    private fun launchYandexMusic(sourceView: View? = null, provider: String? = null) {
        if (!getSharedPreferences("music_tv", MODE_PRIVATE).getBoolean("classic",false) &&
            (provider.isNullOrBlank() || TvMusicServices.supported(provider) != null)) {
            openMusicPlayer(provider, slide = currentPage == 0)
            return
        }
        launchWithGlassTransition(sourceView) {
            try {
                val i = Intent(this, YandexMusicActivity::class.java).apply {
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                    if (!provider.isNullOrBlank()) putExtra("provider", provider)
                }
                startActivity(i)
                overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
            } catch (t: Throwable) {
                Toast.makeText(this, "Не удалось открыть Яндекс Музыку: ${t.message}", Toast.LENGTH_SHORT).show()
            }
        }
    }

    private fun launchMarket(sourceView: View? = null) {
        launchWithGlassTransition(sourceView) {
            try {
                val i = Intent(this, MarketActivity::class.java).apply {
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                }
                startActivity(i)
                overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
            } catch (t: Throwable) {
                Toast.makeText(this, "Не удалось открыть Маркет приложений: ${t.message}", Toast.LENGTH_SHORT).show()
            }
        }
    }

    private val otaDialogPollRunnable = object : Runnable {
        override fun run() {
            if (otaDialog?.isShowing != true) return
            thread(isDaemon = true) {
                try {
                    val conn = (URL("http://127.0.0.1:8080/api/ota/status").openConnection() as HttpURLConnection).apply {
                        connectTimeout = 900
                        readTimeout = 1200
                    }
                    if (conn.responseCode == 200) {
                        val txt = conn.inputStream.bufferedReader().use { it.readText() }
                        val o = JSONObject(txt)
                        handler.post { applyOtaUi(o) }
                    }
                    conn.disconnect()
                } catch (_: Throwable) {}
            }
            handler.postDelayed(this, 1000L)
        }
    }

    private fun applyOtaUi(ota: JSONObject?) {
        if (ota != null) otaLatestJson = ota
        val cur = ota ?: otaLatestJson ?: return
        val avail = cur.optBoolean("updateAvailable", false)
        val busy = cur.optBoolean("busy", false)
        val otaState = cur.optString("state")
        if (setupCompletedState == true && otaState in setOf("downloading", "verifying", "installing", "restarting") && !isFinishing) {
            try {
                otaDialog?.dismiss()
                startActivity(Intent(this, OtaProgressActivity::class.java).apply {
                    putExtra("targetVersion", cur.optString("latestVersion", ""))
                    addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP)
                })
            } catch (_: Exception) {}
        }
        val latestVer = cur.optString("latestVersion", "")
        val pct = cur.optInt("progressPct", 0)
        val replacement = OtaUiGuard.sameVersion(cur.optString("installedVersion"), latestVer)
        val key = "$avail|$busy|$latestVer|$replacement|${if (busy) pct else -1}"
        if (key != lastOtaBtnKey && ::btnOtaUpdate.isInitialized) {
            lastOtaBtnKey = key
            when {
                busy -> {
                    SpriteIcons.setBadge(btnOtaUpdate, R.drawable.ic_sp_hourglass, "$pct%", 13, 5)
                    btnOtaUpdate.setBackgroundResource(R.drawable.bg_choice_tv)
                    btnOtaUpdate.setTextColor(UiTokens.ACCENT)
                }
                avail -> {
                    val label = when {
                        replacement -> "Сборка"
                        latestVer.isNotBlank() -> "v$latestVer"
                        else -> "Обновить"
                    }
                    SpriteIcons.setBadge(btnOtaUpdate, R.drawable.ic_sp_download, label, 13, 5)
                    btnOtaUpdate.setBackgroundResource(R.drawable.bg_choice_tv)
                    btnOtaUpdate.setTextColor(Color.parseColor("#FFE5A8"))
                }
                else -> {
                    SpriteIcons.setBadge(btnOtaUpdate, R.drawable.ic_sp_download, "Обновления", 13, 5)
                    btnOtaUpdate.setBackgroundResource(R.drawable.bg_choice_tv)
                    btnOtaUpdate.setTextColor(UiTokens.TEXT_PRIMARY)
                }
            }
        }
        refreshOtaDialogViews()
    }

    private fun refreshOtaDialogViews() {
        val dlg = otaDialog ?: return
        if (!dlg.isShowing) return
        val o = otaLatestJson
        val tv = otaDialogStatusTv
        val clTv = otaDialogChangelogTv
        val instBtn = otaDialogInstallBtn
        if (o == null) {
            tv?.text = "Проверка обновлений..."
            clTv?.visibility = View.GONE
            instBtn?.isEnabled = false
            return
        }
        val instVer = o.optString("installedVersion", BuildConfig.VERSION_NAME)
        val latVer = o.optString("latestVersion", "")
        val replacement = OtaUiGuard.sameVersion(instVer, latVer)
        val st = o.optString("state", "idle")
        val busy = o.optBoolean("busy", false)
        val avail = o.optBoolean("updateAvailable", false)
        val selection = OtaSelection.from(o)
        val locked = busy || otaInstallRequested || otaTrackPending || o.optBoolean("awaitingBoot")
        val noPackage = o.optBoolean("olderBuild") || o.optBoolean("betaUnavailable")
        otaTracks?.let { row ->
            row.visibility = if (selection.known) View.VISIBLE else View.GONE
            for (i in 0 until row.childCount) {
                val item = row.getChildAt(i) as TextView
                val active = selection.track == item.tag
                val label = if (item.tag == "beta") "Бета" else "Стабильный"
                val caption = if (active) "✓  $label" else label
                if (item.text != caption) item.text = caption
                item.isSelected = active
                item.isClickable = !active && !locked
                item.alpha = if (locked) .56f else 1f
            }
        }
        dlg.getButton(AlertDialog.BUTTON_NEUTRAL)?.isEnabled = !locked
        val pct = o.optInt("progressPct", 0)
        val ptxt = o.optString("progressText", "")
        val err = o.optString("error", "")
        val lastErr = o.optString("lastError", "")
        val effectiveErr = err.ifBlank { lastErr }
        val launcherDaemonMismatch = OtaUiGuard.isVersionMismatch(BuildConfig.VERSION_NAME, instVer)
        val chArr = o.optJSONArray("changedComponents")
        val comps = buildString {
            if (chArr != null && chArr.length() > 0) {
                for (i in 0 until chArr.length()) {
                    if (i > 0) append(", ")
                    val comp = when (val rawC = chArr.optString(i)) {
                        "daemon" -> "система"
                        "launcher" -> "ТВ-экран"
                        "ime" -> "клавиатура"
                        "bootanimation" -> "заставка"
                        else -> rawC
                    }
                    append(comp)
                }
            }
        }
        val sb = android.text.SpannableStringBuilder()
        sb.append("Прошивка станции v").append(instVer).append('\n')
        if (selection.known) {
            val installed = if (o.optString("installedTrack") == "beta") "Бета" else "Стабильный"
            val channel = if (selection.beta) "Бета" else "Стабильный"
            if (installed != channel) sb.append("Установлен канал «$installed». Выбран «$channel».\n")
        }
        if (launcherDaemonMismatch) {
            sb.append("⚠ ТВ-лаунчер v").append(BuildConfig.VERSION_NAME)
                .append(" отличается от службы v").append(instVer).append(" — требуется обновление\n")
        }
        if (avail && latVer.isNotBlank()) {
            sb.append(if (replacement) "Другая сборка v" else "Новая версия v").append(latVer)
            if (comps.isNotBlank()) sb.append(" — ").append(comps)
            sb.append('\n')
        }
        sb.append('\n')
        when {
            otaTrackPending -> sb.append("Сохраняем канал…")
            o.optBoolean("betaUnavailable") -> sb.append("Для вашей станции пока нет бета-версии.")
            o.optBoolean("olderBuild") -> sb.append("Установленная сборка новее. Дождитесь следующего выпуска.")
            st == "error" -> sb.append(SpriteIcons.makeInlineText(this, listOf(R.drawable.ic_sp_cross to " Ошибка: ${effectiveErr.ifBlank { ptxt }}"), 14))
            busy -> sb.append(SpriteIcons.makeInlineText(this, listOf(R.drawable.ic_sp_hourglass to " $pct% — $ptxt"), 14))
            avail && replacement -> sb.append("Можно заменить изменённые компоненты сборкой из канала обновлений.")
            avail -> sb.append(SpriteIcons.makeInlineText(this, listOf(R.drawable.ic_sp_sparkle to " Доступно обновление. Во время установки станция перезагрузится."), 14))
            st == "up_to_date" && launcherDaemonMismatch ->
                sb.append("Новой версии службы нет. Для восстановления нужен пакет с совместимым ТВ-лаунчером.")
            st == "up_to_date" -> sb.append(SpriteIcons.makeInlineText(this, listOf(R.drawable.ic_sp_check to " ${ptxt.ifBlank { "Установлена актуальная версия" }}"), 14))
            else -> sb.append("Нажмите «Проверить обновления» для поиска новой версии.")
        }
        tv?.text = sb
        val cl = o.optString("changelog", "")
        if (cl.isNotBlank()) {
            clTv?.visibility = View.VISIBLE
            clTv?.text = (if (replacement) "Описание сборки" else "Что нового") + "\n$cl"
        } else {
            clTv?.visibility = View.GONE
        }
        instBtn?.visibility = if (noPackage) View.GONE else View.VISIBLE
        instBtn?.isEnabled = !locked && !noPackage && selection.installable &&
            (avail || st == "up_to_date" || launcherDaemonMismatch || (st == "error" && latVer.isNotBlank()))
        instBtn?.text = when {
            busy -> "Обновление ($pct%)..."
            avail && replacement -> "Заменить сборку"
            avail && latVer.isNotBlank() -> "Установить v$latVer"
            launcherDaemonMismatch -> "Восстановить"
            else -> "Переустановить"
        }
    }

    private fun openOtaDialog() {
        try { otaDialog?.dismiss() } catch (_: Throwable) {}
        val body = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(22), dp(16), dp(22), dp(8))
        }
        val statusTv = TextView(this).apply {
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 13.5f
            setLineSpacing(dp(3).toFloat(), 1.0f)
        }
        val changelogTv = TextView(this).apply {
            setTextColor(Color.parseColor("#93C5FD"))
            textSize = 12.5f
            setPadding(0, dp(10), 0, 0)
            visibility = View.GONE
        }
        val tracks = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            visibility = View.GONE
            setPadding(0, 0, 0, dp(10))
        }
        for (track in listOf("stable", "beta")) {
            tracks.addView(TextView(this).apply {
                tag = track
                textSize = 14f
                gravity = Gravity.CENTER
                setTextColor(Color.WHITE)
                setBackgroundResource(R.drawable.bg_choice_tv)
                isFocusable = true
                setOnClickListener {
                    val current = otaLatestJson ?: return@setOnClickListener
                    if (current.optString("releaseTrack") == track || current.optBoolean("busy") ||
                        current.optBoolean("awaitingBoot") || otaTrackPending || otaInstallRequested) return@setOnClickListener
                    otaTrackPending = true
                    refreshOtaDialogViews()
                    thread(name = "SelectUpdateTrack", isDaemon = true) {
                        val result = postStationApi("/api/ota/check", JSONObject().put("releaseTrack", track))
                        handler.post {
                            otaTrackPending = false
                            if (isFinishing || isDestroyed) return@post
                            val actual = result?.optJSONObject("ota")
                            applyOtaUi(actual)
                            if (result?.optBoolean("ok") != true || actual?.optString("releaseTrack") != track) {
                                Toast.makeText(this@MainActivity, result?.optString("message")?.takeIf { it.isNotBlank() }
                                    ?: "Не удалось подтвердить смену канала", Toast.LENGTH_LONG).show()
                            }
                            if (otaDialog?.isShowing == true) {
                                handler.removeCallbacks(otaDialogPollRunnable)
                                handler.post(otaDialogPollRunnable)
                            }
                        }
                    }
                }
            }, LinearLayout.LayoutParams(0, dp(42), 1f).apply { marginEnd = dp(6) })
        }
        body.addView(tracks)
        otaTracks = tracks
        body.addView(statusTv)
        body.addView(changelogTv)
        otaDialogStatusTv = statusTv
        otaDialogChangelogTv = changelogTv

        if (isFinishing || isDestroyed) return
        val dlg = AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
            .setTitle("Обновление прошивки")
            .setIcon(R.drawable.openstation_avatar)
            .setView(ScrollView(this).apply { addView(body) })
            .setPositiveButton("Установить обновление", null)
            .setNeutralButton("Проверить обновления", null)
            .setNegativeButton("Закрыть") { d, _ -> d.dismiss() }
            .create()
        dlg.setOnDismissListener {
            handler.removeCallbacks(otaDialogPollRunnable)
            if (otaDialog === dlg) {
                otaDialog = null
                otaDialogStatusTv = null
                otaDialogChangelogTv = null
                otaDialogInstallBtn = null
                otaTracks = null
            }
        }
        otaDialog = dlg
        dlg.show()
        MenuNarrator.dialog(dlg)

        val posBtn = dlg.getButton(AlertDialog.BUTTON_POSITIVE)
        val neuBtn = dlg.getButton(AlertDialog.BUTTON_NEUTRAL)
        otaDialogInstallBtn = posBtn
        listOf(posBtn, neuBtn, dlg.getButton(AlertDialog.BUTTON_NEGATIVE)).forEach { button ->
            button?.apply {
                isAllCaps = false
                isFocusable = true
                setTextColor(Color.WHITE)
                setBackgroundResource(R.drawable.bg_choice_tv)
                setPadding(dp(13), dp(8), dp(13), dp(8))
                (layoutParams as? ViewGroup.MarginLayoutParams)?.let { params ->
                    params.marginStart = dp(4)
                    params.marginEnd = dp(4)
                    layoutParams = params
                }
            }
        }
        neuBtn?.requestFocus()
        posBtn?.setOnClickListener {
            val cur = otaLatestJson ?: return@setOnClickListener
            val force = !cur.optBoolean("updateAvailable")
            val selection = OtaSelection.from(cur)
            val target = selection.version
            val prompt = otaInstallPrompt(this, cur.optString("installedVersion"), target, force, selection.beta) {
                val latest = otaLatestJson
                if (latest == null || selection != OtaSelection.from(latest) || otaTrackPending ||
                    latest.optBoolean("updateAvailable") == force || !posBtn.isEnabled || otaInstallRequested
                ) {
                    Toast.makeText(this, "Статус изменился. Проверьте версию ещё раз.", Toast.LENGTH_SHORT).show()
                    return@otaInstallPrompt
                }
                otaInstallRequested = true
                posBtn.isEnabled = false
                thread(name = "InstallStationUpdate", isDaemon = true) {
                    val result = postStationApi("/api/ota/install", selection.request(force))
                    handler.post {
                        otaInstallRequested = false
                        if (isFinishing || isDestroyed) return@post
                        if (result?.optBoolean("ok") != true) {
                            Toast.makeText(this, result?.optString("message")?.takeIf { it.isNotBlank() }
                                ?: "Не удалось запустить установку.", Toast.LENGTH_LONG).show()
                        }
                        result?.optJSONObject("ota")?.let { applyOtaUi(it) }
                        handler.removeCallbacks(otaDialogPollRunnable)
                        if (dlg.isShowing) handler.post(otaDialogPollRunnable)
                    }
                }
            }
            showTrackedDialog(prompt)?.let { focusOtaCancel(it) }
        }
        neuBtn?.setOnClickListener {
            postAsync("http://127.0.0.1:8080/api/ota/check", "{}")
            Toast.makeText(this, "Проверка GitHub...", Toast.LENGTH_SHORT).show()
            handler.removeCallbacks(otaDialogPollRunnable)
            handler.postDelayed(otaDialogPollRunnable, 250L)
        }

        refreshOtaDialogViews()
        handler.removeCallbacks(otaDialogPollRunnable)
        handler.post(otaDialogPollRunnable)
    }

    private fun openSetupWizard(manual: Boolean, postOtaVer: String = "") {
        try {
            val i = Intent(this, SetupWizardActivity::class.java).apply {
                putExtra(SetupWizardActivity.EXTRA_MANUAL, manual)
                if (postOtaVer.isNotEmpty()) {
                    putExtra(SetupWizardActivity.EXTRA_POST_OTA_VER, postOtaVer)
                }
                addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP)
            }
            startActivity(i)
        } catch (t: Throwable) {
            Toast.makeText(this, "Не удалось открыть мастер: ${t.message}", Toast.LENGTH_SHORT).show()
        }
    }

    private fun triggerAlice() {
        val activeNow = (LiveOrbState.assistantState != "idle" && LiveOrbState.assistantState != "error") ||
            (assistantState != "idle" && assistantState != "error")
        if (activeNow) {
            postAsync("http://127.0.0.1:8080/api/assistant/stop", "{}")
        } else {
            postAsync("http://127.0.0.1:8080/api/assistant/trigger", """{"reason":"launcher"}""")
        }
    }

    private fun applyRingMode(next: String) {
        ringMode = next
        syncPills()
        val body = JSONObject().put("ledRing", JSONObject().put("mode", next)).toString()
        postAsync("http://127.0.0.1:8080/api/config", body)
    }

    private fun toggleMute() {
        if (muteSaving) return
        if (micHardwareMuted) {
            Toast.makeText(this, "Сначала отпустите кнопку отключения микрофона на станции", Toast.LENGTH_LONG).show()
            return
        }
        val next = !micMuted
        muteSaving = true
        syncPills()
        val body = JSONObject().put("audio", JSONObject().put("micMuted", next)).toString()
        thread(isDaemon = true) {
            val ok = httpPostJson("http://127.0.0.1:8080/api/config", body, 4000)
            handler.post {
                if (isFinishing || isDestroyed) return@post
                muteSaving = false
                if (ok) micMuted = micHardwareMuted || next
                else Toast.makeText(this, "Не удалось изменить состояние микрофона", Toast.LENGTH_SHORT).show()
                syncPills()
                pollDaemonStatus()
            }
        }
    }

    private fun applyOutputRoute(next: String) {
        if (routeSaving || next !in StationCapabilities.audioRoutes) return
        routeSaving = true
        syncPills()
        val body = JSONObject().put("route", next).toString()
        thread(isDaemon = true) {
            val ok = httpPostJson("http://127.0.0.1:8080/api/audio/route", body, 4000)
            handler.post {
                if (isFinishing || isDestroyed) return@post
                routeSaving = false
                if (ok) outputRoute = next
                else Toast.makeText(this, "Не удалось изменить выход звука", Toast.LENGTH_SHORT).show()
                syncPills()
                pollDaemonStatus()
            }
        }
    }

    private fun cycleEqPreset() {
        val order = StationCapabilities.eqPresets
        if (order.isEmpty()) return
        applyEqPreset(order[(order.indexOf(eqPreset) + 1) % order.size])
    }

    private fun applyEqPreset(next: String) {
        eqPreset = next
        if (::eqWidgetController.isInitialized) {
            eqWidgetController.setLocalPreset(next)
        }
        syncPills()
        syncHomeWidgetsUi()
        try {
            startForegroundServiceCompat(Intent(this, StationAudioService::class.java).apply {
                action = StationAudioService.ACTION_SET_EQ
                putExtra(StationAudioService.EXTRA_PRESET, next)
            })
        } catch (_: Throwable) {}
        val body = JSONObject().put("audio", JSONObject().put("eqPreset", next)).toString()
        postAsync("http://127.0.0.1:8080/api/config", body)
    }

    private fun sendCec(cmd: String) {
        val body = JSONObject().put("cmd", cmd).toString()
        postAsync("http://127.0.0.1:8080/api/remote/cec", body)
        val msg = if (cmd == "standby") "Выключение ТВ отправлено" else "Включение ТВ отправлено"
        Toast.makeText(this, msg, Toast.LENGTH_SHORT).show()
    }

    private val visualizerStyles = listOf(
        "stock_wave" to "Волна Макс",
        "stock_bars" to "Столбики Макс",
        "stock_pads" to "Плитки Макс",
        "stock_bricks" to "Кирпичики Макс",
        "stock_fluid" to "Жидкость Макс",
        "pulse_bars" to "Эквалайзер",
        "beat_wave" to "Аудио-волна",
        "bass_nova" to "Бас-нова",
        "mirror_meter" to "Зеркало",
        "spark_burst" to "Искры",
        "vu_plasma" to "VU-плазма",
        "track_title" to "Трек"
    )

    private fun visualizerLabel(style: String): String =
        visualizerStyles.firstOrNull { it.first == style }?.second ?: "Эквалайзер"

    private fun setVisualizerStyle(next: String) {
        val name = visualizerLabel(next)
        LiveOrbState.visualizerStyle = next
        LiveOrbState.previewUntilMs = System.currentTimeMillis() + 8000L
        tileVis.label.text = name
        Toast.makeText(this, "Визуализация экранчика: $name", Toast.LENGTH_SHORT).show()
        val body = JSONObject()
            .put("ledScreen", JSONObject().put("visualizerStyle", next))
            .toString()
        postAsync("http://127.0.0.1:8080/api/config", body)
    }

    private fun makeWidgetCard(onClick: () -> Unit): LinearLayout {
        return LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            UiTokens.surface(this)
            elevation = dp(10).toFloat()
            setPadding(dp(14), dp(10), dp(14), dp(10))
            isFocusable = true
            isClickable = true

            setOnClickListener { onClick() }
        }
    }

    private fun toggleBtFromWidget() {
        btEnabledState = !btEnabledState
        btDiscoverableState = btEnabledState
        syncHomeWidgetsUi()
        postAsync("http://127.0.0.1:8080/api/bluetooth/toggle", "{}")
    }

    private fun showWidgetsConfigDialog() {
        showHomeCustomizationMenu()
    }

    private fun applyWidgetsVisibility() {
        val prefs = getSharedPreferences("openstation_widgets", MODE_PRIVATE)
        if (!prefs.getBoolean("widgets_v2_initialized", false)) {
            prefs.edit()
                .putBoolean("widgets_v2_initialized", true)
                .putBoolean("widget_eq", false)
                .putBoolean("widget_bt", false)
                .putBoolean("widget_weather", false)
                .putBoolean("widget_remote", false)
                .apply()
        }
        val showEq = prefs.getBoolean("widget_eq", false)
        val showBt = prefs.getBoolean("widget_bt", false)
        val showWeather = prefs.getBoolean("widget_weather", false)
        val showRemote = prefs.getBoolean("widget_remote", false)

        if (::eqWidgetController.isInitialized) {
            eqWidgetController.rootCard.visibility = if (showEq) View.VISIBLE else View.GONE
        }
        if (::wBtCard.isInitialized) wBtCard.visibility = if (showBt) View.VISIBLE else View.GONE
        if (::wWeatherCard.isInitialized) wWeatherCard.visibility = if (showWeather) View.VISIBLE else View.GONE
        if (::wRemoteCard.isInitialized) wRemoteCard.visibility = if (showRemote) View.VISIBLE else View.GONE
        if (::wLeftCol.isInitialized) wLeftCol.visibility = if (showEq || showBt) View.VISIBLE else View.GONE
        if (::wRightCol.isInitialized) wRightCol.visibility = if (showWeather || showRemote) View.VISIBLE else View.GONE
        if (::homeTimepiece.isInitialized) homeTimepiece.compact = showEq || showBt || showWeather || showRemote
        fitHomeDock()
    }

    private var remoteStatusPending = false

    private fun showStationWeather() {
        val reading = StationWeather.shared.current
        if (reading != null) {
            weatherOverlay.showWeather(reading.temp, reading.condition, reading.text, reading.city)
        } else {
            val hint = if (StationWeather.shared.loading) "Узнаём погоду…" else "Проверьте город и подключение к сети"
            Toast.makeText(this, hint, Toast.LENGTH_SHORT).show()
        }
    }

    private var displayedWeather: StationWeather.Reading? = null
    private fun syncWeatherHeader() {
        val hasCard = currentPage == 0 && ::wWeatherCard.isInitialized && wWeatherCard.visibility == View.VISIBLE
        tvTopWeather.visibility = if (displayedWeather == null || hasCard) View.GONE else View.VISIBLE
    }

    private fun syncStationWeather() {
        val weather = StationWeather.shared.current
        if (weather != displayedWeather) {
            displayedWeather = weather
            if (weather != null) {
                SpriteIcons.setBadge(tvTopWeather, SpriteIcons.weatherDrawableRes(weather.condition),
                    ScreensaverScenes.formatTemperature(weather.temp), 16, 5)
            }
        }
        syncWeatherHeader()
        if (!::tvWidgetWeatherTemp.isInitialized) return
        fun TextView.show(value: String) {
            if (!value.contentEquals(text)) text = value
        }
        tvWidgetWeatherCity.show(weather?.city?.takeIf { it.isNotBlank() }?.uppercase(Locale.getDefault()) ?: "ПОГОДА СТАНЦИИ")
        tvWidgetWeatherTemp.show(weather?.let { ScreensaverScenes.formatTemperature(it.temp) } ?: "—°")
        tvWidgetWeatherDesc.show(weather?.text?.ifBlank { "Обновлено" }
            ?: if (StationWeather.shared.loading) "Узнаём погоду…" else "Погода недоступна")
    }

    private fun syncHomeWidgetsUi() {
        fun TextView.show(value: String) {
            if (!value.contentEquals(text)) text = value
        }
        if (::tvWidgetBtState.isInitialized && ::vWidgetBtDotBg.isInitialized) {
            val color = when {
                btDiscoverableState -> UiTokens.ACTIVE
                btEnabledState -> 0xff10d281.toInt()
                else -> UiTokens.TEXT_MUTED
            }
            if (Build.VERSION.SDK_INT < 24 || vWidgetBtDotBg.color?.defaultColor != color) {
                vWidgetBtDotBg.setColor(color)
            }
            tvWidgetBtState.show(when {
                btDiscoverableState -> "Поиск пары: ${StationCapabilities.editionName}"
                btEnabledState -> "Включена · Готова к музыке"
                else -> "Выключена · Нажмите"
            })
        }
        syncStationWeather()
        // Resolving a paired remote makes several synchronous Bluetooth binder calls.
        if (::tvWidgetRemoteState.isInitialized && !remoteStatusPending && !appLoadExecutor.isShutdown) {
            remoteStatusPending = true
            appLoadExecutor.execute {
                val st = StationAudioService.instance?.bleRemoteManager?.getRemoteStatus()
                handler.post {
                    remoteStatusPending = false
                    if (isFinishing || isDestroyed || st == null) return@post
                    val bat = if (st.batteryPct >= 0) " · ${st.batteryPct}%" else ""
                    tvWidgetRemoteState.show(if (st.bonded) "${st.name}$bat · Нажмите (Зуммер)"
                        else "Пульт не подключён")
                }
            }
        }
    }

    // -----------------------------------------------------------------------------------------
    // SYNCHRONIZED BOOT REVEAL + BLURRED GLASS TRANSITIONS + WALLPAPER ENGINE
    // -----------------------------------------------------------------------------------------
    private var ivDrawerBlurBg: ImageView? = null
    private var launchTimeoutRunnable: Runnable? = null

    private fun startBootRevealFlow() {
        if (bootRevealStarted) return
        bootRevealStarted = true

        shellCol.alpha = 0f
        shellCol.scaleX = 0.96f
        shellCol.scaleY = 0.96f
        shellCol.translationY = dp(18).toFloat()

        var revealed = false
        val safety = Runnable {
            if (!revealed) {
                revealed = true
                runSynchronizedDesktopReveal(fullReveal = false)
            }
        }
        handler.postDelayed(safety, 950L)

        thread(isDaemon = true, name = "BootRevealSync") {
            var coldFirstBoot = false
            try {
                val conn = (URL("http://127.0.0.1:8080/api/system/startup_show").openConnection() as HttpURLConnection).apply {
                    requestMethod = "POST"
                    doOutput = true
                    connectTimeout = 750
                    readTimeout = 750
                    setRequestProperty("Content-Type", "application/json")
                }
                conn.outputStream.use { it.write("{}".toByteArray(Charsets.UTF_8)) }
                if (conn.responseCode == 200) {
                    val body = conn.inputStream.bufferedReader().use { it.readText() }
                    val obj = JSONObject(body)
                    coldFirstBoot = obj.optBoolean("ok", false) && !obj.optBoolean("alreadyShown", true)
                }
                conn.disconnect()
            } catch (_: Throwable) {}

            handler.post {
                if (!revealed) {
                    revealed = true
                    handler.removeCallbacks(safety)
                    runSynchronizedDesktopReveal(fullReveal = coldFirstBoot)
                }
            }
        }
    }

    private fun runSynchronizedDesktopReveal(fullReveal: Boolean) {
        if (!::shellCol.isInitialized) return
        if (startupShowActive) return

        if (!fullReveal || settingsAction != null || homeCustomOpen) {
            shellCol.animate().cancel()
            shellCol.animate()
                .alpha(1f)
                .scaleX(1f)
                .scaleY(1f)
                .translationY(0f)
                .setDuration(280L)
                .setInterpolator(easeOutCubic)
                .start()
            return
        }

        startupShowActive = true
        setPage(0, animate = false)
        shellCol.animate().cancel()

        shellCol.alpha = 0f
        shellCol.scaleX = 0.96f
        shellCol.scaleY = 0.96f
        shellCol.translationY = dp(18).toFloat()

        handler.postDelayed({
            shellCol.animate()
                .alpha(1f)
                .scaleX(1f)
                .scaleY(1f)
                .translationY(0f)
                .setDuration(980L)
                .setInterpolator(easeOutCubic)
                .start()
        }, 320L)

        handler.postDelayed({
            startupShowActive = false
        }, 1300L)
    }

    private fun runStartupShow() {
        runSynchronizedDesktopReveal(fullReveal = true)
    }

    private fun launchWithGlassTransition(anchorView: View?, launchBlock: () -> Unit) {
        if (!::blurCurtainHost.isInitialized) {
            launchBlock()
            return
        }
        launchTimeoutRunnable?.let { handler.removeCallbacks(it) }
        LiquidGlassKit.blurredWallpaper?.let { ivBlurCurtain.setImageBitmap(it) }

        closeAllOverlays(immediate = false)
        returningFromExternalApp = true

        blurCurtainHost.animate().cancel()
        shellCol.animate().cancel()

        blurCurtainHost.visibility = View.VISIBLE
        blurCurtainHost.alpha = 0f
        blurCurtainHost.animate()
            .alpha(1f)
            .setDuration(200L)
            .setInterpolator(easeOutCubic)
            .start()

        shellCol.animate()
            .scaleX(0.94f)
            .scaleY(0.94f)
            .alpha(0.32f)
            .setDuration(200L)
            .setInterpolator(easeOutCubic)
            .start()

        anchorView?.animate()
            ?.scaleX(1.10f)
            ?.scaleY(1.10f)
            ?.setDuration(150L)
            ?.setInterpolator(easeOutCubic)
            ?.start()

        val safety = Runnable {
            if (returningFromExternalApp && hasWindowFocus()) {
                settleFromExternalAppIfNeeded()
            }
        }
        launchTimeoutRunnable = safety
        handler.postDelayed(safety, 950L)

        pendingLaunchRunnable?.let { handler.removeCallbacks(it) }
        val launchTask = Runnable {
            pendingLaunchRunnable = null
            if (!isFinishing && !isDestroyed) launchBlock()
        }
        pendingLaunchRunnable = launchTask
        handler.postDelayed(launchTask, 145L)
    }

    private fun settleFromExternalAppIfNeeded() {
        if (!returningFromExternalApp) return
        returningFromExternalApp = false
        launchTimeoutRunnable?.let { handler.removeCallbacks(it) }
        launchTimeoutRunnable = null

        if (!::blurCurtainHost.isInitialized || !::shellCol.isInitialized) return
        LiquidGlassKit.blurredWallpaper?.let { ivBlurCurtain.setImageBitmap(it) }

        blurCurtainHost.animate().cancel()
        shellCol.animate().cancel()

        blurCurtainHost.visibility = View.VISIBLE
        blurCurtainHost.alpha = 0.90f
        shellCol.scaleX = 0.94f
        shellCol.scaleY = 0.94f
        shellCol.alpha = 0.35f

        shellCol.animate()
            .scaleX(1f)
            .scaleY(1f)
            .alpha(1f)
            .setDuration(300L)
            .setInterpolator(easeOutCubic)
            .start()

        blurCurtainHost.animate()
            .alpha(0f)
            .setDuration(320L)
            .setInterpolator(easeOutCubic)
            .withEndAction {
                blurCurtainHost.visibility = View.GONE
            }
            .start()
    }

    private fun refreshWallpaperViews() {
        fun bind(view: ImageView, bitmap: android.graphics.Bitmap?) {
            if (bitmap != null && (view.drawable as? android.graphics.drawable.BitmapDrawable)?.bitmap !== bitmap)
                view.setImageBitmap(bitmap)
        }
        val sharp = LiquidGlassKit.sharpWallpaper
        val blurred = LiquidGlassKit.blurredWallpaper
        if (::ivBg.isInitialized) bind(ivBg, sharp)
        if (::ivBlurCurtain.isInitialized) bind(ivBlurCurtain, blurred)
        ivDrawerBlurBg?.let { bind(it, blurred) }
        if (!::rootFrame.isInitialized || (lastGlassSharp?.get() === sharp && lastGlassBlur?.get() === blurred)) return
        LiquidGlassKit.refreshGlassTree(rootFrame)
        lastGlassSharp = sharp?.let { java.lang.ref.WeakReference(it) }
        lastGlassBlur = blurred?.let { java.lang.ref.WeakReference(it) }
    }
    private var lastGlassSharp: java.lang.ref.WeakReference<android.graphics.Bitmap>? = null
    private var lastGlassBlur: java.lang.ref.WeakReference<android.graphics.Bitmap>? = null

    private fun applyWallpaperTheme(themeId: String, persist: Boolean = true) {
        LiquidGlassKit.setWallpaper(this, themeId, persist)
        refreshWallpaperViews()
    }

    // -----------------------------------------------------------------------------------------
    // APPS DRAWER OVERLAY (DPAD_DOWN on Home -> Frosted Grid with OPENSTATION APPS #1)
    // -----------------------------------------------------------------------------------------
    private fun buildAppsDrawerOverlay(): FrameLayout {
        val overlay = FrameLayout(this).apply {
            isClickable = true
            isFocusable = false
        }
        val blurBg = ImageView(this).apply {
            LiquidGlassKit.blurredWallpaper?.let { setImageBitmap(it) }
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        ivDrawerBlurBg = blurBg
        val scrim = View(this).apply {
            setBackgroundColor(Color.parseColor("#BA040812"))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        overlay.addView(blurBg)
        overlay.addView(scrim)

        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(26), dp(22), dp(26), dp(20))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }

        val headerRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                bottomMargin = dp(14)
            }
        }
        val titleCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val tvTitle = TextView(this).apply {
            text = "Приложения"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 22f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
        }
        val tvSub = TextView(this).apply {
            text = "ОК — открыть    ·    Удерживайте ОК, чтобы добавить приложение на главный экран"
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11.5f
            setPadding(0, dp(2), 0, 0)
        }
        titleCol.addView(tvTitle)
        titleCol.addView(tvSub)

        tvDrawerStatusPill = TextView(this).apply {
            text = "Список приложений"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 11.5f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(dp(14), dp(6), dp(14), dp(6))
            UiTokens.surface(this)
            isFocusable = false
        }
        headerRow.addView(titleCol)
        headerRow.addView(tvDrawerStatusPill)
        panel.addView(headerRow)

        drawerScrollView = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                0,
                1f
            )
        }
        drawerAppsGrid = GridLayout(this).apply {
            clipChildren = false
            clipToPadding = false
            columnCount = APP_GRID_COLUMNS
            useDefaultMargins = false
            layoutParams = ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        }
        drawerScrollView.addView(drawerAppsGrid)
        panel.addView(drawerScrollView)

        val footerHint = TextView(this).apply {
            text = SpriteIcons.makeInlineText(
                this@MainActivity,
                listOf(R.drawable.ic_sp_arrow_up to " или BACK — вернуться на рабочий стол (${LiveOrbState.effectiveName()})"),
                12
            )
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11f
            gravity = Gravity.CENTER
            setPadding(0, dp(10), 0, 0)
        }
        panel.addView(footerHint)

        overlay.addView(panel)
        return overlay
    }

    private fun openAppsDrawer(focusPkg: String = PKG_OPENSTATION_APPS) {
        if (!::appsDrawerOverlay.isInitialized) return
        if (!appsDrawerOpen) drawerFromDock = currentPage == 0 && homeDock.hasFocus()
        reorderingPkg = null
        appsDrawerOpen = true
        loadAndRenderApps()
        LiquidGlassKit.blurredWallpaper?.let { ivDrawerBlurBg?.setImageBitmap(it) }

        appsDrawerOverlay.animate().cancel()
        appsDrawerOverlay.visibility = View.VISIBLE
        syncLayerFocusability()
        appsDrawerOverlay.alpha = 0f
        appsDrawerOverlay.translationY = dp(48).toFloat()
        appsDrawerOverlay.animate()
            .alpha(1f)
            .translationY(0f)
            .setDuration(250L)
            .setInterpolator(easeOutCubic)
            .start()

        drawerScrollView.scrollTo(0, 0)
        val immediateTarget = drawerTileViews[focusPkg] ?: drawerTileViews[PKG_OPENSTATION_APPS]
        immediateTarget?.requestFocus()
        handler.post {
            if (appsDrawerOpen && !appContextOpen && !appInfoOpen) {
                val target = drawerTileViews[focusPkg] ?: drawerTileViews[PKG_OPENSTATION_APPS]
                target?.requestFocus()
            }
        }
    }

    private fun closeAppsDrawer(immediate: Boolean = false) {
        if (!::appsDrawerOverlay.isInitialized) return
        if (!appsDrawerOpen && appsDrawerOverlay.visibility != View.VISIBLE) return
        reorderingPkg = null
        appsDrawerOpen = false
        val returnToDock = drawerFromDock
        drawerFromDock = false
        syncLayerFocusability()
        if (immediate) {
            appsDrawerOverlay.animate().cancel()
            appsDrawerOverlay.visibility = View.GONE
            appsDrawerOverlay.alpha = 0f
            appsDrawerOverlay.translationY = 0f
            return
        }
        if (!returnToDock || currentPage != 0 || !homeDock.enter()) focusPageControlDirect(currentPage)
        appsDrawerOverlay.animate().cancel()
        appsDrawerOverlay.animate()
            .alpha(0f)
            .translationY(dp(42).toFloat())
            .setDuration(200L)
            .setInterpolator(easeOutCubic)
            .withEndAction {
                if (!appsDrawerOpen) {
                    appsDrawerOverlay.visibility = View.GONE
                    appsDrawerOverlay.translationY = 0f
                    syncLayerFocusability()
                    if (!homeCustomOpen && !appContextOpen && !appInfoOpen && currentPage == 0 && !page0View.hasFocus()) {
                        if (!returnToDock || !homeDock.enter()) focusPageControlDirect(0)
                    }
                }
            }
            .start()
    }

    // -----------------------------------------------------------------------------------------
    // Home customization. Only the explicit "Open settings" action leaves the preview.
    // -----------------------------------------------------------------------------------------
    private var savingCompanionMode = false
    private val companionPrefs by lazy { getSharedPreferences("openstation_ui", MODE_PRIVATE) }
    private fun companionMode() = CompanionMode.parse(companionPrefs.getString(CompanionMode.KEY, null))

    private fun cycleCompanionMode(button: TextView) {
        if (savingCompanionMode) return
        savingCompanionMode = true
        val mode = companionMode().next()
        thread(name = "CompanionSetting", isDaemon = true) {
            val reply = postStationApi("/api/assistant/tv_companion", JSONObject().put("mode", mode.id))
            handler.post {
                savingCompanionMode = false
                if (isDestroyed || isFinishing) return@post
                if (reply?.optBoolean("ok") == true && reply.optString("mode") == mode.id) {
                    StationAudioService.instance?.updateCompanionMode(mode)
                } else {
                    Toast.makeText(this, "Не удалось изменить видимость персонажей", Toast.LENGTH_SHORT).show()
                }
                button.text = companionMode().title
                button.contentDescription = button.text
            }
        }
    }

    private fun syncCompanion() {
        if (!::companionStage.isInitialized) return
        val render = launcherResumed && hdmiRenderAllowed
        val mode = companionMode()
        companionStage.showHelpers(mode.helpers)
        companionStage.visibility = if (mode == CompanionMode.OFF) View.GONE else View.VISIBLE
        companionStage.activate(render && mode != CompanionMode.OFF, keepLastFrame = !launcherResumed)
        demoStage?.activate(render)
        companionStage.allowPatrol(mode.patrol && !homeCustomOpen && !appsDrawerOpen && !appContextOpen && !appInfoOpen &&
            weatherOverlay.visibility != View.VISIBLE && !screensaverOverlay.patrolHidden)
    }

    private fun showHomeSheet(sheet: View, initial: View) {
        if (!homeCustomOpen) overlayReturnFocus = currentFocus
        settingsSubpage = false
        timersScreenRef = null
        homeCustomOverlay.animate().cancel()
        homeCustomOverlay.removeAllViews()
        homeCustomOverlay.addView(sheet, FrameLayout.LayoutParams(-1, -1))
        homeCustomOpen = true
        homeCustomOverlay.visibility = View.VISIBLE
        homeCustomOverlay.alpha = 1f
        syncLayerFocusability()
        initial.requestFocus()
        sheet.post { if (sheet.isShown && !sheet.hasFocus()) initial.requestFocus() }
    }

    private fun showClockPicker() {
        demoStage = null
        val (picker, initial) = homeTimepiece.picker(
            mode = companionMode(),
            onMode = ::cycleCompanionMode,
            onDone = { closeHomeCustomizationMenu() },
            onWallpaper = { showHomeCustomizationMenu() },
            onPreview = {
                val demo = CompanionStage(this, tutorial = true)
                demo.openStationSettings = { if (demoStage === demo) openSettingsWithAssistant() }
                demoStage = demo
                showHomeSheet(demo, demo)
            }
        )
        showHomeSheet(picker, initial)
    }

    private fun showHomeCustomizationMenu() {
        if (!::homeCustomOverlay.isInitialized) return
        timersScreenRef = null
        homeCustomOverlay.removeAllViews()

        val scrim = View(this).apply {
            setBackgroundColor(Color.parseColor("#B811141D"))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        homeCustomOverlay.addView(scrim)

        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(22), dp(18), dp(22), dp(18))
            UiTokens.surface(this, panel = true)
            elevation = dp(28).toFloat()
            isClickable = true
            layoutParams = FrameLayout.LayoutParams(
                dp(740),
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        }

        val tvHead = TextView(this).apply {
            text = "НАСТРОЙКА ГЛАВНОГО ЭКРАНА"
            setTextColor(Color.WHITE)
            textSize = 18f
            letterSpacing = 0.05f
            typeface = Typeface.DEFAULT_BOLD
        }
        val tvSub = TextView(this).apply {
            text = "Обои с оптическим преломлением Liquid Glass · Модульные виджеты рабочего стола"
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11.5f
            setPadding(0, dp(2), 0, dp(10))
        }
        panel.addView(tvHead)
        panel.addView(tvSub)

        val scroll = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        }
        val body = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
        }

        val saverDelay = makeTextIconPill(R.drawable.ic_settings, "Заставка", primary = false) { }
        fun updateSaverDelayLabel() {
            val minutes = getSharedPreferences("openstation_ui", MODE_PRIVATE).getInt("screensaver_idle_minutes", 10)
            (saverDelay.getChildAt(1) as TextView).text = if (minutes == 0) "Заставка автоматически: выключена" else "Заставка через $minutes мин"
        }
        updateSaverDelayLabel()
        saverDelay.setOnClickListener {
            val prefs = getSharedPreferences("openstation_ui", MODE_PRIVATE)
            val current = prefs.getInt("screensaver_idle_minutes", 10)
            val next = ScreensaverIdlePolicy.nextMinutes(current)
            prefs.edit().putInt("screensaver_idle_minutes", next).apply()
            updateSaverDelayLabel()
            scheduleScreensaver()
        }
        body.addView(saverDelay)

        val saverControlsRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = dp(8)
            }
        }
        val saverThemeBtn = makeTextIconPill(R.drawable.ic_wave, "Тема заставки", primary = false) { }
        fun updateSaverThemeLabel() {
            val prefs = getSharedPreferences("openstation_ui", MODE_PRIVATE)
            val curId = prefs.getString(ScreensaverScenes.PREF_KEY_SCENE, ScreensaverScenes.SCENE_AUTO)
            (saverThemeBtn.getChildAt(1) as TextView).text = "Мир заставки: ${ScreensaverScenes.preferenceLabel(curId)}"
        }
        updateSaverThemeLabel()
        saverThemeBtn.setOnClickListener {
            val prefs = getSharedPreferences("openstation_ui", MODE_PRIVATE)
            val curId = prefs.getString(ScreensaverScenes.PREF_KEY_SCENE, ScreensaverScenes.SCENE_AUTO)
            val nextId = ScreensaverScenes.nextPreference(curId)
            prefs.edit().putString(ScreensaverScenes.PREF_KEY_SCENE, nextId).apply()
            updateSaverThemeLabel()
        }
        saverThemeBtn.layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
            marginEnd = dp(8)
        }
        val saverPreviewBtn = makeTextIconPill(R.drawable.ic_play, "Включить сейчас", primary = true) {
            closeHomeCustomizationMenu()
            saverPreviewRunnable?.let { handler.removeCallbacks(it) }
            val r = Runnable {
                saverPreviewRunnable = null
                if (launcherResumed && !isFinishing && !isDestroyed) openScreensaver()
            }
            saverPreviewRunnable = r
            handler.postDelayed(r, 180L)
        }
        saverControlsRow.addView(saverThemeBtn)
        saverControlsRow.addView(saverPreviewBtn)
        body.addView(saverControlsRow)

        body.addView(makeSectionTitle("Обои рабочего стола", R.drawable.ic_wave))

        val wallGrid = GridLayout(this).apply {
            columnCount = 3
            useDefaultMargins = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                bottomMargin = dp(12)
            }
        }

        var firstWallpaperBtn: View? = null
        val wallSwatches = ArrayList<Pair<String, ImageView>>()
        val tileW = dp(220)
        LiquidGlassKit.THEMES.forEachIndexed { idx, theme ->
            val card = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(10), dp(8), dp(10), dp(8))
                isFocusable = true
                isClickable = true
                UiTokens.surface(this, marked = theme.id == LiquidGlassKit.currentThemeId)
                layoutParams = GridLayout.LayoutParams().apply {
                    width = tileW
                    height = dp(52)
                    setMargins(dp(4), dp(4), dp(4), dp(4))
                }

            }
            if (idx == 0) firstWallpaperBtn = card

            val swatch = ImageView(this).apply {
                scaleType = ImageView.ScaleType.CENTER_CROP
                setImageBitmap(LiquidGlassKit.loadThumbnail(this@MainActivity, theme.id, dp(56), dp(34)))
                background = GradientDrawable(
                    GradientDrawable.Orientation.TL_BR,
                    intArrayOf(
                        Color.parseColor(theme.baseDarkHex),
                        Color.parseColor(theme.secondaryHex),
                        Color.parseColor(theme.primaryHex)
                    )
                ).apply {
                    cornerRadius = dp(8).toFloat()
                    setStroke(dp(1), Color.parseColor("#88FFFFFF"))
                }
                clipToOutline = true
                outlineProvider = object : ViewOutlineProvider() {
                    override fun getOutline(v: View, o: Outline) {
                        o.setRoundRect(0, 0, v.width, v.height, dp(8).toFloat())
                    }
                }
                layoutParams = LinearLayout.LayoutParams(dp(56), dp(34)).apply {
                    marginEnd = dp(9)
                }
            }
            val txtCol = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            val tvT = TextView(this).apply {
                text = theme.title
                setTextColor(Color.WHITE)
                textSize = 11.5f
                typeface = Typeface.DEFAULT_BOLD
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
            }
            val tvS = TextView(this).apply {
                text = theme.subtitle
                setTextColor(UiTokens.TEXT_MUTED)
                textSize = 9.5f
                maxLines = 1
            }
            txtCol.addView(tvT)
            txtCol.addView(tvS)

            val tvMark = ImageView(this).apply {
                setImageResource(R.drawable.ic_sp_check)
                scaleType = ImageView.ScaleType.FIT_CENTER
                val sz = dp(18)
                layoutParams = LinearLayout.LayoutParams(sz, sz)
                visibility = if (theme.id == LiquidGlassKit.currentThemeId) View.VISIBLE else View.INVISIBLE
            }
            wallSwatches.add(theme.id to tvMark)

            card.addView(swatch)
            card.addView(txtCol)
            card.addView(tvMark)
            card.setOnClickListener {
                applyWallpaperTheme(theme.id, persist = true)
                wallSwatches.forEach { (id, badge) ->
                    badge.visibility = if (id == theme.id) View.VISIBLE else View.INVISIBLE
                }
                LiquidGlassKit.refreshGlassTree(homeCustomOverlay)
                Toast.makeText(this, "Обои: ${theme.title}", Toast.LENGTH_SHORT).show()
            }
            wallGrid.addView(card)
        }
        body.addView(wallGrid)

        body.addView(makeSectionTitle("Виджеты на главном экране", R.drawable.ic_hw_eq))

        val prefs = getSharedPreferences("openstation_widgets", MODE_PRIVATE)
        val widgetDefs = listOf(
            Triple("widget_eq", "Эквалайзер (Live EQ)", "Полосы БАС · 60Hz–14kHz"),
            Triple("widget_bt", "Bluetooth колонка", "Быстрое подключение телефона"),
            Triple("widget_weather", "Виджет погоды", "Температура и прогноз"),
            Triple("widget_remote", "Поиск BLE-пульта", "Заряд и звуковой сигнал")
        )

        val widgetsGrid = GridLayout(this).apply {
            columnCount = 2
            useDefaultMargins = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                bottomMargin = dp(14)
            }
        }
        val wCardW = dp(336)
        for ((key, title, desc) in widgetDefs) {
            var enabled = prefs.getBoolean(key, false)
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(12), dp(8), dp(12), dp(8))
                isFocusable = true
                isClickable = true
                UiTokens.surface(this)
                layoutParams = GridLayout.LayoutParams().apply {
                    width = wCardW
                    height = dp(48)
                    setMargins(dp(4), dp(4), dp(4), dp(4))
                }

            }
            val txtCol = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            val tvTitle = TextView(this).apply {
                text = title
                setTextColor(Color.WHITE)
                textSize = 12f
                typeface = Typeface.DEFAULT_BOLD
                maxLines = 1
            }
            val tvDesc = TextView(this).apply {
                text = desc
                setTextColor(UiTokens.TEXT_MUTED)
                textSize = 9.5f
                maxLines = 1
            }
            txtCol.addView(tvTitle)
            txtCol.addView(tvDesc)

            val pill = TextView(this).apply {
                textSize = 10.5f
                typeface = Typeface.DEFAULT_BOLD
                setPadding(dp(10), dp(4), dp(10), dp(4))
            }
            fun updatePill() {
                pill.text = if (enabled) "ВКЛ" else "ВЫКЛ"
                pill.setTextColor(Color.parseColor(if (enabled) "#090D16" else "#94A3B8"))
                pill.background = GradientDrawable().apply {
                    cornerRadius = dp(999).toFloat()
                    setColor(Color.parseColor(if (enabled) "#F1F5F9" else "#1E293B"))
                    if (!enabled) setStroke(dp(1), Color.parseColor("#2AFFFFFF"))
                }
            }
            updatePill()

            row.addView(txtCol)
            row.addView(pill)
            row.setOnClickListener {
                enabled = !enabled
                prefs.edit()
                    .putBoolean("widgets_v2_initialized", true)
                    .putBoolean(key, enabled)
                    .apply()
                updatePill()
                applyWidgetsVisibility()
                syncHomeWidgetsUi()
                handler.removeCallbacks(widgetEqTickRunnable)
                handler.post(widgetEqTickRunnable)
            }
            widgetsGrid.addView(row)
        }
        body.addView(widgetsGrid)
        scroll.addView(body)
        panel.addView(scroll)

        val actionsRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END or Gravity.CENTER_VERTICAL
            setPadding(0, dp(4), 0, 0)
        }

        val hiddenCount = getHiddenAppPackages().size
        if (hiddenCount > 0) {
            val btnHidden = makeTextIconPill(R.drawable.ic_yaos_apps, "Скрытые ($hiddenCount)", primary = false) {
                showHiddenAppsMenu()
            }.apply {
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36)).apply {
                    marginEnd = dp(8)
                }
            }
            actionsRow.addView(btnHidden)
        }

        val btnOpenMarket = makeTextIconPill(R.drawable.ic_market_app, "Маркет", primary = false) {
            closeHomeCustomizationMenu(immediate = true)
            launchMarket()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36)).apply {
                marginEnd = dp(8)
            }
        }
        val btnOpenDrawer = makeTextIconPill(R.drawable.ic_yaos_apps, "Приложения", primary = false) {
            closeHomeCustomizationMenu(immediate = true)
            openAppsDrawer()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36)).apply {
                marginEnd = dp(8)
            }
        }
        val btnDone = makeTextIconPill(R.drawable.ic_sp_check, "Готово", primary = true) {
            closeHomeCustomizationMenu()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36))
        }
        actionsRow.addView(btnOpenMarket)
        actionsRow.addView(btnOpenDrawer)
        actionsRow.addView(btnDone)
        panel.addView(actionsRow)

        homeCustomOverlay.addView(panel)
        homeCustomOpen = true
        homeCustomOverlay.animate().cancel()
        homeCustomOverlay.visibility = View.VISIBLE
        syncLayerFocusability()
        revealSettingsPanel(scrim, panel)

        (firstWallpaperBtn ?: btnDone).requestFocus()
        handler.post {
            if (homeCustomOpen && !appInfoOpen && panel.isShown && !panel.hasFocus())
                (firstWallpaperBtn ?: btnDone).requestFocus()
        }
    }

    private fun revealSettingsPanel(scrim: View, panel: View) {
        homeCustomOverlay.alpha = 1f
        if (!hdmiRenderAllowed || !TvStage.motionEnabled(panel)) return
        // The scrim is a single solid fill. Fading the entire container needs a fullscreen layer.
        scrim.alpha = 0f
        scrim.animate().alpha(1f).setDuration(160L).setInterpolator(easeOutCubic).start()
        TvStage.enterPanel(panel, dp(12))
    }

    private fun closeHomeCustomizationMenu(immediate: Boolean = false) {
        if (!::homeCustomOverlay.isInitialized) return
        demoStage = null
        timersScreenRef = null
        if (settingsSubpage && !immediate) {
            showOpenStationSettings()
            return
        }
        settingsSubpage = false
        if (!homeCustomOpen && homeCustomOverlay.visibility != View.VISIBLE) return
        homeCustomOpen = false
        syncLayerFocusability()
        if (immediate) {
            homeCustomOverlay.animate().cancel()
            homeCustomOverlay.visibility = View.GONE
            homeCustomOverlay.alpha = 0f
            homeCustomOverlay.removeAllViews()
            overlayReturnFocus = null
            return
        }
        val returnTo = overlayReturnFocus
        overlayReturnFocus = null
        if (returnTo != null && returnTo.isAttachedToWindow && returnTo.isShown && returnTo.isFocusable) {
            returnTo.requestFocus()
        } else {
            focusPageControlDirect(currentPage)
        }
        homeCustomOverlay.animate().cancel()
        homeCustomOverlay.animate()
            .alpha(0f)
            .setDuration(170L)
            .setInterpolator(easeOutCubic)
            .withEndAction {
                if (!homeCustomOpen) {
                    homeCustomOverlay.visibility = View.GONE
                    homeCustomOverlay.removeAllViews()
                    syncLayerFocusability()
                    if (!appsDrawerOpen && !appContextOpen && !appInfoOpen && currentPage == 0 &&
                        (currentFocus == null || isViewInside(currentFocus!!, homeCustomOverlay))
                    ) {
                        focusPageControlDirect(0)
                    }
                }
            }
            .start()
    }

    private fun remoteTileCaption(): String {
        val state = StationAudioService.instance?.bleRemoteManager?.getRemoteStatus()
        return when {
            state?.connected == true -> if (state.batteryPct in 0..100) "Заряд · ${state.batteryPct}%" else "Подключён"
            state?.bonded == true -> "В памяти"
            else -> "Подключить"
        }
    }

    private fun syncServiceChips() {
        if (::tvServiceRemote.isInitialized && openStationSettingsPanel?.isShown == true) {
            val remote = remoteTileCaption()
            if (tvServiceRemote.text != remote) tvServiceRemote.text = remote
        }
        if (::tvServicePersona.isInitialized) {
            val eff = LiveOrbState.effectiveName()
            val voice = assistantVoiceOptions.firstOrNull { it.id == assistantVoiceState }?.label
            val label = if (voice.isNullOrBlank()) eff else "$eff · $voice"
            if (tvServicePersona.text != label) tvServicePersona.text = label
        }
        if (::tvServiceTimers.isInitialized) {
            val ringing = lastRingingAlarmJson
            val tCount = lastTimersJson?.length() ?: 0
            val aEnabled = (0 until (lastAlarmsJson?.length() ?: 0)).count {
                lastAlarmsJson?.optJSONObject(it)?.optBoolean("enabled", false) == true
            }
            val isRingingTimer = ringing?.optBoolean("isTimer", false) == true
            val lbl = when {
                ringing != null && isRingingTimer -> "Сработал таймер!"
                ringing != null -> "Звонит будильник!"
                tCount > 0 && aEnabled > 0 -> "Таймеров: $tCount · будильников: $aEnabled"
                tCount > 0 -> "Активных таймеров: $tCount"
                aEnabled > 0 -> "Будильников: $aEnabled"
                else -> "Нет активных"
            }
            tvServiceTimers.text = lbl
            tvServiceTimers.setTextColor(if (ringing != null) Color.parseColor("#FCA5A5") else UiTokens.TEXT_MUTED)
        }
    }

    private fun makeModalGlassPanel(widthDp: Int): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        clipChildren = false
        clipToPadding = false
        setPadding(dp(22), dp(18), dp(22), dp(18))
        UiTokens.surface(this, panel = true)
        elevation = dp(28).toFloat()
        isClickable = true
        val maxW = (resources.displayMetrics.widthPixels - dp(36)).coerceAtLeast(dp(320))
        layoutParams = FrameLayout.LayoutParams(
            minOf(dp(widthDp), maxW),
            ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.CENTER
        )
    }

    // FocusFinder translates coordinates relative to the given root and throws for an unrelated view.
    private fun nextPageFocus(root: ViewGroup, focused: View, direction: Int): View? =
        if (isViewInside(focused, root)) FocusFinder.getInstance().findNextFocus(root, focused, direction) else null

    private fun isViewInside(v: View, ancestor: View): Boolean {
        var p: Any? = v
        while (p is View) {
            if (p === ancestor) return true
            p = p.parent
        }
        return false
    }

    private fun presentOverlayModal(panel: View, initialFocus: View?) {
        if (!::homeCustomOverlay.isInitialized) return
        if (!homeCustomOpen) {
            overlayReturnFocus = currentFocus?.takeIf { !isViewInside(it, homeCustomOverlay) }
        }
        if (openStationSettingsPanel?.parent === homeCustomOverlay) settingsSubpage = true
        homeCustomOverlay.removeAllViews()
        val scrim = View(this).apply {
            setBackgroundColor(Color.parseColor("#B811141D"))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        homeCustomOverlay.addView(scrim)
        val scrollHost = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            clipToPadding = false
            clipChildren = false
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        }
        // The host is centered. Centering a tall child would put its top above scrollY = 0.
        (panel.layoutParams as? FrameLayout.LayoutParams)?.gravity = Gravity.TOP or Gravity.CENTER_HORIZONTAL
        scrollHost.addView(panel)
        homeCustomOverlay.addView(scrollHost)
        homeCustomOpen = true
        homeCustomOverlay.animate().cancel()
        homeCustomOverlay.visibility = View.VISIBLE
        syncLayerFocusability()
        revealSettingsPanel(scrim, scrollHost)
        initialFocus?.requestFocus()
        handler.post {
            if (homeCustomOpen && !appInfoOpen && scrollHost.isShown && !scrollHost.hasFocus())
                initialFocus?.requestFocus()
        }
    }

    private fun makeModalSubHeading(title: String): TextView = TextView(this).apply {
        text = title.uppercase(Locale.getDefault())
        setTextColor(UiTokens.ACCENT)
        textSize = 10.5f
        letterSpacing = 0.08f
        typeface = Typeface.DEFAULT_BOLD
        setPadding(0, dp(8), 0, dp(5))
    }

    private fun makeModalChoicePill(label: String, selected: Boolean, onClick: () -> Unit): TextView =
        TextView(this).apply {
            contentDescription = label
            text = label
            textSize = 12f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            setTextColor(Color.parseColor(if (selected) "#90D1FF" else "#E2E8F0"))
            setPadding(dp(12), dp(7), dp(12), dp(7))
            setBackgroundResource(R.drawable.bg_choice_tv)
            isSelected = selected
            isFocusable = true
            isClickable = true
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                marginEnd = dp(6)
            }

            setOnClickListener { onClick() }
        }

    /** Wrap choices within the available width of the modal. */
    private fun addWrappedModalPills(pills: List<TextView>, maxWidthPx: Int, outRows: MutableList<LinearLayout>) {
        var row: LinearLayout? = null
        var used = 0
        for (p in pills) {
            p.measure(View.MeasureSpec.UNSPECIFIED, View.MeasureSpec.UNSPECIFIED)
            val margin = (p.layoutParams as? ViewGroup.MarginLayoutParams)?.marginEnd ?: 0
            val w = p.measuredWidth + margin
            if (row == null || (used > 0 && used + w > maxWidthPx)) {
                row = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    if (outRows.isNotEmpty()) setPadding(0, dp(6), 0, 0)
                }
                outRows.add(row)
                used = 0
            }
            row.addView(p)
            used += w
        }
    }

    private fun showAssistantPersonaModal() {
        timersScreenRef = null
        val panel = makeModalGlassPanel(690)
        panel.addView(TextView(this).apply {
            text = "Имя и голос ассистента"
            setTextColor(Color.WHITE)
            textSize = 17.5f
            letterSpacing = 0.05f
            typeface = Typeface.DEFAULT_BOLD
        })
        panel.addView(TextView(this).apply {
            text = "Изменения сохраняются при выборе. Кнопка «Назад» закроет это окно."
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 11.5f
            setPadding(0, dp(2), 0, dp(8))
        })

        val nameMap = LinkedHashMap<String, TextView>()
        val wakeMap = LinkedHashMap<String, TextView>()
        lateinit var voiceBtn: TextView
        val voiceProvider = assistantProviderState
        val voiceOptions = AssistantPersonalities.voicesFor(
            voiceProvider,
            assistantVoiceOptions,
            fallbackGemini = AssistantPersonalities.geminiModalVoices
        )
        val promptMap = LinkedHashMap<String, TextView>()
        var curPromptKey = AssistantPersonalities.keyForPrompt(assistantPromptState)
        lateinit var wakeHeading: TextView
        lateinit var wakeRow: LinearLayout

        fun refreshHighlights() {
            val preset = listOf("Алиса", "Джарвис", "Пятница", "Макс")
                .firstOrNull { it.equals(assistantNameState, ignoreCase = true) }
            nameMap["custom"]?.let {
                SpriteIcons.setBadge(it, R.drawable.ic_sp_edit, if (preset == null) assistantNameState else "Своё имя", 14, 5)
            }
            nameMap.forEach { (k, tv) ->
                val sel = (k == (preset ?: "custom"))
                tv.isSelected = sel
                tv.setTextColor(Color.parseColor(if (sel) "#90D1FF" else "#E2E8F0"))
            }
            val isAlisa = assistantNameState.equals("Алиса", ignoreCase = true) ||
                assistantNameState.equals("Alisa", ignoreCase = true)
            val showWakeRow = isAlisa && assistantWakeAvailablePhrases.isNotEmpty()
            wakeHeading.visibility = if (showWakeRow) View.VISIBLE else View.GONE
            wakeRow.visibility = if (showWakeRow) View.VISIBLE else View.GONE
            wakeMap.forEach { (k, tv) ->
                val phraseRu = if (k == "yandex") "яндекс" else "алиса"
                val available = assistantWakeAvailablePhrases.contains(phraseRu)
                val sel = (k == assistantWakePhraseState) && available
                tv.isEnabled = available
                tv.alpha = if (available) 1f else 0.45f
                tv.isSelected = sel
                tv.setTextColor(Color.parseColor(if (sel) "#90D1FF" else "#E2E8F0"))
            }
            val voiceLabel = voiceOptions.firstOrNull { it.id == assistantVoiceState }?.label
                ?.takeIf { it.isNotBlank() } ?: assistantVoiceState.ifBlank { "Выбрать" }
            voiceBtn.text = "$voiceLabel  ›"
            voiceBtn.contentDescription = "Голос · $voiceLabel"
            promptMap.forEach { (k, tv) ->
                val sel = (k == curPromptKey)
                tv.isSelected = sel
                tv.setTextColor(Color.parseColor(if (sel) "#90D1FF" else "#E2E8F0"))
            }
        }

        fun applyName(newName: String) {
            val clean = newName.trim().ifEmpty { "Алиса" }
            assistantNameState = clean
            val patch = JSONObject().put("name", clean)
            val wantMale = AssistantPersonalities.isLikelyMaleName(clean)
            val curIsMale = AssistantPersonalities.isMaleVoice(assistantVoiceState, assistantProviderState)
            if (wantMale != curIsMale) {
                assistantVoiceState = AssistantPersonalities.defaultVoiceForName(clean, assistantProviderState)
                assistantVoiceGenderState = assistantVoiceOptions.firstOrNull { it.id == assistantVoiceState }?.gender.orEmpty()
                patch.put(AssistantPersonalities.voiceKey(assistantProviderState), assistantVoiceState)
            }
            LiveOrbState.updateAssistantPersona(assistantNameState, assistantVoiceState, assistantVoiceGenderState)
            companionStage.refresh()
            syncServiceChips()
            refreshHighlights()
            postAsync("http://127.0.0.1:8080/api/config", JSONObject().put("assistant", patch).toString())
            Toast.makeText(this, "Имя ассистента: «$clean»", Toast.LENGTH_SHORT).show()
        }

        panel.addView(makeModalSubHeading("Как зовут помощника"))
        val nameScroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            clipChildren = false
            clipToPadding = false
        }
        val nameRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        var firstFocusView: View? = null
        listOf("Алиса", "Джарвис", "Пятница", "Макс").forEachIndexed { idx, n ->
            val pill = makeModalChoicePill(n, n.equals(assistantNameState, ignoreCase = true)) {
                applyName(n)
            }
            if (idx == 0) firstFocusView = pill
            nameMap[n] = pill
            nameRow.addView(pill)
        }
        val customBtn = makeModalChoicePill("Своё имя", false) {
            val et = EditText(this).apply {
                hint = "Например: Алиса, Джарвис, Ника..."
                setText(assistantNameState)
                setSingleLine(true)
            }
            showTrackedDialog(
                AlertDialog.Builder(this)
                    .setTitle("Своё имя ассистента")
                    .setMessage("Произнесите это имя, чтобы обратиться к помощнику.")
                    .setView(et)
                    .setPositiveButton("Сохранить") { _, _ ->
                        val entered = et.text?.toString()?.trim().orEmpty()
                        if (entered.isNotEmpty()) applyName(entered)
                    }
                    .setNegativeButton("Отмена", null)
            )
        }
        nameMap["custom"] = customBtn
        nameRow.addView(customBtn)
        nameScroll.addView(nameRow)
        panel.addView(nameScroll)

        wakeHeading = makeModalSubHeading("На какое слово откликаться")
        panel.addView(wakeHeading)
        wakeRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        listOf("alisa" to "Алиса", "yandex" to "Яндекс").forEach { (id, lbl) ->
            val pill = makeModalChoicePill(lbl, id == assistantWakePhraseState) {
                val phraseRu = if (id == "yandex") "яндекс" else "алиса"
                if (!assistantWakeAvailablePhrases.contains(phraseRu)) return@makeModalChoicePill
                assistantWakePhraseState = id
                refreshHighlights()
                postAsync(
                    "http://127.0.0.1:8080/api/config",
                    JSONObject().put("assistant", JSONObject().put("wakePhrase", id)).toString()
                )
                Toast.makeText(this, "Слово активации: $lbl", Toast.LENGTH_SHORT).show()
            }
            wakeMap[id] = pill
            wakeRow.addView(pill)
        }
        panel.addView(wakeRow)

        panel.addView(makeModalSubHeading("Голос ассистента"))
        voiceBtn = makeModalChoicePill("Выбрать голос", false) {
            if (voiceOptions.isEmpty() || isFinishing || isDestroyed) return@makeModalChoicePill
            val picker = tvOptionPicker(
                "Голос ассистента", "Текущий голос отмечен галочкой. Нажмите ОК, чтобы выбрать другой.",
                voiceOptions.map { it.label.ifBlank { it.id } },
                voiceOptions.indexOfFirst { it.id == assistantVoiceState },
            ) { index ->
                if (voiceProvider != assistantProviderState) {
                    Toast.makeText(this, "Сервис изменился. Откройте настройки заново.", Toast.LENGTH_SHORT).show()
                    return@tvOptionPicker
                }
                val opt = voiceOptions[index]
                if (opt.id == assistantVoiceState) return@tvOptionPicker
                assistantVoiceState = opt.id
                assistantVoiceGenderState = opt.gender
                LiveOrbState.updateAssistantPersona(assistantNameState, opt.id, opt.gender)
                companionStage.refresh()
                refreshHighlights()
                postAsync(
                    "http://127.0.0.1:8080/api/config",
                    JSONObject().put("assistant", JSONObject().put(AssistantPersonalities.voiceKey(voiceProvider), opt.id)).toString()
                )
            }
            activeDialogs.add(picker)
            picker.setOnDismissListener {
                activeDialogs.remove(picker)
                if (!isFinishing && !isDestroyed && voiceBtn.isShown) voiceBtn.requestFocus()
            }
            picker.show()
            MenuNarrator.dialog(picker)
        }.apply {
            isEnabled = voiceOptions.isNotEmpty()
            maxLines = 1
            ellipsize = android.text.TextUtils.TruncateAt.END
        }
        panel.addView(voiceBtn)

        panel.addView(makeModalSubHeading("Характер ответов"))
        val promptScroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            clipChildren = false
            clipToPadding = false
        }
        val promptRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        AssistantPersonalities.presets.forEach { (key, label, fullPrompt) ->
            val pill = makeModalChoicePill(label, key == curPromptKey) {
                curPromptKey = key
                assistantPromptState = fullPrompt
                refreshHighlights()
                postAsync(
                    "http://127.0.0.1:8080/api/config",
                    JSONObject().put("assistant", JSONObject().put("systemPrompt", fullPrompt)).toString()
                )
                Toast.makeText(this, "Характер: $label", Toast.LENGTH_SHORT).show()
            }
            promptMap[key] = pill
            promptRow.addView(pill)
        }
        promptScroll.addView(promptRow)
        panel.addView(promptScroll)

        refreshHighlights()

        val footer = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(16) }
        }
        val btnDone = makeTextIconPill(R.drawable.ic_sp_check, "Готово", primary = true) {
            closeHomeCustomizationMenu()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36))
        }
        footer.addView(btnDone)
        panel.addView(footer)
        presentOverlayModal(panel, firstFocusView ?: btnDone)
    }

    private fun showBlindControlsModal() {
        timersScreenRef = null
        val panel = makeModalGlassPanel(700)
        panel.addView(TextView(this).apply {
            text = "Жесты и кнопки"
            setTextColor(Color.WHITE)
            textSize = 17f
            letterSpacing = 0.05f
            typeface = Typeface.DEFAULT_BOLD
        })
        panel.addView(TextView(this).apply {
            text = "Кнопки работают и при выключенном ТВ. В режиме «Рация» для разговора удерживайте голосовую кнопку пульта. Одиночное и двойное нажатия на неё отключены."
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11.5f
            setPadding(0, dp(2), 0, dp(10))
        })

        val actionLabels = mapOf(
            "assistant" to "Вызвать ассистента",
            "wyoming" to "Home Assistant (Wyoming)",
            "setup_wizard" to "Мастер установки",
            "play_pause" to "Пауза / Воспроизведение",
            "next" to "Следующий трек",
            "prev" to "Предыдущий трек",
            "mic_mute" to "Микрофон вкл/выкл",
            "stop_alarm" to "Стоп таймера/будильника",
            "led_cycle" to "Сменить подсветку",
            "bt_toggle" to "Bluetooth колонка",
            "vol_up" to "Громче",
            "vol_down" to "Тише",
            "push_to_talk" to "Рация (пока держите кнопку)",
            "launcher" to "Домой (ТВ)",
            "none" to "Ничего"
        )
        val actions = StationCapabilities.inputActions
        val remoteHoldActions = (actions.filter { it != "none" } + listOf("push_to_talk", "none")).distinct()
        val remoteTaps = mutableListOf<TextView>()
        var holdAction: TextView? = null
        fun syncRemoteTaps() {
            val enabled = remoteLongState != "push_to_talk"
            if (!enabled && remoteTaps.any { it.hasFocus() }) holdAction?.requestFocus()
            for (tap in remoteTaps) {
                tap.isEnabled = enabled
                tap.isFocusable = enabled
                tap.alpha = if (enabled) 1f else 0.45f
            }
        }

        var firstAction: TextView? = null
        fun addActionRow(title: CharSequence, getter: () -> String, setter: (String) -> Unit, field: String, allowPtt: Boolean = false) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = dp(6)
                }
            }
            row.addView(TextView(this).apply {
                text = title
                setTextColor(UiTokens.TEXT_SECONDARY)
                textSize = 12.5f
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            })
            val opts = if (allowPtt) remoteHoldActions else actions
            lateinit var pill: TextView
            var saving = false
            pill = makeModalChoicePill(actionLabels[getter()] ?: getter(), false) {
                if (saving) return@makeModalChoicePill
                val labels = opts.map { actionLabels[it] ?: it }.toTypedArray()
                showTrackedDialog(
                    AlertDialog.Builder(this)
                        .setTitle(title)
                        .setSingleChoiceItems(labels, opts.indexOf(getter())) { dialog, index ->
                            val action = opts[index]
                            dialog.dismiss()
                            if (action != getter()) {
                                saving = true
                                pill.text = "Сохраняем…"
                                val patch = JSONObject().put("input", JSONObject().put(field, action)).toString()
                                thread(isDaemon = true) {
                                    val ok = httpPostJson("http://127.0.0.1:8080/api/config", patch, timeoutMs = 4000)
                                    handler.post {
                                        if (isFinishing || isDestroyed) return@post
                                        saving = false
                                        if (ok) setter(action)
                                        else Toast.makeText(this, "Не удалось подтвердить назначение кнопки.", Toast.LENGTH_SHORT).show()
                                        pill.text = actionLabels[getter()] ?: getter()
                                        pill.contentDescription = "$title · ${pill.text}"
                                        if (allowPtt) syncRemoteTaps()
                                    }
                                }
                            }
                        }
                        .setNegativeButton("Отмена", null)
                )
            }
            if (firstAction == null) firstAction = pill
            if (allowPtt) holdAction = pill
            pill.contentDescription = "$title · ${pill.text}"
            if (field == "remoteShort" || field == "remoteDouble") remoteTaps.add(pill)
            row.addView(pill)
            panel.addView(row)
        }

        addActionRow("Станция · голосовая кнопка, удержание", { actionLongState }, { actionLongState = it }, "actionLong")
        addActionRow("Пульт · голосовая кнопка, одно нажатие", { remoteShortState }, { remoteShortState = it }, "remoteShort")
        addActionRow("Пульт · голосовая кнопка, два нажатия", { remoteDoubleState }, { remoteDoubleState = it }, "remoteDouble")
        addActionRow("Пульт · голосовая кнопка, удержание", { remoteLongState }, { remoteLongState = it }, "remoteLong", allowPtt = true)
        syncRemoteTaps()
        addActionRow("Пульт: Play/Pause (2 нажатия)", { remotePlayDoubleState }, { remotePlayDoubleState = it }, "remotePlayDouble")
        addActionRow(
            SpriteIcons.makeInlineText(this, listOf(0 to "Пульт: ", R.drawable.ic_sp_arrow_left to " (удержание)"), 13),
            { remoteLeftLongState },
            { remoteLeftLongState = it },
            "remoteLeftLong"
        )
        addActionRow(
            SpriteIcons.makeInlineText(this, listOf(0 to "Пульт: ", R.drawable.ic_sp_arrow_right to " (удержание)"), 13),
            { remoteRightLongState },
            { remoteRightLongState = it },
            "remoteRightLong"
        )
        addActionRow("Пульт: Назад (удержание)", { remoteBackLongState }, { remoteBackLongState = it }, "remoteBackLong")

        val footer = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                topMargin = dp(10)
            }
        }
        val btnDone = TextView(this).apply {
            text = "Готово"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 12.5f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(dp(20), dp(8), dp(20), dp(8))
            setBackgroundResource(R.drawable.bg_choice_tv)
            isFocusable = true
            isClickable = true
            setOnClickListener { closeHomeCustomizationMenu() }
        }
        footer.addView(btnDone)
        panel.addView(footer)
        presentOverlayModal(panel, firstAction ?: btnDone)
    }

    private fun showKeyboardModal() {
        timersScreenRef = null
        val panel = makeModalGlassPanel(620)
        panel.addView(TextView(this).apply {
            text = "ВИРТУАЛЬНАЯ КЛАВИАТУРА"
            setTextColor(Color.WHITE)
            textSize = 17f
            letterSpacing = 0.05f
            typeface = Typeface.DEFAULT_BOLD
        })
        panel.addView(TextView(this).apply {
            text = "Экранная клавиатура OpenStation для поиска и ввода текста с пульта ДУ в любом ТВ-приложении."
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 12f
            setPadding(0, dp(4), 0, dp(12))
        })

        val tvStatus = TextView(this).apply {
            text = "Проверяю состояние клавиатуры…"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 13f
            setPadding(dp(12), dp(10), dp(12), dp(10))
            setBackgroundColor(Color.parseColor("#18FFFFFF"))
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(12)
            }
        }
        panel.addView(tvStatus)

        lateinit var btnActivate: TextView
        var checking = false
        var canActivate = false
        fun applyStatusJson(obj: JSONObject?) {
            checking = false
            canActivate = obj != null && obj.optBoolean("installed") && !(obj.optBoolean("enabled") && obj.optBoolean("selected") && obj.optBoolean("showWithHardKeyboard"))
            btnActivate.text = when {
                !canActivate -> "Проверить ещё раз"
                else -> "Включить клавиатуру"
            }
            btnActivate.contentDescription = btnActivate.text
            if (obj == null) {
                val cur = try { Settings.Secure.getString(contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD).orEmpty() } catch (_: Throwable) { "" }
                tvStatus.text = "Станция пока не ответила. Текущая клавиатура — ${cur.ifBlank { "не выбрана" }}."
                return
            }
            val inst = obj.optBoolean("installed", false)
            val en = obj.optBoolean("enabled", false)
            val sel = obj.optBoolean("selected", false)
            val hard = obj.optBoolean("showWithHardKeyboard", false)
            val def = obj.optString("defaultIme", "")
            tvStatus.text = when {
                !inst -> "Клавиатура OpenStation не найдена. Проверьте обновления прошивки."
                sel && en && hard -> "Клавиатура OpenStation включена. Она появится при вводе текста с пульта."
                sel && en -> "Клавиатура выбрана, но скрыта при подключённом пульте. Включите её для ввода с пульта."
                else -> "Клавиатура OpenStation установлена. Сейчас выбрана ${def.ifBlank { "системная клавиатура" }}."
            }
        }

        fun queryImeStatus(activate: Boolean) {
            if (checking) return
            checking = true
            btnActivate.text = if (activate) "Включаем…" else "Проверяем…"
            btnActivate.contentDescription = btnActivate.text
            thread(isDaemon = true) {
                var parsed: JSONObject? = null
                try {
                    val conn = (java.net.URL("http://127.0.0.1:8080/api/system/ime").openConnection() as java.net.HttpURLConnection).apply {
                        connectTimeout = 1500
                        readTimeout = if (activate) 8000 else 2000
                        requestMethod = if (activate) "POST" else "GET"
                        if (activate) {
                            doOutput = true
                            setRequestProperty("Content-Type", "application/json")
                            outputStream.use { it.write("{}".toByteArray()) }
                        }
                    }
                    val code = conn.responseCode
                    val body = (if (code in 200..299) conn.inputStream else conn.errorStream)?.bufferedReader()?.use { it.readText() }
                    conn.disconnect()
                    if (!body.isNullOrBlank()) parsed = JSONObject(body)
                } catch (_: Throwable) {}
                runOnUiThread {
                    applyStatusJson(parsed)
                    if (activate && parsed != null) {
                        val ok = parsed.optBoolean("ok", false)
                        Toast.makeText(
                            this,
                            if (ok) "Клавиатура OpenStation активирована" else "OpenStationIME не установлена — запустите OTA-восстановление",
                            Toast.LENGTH_SHORT
                        ).show()
                    }
                }
            }
        }

        btnActivate = makeModalChoicePill("Проверяем…", false) {
            if (!checking) queryImeStatus(activate = canActivate)
        }
        val rowActions = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(8)
            }
        }
        rowActions.addView(btnActivate)
        val btnSysIme = makeModalChoicePill("Язык и ввод ТВ", false) {
            closeHomeCustomizationMenu()
            openSettingsIntent(Settings.ACTION_INPUT_METHOD_SETTINGS, "com.android.tv.settings")
        }
        (btnSysIme.layoutParams as? LinearLayout.LayoutParams ?: LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
        )).apply { marginStart = dp(8) }.also { btnSysIme.layoutParams = it }
        rowActions.addView(btnSysIme)
        panel.addView(rowActions)

        val footer = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                topMargin = dp(8)
            }
        }
        val btnDone = TextView(this).apply {
            text = "Готово"
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 12.5f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(dp(20), dp(8), dp(20), dp(8))
            setBackgroundResource(R.drawable.bg_choice_tv)
            isFocusable = true
            isClickable = true
            setOnClickListener { closeHomeCustomizationMenu() }
        }
        footer.addView(btnDone)
        panel.addView(footer)
        presentOverlayModal(panel, btnActivate)
        queryImeStatus(activate = false)
    }

    private fun showTimersModal() {
        val screen = TimersScreen(
            this,
            post = { path, body ->
                thread(isDaemon = true) {
                    httpPostJson("http://127.0.0.1:8080$path", body)
                    pollDaemonStatus()
                }
            },
            onClose = { closeHomeCustomizationMenu() }
        ).apply {
            layoutParams = FrameLayout.LayoutParams(
                dp(820),
                dp(450),
                Gravity.CENTER
            )
        }
        presentOverlayModal(screen, null)
        timersScreenRef = screen
        screen.update(lastTimersJson, lastTimersFetchedMs, lastAlarmsJson, lastRingingAlarmJson)
        screen.focusFirst()
        thread(isDaemon = true) { pollDaemonStatus() }
    }

    // -----------------------------------------------------------------------------------------
    // ANCHORED APP CONTEXT MENU + REORDER + HIDE + UNINSTALL + LIQUID GLASS APP INFO
    // -----------------------------------------------------------------------------------------
    private fun showAnchoredAppMenu(app: AppEntry, anchor: View) {
        if (!::appContextOverlay.isInitialized || !::rootFrame.isInitialized) return
        appContextOverlay.removeAllViews()
        appContextOverlay.tag = app.pkg

        val scrim = View(this).apply {
            setBackgroundColor(Color.parseColor("#6602050E"))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        appContextOverlay.addView(scrim)

        val isPinnedApps = (app.pkg == PKG_OPENSTATION_APPS)
        val isSysPkg = !app.isVirtual && try {
            val ai = packageManager.getApplicationInfo(app.pkg, 0)
            (ai.flags and ApplicationInfo.FLAG_SYSTEM) != 0
        } catch (_: Throwable) {
            false
        }

        val menuW = dp(258)
        val fromDock = homeDock.item(app.pkg) === anchor
        val itemCountEst = if (fromDock) 3 else 2 + (if (!isPinnedApps) 2 else 0) + (if (!app.isVirtual) 2 else 0)
        val menuEstH = dp(66 + itemCountEst * 42)

        val anchorLoc = IntArray(2)
        val rootLoc = IntArray(2)
        anchor.getLocationInWindow(anchorLoc)
        rootFrame.getLocationInWindow(rootLoc)
        val ax = anchorLoc[0] - rootLoc[0]
        val ay = anchorLoc[1] - rootLoc[1]
        val rootW = if (rootFrame.width > 0) rootFrame.width else resources.displayMetrics.widthPixels
        val rootH = if (rootFrame.height > 0) rootFrame.height else resources.displayMetrics.heightPixels

        val placeRightX = ax + anchor.width + dp(10)
        val placeLeftX = ax - menuW - dp(10)
        val finalX = if (placeRightX + menuW <= rootW - dp(14)) {
            placeRightX
        } else {
            placeLeftX.coerceIn(dp(14), maxOf(dp(14), rootW - menuW - dp(14)))
        }
        val finalY = (ay - dp(4)).coerceIn(dp(16), maxOf(dp(16), rootH - menuEstH - dp(16)))

        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), dp(12), dp(12), dp(10))
            UiTokens.surface(this, panel = true)
            elevation = dp(32).toFloat()
            isClickable = true
            layoutParams = FrameLayout.LayoutParams(
                menuW,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                leftMargin = finalX
                topMargin = finalY
            }
        }

        val headRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(4), 0, dp(4), dp(8))
        }
        val headIc = ImageView(this).apply {
            setImageDrawable(app.icon)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(dp(28), dp(28)).apply { marginEnd = dp(9) }
        }
        val headCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val tvHeadTitle = TextView(this).apply {
            text = app.label
            setTextColor(Color.WHITE)
            textSize = 13f
            typeface = Typeface.DEFAULT_BOLD
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        val tvHeadTag = TextView(this).apply {
            text = when {
                isPinnedApps -> "Закреплено первым (#1)"
                app.isVirtual -> "Встроенный модуль"
                isSysPkg -> "Системное приложение"
                else -> app.pkg
            }
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 9.5f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        headCol.addView(tvHeadTitle)
        headCol.addView(tvHeadTag)
        headRow.addView(headIc)
        headRow.addView(headCol)
        panel.addView(headRow)

        val div = View(this).apply {
            setBackgroundColor(Color.parseColor("#33FFFFFF"))
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1)).apply {
                bottomMargin = dp(6)
            }
        }
        panel.addView(div)

        var firstBtn: View? = null
        fun addMenuAction(label: String, accentHex: String = "#F8FAFC", onAction: () -> Unit) {
            val btn = TextView(this).apply {
                text = label
                setTextColor(Color.parseColor(accentHex))
                textSize = 12.5f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setPadding(dp(12), dp(8), dp(12), dp(8))
                isFocusable = true
                isClickable = true
                UiTokens.surface(this)
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    bottomMargin = dp(4)
                }

                setOnClickListener {
                    closeAnchoredAppMenu(immediate = true, restoreFocus = false)
                    onAction()
                }
            }
            if (firstBtn == null) firstBtn = btn
            panel.addView(btn)
        }

        addMenuAction("Открыть", "#FFFFFFFF") {
            launchApp(app, anchor)
        }
        if (!app.isVirtual) {
            val favorite = app.pkg in favoritePackages()
            addMenuAction(if (favorite) "Убрать с главного экрана" else "На главный экран", "#90D1FF") {
                toggleFavorite(app.pkg)
            }
        }
        if (!isPinnedApps && !fromDock) {
            addMenuAction("Переместить", "#90D1FF") {
                startReorderMode(app)
            }
            addMenuAction("Скрыть приложение", "#CBD5E1") {
                hideAppPackage(app)
            }
        }
        if (!app.isVirtual && !fromDock) {
            if (!isSysPkg) {
                addMenuAction("Удалить приложение", "#FCA5A5") {
                    uninstallAppEntry(app)
                }
            } else {
                addMenuAction("Параметры пакета", "#FCA5A5") {
                    try {
                        startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS).apply {
                            data = Uri.parse("package:${app.pkg}")
                            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        })
                    } catch (_: Throwable) {}
                }
            }
        }
        addMenuAction("О приложении", "#E2E8F0") {
            showAppInfoModal(app)
        }

        appContextOverlay.addView(panel)
        appContextOpen = true
        appContextOverlay.animate().cancel()
        appContextOverlay.visibility = View.VISIBLE
        syncLayerFocusability()
        appContextOverlay.alpha = 0f
        panel.scaleX = 0.90f
        panel.scaleY = 0.90f
        appContextOverlay.animate()
            .alpha(1f)
            .setDuration(150L)
            .setInterpolator(easeOutCubic)
            .start()
        panel.animate()
            .scaleX(1f)
            .scaleY(1f)
            .setDuration(170L)
            .setInterpolator(easeOutCubic)
            .start()

        firstBtn?.requestFocus()
        handler.post { if (appContextOpen) firstBtn?.requestFocus() }
    }

    private fun closeAnchoredAppMenu(immediate: Boolean = false, restoreFocus: Boolean = true) {
        if (!::appContextOverlay.isInitialized) return
        if (!appContextOpen && appContextOverlay.visibility != View.VISIBLE) return
        val prevPkg = appContextOverlay.tag as? String
        appContextOpen = false
        syncLayerFocusability()
        if (immediate) {
            appContextOverlay.animate().cancel()
            appContextOverlay.visibility = View.GONE
            appContextOverlay.alpha = 0f
            appContextOverlay.removeAllViews()
            if (restoreFocus && prevPkg != null) focusAppTileByPkg(prevPkg)
            return
        }
        if (restoreFocus && prevPkg != null) focusAppTileByPkg(prevPkg)
        appContextOverlay.animate().cancel()
        appContextOverlay.animate()
            .alpha(0f)
            .setDuration(140L)
            .setInterpolator(easeOutCubic)
            .withEndAction {
                if (!appContextOpen) {
                    appContextOverlay.visibility = View.GONE
                    appContextOverlay.removeAllViews()
                    syncLayerFocusability()
                    if (restoreFocus && prevPkg != null && !appInfoOpen) focusAppTileByPkg(prevPkg)
                }
            }
            .start()
    }

    private fun focusAppTileByPkg(pkg: String) {
        val findView = {
            if (appsDrawerOpen) {
                drawerTileViews[pkg] ?: drawerTileViews[PKG_OPENSTATION_APPS]
            } else if (currentPage == 0) {
                homeDock.item(pkg) ?: clockButton
            } else {
                screen1TileViews[pkg] ?: screen1TileViews[PKG_OPENSTATION_APPS]
            }
        }
        findView()?.requestFocus()
        handler.post {
            if (!appContextOpen && !appInfoOpen) {
                findView()?.requestFocus()
            }
        }
    }

    private fun startReorderMode(app: AppEntry) {
        if (app.pkg == PKG_OPENSTATION_APPS) {
            Toast.makeText(this, "Маркет приложений всегда закреплён первым", Toast.LENGTH_SHORT).show()
            return
        }
        reorderingPkg = app.pkg
        loadAndRenderApps()
        focusAppTileByPkg(app.pkg)
        Toast.makeText(this, "Перемещение: стрелки сдвинуть · OK сохранить", Toast.LENGTH_SHORT).show()
    }

    private fun moveReorderingApp(delta: Int) {
        val targetPkg = reorderingPkg ?: return
        val idx = activeAppEntries.indexOfFirst { it.pkg == targetPkg }
        val newIdx = StationAppsPolicy.moveDestination(idx, delta, activeAppEntries.size) ?: return
        val reordered = activeAppEntries.toMutableList()
        reordered.add(newIdx, reordered.removeAt(idx))
        activeAppEntries = reordered
        saveAppOrder(reordered.map { it.pkg })

        // A D-pad repeat only changes position. Keep the existing tiles and installed-app cache.
        fun moveTile(grid: GridLayout) {
            val tile = grid.getChildAt(idx)
            grid.removeViewAt(idx)
            grid.addView(tile, newIdx)
        }
        moveTile(appsGrid)
        if (::drawerAppsGrid.isInitialized) moveTile(drawerAppsGrid)
        updateStationTileNavigation()
        val tiles = if (appsDrawerOpen) drawerTileViews else screen1TileViews
        tiles[targetPkg]?.requestFocus()
    }

    private fun showTrackedDialog(builder: AlertDialog.Builder): AlertDialog? {
        if (isFinishing || isDestroyed) return null
        val dlg = builder.create()
        activeDialogs.add(dlg)
        dlg.setOnDismissListener { activeDialogs.remove(dlg) }
        dlg.show()
        MenuNarrator.dialog(dlg)
        return dlg
    }

    private fun exitReorderMode(showToast: Boolean = false) {
        val pkg = reorderingPkg ?: return
        reorderingPkg = null
        loadAndRenderApps(focusPkgAfter = pkg)
        if (showToast) Toast.makeText(this, "Расположение сохранено", Toast.LENGTH_SHORT).show()
    }

    private fun finishReorderMode() = exitReorderMode(showToast = true)

    private fun hideAppPackage(app: AppEntry) {
        if (app.pkg == PKG_OPENSTATION_APPS) {
            Toast.makeText(this, "Нельзя скрыть Маркет приложений", Toast.LENGTH_SHORT).show()
            return
        }
        val hidden = getHiddenAppPackages()
        hidden.add(app.pkg)
        saveHiddenAppPackages(hidden)
        forgetFavorite(app.pkg)
        loadAndRenderApps(focusPkgAfter = PKG_OPENSTATION_APPS)
        Toast.makeText(this, "«${app.label}» скрыто (вернуть можно через удерж. OK на главном экране)", Toast.LENGTH_SHORT).show()
    }

    private fun unhideAppPackage(pkg: String) {
        val hidden = getHiddenAppPackages()
        hidden.remove(pkg)
        saveHiddenAppPackages(hidden)
        loadAndRenderApps()
    }

    private fun uninstallAppEntry(app: AppEntry) {
        if (app.isVirtual) return
        Toast.makeText(this, "Удаление ${app.label}...", Toast.LENGTH_SHORT).show()
        MarketInstaller.uninstallPackage(this, app.pkg, MarketPrefs.isPreferDaemonRoot(this)) { ok, msg ->
            runOnUiThread {
                if (isFinishing || isDestroyed) return@runOnUiThread
                Toast.makeText(this, msg, Toast.LENGTH_SHORT).show()
                if (ok) {
                    loadAndRenderApps(focusPkgAfter = PKG_OPENSTATION_APPS)
                }
            }
        }
    }

    private fun showHiddenAppsMenu() {
        if (!::appInfoOverlay.isInitialized) return
        appInfoOverlay.removeAllViews()

        val scrim = View(this).apply {
            setBackgroundColor(Color.parseColor("#B811141D"))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        appInfoOverlay.addView(scrim)

        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(22), dp(18), dp(22), dp(18))
            UiTokens.surface(this, panel = true)
            elevation = dp(34).toFloat()
            isClickable = true
            layoutParams = FrameLayout.LayoutParams(dp(480), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER)
        }
        val tvT = TextView(this).apply {
            text = "СКРЫТЫЕ ПРИЛОЖЕНИЯ"
            setTextColor(Color.WHITE)
            textSize = 16f
            typeface = Typeface.DEFAULT_BOLD
        }
        val tvS = TextView(this).apply {
            text = "Нажмите на приложение, чтобы вернуть его в список"
            setTextColor(UiTokens.TEXT_MUTED)
            textSize = 11.5f
            setPadding(0, dp(2), 0, dp(10))
        }
        panel.addView(tvT)
        panel.addView(tvS)

        val hidden = getHiddenAppPackages().toList().sorted()
        var firstFocus: View? = null
        val pm = packageManager
        for (pkg in hidden) {
            val lbl = when (pkg) {
                PKG_YANDEX_MUSIC -> "Музыка"
                PKG_RADIO -> "Радио"
                else -> try { pm.getApplicationLabel(pm.getApplicationInfo(pkg, 0)).toString() } catch (_: Throwable) { pkg }
            }
            val row = makeTextIconPill(R.drawable.ic_yaos_apps, "Вернуть: $lbl", primary = false) {
                unhideAppPackage(pkg)
                Toast.makeText(this, "«$lbl» возвращено в список", Toast.LENGTH_SHORT).show()
                closeAppInfoModal()
                if (::homeCustomOverlay.isInitialized && homeCustomOverlay.visibility == View.VISIBLE) {
                    showHomeCustomizationMenu()
                }
            }.apply {
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(38)).apply {
                    bottomMargin = dp(6)
                }
            }
            if (firstFocus == null) firstFocus = row
            panel.addView(row)
        }

        val btnClose = makeTextIconPill(R.drawable.ic_sp_cross, "Закрыть", primary = true) {
            closeAppInfoModal()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36)).apply {
                gravity = Gravity.END
                topMargin = dp(8)
            }
        }
        panel.addView(btnClose)
        appInfoOverlay.addView(panel)
        appInfoOverlay.tag = null
        appInfoOpen = true
        appInfoOverlay.visibility = View.VISIBLE
        syncLayerFocusability()
        appInfoOverlay.alpha = 1f
        (firstFocus ?: btnClose).requestFocus()
        handler.post { if (appInfoOpen) (firstFocus ?: btnClose).requestFocus() }
    }

    private fun showAppInfoModal(app: AppEntry) {
        if (!::appInfoOverlay.isInitialized) return
        appInfoOverlay.removeAllViews()
        appInfoOverlay.tag = app.pkg

        val scrim = View(this).apply {
            setBackgroundColor(Color.parseColor("#B811141D"))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        appInfoOverlay.addView(scrim)

        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(22), dp(18), dp(22), dp(18))
            UiTokens.surface(this, panel = true)
            elevation = dp(34).toFloat()
            isClickable = true
            layoutParams = FrameLayout.LayoutParams(dp(500), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER)
        }

        val topRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, dp(12))
        }
        val iv = ImageView(this).apply {
            setImageDrawable(app.icon)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(dp(52), dp(52)).apply { marginEnd = dp(14) }
        }
        val titleCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val tvTitle = TextView(this).apply {
            text = app.label
            setTextColor(Color.WHITE)
            textSize = 18f
            typeface = Typeface.DEFAULT_BOLD
        }
        val tvPkg = TextView(this).apply {
            text = if (app.isVirtual) "Встроенный модуль ${StationCapabilities.editionName}" else app.pkg
            setTextColor(UiTokens.ACCENT)
            textSize = 11.5f
        }
        titleCol.addView(tvTitle)
        titleCol.addView(tvPkg)
        topRow.addView(iv)
        topRow.addView(titleCol)
        panel.addView(topRow)

        val details = ArrayList<Pair<String, String>>()
        if (app.pkg == PKG_OPENSTATION_APPS) {
            details.add("Модуль" to "Маркет приложений (OPENSTATION APPS · Каталог ТВ и APK)")
            details.add("Версия лаунчера" to BuildConfig.VERSION_NAME)
            details.add("Позиция" to "Закреплён #1 в списке приложений")
        } else if (app.pkg == PKG_YANDEX_MUSIC) {
            details.add("Модуль" to "Нативный Hi-Fi плеер Яндекс Музыки")
            details.add("Версия лаунчера" to BuildConfig.VERSION_NAME)
            details.add("Режим" to "Винил · Моя волна · DSP 10-band")
        } else if (app.pkg == PKG_RADIO) {
            details.add("Модуль" to "Встроенный плеер Интернет-радио")
            details.add("Версия лаунчера" to BuildConfig.VERSION_NAME)
            details.add("Режим" to "ICY метаданные · Каталог Radio-Browser · Свои URL")
        } else {
            try {
                val pi = packageManager.getPackageInfo(app.pkg, 0)
                val ai = packageManager.getApplicationInfo(app.pkg, 0)
                val isSys = (ai.flags and ApplicationInfo.FLAG_SYSTEM) != 0
                val apkMb = try {
                    val f = java.io.File(ai.sourceDir)
                    if (f.exists()) String.format(Locale.US, "%.1f МБ", f.length() / (1024f * 1024f)) else "—"
                } catch (_: Throwable) { "—" }
                @Suppress("DEPRECATION")
                val versionCode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) pi.longVersionCode else pi.versionCode.toLong()
                details.add("Версия" to "${pi.versionName ?: "—"} ($versionCode)")
                details.add("Тип" to if (isSys) "Системный пакет" else "Установленное APK")
                details.add("Формат" to if (app.leanback) "Android TV (Leanback)" else "Обычное Android")
                details.add("Target SDK" to "API ${ai.targetSdkVersion}")
                details.add("Размер APK" to apkMb)
            } catch (_: Throwable) {
                details.add("Пакет" to app.pkg)
            }
        }

        for ((k, v) in details) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                setPadding(dp(4), dp(4), dp(4), dp(4))
            }
            val tk = TextView(this).apply {
                text = k
                setTextColor(UiTokens.TEXT_MUTED)
                textSize = 12f
                layoutParams = LinearLayout.LayoutParams(dp(120), ViewGroup.LayoutParams.WRAP_CONTENT)
            }
            val tv = TextView(this).apply {
                text = v
                setTextColor(UiTokens.TEXT_PRIMARY)
                textSize = 12f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            row.addView(tk)
            row.addView(tv)
            panel.addView(row)
        }

        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END or Gravity.CENTER_VERTICAL
            setPadding(0, dp(14), 0, 0)
        }
        if (!app.isVirtual) {
            val btnSys = makeTextIconPill(R.drawable.ic_settings, "В системе", primary = false) {
                closeAppInfoModal()
                try {
                    startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS).apply {
                        data = Uri.parse("package:${app.pkg}")
                        addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    })
                } catch (_: Throwable) {}
            }.apply {
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36)).apply {
                    marginEnd = dp(8)
                }
            }
            btnRow.addView(btnSys)
        }
        val btnClose = makeTextIconPill(R.drawable.ic_sp_cross, "Закрыть", primary = true) {
            closeAppInfoModal()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36))
        }
        btnRow.addView(btnClose)
        panel.addView(btnRow)

        appInfoOverlay.addView(panel)
        appInfoOpen = true
        appInfoOverlay.animate().cancel()
        appInfoOverlay.visibility = View.VISIBLE
        syncLayerFocusability()
        appInfoOverlay.alpha = 0f
        panel.scaleX = 0.93f
        panel.scaleY = 0.93f
        appInfoOverlay.animate().alpha(1f).setDuration(170L).setInterpolator(easeOutCubic).start()
        panel.animate().scaleX(1f).scaleY(1f).setDuration(190L).setInterpolator(easeOutCubic).start()
        btnClose.requestFocus()
        handler.post { if (appInfoOpen) btnClose.requestFocus() }
    }

    private fun closeAppInfoModal(immediate: Boolean = false) {
        if (!::appInfoOverlay.isInitialized) return
        if (!appInfoOpen && appInfoOverlay.visibility != View.VISIBLE) return
        val prevPkg = appInfoOverlay.tag as? String
        appInfoOpen = false
        syncLayerFocusability()
        fun restoreFocusAfterInfo() {
            if (homeCustomOpen) {
                homeCustomOverlay.requestFocus(View.FOCUS_DOWN)
            } else if (prevPkg != null && (appsDrawerOpen || currentPage == 2 || homeDock.item(prevPkg) != null)) {
                focusAppTileByPkg(prevPkg)
            }
        }
        if (immediate) {
            appInfoOverlay.animate().cancel()
            appInfoOverlay.visibility = View.GONE
            appInfoOverlay.alpha = 0f
            appInfoOverlay.removeAllViews()
            restoreFocusAfterInfo()
            return
        }
        restoreFocusAfterInfo()
        appInfoOverlay.animate().cancel()
        appInfoOverlay.animate()
            .alpha(0f)
            .setDuration(150L)
            .setInterpolator(easeOutCubic)
            .withEndAction {
                if (!appInfoOpen) {
                    appInfoOverlay.visibility = View.GONE
                    appInfoOverlay.removeAllViews()
                    syncLayerFocusability()
                    restoreFocusAfterInfo()
                }
            }
            .start()
    }

    // INVISIBLE keeps the layout intact. Restore it before focus is returned or an exit fade begins.
    private fun syncBaseVisibility() {
        val settingsCovered = homeCustomOpen && openStationSettingsPanel?.parent === homeCustomOverlay
        val base = if (settingsCovered) View.INVISIBLE else View.VISIBLE
        bgLayerHost.visibility = base
        shellCol.visibility = base
    }

    private fun syncLayerFocusability() {
        val infoActive = appInfoOpen
        val ctxActive = appContextOpen
        val customActive = homeCustomOpen
        val drawerActive = appsDrawerOpen
        val anyOverlay = infoActive || ctxActive || customActive || drawerActive
        syncBaseVisibility()
        syncCompanion()
        if (::shellCol.isInitialized) {
            shellCol.descendantFocusability =
                if (anyOverlay) ViewGroup.FOCUS_BLOCK_DESCENDANTS else ViewGroup.FOCUS_AFTER_DESCENDANTS
        }
        if (::appsDrawerOverlay.isInitialized) {
            appsDrawerOverlay.descendantFocusability =
                if (drawerActive && !infoActive && !ctxActive && !customActive) {
                    ViewGroup.FOCUS_AFTER_DESCENDANTS
                } else {
                    ViewGroup.FOCUS_BLOCK_DESCENDANTS
                }
        }
        if (::homeCustomOverlay.isInitialized) {
            homeCustomOverlay.descendantFocusability =
                if (customActive && !infoActive && !ctxActive) {
                    ViewGroup.FOCUS_AFTER_DESCENDANTS
                } else {
                    ViewGroup.FOCUS_BLOCK_DESCENDANTS
                }
        }
        if (::appContextOverlay.isInitialized) {
            appContextOverlay.descendantFocusability =
                if (ctxActive && !infoActive) {
                    ViewGroup.FOCUS_AFTER_DESCENDANTS
                } else {
                    ViewGroup.FOCUS_BLOCK_DESCENDANTS
                }
        }
        if (::appInfoOverlay.isInitialized) {
            appInfoOverlay.descendantFocusability =
                if (infoActive) {
                    ViewGroup.FOCUS_AFTER_DESCENDANTS
                } else {
                    ViewGroup.FOCUS_BLOCK_DESCENDANTS
                }
        }
    }

    private fun closeAllOverlays(immediate: Boolean = false) {
        if (::screensaverOverlay.isInitialized && screensaverOverlay.isOpen) {
            screensaverOverlay.close(immediate = immediate)
        }
        closeAppInfoModal(immediate = immediate)
        closeAnchoredAppMenu(immediate = immediate, restoreFocus = false)
        closeHomeCustomizationMenu(immediate = immediate)
        closeAppsDrawer(immediate = immediate)
        syncLayerFocusability()
    }

    private fun handleOverlayBackPressed(): Boolean {
        if (appInfoOpen || (::appInfoOverlay.isInitialized && appInfoOverlay.visibility == View.VISIBLE)) {
            closeAppInfoModal()
            return true
        }
        if (appContextOpen) {
            closeAnchoredAppMenu()
            return true
        }
        if (homeCustomOpen) {
            if (demoStage != null) showClockPicker() else closeHomeCustomizationMenu()
            return true
        }
        if (reorderingPkg != null) {
            finishReorderMode()
            return true
        }
        if (appsDrawerOpen) {
            closeAppsDrawer()
            return true
        }
        return false
    }

    private fun shouldArmOkLongPress(focused: View?): Boolean {
        if (reorderingPkg != null) return false
        if (appInfoOpen || appContextOpen || homeCustomOpen) return false
        if (appsDrawerOpen) {
            return findAppForView(focused) != null
        }
        if (currentPage == 0) {
            if (homeDock.hasFocus()) return findAppForView(focused) != null
            if (::eqWidgetController.isInitialized && eqWidgetController.isAdjusting()) return false
            return true
        }
        if (currentPage == 2 && (findAppForView(focused) != null || findPluginForView(focused) != null)) return true
        return false
    }

    private fun handleOkLongPress(anchor: View?) {
        if (isFinishing || isDestroyed || !launcherResumed || appInfoOpen || appContextOpen || homeCustomOpen ||
            (::screensaverOverlay.isInitialized && screensaverOverlay.isOpen) ||
            (::weatherOverlay.isInitialized && weatherOverlay.visibility == View.VISIBLE)
        ) return
        anchor?.isPressed = false
        anchor?.refreshDrawableState()
        if (appsDrawerOpen) {
            val app = findAppForView(anchor ?: currentFocus) ?: return
            showAnchoredAppMenu(app, anchor ?: currentFocus ?: return)
            return
        }
        if (currentPage == 2) {
            val app = findAppForView(anchor ?: currentFocus)
            if (app != null) {
                showAnchoredAppMenu(app, anchor ?: currentFocus ?: return)
                return
            }
            val plugin = findPluginForView(anchor ?: currentFocus)
            if (plugin != null) {
                showPluginDetails(plugin)
                return
            }
        }
        if (currentPage == 0 && !homeCustomOpen) {
            if (homeDock.hasFocus()) {
                val key = anchor ?: currentFocus ?: return
                val app = findAppForView(key) ?: return
                if (homeDock.item(app.pkg) === key) showAnchoredAppMenu(app, key)
                return
            }
            showClockPicker()
        }
    }

    private fun findPluginForView(v: View?): PluginItem? {
        val id = (v?.tag as? String)?.takeIf { it.startsWith("plugin:") }?.removePrefix("plugin:") ?: return null
        return pluginItemsById[id]
    }

    private fun findAppForView(v: View?): AppEntry? {
        val pkg = v?.tag as? String ?: return null
        return activeAppEntries.firstOrNull { it.pkg == pkg }
    }

    private fun focusFirstVisibleHomeWidget(): Boolean {
        if (::eqWidgetController.isInitialized && eqWidgetController.rootCard.visibility == View.VISIBLE) {
            eqWidgetController.focusDefault()
            return true
        }
        if (::wBtCard.isInitialized && wBtCard.visibility == View.VISIBLE) {
            wBtCard.requestFocus()
            return true
        }
        if (::wWeatherCard.isInitialized && wWeatherCard.visibility == View.VISIBLE) {
            wWeatherCard.requestFocus()
            return true
        }
        if (::wRemoteCard.isInitialized && wRemoteCard.visibility == View.VISIBLE) {
            wRemoteCard.requestFocus()
            return true
        }
        return false
    }

    private fun nudgeView(v: View?, dx: Float, dy: Float) {
        if (v == null) return
        v.animate().cancel()
        v.animate()
            .translationXBy(dx)
            .translationYBy(dy)
            .setDuration(90L)
            .setInterpolator(easeOutCubic)
            .withEndAction {
                v.animate()
                    .translationXBy(-dx)
                    .translationYBy(-dy)
                    .setDuration(160L)
                    .setInterpolator(easeOutCubic)
                    .start()
            }
            .start()
    }

    private fun postAsync(url: String, jsonBody: String) {
        if (url == "http://127.0.0.1:8080/api/config") {
            // Adjacent choices (e.g. name, then voice) may edit the same key.
            // Keep the user's order and allow already accepted changes to finish.
            if (configWrites.isShutdown) return
            configWrites.execute {
                if (!httpPostJson(url, jsonBody, timeoutMs = 4000)) {
                    handler.post {
                        if (!isFinishing && !isDestroyed) {
                            Toast.makeText(this, "Не удалось подтвердить сохранение. Проверьте настройку.", Toast.LENGTH_LONG).show()
                        }
                    }
                }
            }
        } else {
            thread(isDaemon = true) { httpPostJson(url, jsonBody) }
        }
    }

    private fun httpPostJson(url: String, jsonBody: String, timeoutMs: Int = 900): Boolean {
        var conn: HttpURLConnection? = null
        return try {
            conn = (URL(url).openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                connectTimeout = 900
                readTimeout = timeoutMs
                setRequestProperty("Content-Type", "application/json")
            }
            conn.outputStream.use { it.write(jsonBody.toByteArray(Charsets.UTF_8)) }
            conn.responseCode in 200..299
        } catch (_: Throwable) {
            false
        } finally {
            conn?.disconnect()
        }
    }
}
