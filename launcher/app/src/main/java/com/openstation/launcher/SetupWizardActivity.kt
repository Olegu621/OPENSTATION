package com.openstation.launcher

import android.animation.ValueAnimator
import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.wifi.WifiManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.Settings
import android.text.SpannableString
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import android.text.style.RelativeSizeSpan
import android.text.style.StyleSpan
import android.text.InputType
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.animation.DecelerateInterpolator
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import kotlin.concurrent.thread

class SetupWizardActivity : Activity() {
    companion object {
        const val PREFS_NAME = "openstation_launcher_prefs"
        const val KEY_WIZARD_DISMISSED_VER = "wizard_dismissed_ver"
        const val CURRENT_WIZARD_VER = 3
        const val EXTRA_MANUAL = "manual"
        const val EXTRA_POST_OTA_VER = "post_ota_version"
        private const val TOTAL_STEPS = 7
        private const val OPENAI_MODE_HINT =
            "Для Realtime нужен ключ OpenAI. Подписка ChatGPT оплачивается отдельно."
        private const val OPENAI_KEY_HINT =
            "Проверьте доступ к OpenAI Realtime. Удобнее всего вставить ключ через панель на телефоне."
        private const val OPENAI_KEY_PLACEHOLDER = "sk-proj-..."
        private const val PROVIDER_PATCH_GRACE_MS = 4000L
        private const val TZ_PATCH_GRACE_MS = 18_000L

        private data class TimezonePreset(
            val id: String,
            val shortLabel: String,
            val fullLabel: String,
        )

        private val TIMEZONE_PRESETS =
            listOf(
                TimezonePreset("", "Авто (по IP)", "Автоматически по IP-адресу"),
                TimezonePreset("Europe/Kaliningrad", "Калининград (+2)", "UTC+2 · Калининград"),
                TimezonePreset("Europe/Moscow", "Москва (+3)", "UTC+3 · Москва, Санкт-Петербург"),
                TimezonePreset("Europe/Minsk", "Минск (+3)", "UTC+3 · Минск"),
                TimezonePreset("Europe/Samara", "Самара (+4)", "UTC+4 · Самара, Ижевск"),
                TimezonePreset("Asia/Yekaterinburg", "Екатеринбург (+5)", "UTC+5 · Екатеринбург, Уфа, Челябинск"),
                TimezonePreset("Etc/GMT-5", "Казахстан (+5)", "UTC+5 · Казахстан (Астана, Алматы)"),
                TimezonePreset("Asia/Tashkent", "Ташкент (+5)", "UTC+5 · Ташкент"),
                TimezonePreset("Asia/Omsk", "Омск (+6)", "UTC+6 · Омск"),
                TimezonePreset("Asia/Bishkek", "Бишкек (+6)", "UTC+6 · Бишкек"),
                TimezonePreset("Asia/Novosibirsk", "Новосибирск (+7)", "UTC+7 · Новосибирск, Томск"),
                TimezonePreset("Asia/Krasnoyarsk", "Красноярск (+7)", "UTC+7 · Красноярск, Кемерово"),
                TimezonePreset("Asia/Irkutsk", "Иркутск (+8)", "UTC+8 · Иркутск, Улан-Удэ"),
                TimezonePreset("Asia/Yakutsk", "Якутск (+9)", "UTC+9 · Якутск, Чита"),
                TimezonePreset("Asia/Vladivostok", "Владивосток (+10)", "UTC+10 · Владивосток, Хабаровск"),
                TimezonePreset("Asia/Magadan", "Магадан (+11)", "UTC+11 · Магадан, Южно-Сахалинск"),
                TimezonePreset("Asia/Kamchatka", "Камчатка (+12)", "UTC+12 · Петропавловск-Камчатский"),
                TimezonePreset("Asia/Baku", "Баку (+4)", "UTC+4 · Баку"),
                TimezonePreset("Asia/Tbilisi", "Тбилиси (+4)", "UTC+4 · Тбилиси"),
                TimezonePreset("Asia/Yerevan", "Ереван (+4)", "UTC+4 · Ереван"),
                TimezonePreset("Europe/Kiev", "Киев (+2/+3)", "UTC+2/+3 · Киев"),
                TimezonePreset("Europe/Berlin", "Берлин (+1/+2)", "UTC+1/+2 · Берлин, Центральная Европа"),
                TimezonePreset("Europe/London", "Лондон (+0/+1)", "UTC+0/+1 · Лондон"),
                TimezonePreset("UTC", "UTC+0", "UTC+0 · Всемирное время (UTC)"),
            )

        private fun normalizeTimezoneId(raw: String): String =
            when (raw.trim()) {
                "Asia/Almaty", "Asia/Qostanay" -> "Etc/GMT-5"
                "Europe/Kyiv" -> "Europe/Kiev"
                else -> raw.trim()
            }
    }

    private val handler = Handler(Looper.getMainLooper())
    private var currentStep = 1
    private var prevStep = 1
    private var manualLaunch = false
    private var postOtaVersion = ""
    private var initialSetupCompleted: Boolean? = null
    private var lastQrUrl: String? = null
    private var hasQrState = false
    private var lastKwsDetections = -1
    private var progressAnim: ValueAnimator? = null

    // Stage chrome & navigation
    private lateinit var rootFrame: FrameLayout
    private lateinit var shellContainer: LinearLayout
    private lateinit var headerOtaBadge: TextView
    private lateinit var stepRail: WizardStepRailView
    private lateinit var stepStage: FrameLayout
    private lateinit var screenViews: Array<LinearLayout>
    private lateinit var btnPrev: TextView
    private lateinit var btnNext: TextView
    private lateinit var btnFinish: LinearLayout
    private lateinit var tvStepCounter: TextView
    private lateinit var footerProgressFill: View

    // Screen 1: Remote control
    private lateinit var remoteHeroView: WizardHeroGlyphView
    private lateinit var tvRemoteStatus: TextView
    private lateinit var tvRemoteConnection: TextView
    private lateinit var tvRemoteHelp: TextView
    private lateinit var btnBuzz: TextView
    private lateinit var btnPair: TextView
    private lateinit var ivQrScreen1: ImageView
    private lateinit var tvQrUrlScreen1: TextView

    // Screen 2: Wi-Fi & Phone Link
    private lateinit var wifiHeroView: WizardHeroGlyphView
    private lateinit var tvWifiStatus: TextView
    private lateinit var btnWifiOpenSettings: TextView
    private lateinit var btnWifiDnsToggle: TextView
    private lateinit var btnWifiTimezone: TextView
    private lateinit var tvWifiTimeNow: TextView
    private lateinit var ivQrScreen2: ImageView
    private lateinit var tvQrUrlScreen2: TextView

    // Screen 3: OTA Update
    private lateinit var otaHeroView: WizardHeroGlyphView
    private lateinit var tvOtaTitle: TextView
    private lateinit var tvOtaVersion: TextView
    private lateinit var tvOtaStatus: TextView
    private lateinit var btnOtaCheck: TextView
    private lateinit var btnOtaInstall: TextView

    // Screen 4: Assistant & ADB Agent
    private lateinit var wizardOrbScreen4: AliceOrbView
    private lateinit var waveView: WizardWaveformView
    private lateinit var tvAliceStatus: TextView
    private lateinit var tvAliceHeading: TextView
    private lateinit var tvStep4WakePhraseLabel: TextView
    private lateinit var llStep4WakePhraseRow: LinearLayout
    private lateinit var tvPersonalityLabel: TextView
    private lateinit var btnStep4WakeToggle: TextView
    private lateinit var btnStep4AgentToggle: TextView
    private lateinit var btnVoice: TextView
    private lateinit var llStep4ProviderRow: LinearLayout
    private lateinit var tvStep4ProviderLabel: TextView
    private lateinit var tvStep4ProviderHint: TextView
    private val namePills = LinkedHashMap<String, TextView>()
    private val wakePills = LinkedHashMap<String, TextView>()
    private val providerPills = LinkedHashMap<String, TextView>()
    private val promptPills = LinkedHashMap<String, TextView>()

    // Screen 5: Yandex Music & Audio
    private lateinit var musicHeroView: WizardHeroGlyphView
    private lateinit var tvMusicHint: TextView
    private lateinit var tvMusicStatus: TextView
    private lateinit var btnMusicLogin: TextView
    private lateinit var btnMyWave: TextView
    private val routePills = LinkedHashMap<String, TextView>()
    private val eqPills = LinkedHashMap<String, TextView>()

    // Screen 6: 24-LED Halo & TV
    private lateinit var ledRingPreview: WizardLedRingPreviewView
    private lateinit var tvLedCaption: TextView
    private val ringPills = LinkedHashMap<String, TextView>()
    private val colorSwatches = LinkedHashMap<String, View>()
    private val actionPills = LinkedHashMap<String, TextView>()
    private lateinit var btnAutoBri: TextView

    // Screen 7: Finish & Summary
    private val summaryTiles = ArrayList<TextView>(TOTAL_STEPS - 1)

    // Cached state from daemon
    private var curIp = ""
    private var curWifiSsid = ""
    private var curEthernetActive = false
    private var curWifiEnabled = false
    private var curFwVersion = BuildConfig.VERSION_NAME
    private var curAgentMode = true
    private var dnsCatalogLoaded = false
    private var dnsState: WizardDns? = null
    private var curTimezone = ""
    private var curAutoTimezone = true
    private var curLocalHHMM = ""
    private var tzPatchSeq = 0
    private var tzPatchPendingUntilMs = 0L
    private var activeDialog: Dialog? = null
    private val pollInFlight = java.util.concurrent.atomic.AtomicBoolean(false)
    private var curOtaState = "idle"
    private var curOtaBusy = false
    private var curOtaSelection = OtaSelection.from(null)
    private val curOtaLatest get() = curOtaSelection.version
    private var curOtaUpdateAvailable = false
    private var otaInstallRequested = false
    private var awaitingOtaBoot = false
    private var curOtaPct = 0
    private var curOtaProgressText = ""
    private var curOtaChangelog = ""
    private var curOtaError = ""
    private var curHasKey = false
    private var curAssistantName = "Алиса"
    private var curWakePhrase = "alisa"
    private var curWakeEngine = "kws"
    private var curAvailableWakePhrases: Set<String> = emptySet()
    private var curVoice = "Aoede"
    private var curProxyHost = "ai-pool.comss.one"
    private var curProvider = AssistantPersonalities.PROVIDER_GEMINI
    private var curProviders: List<ProviderOption> = emptyList()
    private var curVoiceOptions: List<VoiceOption> = emptyList()
    private var publishedVoices: List<VoiceOption> = emptyList()
    private var publishedVoiceProvider = ""
    private var curVoiceGender = ""
    private var curOpenAiProxyHost = ""
    private val curVoiceByProvider = HashMap<String, String>()
    private var providerPatchPendingUntilMs = 0L
    private var curWakeEn = true
    private var curKwsReady = false
    private var curKwsDetections = 0
    private var curVadSpeech = false
    private var curAudioRms = 0
    private var curAudioNoise = 0
    private var curMusicLoggedIn = false
    private var curMusicPlus = false
    private var curRoute = "speakers"
    private var curEq = "balanced"
    private var curRingMode = "music"
    private var curRingColorHex = "#00d4ff"
    private var curAutoBri = true
    private var curActShort = "assistant"
    private var activePromptPreset = ""
    private var wizardResumed = false
    private var savingSetup = false
    private val changes = WizardChanges()
    private val saveExecutor = java.util.concurrent.Executors.newSingleThreadExecutor { job ->
        Thread(job, "WizardSettings").apply { isDaemon = true }
    }
    private var remoteAutoSearching = false
    private var cancelRemoteSearch: (() -> Unit)? = null
    private var searchRevision = 0

    private fun stopRemoteSearch() {
        searchRevision++
        handler.removeCallbacks(remoteRetryRunnable)
        remoteAutoSearching = false
        cancelRemoteSearch?.invoke()
        cancelRemoteSearch = null
    }
    private var initialWindowFocusHandled = false
    private var remoteSearchDetail = "Ищем пульт по Bluetooth…"
    private val remoteRetryRunnable =
        Runnable {
            if (wizardResumed && !isFinishing && !isDestroyed && currentStep == 1 && !remoteAutoSearching) {
                startRemoteAutoPair()
            }
        }

    private val pollRunnable =
        object : Runnable {
            override fun run() {
                pollDaemonStatus()
                handler.postDelayed(this, 1000L)
            }
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setBackgroundDrawable(null)
        manualLaunch = intent?.getBooleanExtra(EXTRA_MANUAL, false) ?: false
        postOtaVersion = intent?.getStringExtra(EXTRA_POST_OTA_VER)?.trim().orEmpty()
        StationAudioService.ensureStarted(this)
        currentStep = savedInstanceState?.getInt("step", 1)?.coerceIn(1, TOTAL_STEPS) ?: 1
        prevStep = currentStep
        buildUi()
        runEntranceAnimation()
        updateStepUi(focusContent = true, animateTransition = false)
        updateQrCodes(detectLocalIp())
        btnNext.post {
            if (!isFinishing && !isDestroyed && currentStep < TOTAL_STEPS) {
                btnNext.requestFocus()
            }
        }
    }

    override fun onSaveInstanceState(outState: Bundle) {
        outState.putInt("step", currentStep)
        super.onSaveInstanceState(outState)
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        if (intent == null) return
        setIntent(intent)
        // A hardware hold can bring the singleTask wizard back while another screen is on top.
        // Preserve the step, but use the new launch mode for automatic dismissal.
        manualLaunch = intent.getBooleanExtra(EXTRA_MANUAL, manualLaunch)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus && !initialWindowFocusHandled) {
            initialWindowFocusHandled = true
            if (currentStep == TOTAL_STEPS) btnFinish.requestFocus() else btnNext.requestFocus()
        }
    }

    override fun onStart() {
        super.onStart()
        StationAudioService.setWizardVisible(true)
    }

    override fun onStop() {
        // A system pairing dialog can pause the wizard without hiding it.
        stopRemoteSearch()
        StationAudioService.setWizardVisible(false)
        super.onStop()
    }

    override fun onResume() {
        super.onResume()
        wizardResumed = true
        StationAudioService.ensureStarted(this)
        ledRingPreview.setPreviewActive(currentStep == 6)
        handler.removeCallbacks(pollRunnable)
        if (!savingSetup) handler.post(pollRunnable)
        scheduleRemoteScan()
    }

    override fun onPause() {
        wizardResumed = false
        handler.removeCallbacks(pollRunnable)
        handler.removeCallbacks(remoteRetryRunnable)
        ledRingPreview.setPreviewActive(false)
        dismissActiveDialog()
        super.onPause()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (savingSetup) return true
        return super.dispatchKeyEvent(event)
    }

    override fun onKeyDown(
        keyCode: Int,
        event: KeyEvent?,
    ): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            if ((event?.repeatCount ?: 0) > 0) return true
            if (currentStep > 1) {
                goToStep(currentStep - 1)
                return true
            }
            dismissWizardAndFinish(markSkipped = true)
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    private fun dismissActiveDialog() {
        try {
            activeDialog?.dismiss()
        } catch (_: Throwable) {
        }
        activeDialog = null
    }

    private fun showTrackedDialog(dlg: Dialog, onDismissExtra: (() -> Unit)? = null) {
        if (isFinishing || isDestroyed) return
        dismissActiveDialog()
        activeDialog = dlg
        dlg.setOnDismissListener {
            if (activeDialog === dlg) activeDialog = null
            onDismissExtra?.invoke()
        }
        try {
            dlg.show()
        } catch (_: Throwable) {
            if (activeDialog === dlg) activeDialog = null
        }
    }

    private fun dp(v: Int): Int = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), resources.displayMetrics).toInt()

    private fun dismissWizardAndFinish(markSkipped: Boolean) {
        if (markSkipped && !manualLaunch) {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putInt(KEY_WIZARD_DISMISSED_VER, CURRENT_WIZARD_VER)
                .apply()
            postAsync("http://127.0.0.1:8080/api/setup/dismiss_ota_wizard", "{}")
        }
        finishWithFade()
    }

    private fun finishWithFade() {
        shellContainer
            .animate()
            .alpha(0f)
            .setDuration(150L)
            .withEndAction { finish() }
            .start()
    }

    private fun runEntranceAnimation() {
        stepStage.alpha = 0f
        stepStage.animate().alpha(1f).setDuration(160L).start()
    }

    private fun buildUi() {
        rootFrame = FrameLayout(this).apply {
            setBackgroundColor(WizardColors.canvas)
        }

        shellContainer =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                clipChildren = false
                clipToPadding = false
                setPadding(dp(28), dp(14), dp(28), dp(14))
                layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            }
        rootFrame.addView(shellContainer)

        val header =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                setPadding(0, 0, 0, dp(10))
            }

        val brandRow =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            }
        brandRow.addView(OpenStationMark(this), LinearLayout.LayoutParams(dp(30), dp(30)).apply {
            marginEnd = dp(7)
        })
        brandRow.addView(
            TextView(this).apply {
                text = if (StationCapabilities.isBeta) "${StationCapabilities.editionName} (Beta)" else StationCapabilities.editionName
                setTextColor(WizardColors.text)
                textSize = 15.5f
                typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            },
        )
        headerOtaBadge =
            TextView(this).apply {
                text = postOtaVersion.ifEmpty { curFwVersion }
                setTextColor(WizardColors.muted)
                textSize = 11.5f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        marginStart = dp(8)
                    }
            }
        brandRow.addView(headerOtaBadge)

        val railWrap =
            HorizontalScrollView(this).apply {
                isFocusable = false
                isHorizontalScrollBarEnabled = false
                isFillViewport = false
                clipChildren = false
                layoutParams =
                    LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                        marginStart = dp(10)
                        marginEnd = dp(10)
                    }
            }
        stepRail =
            WizardStepRailView(
                this,
                arrayOf("Пульт", "Сеть", "Обновления", "Помощник", "Музыка", "Свет", "Итоги"),
            ) { targetStep ->
                goToStep(targetStep)
            }
        railWrap.addView(
            stepRail,
            FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER),
        )

        val btnSkip =
            makeActionButton(if (manualLaunch) "Закрыть" else "Позже") {
                dismissWizardAndFinish(markSkipped = true)
            }
        header.addView(brandRow)
        header.addView(railWrap)
        header.addView(btnSkip)
        shellContainer.addView(header)

        stepStage =
            FrameLayout(this).apply {
                clipChildren = false
                clipToPadding = false
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
            }

        screenViews =
            arrayOf(
                buildScreen1Remote(),
                buildScreen2Wifi(),
                buildScreen3Ota(),
                buildScreen4Alice(),
                buildScreen5Music(),
                buildScreen6Lights(),
                buildScreen7Finish(),
            )
        screenViews.forEachIndexed { idx, view ->
            view.visibility = if (idx == 0) View.VISIBLE else View.GONE
            stepStage.addView(view)
        }
        shellContainer.addView(stepStage)

        val footer =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                clipToPadding = false
                setPadding(0, dp(10), 0, 0)
            }

        btnPrev =
            makeActionButton("Назад") {
                goToStep(currentStep - 1)
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_sp_arrow_left, 14, 5, WizardColors.text)
            }

        val footerMidCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
        tvStepCounter =
            TextView(this).apply {
                text = "Шаг 1 из $TOTAL_STEPS"
                setTextColor(WizardColors.muted)
                textSize = 12f
                gravity = Gravity.CENTER
            }
        val track =
            FrameLayout(this).apply {
                setBackgroundColor(WizardColors.border)
                layoutParams =
                    LinearLayout.LayoutParams(dp(220), dp(3)).apply {
                        topMargin = dp(4)
                    }
            }
        footerProgressFill =
            View(this).apply {
                setBackgroundColor(WizardColors.signal)
                layoutParams = FrameLayout.LayoutParams(dp(220) / TOTAL_STEPS, ViewGroup.LayoutParams.MATCH_PARENT)
            }
        track.addView(footerProgressFill)
        footerMidCol.addView(tvStepCounter)
        footerMidCol.addView(track)

        btnNext =
            TextView(this).apply {
                text = "Далее"
                val dRight =
                    SpriteIcons.scaledDrawable(this@SetupWizardActivity, R.drawable.ic_sp_arrow_right, 14, WizardColors.canvas)
                setCompoundDrawablesRelative(null, null, dRight, null)
                compoundDrawablePadding = dp(5)
                setTextColor(WizardColors.canvas)
                textSize = 13.5f
                typeface = Typeface.DEFAULT_BOLD
                gravity = Gravity.CENTER
                setPadding(dp(26), dp(9), dp(26), dp(9))
                background = primaryBackground()
                isFocusable = true
                isClickable = true
                setOnClickListener { goToStep(currentStep + 1) }
            }

        btnFinish =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER
                setPadding(dp(28), dp(10), dp(28), dp(10))
                background = primaryBackground()
                visibility = View.GONE
                isFocusable = true
                isClickable = true
                setOnClickListener { completeSetupAndClose() }
                addView(
                    TextView(this@SetupWizardActivity).apply {
                        text = "На главный экран"
                        setTextColor(WizardColors.canvas)
                        textSize = 14f
                        typeface = Typeface.DEFAULT_BOLD
                    },
                )
            }

        footer.addView(btnPrev)
        footer.addView(footerMidCol)
        footer.addView(btnNext)
        footer.addView(btnFinish)
        shellContainer.addView(footer)

        setContentView(rootFrame)
    }

    private fun primaryBackground(): StateListDrawable {
        fun button(color: Int) = GradientDrawable().apply {
            setColor(color)
            cornerRadius = dp(6).toFloat()
        }
        return StateListDrawable().apply {
            addState(intArrayOf(-android.R.attr.state_enabled), button(WizardColors.muted))
            addState(intArrayOf(android.R.attr.state_pressed), button(WizardColors.accent))
            addState(intArrayOf(android.R.attr.state_focused), button(WizardColors.text))
            addState(intArrayOf(), button(WizardColors.signal))
        }
    }

    private fun makeScreenContainer(horizontal: Boolean = true): LinearLayout =
        LinearLayout(this).apply {
            orientation = if (horizontal) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
            gravity = Gravity.CENTER_VERTICAL
            clipChildren = false
            clipToPadding = false
            setPadding(dp(30), dp(18), dp(30), dp(18))
            background = GradientDrawable().apply {
                setColor(WizardColors.panel)
                cornerRadius = dp(10).toFloat()
            }
            layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        }

    private fun buildScreen1Remote(): LinearLayout {
        val root = makeScreenContainer(horizontal = true)

        val heroCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                layoutParams =
                    LinearLayout.LayoutParams(dp(320), ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        marginEnd = dp(28)
                    }
            }
        remoteHeroView =
            WizardHeroGlyphView(this, WizardHeroGlyphView.Mode.REMOTE).apply {
                layoutParams = LinearLayout.LayoutParams(dp(198), dp(198)).apply { bottomMargin = dp(10) }
            }
        tvRemoteStatus =
            makeStatusBadge("Проверяем пульт…").apply {
                maxLines = 3
                SpriteIcons.setStart(this, R.drawable.ic_sp_antenna, 15, 6, WizardColors.accent)
            }
        heroCol.addView(remoteHeroView)
        heroCol.addView(tvRemoteStatus)

        val rightCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
        rightCol.addView(makeScreenTitle("Пульт станции"))
        tvRemoteHelp = makeScreenSub("Зажмите «Домой» и «Громкость −» на 5 секунд, пока не замигает индикатор. Если пульта нет, переходите дальше.")
        rightCol.addView(tvRemoteHelp)

        val btnRow =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        topMargin = dp(14)
                        bottomMargin = dp(16)
                    }
            }
        tvRemoteConnection =
            TextView(this).apply {
                SpriteIcons.setBadge(this, R.drawable.ic_sp_antenna, "Ищем пульт…", 15, 6, WizardColors.accent)
                setTextColor(WizardColors.accent)
                textSize = 12.5f
                typeface = Typeface.DEFAULT_BOLD
                setPadding(0, dp(9), 0, dp(9))
                layoutParams =
                    LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                        marginEnd = dp(10)
                    }
            }
        btnRow.addView(tvRemoteConnection)
        btnPair = makeActionButton("Искать пульт") {
                startRemoteAutoPair(forceScan = true)
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_refresh, 15, 6, WizardColors.text)
                (layoutParams as? LinearLayout.LayoutParams)?.marginEnd = dp(8)
            }
        btnRow.addView(btnPair)
        btnBuzz = makeActionButton("Найти по звуку") {
                triggerRemoteBuzz()
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_sp_bell, 15, 6, WizardColors.text)
                visibility = View.GONE
            }
        btnRow.addView(btnBuzz)
        rightCol.addView(btnRow)

        val qrTuple = makeCompactQrBox("Откройте настройки на телефоне в той же сети")
        ivQrScreen1 = qrTuple.first
        tvQrUrlScreen1 = qrTuple.second
        rightCol.addView(qrTuple.third)

        root.addView(heroCol)
        root.addView(rightCol)
        return root
    }

    private fun buildScreen2Wifi(): LinearLayout {
        val root = makeScreenContainer(horizontal = true)

        val heroCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                layoutParams =
                    LinearLayout.LayoutParams(dp(320), ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        marginEnd = dp(28)
                    }
            }
        wifiHeroView =
            WizardHeroGlyphView(this, WizardHeroGlyphView.Mode.WIFI).apply {
                layoutParams = LinearLayout.LayoutParams(dp(168), dp(168)).apply { bottomMargin = dp(12) }
            }
        tvWifiStatus = makeStatusBadge("Проверяем сеть…").apply { maxLines = 2 }
        heroCol.addView(wifiHeroView)
        heroCol.addView(tvWifiStatus)

        val rightCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
        rightCol.addView(makeScreenTitle("Сеть и время"))
        rightCol.addView(makeScreenSub("Проверьте подключение и местное время. От часового пояса зависит, когда сработает будильник."))

        val btnRow =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                clipChildren = false
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        topMargin = dp(12)
                        bottomMargin = dp(8)
                    }
            }
        btnWifiOpenSettings =
            makeActionButton("Выбрать сеть Wi-Fi") {
                try {
                    val intentAction = if (curEthernetActive) Settings.ACTION_WIRELESS_SETTINGS else Settings.ACTION_WIFI_SETTINGS
                    startActivity(Intent(intentAction).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
                } catch (t: Throwable) {
                    Toast.makeText(this, "Откройте настройки сети вручную", Toast.LENGTH_SHORT).show()
                }
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_hw_wifi, 15, 6, WizardColors.text)
                (layoutParams as LinearLayout.LayoutParams).marginEnd = dp(10)
            }
        btnRow.addView(btnWifiOpenSettings)

        btnWifiDnsToggle =
            makeActionButton("DNS") {
                val dns = dnsState
                if (dns == null || changes.saving) {
                    Toast.makeText(this, if (dns == null) "Ждём ответ станции…" else "Сохраняем изменения…", Toast.LENGTH_SHORT).show()
                    pollDaemonStatus()
                    return@makeActionButton
                }
                showOptionPicker(
                    title = if (dns.routeOnly) "Подключение к Gemini" else "Настройка DNS",
                    subtitle = dns.subtitle,
                    labels = dns.choices.map { it.label },
                    selected = dns.selected,
                    anchor = btnWifiDnsToggle,
                ) { index ->
                    if (index != dns.selected) applyPrivateDns(dns.choices[index])
                }
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_sp_shield, 15, 6, WizardColors.text)
            }
        btnRow.addView(btnWifiDnsToggle)
        rightCol.addView(btnRow)

        val tzRow =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        bottomMargin = dp(12)
                    }
            }
        btnWifiTimezone =
            makeActionButton("Часовой пояс: Авто") {
                openTimezonePickerDialog()
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_sp_timer, 15, 6, WizardColors.text)
                (layoutParams as LinearLayout.LayoutParams).marginEnd = dp(10)
            }
        tvWifiTimeNow =
            TextView(this).apply {
                text = ""
                setTextColor(WizardColors.muted)
                textSize = 11.5f
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
            }
        tzRow.addView(btnWifiTimezone)
        tzRow.addView(tvWifiTimeNow)
        rightCol.addView(tzRow)

        val qrTuple = makeCompactQrBox("Настроить сеть и время с телефона")
        ivQrScreen2 = qrTuple.first
        tvQrUrlScreen2 = qrTuple.second
        rightCol.addView(qrTuple.third)

        root.addView(heroCol)
        root.addView(rightCol)
        return root
    }

    private fun buildScreen3Ota(): LinearLayout {
        val root = makeScreenContainer(horizontal = true)

        val heroCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                layoutParams =
                    LinearLayout.LayoutParams(dp(320), ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        marginEnd = dp(28)
                    }
            }
        otaHeroView =
            WizardHeroGlyphView(this, WizardHeroGlyphView.Mode.OTA).apply {
                layoutParams = LinearLayout.LayoutParams(dp(168), dp(168)).apply { bottomMargin = dp(12) }
            }
        tvOtaVersion = makeStatusBadge("${StationCapabilities.editionName} v$curFwVersion")
        heroCol.addView(otaHeroView)
        heroCol.addView(tvOtaVersion)

        val rightCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
        tvOtaTitle = makeScreenTitle("Обновления")
        rightCol.addView(tvOtaTitle)
        rightCol.addView(makeScreenSub("Во время установки станция перезагрузится. Оставьте её подключённой к питанию."))

        tvOtaStatus =
            TextView(this).apply {
                text = "Текущая версия: v$curFwVersion"
                setTextColor(WizardColors.text)
                textSize = 12.5f
                maxLines = 4
                ellipsize = TextUtils.TruncateAt.END
                setPadding(dp(14), dp(11), dp(14), dp(11))
                background = GradientDrawable().apply {
                    setColor(WizardColors.canvas)
                    cornerRadius = dp(6).toFloat()
                }
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        topMargin = dp(12)
                        bottomMargin = dp(14)
                    }
            }
        rightCol.addView(tvOtaStatus)

        val btnRow =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                clipChildren = false
            }
        btnOtaCheck =
            makeActionButton("Проверить обновления") {
                postAsync("http://127.0.0.1:8080/api/ota/check", "{}")
                Toast.makeText(this, "Проверяем обновления…", Toast.LENGTH_SHORT).show()
                handler.postDelayed({ pollDaemonStatus() }, 450L)
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_refresh, 15, 6, WizardColors.text)
                (layoutParams as LinearLayout.LayoutParams).marginEnd = dp(10)
            }

        btnOtaInstall =
            makeActionButton("Установить обновление") {
                val selection = curOtaSelection
                val target = selection.version
                val prompt = otaInstallPrompt(this, curFwVersion, target, false, selection.beta) {
                    if (selection != curOtaSelection || !curOtaUpdateAvailable || curOtaBusy ||
                        awaitingOtaBoot || otaInstallRequested || changes.saving
                    ) {
                        Toast.makeText(this, "Проверьте статус обновления ещё раз.", Toast.LENGTH_SHORT).show()
                        return@otaInstallPrompt
                    }
                    otaInstallRequested = true
                    btnOtaInstall.isEnabled = false
                    thread(isDaemon = true) {
                        val ok = httpPostJson("http://127.0.0.1:8080/api/ota/install", selection.request(false).toString()) {
                            it.optBoolean("ok")
                        }
                        handler.post {
                            otaInstallRequested = false
                            if (isFinishing || isDestroyed || !wizardResumed) return@post
                            if (ok) {
                                startActivity(Intent(this, OtaProgressActivity::class.java).putExtra("targetVersion", target))
                            } else {
                                Toast.makeText(this, "Не удалось запустить установку.", Toast.LENGTH_LONG).show()
                                pollDaemonStatus()
                            }
                        }
                    }
                }.create()
                showTrackedDialog(prompt)
                if (prompt.isShowing) focusOtaCancel(prompt)
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_sp_download, 15, 6, WizardColors.text)
                visibility = View.GONE
            }

        btnRow.addView(btnOtaCheck)
        btnRow.addView(btnOtaInstall)
        rightCol.addView(btnRow)

        root.addView(heroCol)
        root.addView(rightCol)
        return root
    }

    private fun buildScreen4Alice(): LinearLayout {
        val root = makeScreenContainer(horizontal = true)

        val heroCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                layoutParams =
                    LinearLayout.LayoutParams(dp(290), ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        marginEnd = dp(24)
                    }
            }
        val orbWrap =
            FrameLayout(this).apply {
                layoutParams = LinearLayout.LayoutParams(dp(124), dp(124)).apply { bottomMargin = dp(10) }
            }
        wizardOrbScreen4 =
            AliceOrbView(this).apply {
                layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            }
        orbWrap.addView(wizardOrbScreen4)
        val waveBox =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_HORIZONTAL
                setPadding(dp(12), dp(4), dp(12), dp(4))
                layoutParams =
                    LinearLayout.LayoutParams(dp(265), ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        bottomMargin = dp(10)
                    }
            }
        waveView =
            WizardWaveformView(this).apply {
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(24))
            }
        waveBox.addView(waveView)

        tvAliceStatus = makeStatusBadge("Проверяем помощника…")
        heroCol.addView(orbWrap)
        heroCol.addView(waveBox)
        heroCol.addView(tvAliceStatus)

        val rightCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
        tvAliceHeading = makeScreenTitle("Голосовой помощник")
        rightCol.addView(tvAliceHeading)

        tvStep4ProviderLabel = makeSubLabel("Сервис")
        llStep4ProviderRow = makeChoiceRow()
        tvStep4ProviderHint = TextView(this).apply {
            text = OPENAI_MODE_HINT
            setTextColor(WizardColors.muted)
            textSize = 11.5f
            setPadding(0, dp(2), 0, dp(4))
            visibility = View.GONE
        }
        rightCol.addView(tvStep4ProviderLabel)
        rightCol.addView(llStep4ProviderRow)
        rightCol.addView(tvStep4ProviderHint)
        tvStep4ProviderLabel.visibility = View.GONE
        llStep4ProviderRow.visibility = View.GONE

        rightCol.addView(makeSubLabel("Имя помощника"))
        val nameRow = makeChoiceRow()
        listOf("Алиса", "Джарвис", "Пятница", "Макс").forEach { n ->
            val p = makeChoiceButton(n) { applyAssistantNameChoice(n) }
            namePills[n] = p
            nameRow.addView(p)
        }
        val customNamePill =
            makeChoiceButton("Своё") { openAssistantNameDialog() }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_sp_edit, 13, 5, WizardColors.text)
            }
        namePills["custom"] = customNamePill
        nameRow.addView(customNamePill)
        rightCol.addView(scrollableRow(nameRow))

        tvStep4WakePhraseLabel = makeSubLabel("На какое слово откликаться")
        rightCol.addView(tvStep4WakePhraseLabel)
        llStep4WakePhraseRow = makeChoiceRow()
        listOf("alisa" to "Алиса", "yandex" to "Яндекс").forEach { (id, lbl) ->
            val p =
                makeChoiceButton(lbl) {
                    val phraseRu = if (id == "yandex") "яндекс" else "алиса"
                    if (!curAvailableWakePhrases.contains(phraseRu)) return@makeChoiceButton
                    curWakePhrase = id
                    pushConfigPatch(JSONObject().put("assistant", JSONObject().put("wakePhrase", id)), "Слово активации: $lbl")
                    syncChoicesHighlight()
                }
            wakePills[id] = p
            llStep4WakePhraseRow.addView(p)
        }
        rightCol.addView(llStep4WakePhraseRow)

        curVoiceOptions = AssistantPersonalities.geminiWizardVoices
        btnVoice = makeActionButton("Выбрать голос") { openVoicePickerDialog() }.apply {
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            (layoutParams as LinearLayout.LayoutParams).topMargin = dp(6)
        }
        rightCol.addView(btnVoice)

        tvPersonalityLabel = makeSubLabel("Характер общения")
        rightCol.addView(tvPersonalityLabel)
        val promptRow = makeChoiceRow()
        AssistantPersonalities.presets.forEach { (key, label, fullPrompt) ->
            val p =
                makeChoiceButton(label) {
                    activePromptPreset = key
                    pushConfigPatch(JSONObject().put("assistant", JSONObject().put("systemPrompt", fullPrompt)), "Характер: $label")
                    syncChoicesHighlight()
                }
            promptPills[key] = p
            promptRow.addView(p)
        }
        rightCol.addView(scrollableRow(promptRow))

        val actRow =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                clipChildren = false
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        topMargin = dp(4)
                    }
            }
        actRow.addView(
            makeActionButton("Ключ API") {
                openApiKeyDialog()
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_key, 15, 6, WizardColors.text)
                (layoutParams as LinearLayout.LayoutParams).marginEnd = dp(8)
            },
        )
        actRow.addView(
            makeActionButton("Проверить связь") {
                testAssistantConnection()
            }.apply {
                (layoutParams as LinearLayout.LayoutParams).marginEnd = dp(8)
            },
        )

        btnStep4WakeToggle =
            makeActionButton("Отклик: вкл.") {
                curWakeEn = !curWakeEn
                pushConfigPatch(
                    JSONObject().put("assistant", JSONObject().put("wakeWordEnabled", curWakeEn)),
                    if (curWakeEn) "Отклик включён" else "Отклик выключен",
                )
                syncChoicesHighlight()
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_hw_mic_on, 15, 6, WizardColors.text)
                (layoutParams as LinearLayout.LayoutParams).marginEnd = dp(8)
            }

        btnStep4AgentToggle =
            makeActionButton("Агент ADB: вкл.") {
                toggleAgentMode()
            }

        rightCol.addView(scrollableRow(actRow))
        val accessRow = makeChoiceRow()
        accessRow.addView(btnStep4WakeToggle)
        accessRow.addView(btnStep4AgentToggle)
        rightCol.addView(scrollableRow(accessRow))

        root.addView(heroCol)
        val choices = ScrollView(this).apply {
            isFillViewport = true
            isVerticalScrollBarEnabled = true
            scrollBarStyle = View.SCROLLBARS_INSIDE_OVERLAY
            overScrollMode = View.OVER_SCROLL_NEVER
            isFocusable = false
            setPadding(0, 0, dp(4), 0)
            rightCol.setPadding(dp(6), dp(4), dp(8), dp(8))
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
            addView(rightCol, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        }
        root.addView(choices)
        return root
    }

    private fun buildScreen5Music(): LinearLayout {
        val root = makeScreenContainer(horizontal = true)

        val leftCard =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                layoutParams =
                    LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f).apply {
                        marginEnd = dp(24)
                    }
            }
        musicHeroView =
            WizardHeroGlyphView(this, WizardHeroGlyphView.Mode.MUSIC).apply {
                layoutParams =
                    LinearLayout.LayoutParams(dp(124), dp(124)).apply {
                        bottomMargin = dp(8)
                        gravity = Gravity.START
                    }
            }
        leftCard.addView(musicHeroView)
        leftCard.addView(makeScreenTitle("Яндекс Музыка"))
        tvMusicHint = makeScreenSub("Другие сервисы и радио доступны в разделе «Музыка».")
        leftCard.addView(tvMusicHint)

        tvMusicStatus =
            TextView(this).apply {
                text = "Проверяем аккаунт…"
                setTextColor(WizardColors.text)
                textSize = 12.5f
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        topMargin = dp(12)
                        bottomMargin = dp(14)
                    }
            }
        leftCard.addView(tvMusicStatus)

        val ymBtns =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                clipChildren = false
            }
        btnMusicLogin = makeActionButton("Войти по QR-коду") {
                try {
                    startActivity(Intent(this, YandexMusicActivity::class.java).putExtra("tab", "auth"))
                } catch (t: Throwable) {
                    Toast.makeText(this, "Ошибка запуска: ${t.message}", Toast.LENGTH_SHORT).show()
                }
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_hw_tv, 15, 6, WizardColors.text)
                (layoutParams as LinearLayout.LayoutParams).marginEnd = dp(8)
                visibility = View.GONE
            }
        ymBtns.addView(btnMusicLogin)
        btnMyWave = makeActionButton("Моя волна") {
                StationAudioService.instance?.musicPlayer?.playMyWave("any", "", openUiOnAuthNeeded = true)
                Toast.makeText(this, "Запускаем «Мою волну»…", Toast.LENGTH_SHORT).show()
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_wave, 15, 6, WizardColors.text)
                visibility = View.GONE
            }
        ymBtns.addView(btnMyWave)
        leftCard.addView(ymBtns)

        val rightCard =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.1f)
            }
        rightCard.addView(makeScreenTitle("Выход звука"))
        rightCard.addView(makeScreenSub(
            if (StationCapabilities.isStationOne) "В режиме «Авто» звук идёт на включённый ТВ или динамики станции."
            else "В режиме «Авто» станция выбирает наушники, включённый ТВ или свои динамики.",
        ))
        val rRow = makeChoiceRow()
        StationCapabilities.audioRoutes.forEach { id ->
            val lbl = StationCapabilities.routeLabel(id)
            val p =
                makeChoiceButton(lbl) {
                    curRoute = id
                    writeSetting("Выход звука · $lbl", {
                        httpPostJson("http://127.0.0.1:8080/api/audio/route", JSONObject().put("route", id).toString()) {
                            it.optBoolean("ok")
                        }
                    }, fields = setOf("audio.route"))
                    syncChoicesHighlight()
                }
            routePills[id] = p
            rRow.addView(p)
        }
        rightCard.addView(scrollableRow(rRow))

        rightCard.addView(makeSubLabel("Профиль эквалайзера"))
        val eqWrap = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            clipChildren = false
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        }
        StationCapabilities.eqPresets.chunked(4).forEach { chunk ->
            val eqRow = makeChoiceRow()
            chunk.forEach { id ->
                val lbl = StationCapabilities.eqLabel(id)
                val p =
                    makeChoiceButton(lbl) {
                        curEq = id
                        try {
                            startForegroundServiceCompat(
                                Intent(this, StationAudioService::class.java).apply {
                                    action = StationAudioService.ACTION_SET_EQ
                                    putExtra(StationAudioService.EXTRA_PRESET, id)
                                },
                            )
                        } catch (_: Throwable) {
                        }
                        pushConfigPatch(JSONObject().put("audio", JSONObject().put("eqPreset", id)), "Эквалайзер: $lbl")
                        syncChoicesHighlight()
                    }
                eqPills[id] = p
                eqRow.addView(p)
            }
            eqWrap.addView(eqRow)
        }
        rightCard.addView(eqWrap)

        root.addView(leftCard)
        root.addView(rightCard)
        return root
    }

    private fun buildScreen6Lights(): LinearLayout {
        val root = makeScreenContainer(horizontal = true)

        val heroCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                clipChildren = false
                layoutParams =
                    LinearLayout.LayoutParams(dp(310), ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        marginEnd = dp(24)
                    }
            }
        val ringWrap =
            FrameLayout(this).apply {
                layoutParams = LinearLayout.LayoutParams(dp(168), dp(168)).apply { bottomMargin = dp(8) }
            }
        ledRingPreview =
            WizardLedRingPreviewView(this).apply {
                layoutParams = FrameLayout.LayoutParams(dp(168), dp(168), Gravity.CENTER)
            }
        ringWrap.addView(ledRingPreview)

        val capRow =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        bottomMargin = dp(10)
                    }
            }
        tvLedCaption =
            TextView(this).apply {
                text = "Светомузыка"
                setTextColor(WizardColors.warning)
                textSize = 12f
                typeface = Typeface.DEFAULT_BOLD
                gravity = Gravity.CENTER
            }
        capRow.addView(tvLedCaption)
        val swatchRow =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER
                clipChildren = false
            }
        listOf(
            "#00d4ff" to "Голубой",
            "#e8c686" to "Золото",
            "#8b5cf6" to "Неон",
            "#10b981" to "Изумруд",
            "#ec4899" to "Розовый",
            "#ffffff" to "Белый",
        ).forEachIndexed { idx, (hex, title) ->
            val sw =
                WizardColorSwatch(this, Color.parseColor(hex)).apply {
                    val sz = dp(31)
                    layoutParams =
                        LinearLayout.LayoutParams(sz, sz).apply {
                            if (idx < 5) marginEnd = dp(8)
                        }
                    contentDescription = title
                    isFocusable = true
                    isClickable = true
                    setOnClickListener {
                        curRingColorHex = hex
                        pushConfigPatch(JSONObject().put("ledRing", JSONObject().put("color", hex)), "Цвет: $title")
                        syncChoicesHighlight()
                    }
                }
            colorSwatches[hex] = sw
            swatchRow.addView(sw)
        }
        heroCol.addView(ringWrap)
        heroCol.addView(capRow)
        heroCol.addView(swatchRow)

        val rightCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_VERTICAL
                clipChildren = false
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
        rightCol.addView(makeScreenTitle("Подсветка и кнопка"))

        rightCol.addView(makeSubLabel("Эффект подсветки"))
        val ringRow = makeChoiceRow()
        listOf(
            "music" to "Светомузыка",
            "rainbow" to "Радуга",
            "solid" to "Сплошной",
            "breathe" to "Дыхание",
            "spinner" to "Спиннер",
            "off" to "Выкл",
        ).forEach { (id, lbl) ->
            val p =
                makeChoiceButton(lbl) {
                    curRingMode = id
                    pushConfigPatch(JSONObject().put("ledRing", JSONObject().put("mode", id)), "Кольцо: $lbl")
                    syncChoicesHighlight()
                }
            if (resources.configuration.fontScale > 1f) p.setPadding(dp(6), dp(6), dp(6), dp(6))
            ringPills[id] = p
            ringRow.addView(p)
        }
        rightCol.addView(scrollableRow(ringRow))

        rightCol.addView(makeSubLabel("Короткое нажатие верхней кнопки"))
        val actRow = makeChoiceRow()
        listOf("assistant" to "Алиса", "wyoming" to "Home Assistant", "play_pause" to "Пауза", "led_cycle" to "Подсветка").forEach {
            (id, lbl) ->
            val p =
                makeChoiceButton(lbl) {
                    curActShort = id
                    pushConfigPatch(JSONObject().put("input", JSONObject().put("actionShort", id)), "Кнопка: $lbl")
                    syncChoicesHighlight()
                }
            actionPills[id] = p
            actRow.addView(p)
        }
        rightCol.addView(actRow)

        val extraRow =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                clipChildren = false
                layoutParams =
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        topMargin = dp(6)
                    }
            }
        btnAutoBri =
            makeActionButton("Автояркость: вкл.") {
                curAutoBri = !curAutoBri
                pushConfigPatch(JSONObject().put("ledRing", JSONObject().put("autoBrightness", curAutoBri)), "Автояркость обновлена")
                syncChoicesHighlight()
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_sp_weather_sun, 15, 6, WizardColors.text)
                (layoutParams as LinearLayout.LayoutParams).marginEnd = dp(8)
            }
        val btnCec =
            makeActionButton("Включить ТВ") {
                postAsync("http://127.0.0.1:8080/api/remote/cec", """{"cmd":"wakeup"}""")
                Toast.makeText(this, "Отправляем команду включения ТВ", Toast.LENGTH_SHORT).show()
            }.apply {
                SpriteIcons.setStart(this, R.drawable.ic_hw_tv, 15, 6, WizardColors.text)
                (layoutParams as LinearLayout.LayoutParams).marginEnd = dp(8)
            }
        val btnShow =
            makeActionButton("Показать эффект") {
                postAsync("http://127.0.0.1:8080/api/system/startup_show", """{"force":true}""")
            }
        if (resources.configuration.fontScale > 1f) {
            listOf(btnAutoBri, btnCec, btnShow).forEach { it.setPadding(dp(11), dp(8), dp(11), dp(8)) }
        }
        extraRow.addView(btnAutoBri)
        extraRow.addView(btnCec)
        extraRow.addView(btnShow)
        rightCol.addView(scrollableRow(extraRow))

        root.addView(heroCol)
        root.addView(rightCol)
        return root
    }

    private fun buildScreen7Finish(): LinearLayout {
        val root =
            makeScreenContainer(horizontal = false).apply {
                gravity = Gravity.CENTER
            }

        root.addView(makeScreenTitle("Проверьте настройки"))
        root.addView(makeScreenSub("Выберите раздел, если хотите что-то изменить.").apply {
            gravity = Gravity.START
            setPadding(0, dp(5), 0, dp(15))
        })
        val names = listOf("Пульт", "Сеть и время", "Обновления", "Помощник", "Музыка и звук", "Подсветка")
        for (start in names.indices step 3) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
                    .apply { bottomMargin = dp(10) }
            }
            for (index in start until start + 3) {
                val tile = makeSummaryTile().apply {
                    text = names[index] + "\nПроверяем…"
                    contentDescription = names[index]
                    setOnClickListener { goToStep(index + 1) }
                    layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f).apply {
                        if (index < start + 2) marginEnd = dp(10)
                    }
                }
                summaryTiles.add(tile)
                row.addView(tile)
            }
            root.addView(row)
        }

        return root
    }

    private fun goToStep(step: Int) {
        if (savingSetup || step !in 1..TOTAL_STEPS) return
        prevStep = currentStep
        currentStep = step
        updateStepUi(focusContent = true, animateTransition = prevStep != step)
    }

    private fun updateStepUi(
        focusContent: Boolean,
        animateTransition: Boolean = true,
    ) {
        ledRingPreview.setPreviewActive(wizardResumed && currentStep == 6)
        stepRail.setActiveStep(currentStep)

        updateStepCounter()
        btnNext.text = if (currentStep == TOTAL_STEPS - 1) "К итогам" else "Далее"
        btnPrev.visibility = if (currentStep > 1) View.VISIBLE else View.INVISIBLE
        btnNext.visibility = if (currentStep < TOTAL_STEPS) View.VISIBLE else View.GONE
        btnFinish.visibility = if (currentStep == TOTAL_STEPS) View.VISIBLE else View.GONE

        val targetWidth = (dp(220) * currentStep) / TOTAL_STEPS
        progressAnim?.cancel()
        val startW = footerProgressFill.layoutParams.width
        if (animateTransition && startW != targetWidth) {
            progressAnim =
                ValueAnimator.ofInt(startW, targetWidth).apply {
                    duration = 180L
                    interpolator = DecelerateInterpolator(2f)
                    addUpdateListener { va ->
                        footerProgressFill.layoutParams =
                            footerProgressFill.layoutParams.apply {
                                width = va.animatedValue as Int
                            }
                        footerProgressFill.requestLayout()
                    }
                    start()
                }
        } else {
            footerProgressFill.layoutParams = footerProgressFill.layoutParams.apply { width = targetWidth }
            footerProgressFill.requestLayout()
        }

        screenViews.forEachIndexed { index, view ->
            // The outgoing page must not receive the next D-pad or OK event.
            view.animate().cancel()
            val active = index + 1 == currentStep
            view.visibility = if (active) View.VISIBLE else View.GONE
            view.alpha = 1f
            if (active && animateTransition) {
                view.alpha = 0.62f
                view.animate().alpha(1f).setDuration(115L).start()
            }
        }

        syncChoicesHighlight()
        scheduleRemoteScan()
        if (focusContent) {
            val primary = if (currentStep == TOTAL_STEPS) btnFinish else btnNext
            if (!primary.requestFocus()) primary.post {
                if (primary.isShown && !isFinishing && !isDestroyed) primary.requestFocus()
            }
        }
    }

    private fun scheduleRemoteScan() {
        handler.removeCallbacks(remoteRetryRunnable)
        if (!wizardResumed) return
        if (currentStep == 1) {
            val st = StationAudioService.instance?.bleRemoteManager?.getRemoteStatus()
            if (st?.connected != true && !remoteAutoSearching) {
                handler.postDelayed(remoteRetryRunnable, 350L)
            }
        } else {
            stopRemoteSearch()
        }
    }

    private fun syncChoicesHighlight() {
        fun styleMap(
            map: Map<String, TextView>,
            selectedKey: String,
        ) {
            map.forEach { (k, tv) ->
                val sel = (k == selectedKey)
                tv.isSelected = sel
                tv.setTextColor(if (sel) WizardColors.accent else WizardColors.text)
            }
        }
        val presetName =
            listOf("Алиса", "Джарвис", "Пятница", "Макс")
                .firstOrNull { it.equals(curAssistantName, ignoreCase = true) }
        namePills["custom"]?.let {
            SpriteIcons.setBadge(it, R.drawable.ic_sp_edit, if (presetName == null) curAssistantName else "Своё", 13, 5, WizardColors.text)
        }
        styleMap(namePills, presetName ?: "custom")
        val isAlisa =
            curAssistantName.equals("Алиса", ignoreCase = true) ||
                curAssistantName.equals("Alisa", ignoreCase = true)
        val showWakeRow = isAlisa && curAvailableWakePhrases.isNotEmpty()
        tvStep4WakePhraseLabel.visibility = if (showWakeRow) View.VISIBLE else View.GONE
        llStep4WakePhraseRow.visibility = if (showWakeRow) View.VISIBLE else View.GONE
        wakePills.forEach { (k, tv) ->
            val phraseRu = if (k == "yandex") "яндекс" else "алиса"
            val available = curAvailableWakePhrases.contains(phraseRu)
            val sel = (k == curWakePhrase) && available
            tv.isEnabled = available
            tv.alpha = if (available) 1f else 0.45f
            tv.isSelected = sel
            tv.setTextColor(if (sel) WizardColors.accent else WizardColors.text)
        }
        val voiceLabel = curVoiceOptions.firstOrNull { it.id == curVoice }?.label
            ?.takeIf { it.isNotBlank() } ?: curVoice.ifBlank { "Выбрать" }
        btnVoice.text = "Голос · $voiceLabel  ›"
        btnVoice.isEnabled = curVoiceOptions.isNotEmpty()
        styleMap(providerPills, curProvider)
        tvStep4ProviderHint.visibility = if (
            AssistantPersonalities.isOpenAi(curProvider) && tvStep4ProviderLabel.visibility == View.VISIBLE
        ) View.VISIBLE else View.GONE
        styleMap(promptPills, activePromptPreset)
        styleMap(routePills, curRoute)
        styleMap(eqPills, curEq)
        styleMap(ringPills, curRingMode)
        styleMap(actionPills, curActShort)
        SpriteIcons.setBadge(btnAutoBri, R.drawable.ic_sp_weather_sun, if (curAutoBri) "Автояркость: вкл." else "Автояркость: выкл.", 15, 6, WizardColors.text)

        SpriteIcons
            .setBadge(
                btnStep4WakeToggle,
                if (curWakeEn) R.drawable.ic_hw_mic_on else R.drawable.ic_hw_mic_off,
                if (curWakeEn) "Отклик: вкл." else "Отклик: выкл.",
                15,
                6,
                if (curWakeEn) WizardColors.success else WizardColors.muted,
            )
        btnStep4WakeToggle.setTextColor(if (curWakeEn) WizardColors.success else WizardColors.muted)

        btnStep4AgentToggle.text = if (curAgentMode) "Агент ADB: вкл." else "Агент ADB: выкл."
        btnStep4AgentToggle.isSelected = curAgentMode
        btnStep4AgentToggle.setTextColor(if (curAgentMode) WizardColors.accent else WizardColors.muted)

        val parsedRingCol =
            try {
                Color.parseColor(curRingColorHex.ifBlank { "#00d4ff" })
            } catch (_: Throwable) {
                Color.parseColor("#00d4ff")
            }
        ledRingPreview.ringMode = curRingMode
        ledRingPreview.ringColor = parsedRingCol
        val ringTitleRu =
            when (curRingMode) {
                "music" -> "Светомузыка"
                "rainbow" -> "Радуга"
                "solid" -> "Сплошной цвет"
                "breathe" -> "Дыхание"
                "spinner" -> "Спиннер"
                "off" -> "Выкл"
                else -> curRingMode
            }
        val colorName = colorSwatches.entries.firstOrNull { it.key.equals(curRingColorHex, true) }?.value?.contentDescription
        tvLedCaption.text = when {
            curRingMode == "off" -> "Подсветка выключена"
            colorName != null && curRingMode in listOf("solid", "breathe", "spinner") -> "$ringTitleRu · $colorName"
            else -> ringTitleRu
        }

        colorSwatches.forEach { (hex, sw) ->
            sw.isSelected = hex.equals(curRingColorHex, ignoreCase = true)
        }
    }

    private fun toggleAgentMode() {
        val next = !curAgentMode
        curAgentMode = next
        syncChoicesHighlight()
        writeSetting(if (next) "Агент ADB включён" else "Агент ADB выключен", {
            httpPostJson("http://127.0.0.1:8080/api/assistant/agent_mode", JSONObject().put("enabled", next).toString()) {
                it.optBoolean("ok") && it.has("agentMode") && it.optBoolean("agentMode") == next
            }
        }, fields = setOf("assistant.agentMode"))
    }

    private fun applyAssistantNameChoice(newName: String) {
        val clean = newName.trim().ifEmpty { "Алиса" }
        curAssistantName = clean
        val patch = JSONObject().put("name", clean)
        val wantMale = AssistantPersonalities.isLikelyMaleName(clean)
        val curIsMale = AssistantPersonalities.isMaleVoice(curVoice, curProvider)
        if (wantMale != curIsMale) {
            curVoice = AssistantPersonalities.defaultVoiceForName(clean, curProvider)
            curVoiceGender = genderOfVoice(curVoice)
            curVoiceByProvider[curProvider] = curVoice
            patch.put(AssistantPersonalities.voiceKey(curProvider), curVoice)
        }
        LiveOrbState.updateAssistantPersona(curAssistantName, curVoice, curVoiceGender)
        pushConfigPatch(JSONObject().put("assistant", patch), "Имя: «$clean»")
        syncChoicesHighlight()
        renderDynamicAssistantTexts()
    }

    private fun genderOfVoice(voiceId: String): String =
        curVoiceOptions.firstOrNull { it.id == voiceId }?.gender.orEmpty()

    private fun openVoicePickerDialog() {
        val options = curVoiceOptions
        val provider = curProvider
        showOptionPicker(
            title = "Выберите голос",
            subtitle = "Сервис · ${AssistantPersonalities.providerLabel(provider)}",
            labels = options.map { it.label.ifBlank { it.id } },
            selected = options.indexOfFirst { it.id == curVoice },
            anchor = btnVoice,
        ) { index ->
            val opt = options[index]
            // A simultaneous change in the web panel may have switched the provider.
            if (provider != curProvider || curVoiceOptions.none { it.id == opt.id }) {
                Toast.makeText(this, "Список голосов изменился. Откройте его ещё раз.", Toast.LENGTH_SHORT).show()
                return@showOptionPicker
            }
            if (opt.id == curVoice) return@showOptionPicker
            curVoice = opt.id
            curVoiceGender = opt.gender
            curVoiceByProvider[provider] = opt.id
            LiveOrbState.updateAssistantPersona(curAssistantName, opt.id, opt.gender)
            pushConfigPatch(
                JSONObject().put("assistant", JSONObject().put(AssistantPersonalities.voiceKey(provider), opt.id)),
                "Голос: ${opt.id}",
            )
            syncChoicesHighlight()
        }
    }

    private fun renderProviderPills() {
        providerPills.clear()
        llStep4ProviderRow.removeAllViews()
        val show = curProviders.size > 1
        curProviders.forEach { prov ->
            val p = makeChoiceButton(prov.label.ifBlank { AssistantPersonalities.providerLabel(prov.id) }) {
                applyProviderChoice(prov.id)
            }
            providerPills[prov.id] = p
            llStep4ProviderRow.addView(p)
        }
        tvStep4ProviderLabel.visibility = if (show) View.VISIBLE else View.GONE
        llStep4ProviderRow.visibility = if (show) View.VISIBLE else View.GONE
    }

    private fun applyProviderChoice(providerId: String) {
        if (providerId == curProvider) return
        curProvider = providerId
        tvAliceStatus.tag = null
        providerPatchPendingUntilMs = SystemClock.uptimeMillis() + PROVIDER_PATCH_GRACE_MS
        applyVoiceCatalogue(providerId)
        val restored = curVoiceByProvider[providerId]?.trim().orEmpty()
        curVoice = if (restored.isNotEmpty() && curVoiceOptions.any { it.id == restored }) restored
        else AssistantPersonalities.defaultVoiceForName(curAssistantName, providerId)
        curVoiceGender = genderOfVoice(curVoice)
        curHasKey = curProviders.firstOrNull { it.id == providerId }?.keySet == true
        LiveOrbState.updateAssistantProvider(providerId)
        LiveOrbState.updateAssistantPersona(curAssistantName, curVoice, curVoiceGender)
        pushConfigPatch(
            JSONObject().put(
                "assistant",
                JSONObject().put("mode", providerId).put(AssistantPersonalities.voiceKey(providerId), curVoice)
            ),
            "Сервис: ${AssistantPersonalities.providerLabel(providerId)}"
        )
        syncChoicesHighlight()
        renderAliceStatus()
    }

    private fun applyVoiceCatalogue(provider: String) {
        val published = if (publishedVoiceProvider == provider) publishedVoices else emptyList()
        val opts = AssistantPersonalities.voicesFor(
            provider,
            published,
            curProviders,
            AssistantPersonalities.geminiWizardVoices
        )
        if (opts == curVoiceOptions) return
        curVoiceOptions = opts
    }

    private fun openAssistantNameDialog() {
        if (isFinishing || isDestroyed) return
        val et =
            EditText(this).apply {
                hint = "Например: Алиса, Джарвис, Ника..."
                setText(curAssistantName)
                setSingleLine(true)
            }
        val dlg =
            AlertDialog
                .Builder(this)
                .setTitle("Своё имя ассистента")
                .setMessage("Ассистент и офлайн-активация перестроятся автоматически.")
                .setView(et)
                .setPositiveButton("Сохранить") { _, _ ->
                    val v =
                        et.text
                            ?.toString()
                            ?.trim()
                            .orEmpty()
                    if (v.isNotEmpty()) applyAssistantNameChoice(v)
                }.setNegativeButton("Отмена", null)
                .create()
        showTrackedDialog(dlg)
    }

    private fun renderDynamicAssistantTexts() {
        tvAliceHeading.text = "Помощник «$curAssistantName»"
    }

    private fun renderAliceStatus() {
        if (tvAliceStatus.tag == "testing" || tvAliceStatus.tag == "test_err") return
        tvAliceStatus.maxLines = 2
        val activeWakeLabel = if (
            (curAssistantName.equals("Алиса", true) || curAssistantName.equals("Alisa", true)) &&
            curWakeEngine == "stock" &&
            curWakePhrase == "yandex"
        ) "Яндекс" else curAssistantName
        val providerLabel = curProviders.firstOrNull { it.id == curProvider }?.label?.ifBlank { null }
            ?: AssistantPersonalities.providerLabel(curProvider)
        when {
            !curHasKey -> SpriteIcons.setBadge(tvAliceStatus, R.drawable.ic_sp_dot_idle, "Нужен ключ $providerLabel", 10, 6, WizardColors.warning)
            !curWakeEn -> SpriteIcons.setBadge(tvAliceStatus, R.drawable.ic_hw_mic_off, "Отклик на голос выключен", 14, 6, WizardColors.text)
            curKwsReady -> SpriteIcons.setBadge(tvAliceStatus, R.drawable.ic_sp_check, "Скажите «$activeWakeLabel»", 14, 6, WizardColors.success)
            else -> SpriteIcons.setBadge(tvAliceStatus, R.drawable.ic_sp_check, "Ключ сохранён", 14, 6, WizardColors.success)
        }
        tvAliceStatus.setTextColor(if (curHasKey) WizardColors.success else WizardColors.warning)
    }

    private fun openApiKeyDialog() {
        if (isFinishing || isDestroyed) return
        val provider = curProvider
        val isOpenAi = AssistantPersonalities.isOpenAi(provider)
        val info = curProviders.firstOrNull { it.id == provider }
        val et =
            EditText(this).apply {
                hint = if (isOpenAi) (info?.keyPlaceholder?.ifBlank { OPENAI_KEY_PLACEHOLDER } ?: OPENAI_KEY_PLACEHOLDER)
                else "Вставьте ключ Gemini API (AIza... или AQ...)"
                inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
                setSingleLine(true)
            }
        val title = if (isOpenAi) "Ключ OpenAI API" else "Ключ Google Gemini Live API"
        val message = if (isOpenAi) (info?.warning?.ifBlank { OPENAI_KEY_HINT } ?: OPENAI_KEY_HINT)
        else "Ключ можно вставить с телефона. Откройте QR-код на шаге «Сеть»."
        val dlg =
            AlertDialog
                .Builder(this)
                .setTitle(title)
                .setMessage(message)
                .setView(et)
                .setPositiveButton("Сохранить и проверить") { _, _ ->
                    val k = et.text?.toString()?.trim() ?: ""
                    if (k.isNotEmpty()) {
                        pushConfigPatch(
                            JSONObject().put(
                                "assistant",
                                JSONObject().put("enabled", true).put("mode", provider)
                                    .put(AssistantPersonalities.apiKeyField(provider), k),
                            ),
                            "Ключ сохранён",
                        ) {
                            if (curProvider == provider && wizardResumed && !savingSetup) {
                                curHasKey = true
                                tvAliceStatus.tag = null
                                testAssistantConnection(overrideKey = k)
                            }
                        }
                    }
                }.setNegativeButton("Отмена", null)
                .create()
        showTrackedDialog(dlg)
    }

    private fun testAssistantConnection(overrideKey: String? = null) {
        val provider = curProvider
        val isOpenAi = AssistantPersonalities.isOpenAi(provider)
        tvAliceStatus.tag = "testing"
        SpriteIcons.setBadge(tvAliceStatus, R.drawable.ic_sp_hourglass, "Проверяем связь с ${AssistantPersonalities.providerLabel(provider)}…", 14, 6, WizardColors.warning)
        tvAliceStatus.setTextColor(WizardColors.warning)
        thread(isDaemon = true) {
            try {
                val body = JSONObject().put("provider", provider)
                if (isOpenAi) {
                    if (curOpenAiProxyHost.isNotBlank()) body.put("openaiProxyHost", curOpenAiProxyHost)
                } else {
                    body.put("geminiProxyHost", curProxyHost)
                }
                if (!overrideKey.isNullOrBlank()) body.put(AssistantPersonalities.apiKeyField(provider), overrideKey)
                val conn =
                    (URL("http://127.0.0.1:8080/api/assistant/test").openConnection() as HttpURLConnection).apply {
                        requestMethod = "POST"
                        doOutput = true
                        connectTimeout = 2000
                        readTimeout = 13000
                        setRequestProperty("Content-Type", "application/json")
                    }
                conn.outputStream.use { it.write(body.toString().toByteArray(Charsets.UTF_8)) }
                val txt = conn.inputStream.bufferedReader().use { it.readText() }
                conn.disconnect()
                val j = JSONObject(txt)
                val ok = j.optBoolean("ok", false)
                val ms = j.optLong("latencyMs", 0L)
                val err = j.optString("error", "")
                val kind = j.optString("kind", "")
                handler.post {
                    if (isFinishing || isDestroyed) return@post
                    if (ok) {
                        tvAliceStatus.maxLines = 1
                        tvAliceStatus.tag = "test_ok"
                        SpriteIcons.setBadge(tvAliceStatus, R.drawable.ic_sp_check, "Связь работает ($ms мс)", 14, 6, WizardColors.success)
                        tvAliceStatus.setTextColor(WizardColors.success)
                    } else if (kind == "geo") {
                        tvAliceStatus.maxLines = 4
                        tvAliceStatus.tag = "test_err"
                        SpriteIcons.setBadge(tvAliceStatus, R.drawable.ic_sp_cross, err.ifBlank { "нет ответа" }, 14, 6, WizardColors.error)
                        tvAliceStatus.setTextColor(WizardColors.error)
                    } else {
                        tvAliceStatus.maxLines = 1
                        tvAliceStatus.tag = "test_err"
                        SpriteIcons.setBadge(tvAliceStatus, R.drawable.ic_sp_cross, "Ошибка: ${err.ifBlank { "нет ответа" }}", 14, 6, WizardColors.error)
                        tvAliceStatus.setTextColor(WizardColors.error)
                    }
                }
            } catch (t: Throwable) {
                handler.post {
                    if (isFinishing || isDestroyed) return@post
                    tvAliceStatus.maxLines = 1
                    tvAliceStatus.tag = "test_err"
                    SpriteIcons.setBadge(tvAliceStatus, R.drawable.ic_sp_cross, "Ошибка теста: ${t.message}", 14, 6, WizardColors.error)
                    tvAliceStatus.setTextColor(WizardColors.error)
                }
            }
        }
    }

    private fun applyPrivateDns(choice: WizardDns.Choice) {
        var error = "Станция не подтвердила настройку DNS. Проверьте подключение."
        val report: (JSONObject) -> Unit = { reply ->
            val reason = reply.optString("error").trim()
            if (reason.any { it in 'А'..'я' }) error = reason.take(180)
        }
        writeSetting(choice.confirmation, {
            if (choice.auto != null) {
                val body = JSONObject().put("network", JSONObject().put("autoDns", choice.auto))
                httpPostJson("http://127.0.0.1:8080/api/config", body.toString(), onHttpError = report) {
                    val network = it.optJSONObject("config")?.optJSONObject("network")
                    network?.opt("autoDns") == choice.auto
                }
            } else {
                val body = JSONObject().put("mode", choice.mode).put("host", choice.host).put("autoDns", false)
                httpPostJson("http://127.0.0.1:8080/api/system/dns", body.toString(), readTimeoutMs = 16_000, onHttpError = report) {
                    it.optBoolean("ok")
                }
            }
        }, fields = setOf("network.dns"), onFailureMessage = { error })
    }

    private fun timezoneShortLabel(rawTz: String): String {
        val norm = normalizeTimezoneId(rawTz)
        return TIMEZONE_PRESETS.firstOrNull { it.id == norm && it.id.isNotEmpty() }?.shortLabel
            ?: rawTz.substringAfter('/').replace('_', ' ').ifBlank { "Авто" }
    }

    private fun openTimezonePickerDialog() {
        val normCur = normalizeTimezoneId(curTimezone)
        val current = TIMEZONE_PRESETS.indexOfFirst {
            if (it.id.isEmpty()) curAutoTimezone else !curAutoTimezone && normCur == it.id
        }
        showOptionPicker(
            title = "Часовой пояс",
            subtitle = if (curLocalHHMM.isNotBlank()) "Сейчас на станции $curLocalHHMM" else "Выберите город или автоопределение",
            labels = TIMEZONE_PRESETS.map { it.fullLabel },
            selected = current,
            anchor = btnWifiTimezone,
        ) { index ->
            val preset = TIMEZONE_PRESETS[index]
            applyTimezone(preset.id, auto = preset.id.isEmpty(), toastLabel = preset.fullLabel)
        }
    }

    private fun showOptionPicker(
        title: String,
        subtitle: String,
        labels: List<String>,
        selected: Int,
        anchor: View,
        onSelect: (Int) -> Unit,
    ) {
        if (isFinishing || isDestroyed || labels.isEmpty()) return
        showTrackedDialog(tvOptionPicker(title, subtitle, labels, selected, onSelect)) {
            // The parent window can still be in touch mode when a pointer
            // opened the list and the remote closed it. Restore the button
            // after the dialog's window has released focus.
            anchor.post {
                if (!isFinishing && !isDestroyed && activeDialog == null && anchor.isShown) {
                    anchor.requestFocusFromTouch()
                }
            }
        }
    }


    private fun applyTimezone(
        tzId: String,
        auto: Boolean,
        toastLabel: String,
    ) {
        val prevAuto = curAutoTimezone
        val prevTz = curTimezone
        val seq = ++tzPatchSeq
        tzPatchPendingUntilMs = SystemClock.uptimeMillis() + TZ_PATCH_GRACE_MS
        curAutoTimezone = auto
        if (!auto && tzId.isNotBlank()) curTimezone = tzId
        renderPolledStatus(postOtaPending = false)
        changes.begin()
        updateStepCounter()
        saveExecutor.execute {
            val payload =
                if (auto) {
                    JSONObject().put("autoTimeZone", true).toString()
                } else {
                    JSONObject().put("timeZone", tzId).put("manual", true).toString()
                }
            var appliedTz = tzId
            var appliedHHMM = curLocalHHMM
            val ok =
                httpPostJson("http://127.0.0.1:8080/api/system/time/sync", payload, readTimeoutMs = 15_000) { resp ->
                    val timeObj = resp.optJSONObject("time")
                    if (timeObj != null) {
                        val tz = timeObj.optString("tz", "").trim()
                        if (tz.isNotEmpty()) appliedTz = tz
                        val hhmm = timeObj.optString("localHHMM", "").trim()
                        if (hhmm.isNotEmpty()) appliedHHMM = hhmm
                    }
                    resp.optBoolean("ok")
                }
            handler.post {
                changes.complete(ok, setOf("time.zone"))
                if (isFinishing || isDestroyed) return@post
                updateStepCounter()
                if (seq != tzPatchSeq) return@post
                tzPatchPendingUntilMs = 0L
                if (ok) {
                    curAutoTimezone = auto
                    if (appliedTz.isNotBlank()) curTimezone = appliedTz
                    if (appliedHHMM.isNotBlank()) curLocalHHMM = appliedHHMM
                    val extra = if (auto && appliedTz.isNotBlank()) " · ${timezoneShortLabel(appliedTz)}" else ""
                    Toast.makeText(this, "Часовой пояс: $toastLabel$extra", Toast.LENGTH_SHORT).show()
                } else {
                    curAutoTimezone = prevAuto
                    curTimezone = prevTz
                    renderPolledStatus(postOtaPending = false)
                    Toast.makeText(this, "Не удалось изменить часовой пояс.", Toast.LENGTH_SHORT).show()
                }
                pollDaemonStatus()
            }
        }
    }

    private fun completeSetupAndClose() {
        if (savingSetup) return
        if (changes.saving) {
            Toast.makeText(this, "Подождите, станция сохраняет изменения.", Toast.LENGTH_SHORT).show()
            return
        }
        if (changes.hasFailure) {
            changes.acknowledgeFailure()
            updateStepCounter()
            Toast.makeText(this, "Не все изменения сохранились. Проверьте разделы или нажмите ещё раз для выхода.", Toast.LENGTH_LONG).show()
            return
        }
        savingSetup = true
        updateStepCounter()
        btnFinish.isEnabled = false
        handler.removeCallbacks(pollRunnable)
        val payload = WizardLaunchPolicy.completionPayload(manualLaunch)
        saveExecutor.execute {
            val ok = httpPostJson("http://127.0.0.1:8080/api/setup/complete", payload) {
                WizardLaunchPolicy.confirmedSetup(it) == true
            }
            handler.post {
                if (isFinishing || isDestroyed) return@post
                if (!ok) {
                    savingSetup = false
                    updateStepCounter()
                    btnFinish.isEnabled = true
                    if (wizardResumed) {
                        if (currentStep == TOTAL_STEPS) btnFinish.requestFocus()
                        handler.post(pollRunnable)
                    }
                    Toast.makeText(this, "Не удалось подтвердить настройку. Попробуйте ещё раз.", Toast.LENGTH_LONG).show()
                    return@post
                }
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                    .edit()
                    .putInt(KEY_WIZARD_DISMISSED_VER, CURRENT_WIZARD_VER)
                    .apply()
                Toast
                    .makeText(
                        this,
                        "Настройка завершена",
                        Toast.LENGTH_SHORT,
                    ).show()
                handler.postDelayed({ if (!isFinishing && !isDestroyed) finishWithFade() }, 360L)
            }
        }
    }

    private fun detectWifiSsid(): String =
        try {
            val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
            val raw =
                wm
                    ?.connectionInfo
                    ?.ssid
                    ?.trim()
                    ?.trim('"')
                    .orEmpty()
            if (raw.isBlank() || raw.equals("<unknown ssid>", ignoreCase = true)) "" else raw
        } catch (_: Throwable) {
            ""
        }

    private fun detectEthernetConnected(): Boolean =
        try {
            val cm = applicationContext.getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
            val hasCap = cm?.allNetworks?.any { net ->
                val nc = cm.getNetworkCapabilities(net)
                nc != null && nc.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)
            } == true
            if (hasCap) true
            else java.io.File("/sys/class/net/eth0/operstate").let { f ->
                f.exists() && f.readText().trim().equals("up", ignoreCase = true)
            }
        } catch (_: Throwable) {
            false
        }

    private fun detectWifiEnabled(): Boolean =
        try {
            val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
            wm?.isWifiEnabled == true
        } catch (_: Throwable) {
            false
        }

    private fun pollDaemonStatus() {
        val revision = changes.pollRevision() ?: return
        if (!pollInFlight.compareAndSet(false, true)) return
        val requestCatalog = !dnsCatalogLoaded && android.os.Build.VERSION.SDK_INT >= 28
        val statusUrl = "http://127.0.0.1:8080/api/status" + if (requestCatalog) "?dnsProviders=1" else ""
        thread(isDaemon = true) {
            var conn: HttpURLConnection? = null
            try {
                val localIp = detectLocalIp()
                val localSsid = detectWifiSsid()
                val ethActive = detectEthernetConnected()
                val wifiOn = detectWifiEnabled()
                if (!SetupAddress.isUsableIpv4(localIp)) {
                    handler.post {
                        if (isFinishing || isDestroyed || !wizardResumed || !changes.accepts(revision) || savingSetup) return@post
                        curWifiSsid = localSsid
                        curIp = ""
                        updateQrCodes("")
                    }
                }
                conn =
                    (URL(statusUrl).openConnection() as HttpURLConnection).apply {
                        connectTimeout = 900
                        readTimeout = 900
                    }
                if (conn.responseCode == 200) {
                    val txt = conn.inputStream.bufferedReader().use { it.readText() }
                    val root = JSONObject(txt)
                    val setupDone = WizardLaunchPolicy.confirmedSetup(root) ?: return@thread
                    StationCapabilities.syncFromDaemonOnce()
                    val fw = root.optString("firmwareVersion", BuildConfig.VERSION_NAME)
                    val postOtaPendingRaw = root.optBoolean("postOtaWizardPending", false)
                    val postOtaVer = root.optString("postOtaWizardVersion", "").trim()
                    val postOtaPending = OtaUiGuard.shouldLaunchUpdateComplete(postOtaPendingRaw, postOtaVer, fw)
                    val dnsMode = root.optString("privateDnsMode", "")
                    val dnsHost = root.optString("privateDnsHost", "")
                    val routeOnly = android.os.Build.VERSION.SDK_INT < 28 || root.optBoolean("privateDnsRouteOnly")
                    val dnsProviders = root.optJSONArray("privateDnsProviders")?.let { items ->
                        (0 until minOf(items.length(), 64)).mapNotNull { index ->
                            val item = items.optJSONObject(index) ?: return@mapNotNull null
                            WizardDns.Provider(item.optString("host"), item.optString("name"))
                        }
                    }
                    val timeObj = root.optJSONObject("time")
                    val polledTz = timeObj?.optString("tz", "")?.trim() ?: ""
                    val polledAutoTz = if (timeObj?.has("autoTimeZone") == true) timeObj.optBoolean("autoTimeZone", true) else null
                    val polledHHMM = timeObj?.optString("localHHMM", "")?.trim() ?: ""
                    val ota = root.optJSONObject("ota")
                    val cfg = root.optJSONObject("config")
                    val automatic = cfg?.optJSONObject("network")?.opt("autoDns") as? Boolean
                        ?: (dnsMode != "hostname" && dnsMode != "off")
                    val astCfg = cfg?.optJSONObject("assistant")
                    val auCfg = cfg?.optJSONObject("audio")
                    val ringCfg = cfg?.optJSONObject("ledRing")
                    val inCfg = cfg?.optJSONObject("input")
                    val ast = root.optJSONObject("assistant")
                    val ww = ast?.optJSONObject("wakeWord")
                    val music = root.optJSONObject("music")
                    val audio = root.optJSONObject("audio")
                    val engine = audio?.optJSONObject("engine")
                    val providers = AssistantPersonalities.providersFromStatus(ast)
                    val polledVoices = AssistantPersonalities.voicesFromStatus(ast)
                    val voiceGender = ast?.optString("voiceGender", "") ?: ""

                    val sysMusicSnap = StationAudioService.instance?.musicPlayer?.getSnapshot()
                    val mLoggedIn = sysMusicSnap?.account?.loggedIn ?: (music?.optBoolean("hasAuth", false) ?: false)
                    val mPlus = sysMusicSnap?.account?.hasPlus ?: (music?.optBoolean("hasPlus", false) ?: false)

                    handler.post {
                        if (isFinishing || isDestroyed || !wizardResumed || !changes.accepts(revision) || savingSetup) return@post
                        if (initialSetupCompleted == null) {
                            initialSetupCompleted = setupDone
                        } else if (WizardLaunchPolicy.shouldCloseAfterWebSetup(
                                manualLaunch, savingSetup, initialSetupCompleted, setupDone, postOtaPending
                            )) {
                            Toast.makeText(this, "Настройка завершена с веб-пульта!", Toast.LENGTH_SHORT).show()
                            dismissWizardAndFinish(markSkipped = true)
                            return@post
                        }

                        if (postOtaPending && postOtaVer.isNotEmpty() && postOtaVersion.isEmpty()) {
                            postOtaVersion = OtaUiGuard.normalizeVersion(postOtaVer)
                        }
                        curWifiSsid = localSsid
                        curEthernetActive = ethActive
                        curWifiEnabled = wifiOn
                        curIp = localIp
                        curFwVersion = fw
                        val old = dnsState
                        if (old == null || old.mode != dnsMode || old.host != dnsHost || old.automatic != automatic ||
                            old.routeOnly != routeOnly || dnsProviders != null
                        ) {
                            dnsState = WizardDns(automatic, routeOnly, dnsMode, dnsHost, dnsProviders ?: old?.providers.orEmpty())
                        }
                        if (requestCatalog) dnsCatalogLoaded = true
                        if (SystemClock.uptimeMillis() >= tzPatchPendingUntilMs) {
                            if (polledTz.isNotEmpty()) curTimezone = polledTz
                            if (polledAutoTz != null) curAutoTimezone = polledAutoTz
                        }
                        if (polledHHMM.isNotEmpty()) curLocalHHMM = polledHHMM
                        curOtaState = ota?.optString("state", "idle") ?: "idle"
                        curOtaBusy = ota?.optBoolean("busy", false) ?: false
                        curOtaSelection = OtaSelection.from(ota)
                        curOtaUpdateAvailable = ota != null && curOtaSelection.installable &&
                            ota.optBoolean("updateAvailable") && !ota.optBoolean("olderBuild") &&
                            !ota.optBoolean("betaUnavailable")
                        awaitingOtaBoot = ota?.optBoolean("awaitingBoot") == true
                        curOtaPct = ota?.optInt("progressPct", 0) ?: 0
                        curOtaProgressText = ota?.optString("progressText", "") ?: ""
                        curOtaChangelog = ota?.optString("changelog", "") ?: ""
                        curOtaError = ota?.optString("error", "") ?: ""

                        curAssistantName = (astCfg?.optString("name", "") ?: "").trim().ifEmpty { "Алиса" }
                        curWakePhrase = astCfg?.optString("wakePhrase", "alisa") ?: "alisa"
                        curWakeEngine = ww?.optString("engine", "kws") ?: "kws"
                        val availArr = ww?.optJSONArray("availablePhrases")
                        val availSet = LinkedHashSet<String>()
                        if (availArr != null) {
                            for (i in 0 until availArr.length()) {
                                val ph = availArr.optString(i, "").trim().lowercase()
                                if (ph.isNotEmpty()) availSet.add(ph)
                            }
                        }
                        curAvailableWakePhrases = availSet
                        curAgentMode = astCfg?.optBoolean("agentMode", ast?.optBoolean("agentMode", true) ?: true) ?: true
                        curProxyHost = astCfg?.optString("geminiProxyHost", "ai-pool.comss.one") ?: "ai-pool.comss.one"
                        curOpenAiProxyHost = astCfg?.optString("openaiProxyHost", "") ?: ""
                        curWakeEn = astCfg?.optBoolean("wakeWordEnabled", true) ?: true
                        curKwsReady = ww?.optBoolean("ready", false) ?: false
                        curKwsDetections = ww?.optInt("detections", 0) ?: 0
                        curVadSpeech = ww?.optBoolean("vadSpeech", false) ?: false
                        curAudioRms = engine?.optDouble("monoRms", 0.0)?.toInt() ?: 0
                        curAudioNoise = engine?.optInt("noiseFloor", 0) ?: 0

                        curRoute = auCfg?.optString("outputRoute", "speakers") ?: "speakers"
                        curEq = auCfg?.optString("eqPreset", "balanced") ?: "balanced"
                        curRingMode = ringCfg?.optString("mode", "music") ?: "music"
                        curRingColorHex = ringCfg?.optString("color", "#00d4ff") ?: "#00d4ff"
                        curAutoBri = ringCfg?.optBoolean("autoBrightness", true) ?: true
                        curActShort = inCfg?.optString("actionShort", "assistant") ?: "assistant"
                        curMusicLoggedIn = mLoggedIn
                        curMusicPlus = mPlus

                        val polledProvider = AssistantPersonalities.providerOf(astCfg)
                        if (polledProvider != curProvider &&
                            SystemClock.uptimeMillis() >= providerPatchPendingUntilMs
                        ) {
                            curProvider = polledProvider
                        }
                        for (prov in listOf(AssistantPersonalities.PROVIDER_GEMINI, AssistantPersonalities.PROVIDER_OPENAI)) {
                            val saved = astCfg?.optString(AssistantPersonalities.voiceKey(prov), "")?.trim().orEmpty()
                            if (saved.isNotEmpty()) curVoiceByProvider[prov] = saved
                        }
                        val hadKey = curHasKey
                        val providerInfo = providers.firstOrNull { it.id == curProvider }
                        val keySetField = AssistantPersonalities.keySetField(curProvider)
                        curHasKey = astCfg?.optBoolean(keySetField, false) == true ||
                            !(astCfg?.optString(AssistantPersonalities.apiKeyField(curProvider), "") ?: "").isBlank() ||
                            (astCfg?.has(keySetField) != true && providerInfo?.keySet == true)
                        if (!hadKey && curHasKey && tvAliceStatus.tag == "test_err") {
                            tvAliceStatus.tag = null
                        }
                        val savedVoice = astCfg?.optString(AssistantPersonalities.voiceKey(curProvider), "")?.trim().orEmpty()
                        curVoice = savedVoice.ifEmpty {
                            if (AssistantPersonalities.isOpenAi(curProvider)) {
                                AssistantPersonalities.defaultVoiceForName(curAssistantName, curProvider)
                            } else "Aoede"
                        }
                        curVoiceByProvider[curProvider] = curVoice
                        if (providers != curProviders) {
                            curProviders = providers
                            renderProviderPills()
                        }
                        if (polledVoices != publishedVoices || publishedVoiceProvider != polledProvider) {
                            publishedVoices = polledVoices
                            publishedVoiceProvider = polledProvider
                        }
                        applyVoiceCatalogue(curProvider)
                        curVoiceGender = genderOfVoice(curVoice)

                        LiveOrbState.updateAssistantProvider(curProvider)
                        val orbGender = if (polledProvider == curProvider) voiceGender.ifBlank { curVoiceGender } else curVoiceGender
                        LiveOrbState.updateAssistantPersona(curAssistantName, curVoice, orbGender)
                        activePromptPreset = AssistantPersonalities.keyForPrompt(astCfg?.optString("systemPrompt", "") ?: "")

                        renderPolledStatus(postOtaPending)
                    }
                }
            } catch (_: Throwable) {
            } finally {
                pollInFlight.set(false)
                try {
                    conn?.disconnect()
                } catch (_: Throwable) {
                }
            }
        }
    }

    private fun renderPolledStatus(postOtaPending: Boolean) {
        updateQrCodes(curIp)
        renderDynamicAssistantTexts()

        val otaBannerVer = postOtaVersion.ifEmpty { if (postOtaPending) curFwVersion else "" }
        headerOtaBadge.text = otaBannerVer.ifEmpty { curFwVersion }
        headerOtaBadge.setTextColor(if (otaBannerVer.isNotEmpty()) WizardColors.accent else WizardColors.muted)

        // Screen 1 Remote
        val remoteSt = StationAudioService.instance?.bleRemoteManager?.getRemoteStatus()
        remoteHeroView.connected = remoteSt?.connected == true
        refreshBleRemoteStatusText()

        // Screen 2 Network (Ethernet LAN / Wi-Fi)
        val netOk = SetupAddress.isUsableIpv4(curIp)
        wifiHeroView.connected = netOk
        wifiHeroView.ethernet = curEthernetActive
        when {
            netOk && curEthernetActive -> {
                SpriteIcons.setBadge(tvWifiStatus, R.drawable.ic_sp_check, "Подключено по кабелю · $curIp", 14, 6, WizardColors.success)
            }
            netOk && curWifiSsid.isNotBlank() -> SpriteIcons.setBadge(tvWifiStatus, R.drawable.ic_sp_check, "$curWifiSsid · $curIp", 14, 6, WizardColors.success)
            netOk -> SpriteIcons.setBadge(tvWifiStatus, R.drawable.ic_sp_check, "В сети · $curIp", 14, 6, WizardColors.success)
            else -> SpriteIcons.setBadge(tvWifiStatus, 0, "Нет подключения к сети")
        }
        tvWifiStatus.setTextColor(if (netOk) WizardColors.success else WizardColors.warning)
        SpriteIcons.setStart(
            btnWifiOpenSettings,
            R.drawable.ic_hw_wifi,
            15,
            6,
            WizardColors.text,
        )
        btnWifiOpenSettings.text = if (curEthernetActive) "Настройки сети" else "Выбрать сеть Wi-Fi"
        val dnsLabel = dnsState?.badge ?: "DNS"
        SpriteIcons.setBadge(btnWifiDnsToggle, R.drawable.ic_sp_shield, dnsLabel, 15, 6, WizardColors.text)
        val tzShort = timezoneShortLabel(curTimezone)
        val tzPillText =
            if (curAutoTimezone) {
                if (curTimezone.isNotBlank()) "Пояс: Авто ($tzShort)" else "Пояс: Авто"
            } else {
                "Пояс: $tzShort"
            }
        SpriteIcons.setBadge(btnWifiTimezone, R.drawable.ic_sp_timer, tzPillText, 15, 6, WizardColors.text)
        btnWifiTimezone.setTextColor(if (!curAutoTimezone && curTimezone.isNotBlank()) WizardColors.success else WizardColors.text)
        tvWifiTimeNow.text =
            when {
                curLocalHHMM.isNotBlank() && curTimezone.isNotBlank() -> "Сейчас $curLocalHHMM"
                curLocalHHMM.isNotBlank() -> curLocalHHMM
                else -> ""
            }

        // Screen 3 OTA
        val replacement = curOtaUpdateAvailable && OtaUiGuard.sameVersion(curFwVersion, curOtaLatest)
        otaHeroView.otaProgress = if (curOtaBusy) curOtaPct else -1
        otaHeroView.connected = !curOtaUpdateAvailable && !curOtaBusy && curOtaError.isBlank() &&
            (curOtaState == "up_to_date" || otaBannerVer.isNotEmpty())
        tvOtaVersion.text = "${StationCapabilities.editionName} v$curFwVersion"
        tvOtaTitle.text =
            if (otaBannerVer.isNotEmpty() && !curOtaUpdateAvailable && !curOtaBusy) "Обновление установлено" else "Обновления"
        val (otaIco, otaMsg) =
            when {
                curOtaBusy -> {
                    R.drawable.ic_sp_hourglass to "${curOtaProgressText.ifBlank { "Загружаем обновление…" }} ($curOtaPct%)"
                }

                replacement -> R.drawable.ic_sp_download to
                    "Доступна другая сборка v$curOtaLatest. Установка заменит изменённые компоненты."
                curOtaUpdateAvailable && curOtaLatest.isNotBlank() -> {
                    R.drawable.ic_sp_download to
                        "Доступна версия $curOtaLatest" + curOtaChangelog.takeIf { it.isNotBlank() }?.let { "\n$it" }.orEmpty()
                }

                curOtaError.isNotBlank() -> {
                    R.drawable.ic_sp_warn to curOtaError
                }

                otaBannerVer.isNotEmpty() -> {
                    R.drawable.ic_sp_check to
                        "Установлена версия $otaBannerVer. Список изменений доступен в веб-панели."
                }

                curOtaState == "up_to_date" -> {
                    R.drawable.ic_sp_check to "Установлена последняя версия"
                }

                else -> {
                    0 to "Установлена версия $curFwVersion."
                }
            }
        val otaColor = when (otaIco) {
            R.drawable.ic_sp_check -> WizardColors.success
            R.drawable.ic_sp_warn -> WizardColors.warning
            else -> WizardColors.accent
        }
        val trackNote = if (curOtaSelection.beta) "Канал «Бета» · " else ""
        SpriteIcons.setBadge(tvOtaStatus, otaIco, trackNote + otaMsg, 15, 7, otaColor)
        btnOtaInstall.visibility = if (curOtaUpdateAvailable && !curOtaBusy) View.VISIBLE else View.GONE
        btnOtaInstall.text = if (replacement) "Заменить сборку" else "Установить обновление"
        btnOtaInstall.isEnabled = !curOtaBusy && !awaitingOtaBoot && !otaInstallRequested
        btnOtaCheck.isEnabled = !curOtaBusy
        btnOtaCheck.alpha = if (curOtaBusy) 0.5f else 1f

        // Screen 4 Alice
        renderAliceStatus()
        waveView.updateTelemetry(curAudioRms, curAudioNoise, curVadSpeech)
        lastKwsDetections = curKwsDetections

        // Screen 5 Music
        val restoreMusicFocus = btnMyWave.isFocused || btnMusicLogin.isFocused
        tvMusicHint.text = if (curMusicLoggedIn) {
            "Запустите «Мою волну» или перейдите к следующему шагу."
        } else {
            "Войдите в аккаунт для доступа к своей музыке."
        }
        btnMusicLogin.visibility = if (curMusicLoggedIn) View.GONE else View.VISIBLE
        btnMyWave.visibility = if (curMusicLoggedIn) View.VISIBLE else View.GONE
        if (restoreMusicFocus) (if (curMusicLoggedIn) btnMyWave else btnMusicLogin).requestFocus()
        if (curMusicLoggedIn) {
            val plus = if (curMusicPlus) " · Плюс" else ""
            SpriteIcons.setBadge(tvMusicStatus, R.drawable.ic_sp_check, "Аккаунт подключён$plus", 14, 6, WizardColors.success)
            tvMusicStatus.setTextColor(WizardColors.success)
        } else {
            SpriteIcons.setBadge(tvMusicStatus, 0, "Войти можно и позже")
            tvMusicStatus.setTextColor(WizardColors.muted)
        }

        // Screen 7 Summary Tiles
        updateSummaryTile(
            summaryTiles[0], remoteSt?.connected == true, "Пульт",
            if (remoteSt?.connected == true) "Подключён" else "Можно подключить позже",
        )
        updateSummaryTile(
            summaryTiles[1], netOk, "Сеть и время",
            if (netOk) listOf(if (curEthernetActive) "Кабель" else "В сети", curLocalHHMM)
                .filter { it.isNotBlank() }.joinToString(" · ") else "Нет подключения",
        )
        updateSummaryTile(
            summaryTiles[2], curOtaError.isBlank() && !curOtaUpdateAvailable && !curOtaBusy, "Обновления",
            when {
                curOtaBusy -> "Идёт обновление · $curOtaPct%"
                replacement -> "Другая сборка"
                curOtaUpdateAvailable -> "Есть обновление"
                curOtaError.isNotBlank() -> "Проверить ещё раз"
                else -> "Версия $curFwVersion"
            },
        )
        updateSummaryTile(
            summaryTiles[3], curHasKey, "Помощник",
            if (curHasKey) "$curAssistantName · $curVoice" else "Нужен ключ API",
        )
        updateSummaryTile(
            summaryTiles[4], curMusicLoggedIn, "Музыка и звук",
            (if (curMusicLoggedIn) "Вход выполнен" else "Без входа") + " · " + StationCapabilities.routeLabel(curRoute),
        )
        updateSummaryTile(
            summaryTiles[5], true, "Подсветка",
            if (curRingMode == "off") "Выключена" else StationCapabilities.ringModeLabel(curRingMode),
        )

        syncChoicesHighlight()
    }

    private fun updateQrCodes(ip: String) {
        val url = SetupAddress.wizardUrl(ip)
        if (hasQrState && url == lastQrUrl) return
        hasQrState = true
        lastQrUrl = url
        fun bindCode(iv: ImageView, tv: TextView, address: String?) {
            val bitmap = address?.let { QrGenerator.generateBitmap(it, 150) }
            (iv.parent as? View)?.visibility = if (bitmap == null) View.GONE else View.VISIBLE
            iv.setImageBitmap(bitmap)
            tv.text = address ?: "Сначала подключите станцию к сети"
        }
        bindCode(ivQrScreen1, tvQrUrlScreen1, url)
        bindCode(ivQrScreen2, tvQrUrlScreen2, SetupAddress.wizardUrl(ip, 2))
    }

    private fun detectLocalIp(): String = LocalNetworkAddress.find(this)

    private fun makeScreenTitle(title: String): TextView =
        TextView(this).apply {
            text = title
            setTextColor(WizardColors.text)
            textSize = 24f
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
        }

    private fun makeScreenSub(sub: String): TextView =
        TextView(this).apply {
            text = sub
            setTextColor(WizardColors.muted)
            textSize = 13f
            setPadding(0, dp(4), 0, 0)
        }

    private fun makeSubLabel(textStr: String): TextView =
        TextView(this).apply {
            text = textStr
            setTextColor(WizardColors.muted)
            textSize = 12f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            setPadding(0, dp(7), 0, dp(4))
        }

    private fun scrollableRow(row: LinearLayout) = HorizontalScrollView(this).apply {
        isHorizontalScrollBarEnabled = false
        isFocusable = false
        row.setPadding(0, dp(2), dp(4), dp(2))
        addView(row)
    }

    private fun makeChoiceRow(): LinearLayout =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            clipChildren = false
            layoutParams =
                LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = dp(2)
                }
        }

    private fun makeStatusBadge(txt: String): TextView =
        TextView(this).apply {
            text = txt
            setTextColor(WizardColors.text)
            textSize = 13f
            gravity = Gravity.CENTER
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(6), 0, dp(6))
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        }

    private fun makeCompactQrBox(caption: String): Triple<ImageView, TextView, LinearLayout> {
        val box =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(0, dp(6), 0, dp(6))
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            }
        val whiteFrame =
            FrameLayout(this).apply {
                setPadding(dp(4), dp(4), dp(4), dp(4))
                background =
                    GradientDrawable().apply {
                        setColor(Color.WHITE)
                        cornerRadius = dp(4).toFloat()
                    }
                layoutParams = LinearLayout.LayoutParams(dp(78), dp(78)).apply { marginEnd = dp(14) }
            }
        val iv =
            ImageView(this).apply {
                layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            }
        whiteFrame.addView(iv)
        val txtCol =
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
        txtCol.addView(
            TextView(this).apply {
                text = caption
                setTextColor(WizardColors.text)
                textSize = 12f
                typeface = Typeface.DEFAULT_BOLD
            },
        )
        val tvUrl =
            TextView(this).apply {
                text = "Получаем адрес…"
                setTextColor(WizardColors.accent)
                textSize = 12.5f
                setPadding(0, dp(2), 0, 0)
            }
        txtCol.addView(tvUrl)
        box.addView(whiteFrame)
        box.addView(txtCol)
        return Triple(iv, tvUrl, box)
    }

    private fun makeSummaryTile(): TextView =
        TextView(this).apply {
            setTextColor(WizardColors.text)
            textSize = 14f
            gravity = Gravity.CENTER_VERTICAL or Gravity.START
            isFocusable = true
            minHeight = dp(84)
            maxLines = 3
            ellipsize = TextUtils.TruncateAt.END
            setLineSpacing(dp(4).toFloat(), 1f)
            setPadding(dp(18), dp(12), dp(14), dp(12))
            setBackgroundResource(R.drawable.bg_choice_tv)
        }

    private fun updateSummaryTile(
        tv: TextView,
        ok: Boolean,
        title: String,
        sub: String,
    ) {
        val label = "$title\n$sub"
        if (tv.text.toString() == label && tv.tag == ok) return
        tv.tag = ok
        tv.text = SpannableString(label).apply {
            val flags = Spanned.SPAN_EXCLUSIVE_EXCLUSIVE
            setSpan(RelativeSizeSpan(0.9f), 0, title.length, flags)
            setSpan(ForegroundColorSpan(WizardColors.muted), 0, title.length, flags)
            setSpan(StyleSpan(Typeface.BOLD), title.length + 1, length, flags)
            if (!ok) setSpan(ForegroundColorSpan(WizardColors.warning), title.length + 1, length, flags)
        }
        SpriteIcons.setStart(tv, if (ok) R.drawable.ic_sp_check else R.drawable.ic_sp_dot_idle,
            17, 12, if (ok) WizardColors.success else WizardColors.warning)
        tv.contentDescription = "$title. $sub. Изменить"
    }

    private fun makeActionButton(
        label: String,
        onClick: () -> Unit,
    ): TextView =
        TextView(this).apply {
            text = label
            setTextColor(WizardColors.text)
            textSize = 12.5f
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            setPadding(dp(15), dp(9), dp(15), dp(9))
            setBackgroundResource(R.drawable.bg_choice_tv)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            isFocusable = true
            isClickable = true
            setOnClickListener { onClick() }
        }

    private fun makeChoiceButton(
        label: String,
        onClick: () -> Unit,
    ): TextView =
        TextView(this).apply {
            text = label
            setTextColor(WizardColors.text)
            textSize = 12.5f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            gravity = Gravity.CENTER
            setPadding(dp(11), dp(7), dp(11), dp(7))
            setBackgroundResource(R.drawable.bg_choice_tv)
            layoutParams =
                LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    marginEnd = dp(7)
                }
            isFocusable = true
            isClickable = true
            setOnClickListener { onClick() }
        }

    private fun startRemoteAutoPair(forceScan: Boolean = false) {
        handler.removeCallbacks(remoteRetryRunnable)
        if (!wizardResumed || currentStep != 1 || remoteAutoSearching) return
        val mgr = StationAudioService.instance?.bleRemoteManager
        if (mgr == null) {
            handler.removeCallbacks(remoteRetryRunnable)
            handler.postDelayed(remoteRetryRunnable, 800L)
            return
        }
        val cur = mgr.getRemoteStatus()
        if (!forceScan && cur.connected) {
            remoteAutoSearching = false
            handler.removeCallbacks(remoteRetryRunnable)
            refreshBleRemoteStatusText()
            return
        }
        remoteAutoSearching = true
        remoteSearchDetail = "Ищем пульт по Bluetooth…"
        SpriteIcons.setBadge(tvRemoteStatus, R.drawable.ic_sp_antenna, remoteSearchDetail, 15, 6, WizardColors.accent)
        tvRemoteStatus.setTextColor(WizardColors.accent)
        SpriteIcons.setBadge(tvRemoteConnection, R.drawable.ic_sp_antenna, "Ищем пульт…", 15, 6, WizardColors.accent)
        tvRemoteConnection.setTextColor(WizardColors.accent)

        val revision = ++searchRevision
        cancelRemoteSearch = mgr.startAutoScanAndPair(30000L, forceScan = forceScan) { st, detail ->
            handler.post {
                if (revision != searchRevision || currentStep != 1 || isFinishing || isDestroyed) return@post
                if (st == "connected" || st == "not_found" || st == "error") cancelRemoteSearch = null
                val col =
                    when (st) {
                        "connected" -> WizardColors.success
                        "error", "not_found" -> WizardColors.warning
                        else -> WizardColors.accent
                    }
                remoteSearchDetail = detail
                SpriteIcons.setBadge(tvRemoteStatus, R.drawable.ic_sp_gamepad, detail, 15, 6, WizardColors.text)
                tvRemoteStatus.setTextColor(col)
                if (st == "connected") {
                    remoteAutoSearching = false
                    handler.removeCallbacks(remoteRetryRunnable)
                    SpriteIcons.setBadge(tvRemoteConnection, R.drawable.ic_sp_check, "Пульт подключён", 14, 6, WizardColors.success)
                    tvRemoteConnection.setTextColor(WizardColors.success)
                } else if (st == "not_found" || st == "error") {
                    remoteAutoSearching = false
                    if (wizardResumed && currentStep == 1) {
                        SpriteIcons.setBadge(tvRemoteConnection, R.drawable.ic_sp_antenna, "Повторяем поиск…", 15, 6, WizardColors.accent)
                        tvRemoteConnection.setTextColor(WizardColors.warning)
                        handler.removeCallbacks(remoteRetryRunnable)
                        handler.postDelayed(remoteRetryRunnable, 1800L)
                    }
                } else {
                    SpriteIcons.setBadge(tvRemoteConnection, R.drawable.ic_sp_antenna, "Подключаем пульт…", 15, 6, WizardColors.accent)
                    tvRemoteConnection.setTextColor(WizardColors.accent)
                }
            }
        }
    }

    private fun triggerRemoteBuzz() {
        val mgr = StationAudioService.instance?.bleRemoteManager
        if (mgr == null) {
            Toast.makeText(this, "BLE-служба ещё запускается...", Toast.LENGTH_SHORT).show()
            return
        }
        mgr.triggerBuzzer { ok, msg ->
            handler.post {
                if (isFinishing || isDestroyed) return@post
                Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
                SpriteIcons.setBadge(tvRemoteStatus, if (ok) R.drawable.ic_sp_bell else R.drawable.ic_sp_gamepad, msg, 15, 6, WizardColors.text)
            }
        }
    }

    private fun refreshBleRemoteStatusText() {
        val mgr = StationAudioService.instance?.bleRemoteManager ?: return
        val st = mgr.getRemoteStatus()
        val bat = if (st.batteryPct >= 0) " · ${st.batteryPct}%" else ""
        val changed = btnBuzz.isShown && !st.connected && btnBuzz.isFocused
        btnBuzz.visibility = if (st.connected) View.VISIBLE else View.GONE
        btnPair.text = if (st.connected) "Другой пульт" else "Искать пульт"
        if (changed) btnPair.requestFocus()
        tvRemoteHelp.text = if (st.connected) {
            "Выбирайте раздел стрелками, подтверждайте кнопкой ОК. «Назад» вернёт на предыдущий шаг."
        } else {
            "Зажмите «Домой» и «Громкость −» на 5 секунд, пока не замигает индикатор. Если пульта нет, переходите дальше."
        }
        if (st.connected) {
            remoteAutoSearching = false
            handler.removeCallbacks(remoteRetryRunnable)
            SpriteIcons.setBadge(tvRemoteStatus, 0, st.name.ifBlank { "Пульт Bluetooth" } + bat)
            tvRemoteStatus.setTextColor(WizardColors.success)
            SpriteIcons.setBadge(tvRemoteConnection, R.drawable.ic_sp_check, "Подключён", 14, 6, WizardColors.success)
            tvRemoteConnection.setTextColor(WizardColors.success)
            return
        }
        if (remoteAutoSearching && currentStep == 1) {
            SpriteIcons.setBadge(tvRemoteStatus, R.drawable.ic_sp_antenna, remoteSearchDetail, 15, 6, WizardColors.accent)
            tvRemoteStatus.setTextColor(WizardColors.accent)
            return
        }
        SpriteIcons.setBadge(tvRemoteConnection, R.drawable.ic_sp_antenna, "Нет подключения", 15, 6, WizardColors.accent)
        tvRemoteConnection.setTextColor(WizardColors.warning)
        SpriteIcons.setBadge(
            tvRemoteStatus,
            0,
            when {
                st.bonded -> "Пульт ${st.name} в памяти$bat"
                else -> "Ожидание пульта («Домой» + «−»)"
            },
        )
        tvRemoteStatus.setTextColor(WizardColors.warning)
    }

    private fun pushConfigPatch(
        patch: JSONObject,
        toastMsg: String,
        onSuccess: () -> Unit = {},
    ) {
        val fields = buildSet {
            patch.keys().forEach { section ->
                val part = patch.optJSONObject(section)
                if (part == null) add(section)
                else part.keys().forEach { field -> add("$section.$field") }
            }
        }
        writeSetting(toastMsg, {
            httpPostJson("http://127.0.0.1:8080/api/config", patch.toString()) {
                it.optJSONObject("config") != null
            }
        }, onSuccess, fields)
    }

    private fun updateStepCounter() {
        tvStepCounter.text = when {
            savingSetup -> "Завершаем настройку…"
            changes.saving -> "Сохраняем изменения…"
            changes.hasFailure -> "Часть изменений не сохранена"
            else -> "Шаг $currentStep из $TOTAL_STEPS"
        }
        tvStepCounter.setTextColor(if (changes.hasFailure) WizardColors.warning else WizardColors.muted)
    }

    private fun writeSetting(
        toastMsg: String,
        request: () -> Boolean,
        onSuccess: () -> Unit = {},
        fields: Set<String>,
        onFailureMessage: () -> String = { "Не удалось сохранить изменение. Проверьте настройку ещё раз." },
    ) {
        if (savingSetup) return
        changes.begin()
        updateStepCounter()
        saveExecutor.execute {
            val ok = runCatching { request() }.getOrDefault(false)
            handler.post {
                changes.complete(ok, fields)
                if (isFinishing || isDestroyed) return@post
                updateStepCounter()
                if (ok) onSuccess()
                if (wizardResumed) {
                    if (!ok || !changes.saving) {
                        val msg = if (ok) toastMsg else onFailureMessage()
                        Toast.makeText(this, msg, if (ok) Toast.LENGTH_SHORT else Toast.LENGTH_LONG).show()
                    }
                    if (!changes.saving) pollDaemonStatus()
                }
            }
        }
    }

    private fun postAsync(
        url: String,
        jsonBody: String,
    ) {
        thread(isDaemon = true) { httpPostJson(url, jsonBody) }
    }

    private fun httpPostJson(
        url: String,
        jsonBody: String,
        readTimeoutMs: Int = 4000,
        onHttpError: ((JSONObject) -> Unit)? = null,
        confirmed: ((JSONObject) -> Boolean)? = null,
    ): Boolean {
        var conn: HttpURLConnection? = null
        return try {
            conn =
                (URL(url).openConnection() as HttpURLConnection).apply {
                    requestMethod = "POST"
                    doOutput = true
                    connectTimeout = 2000
                    readTimeout = readTimeoutMs
                    instanceFollowRedirects = false
                    setRequestProperty("Content-Type", "application/json")
                }
            conn.outputStream.use { it.write(jsonBody.toByteArray(Charsets.UTF_8)) }
            if (conn.responseCode !in 200..299) {
                if (onHttpError != null) conn.errorStream?.bufferedReader(Charsets.UTF_8)?.use {
                    onHttpError(JSONObject(it.readText()))
                }
                return false
            }
            if (confirmed == null) return true
            val result = conn.inputStream.bufferedReader(Charsets.UTF_8).use { JSONObject(it.readText()) }
            confirmed(result)
        } catch (_: Throwable) {
            false
        } finally {
            conn?.disconnect()
        }
    }

    override fun onDestroy() {
        saveExecutor.shutdown()
        handler.removeCallbacksAndMessages(null)
        dismissActiveDialog()
        try {
            progressAnim?.cancel()
        } catch (_: Throwable) {
        }
        progressAnim = null
        try {
            if (::ivQrScreen1.isInitialized) ivQrScreen1.setImageDrawable(null)
            if (::ivQrScreen2.isInitialized) ivQrScreen2.setImageDrawable(null)
        } catch (_: Throwable) {
        }
        stopRemoteSearch()
        super.onDestroy()
    }
}
