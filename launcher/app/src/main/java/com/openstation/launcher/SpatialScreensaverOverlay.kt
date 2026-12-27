package com.openstation.launcher

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.PorterDuff
import android.graphics.PorterDuffColorFilter
import android.graphics.RadialGradient
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.graphics.drawable.ClipDrawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.LayerDrawable
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.TextUtils
import android.util.TypedValue
import android.view.Choreographer
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.ViewOutlineProvider
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import java.net.HttpURLConnection
import java.net.URL
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.TimeZone
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.ThreadFactory
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin
import kotlin.random.Random

/**
 * Full-screen Spatial Cinema Screensaver for OpenStation Max TV:
 * - Curated 5-world scenic gallery (Aurora Fjord, Bioluminescent Cove, Golden Dolomites,
 *   1080p60 Mist Forest video, and Music-Reactive Pulsar Nebula) with silky Ken Burns camera
 *   motion, smooth cross-dissolves, and auto-rotation or instant DPAD Left/Right switching.
 * - Real-time 60fps Choreographer atmospheric canvas (aurora waves, stardust, fireflies,
 *   and orbital audio harmonics tuned to LiveOrbState).
 * - Editorial asymmetric HUD with OLED burn-in drift protection: giant tabular HH:mm + :ss
 *   timepiece, frosted Date + Live Weather capsules (bottom-left), and adaptive-tinted
 *   Liquid Glass Now Playing dock with live 18-bar spectrum & album aura (bottom-right).
 */
class SpatialScreensaverOverlay(
    private val context: Context,
    private val onDismissRequested: () -> Unit
) {
    companion object {
        private const val PREFS_UI = "openstation_ui"
        private const val AUTO_CYCLE_MS = 90_000L
        private val mediumTypeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)

        private fun topShade(h: Float) = LinearGradient(
            0f, 0f, 0f, h * .25f, 0x5402040B, Color.TRANSPARENT, Shader.TileMode.CLAMP
        )

        private fun bottomShade(h: Float) = LinearGradient(
            0f, h * .48f, 0f, h, intArrayOf(Color.TRANSPARENT, 0x3803060E, 0xB602040B.toInt()),
            floatArrayOf(0f, .55f, 1f), Shader.TileMode.CLAMP
        )

        // Only the private scenic cache owns these mutable bitmaps. Apply the
        // two edge fades once, before upload, without copying a full-size photo.
        private fun scenicBitmap(app: Context, resId: Int, w: Int, h: Int): Bitmap? {
            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeResource(app.resources, resId, bounds)
            if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return null
            val options = BitmapFactory.Options().apply {
                inPreferredConfig = Bitmap.Config.RGB_565
                inMutable = true
                inScaled = false
                inSampleSize = min(bounds.outWidth / w, bounds.outHeight / h).coerceAtLeast(1)
            }
            val raw = BitmapFactory.decodeResource(app.resources, resId, options) ?: return null
            val bitmap = if (raw.width == w && raw.height == h) raw else {
                val target = Bitmap.createBitmap(w, h, Bitmap.Config.RGB_565)
                Canvas(target).drawBitmap(raw, null, RectF(0f, 0f, w.toFloat(), h.toFloat()),
                    Paint(Paint.FILTER_BITMAP_FLAG or Paint.DITHER_FLAG))
                raw.recycle()
                target
            }
            val canvas = Canvas(bitmap)
            val paint = Paint(Paint.DITHER_FLAG)
            paint.shader = topShade(h.toFloat())
            canvas.drawRect(0f, 0f, w.toFloat(), h * .25f, paint)
            paint.shader = bottomShade(h.toFloat())
            canvas.drawRect(0f, h * .48f, w.toFloat(), h.toFloat(), paint)
            return bitmap
        }
    }

    /** The launcher may stop drawing behind the scene once the opening fade is complete. */
    var onCovered: ((Boolean) -> Unit)? = null
    val rootOverlay: FrameLayout
    var isOpen: Boolean = false
        private set

    private val handler = Handler(Looper.getMainLooper())
    private val prefs by lazy { context.applicationContext.getSharedPreferences(PREFS_UI, Context.MODE_PRIVATE) }
    private val secFmt = SimpleDateFormat("ss", Locale("ru", "RU"))
    private val hmFmt = SimpleDateFormat("HH:mm", Locale("ru", "RU"))
    private val fullDateFmt = SimpleDateFormat("EEEE, d MMMM", Locale("ru", "RU"))

    private lateinit var videoBackground: VideoBackdropView
    private lateinit var fadeCurtain: View
    private lateinit var ivPhotoA: ImageView
    private lateinit var ivPhotoB: ImageView
    private lateinit var atmosphereView: ScreensaverAtmosphereView

    private lateinit var hudContainer: FrameLayout
    private lateinit var scenePillBox: LinearLayout
    private lateinit var tvSceneTitle: TextView
    private lateinit var tvSceneSub: TextView
    private val sceneDots = ArrayList<View>()
    private lateinit var assistantPill: LinearLayout
    private lateinit var tvAssistantPill: TextView

    private lateinit var clockCluster: LinearLayout
    private lateinit var tvBigClock: TextView
    private lateinit var tvClockSec: TextView
    private lateinit var tvDateBadge: TextView
    private lateinit var weatherPill: TextView

    private lateinit var musicCard: LinearLayout
    private lateinit var albumAuraView: View
    private lateinit var ivMusicCover: ImageView
    private lateinit var tvMusicBadge: TextView
    private lateinit var spectrumView: ScreensaverSpectrumView
    private lateinit var tvMusicTitle: TextView
    private lateinit var tvMusicArtist: TextView
    private lateinit var pbMusic: ProgressBar
    private lateinit var tvMusicTime: TextView
    private lateinit var idleCuePill: TextView

    private var currentScene: ScreensaverScenes.SceneSpec = ScreensaverScenes.SCENES.first()
    private var activePhotoSlotA = true
    // Only the UI thread touches the two-entry LRU. Decode one photo at a time,
    // skip superseded requests in the queue, and retire the worker between uses.
    private val loadedBitmaps = LinkedHashMap<Int, Bitmap>(3, .75f, true)
    private val photoDecoder = ThreadPoolExecutor(
        0, 1, 10L, TimeUnit.SECONDS, LinkedBlockingQueue<Runnable>(),
        ThreadFactory { task -> Thread(task, "SaverPhotoDecode") }
    )
    @Volatile private var photoGeneration = 0L
    private var albumAccentColor: Int = UiTokens.ACCENT
    private var lastAccentCoverBitmap: Bitmap? = null
    private var curtainFallbackRunnable: Runnable? = null
    private var customWeatherOverride: String? = null
    private var musicVisible = false
    private var burnInStep = 0
    private var lastWeatherFetchMs = 0L

    private val orbStateListener = LiveOrbState.StateListener {
        if (isOpen) {
            refreshLiveClockTelemetry()
        }
    }

    private val burnInDriftRunnable = object : Runnable {
        override fun run() {
            if (!isOpen) return
            burnInStep = (burnInStep + 1) % 8
            val angle = burnInStep * (PI.toFloat() / 4f)
            val dx = cos(angle) * dp(7).toFloat()
            val dy = sin(angle) * dp(5).toFloat()
            hudContainer.animate()
                .translationX(dx)
                .translationY(dy)
                .setDuration(4200L)
                .setInterpolator(MotionPrefs.easeInOutCurve)
                .start()
            handler.postDelayed(this, 18_000L)
        }
    }

    private val oneSecondTick = object : Runnable {
        override fun run() {
            if (!isOpen) return
            refreshLiveClockTelemetry()
            handler.postDelayed(this, 1000L)
        }
    }

    private val autoCycleRunnable = object : Runnable {
        override fun run() {
            if (!isOpen) return
            if (getScenePreference() == ScreensaverScenes.SCENE_AUTO) {
                switchScene(ScreensaverScenes.stepVisualScene(currentScene.id, +1), saveChoice = false)
            }
            handler.postDelayed(this, AUTO_CYCLE_MS)
        }
    }

    private val dimChromeRunnable = Runnable {
        if (!isOpen) return@Runnable
        scenePillBox.animate().alpha(0.32f).setDuration(900L).start()
        idleCuePill.animate().alpha(0.24f).setDuration(900L).start()
    }

    init {
        rootOverlay = buildUi()
    }

    private fun dp(v: Int): Int = SpatialUiKit.dp(context, v)

    private fun getScenePreference(): String =
        ScreensaverScenes.normalizePreference(prefs.getString(ScreensaverScenes.PREF_KEY_SCENE, ScreensaverScenes.SCENE_AUTO))

    private fun buildUi(): FrameLayout {
        val root = FrameLayout(context).apply {
            visibility = View.GONE
            alpha = 0f
            elevation = dp(38).toFloat()
            outlineProvider = null
            isClickable = true
            isFocusable = true
            isFocusableInTouchMode = true
            SpatialUiKit.disableSystemHighlight(this)
            setBackgroundColor(Color.parseColor("#02040A"))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
            setOnClickListener {
                if (isOpen) onDismissRequested()
            }
        }

        // The root already paints the fallback behind photos. Video uses a transparent root.
        videoBackground = VideoBackdropView(context).apply {
            visibility = View.GONE
        }
        root.addView(videoBackground, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.MATCH_PARENT
        ))

        // Layer 1: Dual Ken Burns Photo Crossfade Views (avoid permanent 4K GPU FBOs when hidden)
        ivPhotoA = ImageView(context).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            alpha = 0f
            visibility = View.GONE
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        ivPhotoB = ImageView(context).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            alpha = 0f
            visibility = View.GONE
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        root.addView(ivPhotoA)
        root.addView(ivPhotoB)

        fadeCurtain = View(context).apply {
            setBackgroundColor(Color.BLACK)
            visibility = View.GONE
            alpha = 1f
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        root.addView(fadeCurtain)

        videoBackground.onFirstFrameReady = {
            cancelCurtainFallback()
            if (isOpen && videoResForScene(currentScene.id) != null && fadeCurtain.visibility == View.VISIBLE) {
                fadeCurtain.animate().cancel()
                fadeCurtain.animate()
                    .alpha(0f)
                    .setDuration(MotionPrefs.dur(context, 380L))
                    .setInterpolator(MotionPrefs.easeOutCurve)
                    .withEndAction {
                        if (isOpen) fadeCurtain.visibility = View.GONE
                    }
                    .start()
            }
        }
        videoBackground.onPlaybackError = {
            if (isOpen && videoResForScene(currentScene.id) != null) {
                val fallbackRes = if (currentScene.id == ScreensaverScenes.SCENE_FIREPLACE) {
                    R.drawable.saver_dolomites
                } else {
                    R.drawable.saver_aurora
                }
                showStaticScenicPhoto(fallbackRes, immediate = false)
            }
        }

        // Layer 2: 60fps Atmospheric Light, Particles, Cinema Vignette & Audio Pulsar Renderer
        atmosphereView = ScreensaverAtmosphereView(context, ::applyMotionFrame)
        root.addView(atmosphereView, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.MATCH_PARENT
        ))

        // Layer 3: Asymmetric Spatial Cinema HUD (inside Burn-in Drift Container)
        hudContainer = FrameLayout(context).apply {
            clipChildren = false
            clipToPadding = false
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        root.addView(hudContainer)

        // Top-Left: Subtle Assistant Live Status Whisper Pill
        assistantPill = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            visibility = View.GONE
            setPadding(dp(14), dp(7), dp(14), dp(7))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#88141515"))
                setStroke(dp(1), UiTokens.BORDER)
                cornerRadius = dp(999).toFloat()
            }
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.START
            ).apply {
                leftMargin = dp(48)
                topMargin = dp(34)
            }
        }
        tvAssistantPill = TextView(context).apply {
            text = ""
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 13f
            typeface = mediumTypeface
            letterSpacing = 0.03f
        }
        assistantPill.addView(tvAssistantPill)
        hudContainer.addView(assistantPill)

        // Top-Right: Scenic World Capsule + Pagination Dots
        scenePillBox = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.END
            setPadding(dp(16), dp(10), dp(16), dp(10))
            background = GradientDrawable(
                GradientDrawable.Orientation.TL_BR,
                intArrayOf(Color.parseColor("#60141515"), Color.parseColor("#2A050A14"))
            ).apply {
                cornerRadius = dp(18).toFloat()
                setStroke(dp(1), Color.parseColor("#34FFFFFF"))
            }
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.END
            ).apply {
                rightMargin = dp(48)
                topMargin = dp(32)
            }
        }
        tvSceneTitle = TextView(context).apply {
            SpriteIcons.setBadge(this, R.drawable.ic_sp_sparkle, "Северное сияние", 14, 6)
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 13.5f
            typeface = Typeface.DEFAULT_BOLD
            letterSpacing = 0.04f
            gravity = Gravity.END
        }
        tvSceneSub = TextView(context).apply {
            text = SpriteIcons.makeInlineText(
                context,
                listOf(R.drawable.ic_sp_arrow_left to " ", R.drawable.ic_sp_arrow_right to " Сменить мир"),
                12
            )
            setTextColor(Color.parseColor("#99CBD5E1"))
            textSize = 11f
            typeface = mediumTypeface
            gravity = Gravity.END
            setPadding(0, dp(2), 0, dp(6))
        }
        val dotsRow = LinearLayout(context).apply {
            // Allow the active indicator to grow on all four sides.
            setPadding(dp(2), dp(2), dp(2), dp(2))
            clipToPadding = false
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END or Gravity.CENTER_VERTICAL
        }
        ScreensaverScenes.SCENES.forEachIndexed { idx, _ ->
            val dot = View(context).apply {
                layoutParams = LinearLayout.LayoutParams(dp(6), dp(6)).apply {
                    if (idx > 0) leftMargin = dp(6)
                }
                background = GradientDrawable().apply {
                    shape = GradientDrawable.OVAL
                    setColor(Color.parseColor("#66FFFFFF"))
                }
            }
            sceneDots.add(dot)
            dotsRow.addView(dot)
        }
        scenePillBox.addView(tvSceneTitle)
        scenePillBox.addView(tvSceneSub)
        scenePillBox.addView(dotsRow)
        hudContainer.addView(scenePillBox)

        // Bottom-Left: Editorial StandBy Timepiece + Frosted Date & Weather Capsules
        clockCluster = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.START
            clipChildren = false
            clipToPadding = false
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM or Gravity.START
            ).apply {
                leftMargin = dp(44)
                bottomMargin = dp(40)
            }
        }

        val clockBaselineRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.BOTTOM
            isBaselineAligned = false
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        }
        tvBigClock = TextView(context).apply {
            text = "00:00"
            setTextColor(Color.parseColor("#FAFFFFFF"))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 108f)
            typeface = mediumTypeface
            fontFeatureSettings = "tnum"
            letterSpacing = -0.02f
            isSingleLine = true
            maxLines = 1
            includeFontPadding = true
            // The hours and blurred shadow change once a minute. Keep the seconds
            // outside this small layer and leave room for the shadow at both edges.
            val inset = dp(18)
            setShadowLayer(inset.toFloat(), 0f, dp(4).toFloat(), Color.parseColor("#8C000000"))
            setPadding(inset, 0, inset, 0)
            setLayerType(View.LAYER_TYPE_HARDWARE, null)
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                leftMargin = -inset
                rightMargin = -inset
            }
        }
        tvClockSec = TextView(context).apply {
            text = "00"
            setTextColor(Color.parseColor("#DBE2E8F0"))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 21f)
            typeface = mediumTypeface
            fontFeatureSettings = "tnum"
            letterSpacing = 0.03f
            isSingleLine = true
            maxLines = 1
            gravity = Gravity.CENTER
            minWidth = dp(52)
            setPadding(dp(11), dp(5), dp(11), dp(5))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#60141515"))
                setStroke(dp(1), Color.parseColor("#3BFFFFFF"))
                cornerRadius = dp(999).toFloat()
            }
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                leftMargin = dp(10)
                bottomMargin = dp(22)
            }
        }
        clockBaselineRow.addView(tvBigClock)
        clockBaselineRow.addView(tvClockSec)
        clockCluster.addView(clockBaselineRow)

        val metaPillsRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = dp(4)
            }
        }
        tvDateBadge = TextView(context).apply {
            text = ""
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 12f
            typeface = Typeface.DEFAULT_BOLD
            letterSpacing = 0.06f
            setPadding(dp(14), dp(7), dp(14), dp(7))
            background = GradientDrawable(
                GradientDrawable.Orientation.TL_BR,
                intArrayOf(Color.parseColor("#78141515"), Color.parseColor("#38060B16"))
            ).apply {
                cornerRadius = dp(999).toFloat()
                setStroke(dp(1), Color.parseColor("#3BFFFFFF"))
            }
        }
        weatherPill = TextView(context).apply {
            text = ""
            visibility = View.GONE
            setTextColor(UiTokens.TEXT_PRIMARY)
            textSize = 12f
            typeface = mediumTypeface
            letterSpacing = 0.02f
            isSingleLine = true
            maxLines = 1
            setPadding(dp(14), dp(7), dp(14), dp(7))
            background = GradientDrawable(
                GradientDrawable.Orientation.TL_BR,
                intArrayOf(Color.parseColor("#88141515"), Color.parseColor("#60141515"))
            ).apply {
                cornerRadius = dp(999).toFloat()
                setStroke(dp(1), UiTokens.BORDER)
            }
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                leftMargin = dp(8)
            }
        }
        metaPillsRow.addView(tvDateBadge)
        metaPillsRow.addView(weatherPill)
        clockCluster.addView(metaPillsRow)
        hudContainer.addView(clockCluster)

        // Bottom-Right: Adaptive Album-Glow Liquid Glass Now Playing Card (sized to keep generous clearance from clock/weather pills)
        musicCard = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            visibility = View.GONE
            clipChildren = false
            clipToPadding = false
            setPadding(dp(13), dp(12), dp(16), dp(12))
            elevation = dp(18).toFloat()
            layoutParams = FrameLayout.LayoutParams(
                dp(432),
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM or Gravity.END
            ).apply {
                rightMargin = dp(44)
                bottomMargin = dp(40)
            }
        }

        val artHost = FrameLayout(context).apply {
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(dp(74), dp(74)).apply {
                marginEnd = dp(14)
            }
        }
        albumAuraView = View(context).apply {
            layoutParams = FrameLayout.LayoutParams(dp(96), dp(96), Gravity.CENTER)
        }
        val coverWrap = FrameLayout(context).apply {
            clipToOutline = true
            outlineProvider = object : ViewOutlineProvider() {
                override fun getOutline(view: View, outline: android.graphics.Outline) {
                    outline.setRoundRect(0, 0, view.width, view.height, dp(14).toFloat())
                }
            }
            layoutParams = FrameLayout.LayoutParams(dp(72), dp(72), Gravity.CENTER)
        }
        ivMusicCover = ImageView(context).apply {
            setSpriteDrawable(R.drawable.sprite_ym_emblem)
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        val coverRim = View(context).apply {
            background = GradientDrawable().apply {
                setColor(Color.TRANSPARENT)
                setStroke(dp(1), Color.parseColor("#66FFFFFF"))
                cornerRadius = dp(14).toFloat()
            }
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        coverWrap.addView(ivMusicCover)
        coverWrap.addView(coverRim)
        artHost.addView(albumAuraView)
        artHost.addView(coverWrap)
        musicCard.addView(artHost)

        val metaCol = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val badgeRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        tvMusicBadge = TextView(context).apply {
            SpriteIcons.setBadge(this, R.drawable.ic_sp_dot_ok, "ЯНДЕКС МУЗЫКА", 10, 6)
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 10f
            typeface = Typeface.DEFAULT_BOLD
            letterSpacing = 0.05f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        spectrumView = ScreensaverSpectrumView(context).apply {
            layoutParams = LinearLayout.LayoutParams(dp(44), dp(13)).apply {
                marginEnd = dp(8)
            }
        }
        tvMusicTime = TextView(context).apply {
            text = ""
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 10.5f
            fontFeatureSettings = "tnum"
        }
        badgeRow.addView(tvMusicBadge)
        badgeRow.addView(spectrumView)
        badgeRow.addView(tvMusicTime)

        tvMusicTitle = TextView(context).apply {
            text = ""
            setTextColor(Color.parseColor("#FFFFFF"))
            textSize = 18f
            typeface = Typeface.DEFAULT_BOLD
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.MARQUEE
            marqueeRepeatLimit = -1
            isSelected = true
            setPadding(0, dp(2), 0, dp(1))
        }
        tvMusicArtist = TextView(context).apply {
            text = ""
            setTextColor(UiTokens.TEXT_SECONDARY)
            textSize = 12.5f
            typeface = mediumTypeface
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, 0, 0, dp(7))
        }
        pbMusic = ProgressBar(context, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 1000
            progress = 0
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(4))
        }
        metaCol.addView(badgeRow)
        metaCol.addView(tvMusicTitle)
        metaCol.addView(tvMusicArtist)
        metaCol.addView(pbMusic)
        musicCard.addView(metaCol)
        hudContainer.addView(musicCard)

        // Subtle Footer Cue (Bottom-Right when idle)
        idleCuePill = TextView(context).apply {
            text = SpriteIcons.makeInlineText(
                context,
                listOf(
                    R.drawable.ic_sp_arrow_left to " ",
                    R.drawable.ic_sp_arrow_right to " Сменить сцену  ·  Любая другая клавиша — выход"
                ),
                12
            )
            setTextColor(Color.parseColor("#CBE2E8F0"))
            textSize = 11.5f
            typeface = mediumTypeface
            letterSpacing = 0.04f
            setPadding(dp(14), dp(6), dp(14), dp(6))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#38060B16"))
                setStroke(dp(1), Color.parseColor("#24FFFFFF"))
                cornerRadius = dp(999).toFloat()
            }
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM or Gravity.END
            ).apply {
                rightMargin = dp(44)
                bottomMargin = dp(40)
            }
        }
        hudContainer.addView(idleCuePill)

        styleMusicCard(albumAccentColor)
        return root
    }

    private fun styleMusicCard(accent: Int) {
        val r = Color.red(accent)
        val g = Color.green(accent)
        val b = Color.blue(accent)
        val tintTop = Color.argb(176, 8 + (r * 0.09f).toInt(), 12 + (g * 0.09f).toInt(), 24 + (b * 0.11f).toInt())
        val tintBot = Color.argb(198, 5 + (r * 0.05f).toInt(), 8 + (g * 0.05f).toInt(), 16 + (b * 0.06f).toInt())
        val rimColor = Color.argb(145, min(255, 110 + (r * 0.55f).toInt()), min(255, 120 + (g * 0.55f).toInt()), min(255, 140 + (b * 0.55f).toInt()))

        musicCard.background = GradientDrawable(
            GradientDrawable.Orientation.TL_BR,
            intArrayOf(tintTop, tintBot)
        ).apply {
            cornerRadius = dp(24).toFloat()
            setStroke(dp(1), rimColor)
        }

        val glowCenter = Color.argb(135, r, g, b)
        val glowEdge = Color.argb(0, r, g, b)
        albumAuraView.background = GradientDrawable(
            GradientDrawable.Orientation.TOP_BOTTOM,
            intArrayOf(glowCenter, glowEdge)
        ).apply {
            gradientType = GradientDrawable.RADIAL_GRADIENT
            gradientRadius = dp(52).toFloat()
            setColors(intArrayOf(glowCenter, Color.argb(55, r, g, b), glowEdge))
        }

        val radiusPx = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, 4f, context.resources.displayMetrics)
        val track = GradientDrawable().apply {
            setColor(Color.parseColor("#2AFFFFFF"))
            cornerRadius = radiusPx
        }
        val fill = GradientDrawable(
            GradientDrawable.Orientation.LEFT_RIGHT,
            intArrayOf(Color.argb(255, min(255, r + 45), min(255, g + 45), min(255, b + 45)), Color.parseColor("#FDE68A"))
        ).apply {
            cornerRadius = radiusPx
        }
        pbMusic.progressDrawable = LayerDrawable(arrayOf(track, ClipDrawable(fill, Gravity.START, ClipDrawable.HORIZONTAL))).apply {
            setId(0, android.R.id.background)
            setId(1, android.R.id.progress)
        }
    }

    fun open() {
        if (isOpen) return
        isOpen = true

        AnimatedSpriteHelper.setExclusiveVisibleRoot(rootOverlay)
        rootOverlay.setBackgroundColor(0xFF02040A.toInt())
        cancelCurtainFallback()
        rootOverlay.animate().cancel()
        ivPhotoA.animate().cancel()
        ivPhotoB.animate().cancel()
        fadeCurtain.animate().cancel()
        fadeCurtain.visibility = View.GONE
        fadeCurtain.alpha = 1f

        val pref = getScenePreference()
        val startScene = if (pref == ScreensaverScenes.SCENE_AUTO) {
            val savedLast = prefs.getString("screensaver_last_auto_id", null)
            ScreensaverScenes.stepVisualScene(savedLast, +1).also {
                prefs.edit().putString("screensaver_last_auto_id", it.id).apply()
            }
        } else {
            ScreensaverScenes.findScene(pref)
        }

        applySceneVisuals(startScene, immediate = true)
        refreshLiveClockTelemetry()
        syncIdleCueVisibility()

        rootOverlay.visibility = View.VISIBLE
        rootOverlay.alpha = 0f
        rootOverlay.scaleX = 1.035f
        rootOverlay.scaleY = 1.035f
        rootOverlay.animate()
            .alpha(1f)
            .scaleX(1f)
            .scaleY(1f)
            .setDuration(MotionPrefs.dur(context, 360L))
            .setInterpolator(MotionPrefs.easeOutCurve)
            .withEndAction {
                if (isOpen) {
                    onCovered?.invoke(true)
                    AnimatedSpriteHelper.syncAll()
                }
            }
            .start()

        atmosphereView.setScene(startScene)
        atmosphereView.setRunning(true)

        LiveOrbState.addListener(orbStateListener)
        fetchSilentWeatherIfNeeded()
        handler.removeCallbacks(oneSecondTick)
        handler.post(oneSecondTick)
        handler.removeCallbacks(autoCycleRunnable)
        handler.postDelayed(autoCycleRunnable, AUTO_CYCLE_MS)
        handler.removeCallbacks(burnInDriftRunnable)
        handler.postDelayed(burnInDriftRunnable, 12_000L)
        bumpSceneChromeReveal()

        rootOverlay.post {
            if (isOpen) rootOverlay.requestFocus()
        }
    }

    fun close(immediate: Boolean = false) {
        if (!isOpen && rootOverlay.visibility != View.VISIBLE) return
        isOpen = false
        photoGeneration++
        onCovered?.invoke(false)
        LiveOrbState.removeListener(orbStateListener)
        AnimatedSpriteHelper.setExclusiveVisibleRoot(null)
        handler.removeCallbacks(oneSecondTick)
        handler.removeCallbacks(autoCycleRunnable)
        handler.removeCallbacks(dimChromeRunnable)
        handler.removeCallbacks(burnInDriftRunnable)
        hudContainer.animate().cancel()
        hudContainer.translationX = 0f
        hudContainer.translationY = 0f
        cancelCurtainFallback()
        rootOverlay.animate().cancel()
        ivPhotoA.animate().cancel()
        ivPhotoB.animate().cancel()
        fadeCurtain.animate().cancel()
        fadeCurtain.visibility = View.GONE
        videoBackground.setRunning(false)
        atmosphereView.setRunning(false)

        val releaseScenicMemory = {
            ivPhotoA.animate().cancel()
            ivPhotoB.animate().cancel()
            ivPhotoA.setImageDrawable(null)
            ivPhotoB.setImageDrawable(null)
            ivPhotoA.visibility = View.GONE
            ivPhotoB.visibility = View.GONE
            lastAccentCoverBitmap = null
            loadedBitmaps.clear()
        }

        if (immediate) {
            releaseScenicMemory()
            rootOverlay.visibility = View.GONE
            rootOverlay.alpha = 0f
            rootOverlay.scaleX = 1f
            rootOverlay.scaleY = 1f
            return
        }

        rootOverlay.animate()
            .alpha(0f)
            .scaleX(1.025f)
            .scaleY(1.025f)
            .setDuration(MotionPrefs.dur(context, 260L))
            .setInterpolator(MotionPrefs.easeOutCurve)
            .withEndAction {
                if (!isOpen) {
                    releaseScenicMemory()
                    rootOverlay.visibility = View.GONE
                    rootOverlay.scaleX = 1f
                    rootOverlay.scaleY = 1f
                }
            }
            .start()
    }

    private fun switchScene(next: ScreensaverScenes.SceneSpec, saveChoice: Boolean) {
        if (!isOpen) return
        if (saveChoice) {
            prefs.edit().putString(ScreensaverScenes.PREF_KEY_SCENE, next.id).apply()
        } else {
            prefs.edit().putString("screensaver_last_auto_id", next.id).apply()
        }
        applySceneVisuals(next, immediate = false)
        atmosphereView.setScene(next)
        bumpSceneChromeReveal()
    }

    private fun videoResForScene(sceneId: String): Int? = when (sceneId) {
        ScreensaverScenes.SCENE_PLANET_EARTH -> R.raw.saver_earth
        ScreensaverScenes.SCENE_FIREPLACE -> R.raw.saver_fireplace
        else -> null
    }

    private fun cancelCurtainFallback() {
        curtainFallbackRunnable?.let { fadeCurtain.removeCallbacks(it) }
        curtainFallbackRunnable = null
    }

    private fun raiseVideoCurtain() {
        cancelCurtainFallback()
        fadeCurtain.animate().cancel()
        fadeCurtain.alpha = 1f
        fadeCurtain.visibility = View.VISIBLE
        val r = Runnable {
            curtainFallbackRunnable = null
            if (isOpen && videoResForScene(currentScene.id) != null && fadeCurtain.visibility == View.VISIBLE) {
                videoBackground.onFirstFrameReady?.invoke()
            }
        }
        curtainFallbackRunnable = r
        fadeCurtain.postDelayed(r, 520L)
    }

    private fun showStaticScenicPhoto(resId: Int, immediate: Boolean) {
        loadedBitmaps[resId]?.takeUnless { it.isRecycled }?.let {
            showStaticScenicBitmap(it, immediate, shaded = true)
            return
        }

        // Do not touch the previous view until the new photo is ready. ImageViews
        // may still hold the evicted bitmap during a crossfade, so never recycle it.
        if (loadedBitmaps.size >= 2) loadedBitmaps.remove(loadedBitmaps.keys.first())
        val generation = photoGeneration
        val app = context.applicationContext
        val targetW = context.resources.displayMetrics.widthPixels.coerceIn(1280, 1920)
        val targetH = targetW * 9 / 16
        photoDecoder.execute {
            if (generation != photoGeneration) return@execute
            val bitmap = try {
                scenicBitmap(app, resId, targetW, targetH)
            } catch (_: OutOfMemoryError) {
                null
            } catch (_: RuntimeException) {
                null
            } ?: return@execute
            if (generation != photoGeneration) return@execute
            bitmap.prepareToDraw()
            handler.post {
                if (!isOpen || generation != photoGeneration) return@post
                loadedBitmaps[resId] = bitmap
                showStaticScenicBitmap(bitmap, immediate && rootOverlay.alpha < .5f, shaded = true)
            }
        }
    }

    private fun applySceneVisuals(scene: ScreensaverScenes.SceneSpec, immediate: Boolean) {
        photoGeneration++
        currentScene = scene
        val pref = getScenePreference()
        val autoSuffix = if (pref == ScreensaverScenes.SCENE_AUTO) " · Авто" else ""
        SpriteIcons.setBadge(tvSceneTitle, R.drawable.ic_sp_sparkle, "${scene.title}$autoSuffix", 14, 6)
        tvSceneSub.text = scene.subtitle

        sceneDots.forEachIndexed { idx, dot ->
            val selected = ScreensaverScenes.SCENES.getOrNull(idx)?.id == scene.id
            (dot.background as? GradientDrawable)?.setColor(
                if (selected) Color.parseColor(scene.accentHex) else Color.parseColor("#4DFFFFFF")
            )
            dot.scaleX = if (selected) 1.35f else 1f
            dot.scaleY = if (selected) 1.35f else 1f
        }

        val resId = when (scene.id) {
            ScreensaverScenes.SCENE_AURORA -> R.drawable.saver_aurora
            ScreensaverScenes.SCENE_BIOLUMINESCENT -> R.drawable.saver_bioluminescent
            ScreensaverScenes.SCENE_DOLOMITES -> R.drawable.saver_dolomites
            ScreensaverScenes.SCENE_MIST_FOREST -> R.drawable.saver_forest
            else -> R.drawable.saver_aurora
        }

        val videoRes = videoResForScene(scene.id)
        if (videoRes != null) {
            cancelCurtainFallback()
            ivPhotoA.animate().cancel()
            ivPhotoB.animate().cancel()
            rootOverlay.setBackgroundColor(Color.TRANSPARENT)
            ivPhotoA.animate().alpha(0f).setDuration(if (immediate) 0L else 650L).withEndAction {
                if (videoResForScene(currentScene.id) != null) ivPhotoA.visibility = View.GONE
            }.start()
            ivPhotoB.animate().alpha(0f).setDuration(if (immediate) 0L else 650L).withEndAction {
                if (videoResForScene(currentScene.id) != null) ivPhotoB.visibility = View.GONE
            }.start()

            raiseVideoCurtain()
            atmosphereView.setPhotoVisible(false)
            videoBackground.setVideoRes(videoRes)
            videoBackground.setRunning(true)
            return
        }

        // Non-video scene: release hardware video decoder so GPU memory stays clean
        if (scene.id == ScreensaverScenes.SCENE_CUSTOM) {
            val existing = LiquidGlassKit.customScreensaverBitmap
            if (existing != null && !existing.isRecycled) {
                showStaticScenicBitmap(existing, immediate)
            } else {
                showStaticScenicPhoto(resId, immediate)
            }
            val generation = photoGeneration
            Thread {
                val changed = LiquidGlassKit.syncCustomBackgroundFromDaemon(context)
                if (changed) MainActivity.refreshWallpaperFromService()
                val fresh = LiquidGlassKit.customScreensaverBitmap
                if (fresh != null && !fresh.isRecycled && (changed || existing == null)) {
                    handler.post {
                        if (isOpen && generation == photoGeneration && !fresh.isRecycled) {
                            // A downloaded image wins even if its fallback is still decoding.
                            photoGeneration++
                            showStaticScenicBitmap(fresh, immediate = false)
                        }
                    }
                }
            }.start()
            return
        }
        showStaticScenicPhoto(resId, immediate)
    }

    private fun showStaticScenicBitmap(bmp: Bitmap, immediate: Boolean, shaded: Boolean = false) {
        cancelCurtainFallback()
        ivPhotoA.animate().cancel()
        ivPhotoB.animate().cancel()
        fadeCurtain.animate().cancel()
        videoBackground.setRunning(false)
        fadeCurtain.visibility = View.GONE
        fadeCurtain.alpha = 1f
        rootOverlay.setBackgroundColor(Color.parseColor("#02040A"))

        val showView = if (activePhotoSlotA) ivPhotoA else ivPhotoB
        val hideView = if (activePhotoSlotA) ivPhotoB else ivPhotoA
        activePhotoSlotA = !activePhotoSlotA

        atmosphereView.setPhotoVisible(true, shaded)
        showView.setImageBitmap(bmp)
        showView.visibility = View.VISIBLE
        // Keep the solid fallback only while neither layer covers the screen.
        fun covered() {
            if (isOpen && showView.visibility == View.VISIBLE && !bmp.hasAlpha()) {
                rootOverlay.background = null
            }
        }
        if (immediate) {
            showView.alpha = 1f
            hideView.alpha = 0f
            hideView.visibility = View.GONE
            hideView.setImageDrawable(null)
            covered()
        } else {
            showView.alpha = 0f
            showView.animate().alpha(1f).setDuration(850L).setInterpolator(MotionPrefs.easeInOutCurve)
                .withEndAction { covered() }.start()
            hideView.animate().alpha(0f).setDuration(850L).withEndAction {
                if (hideView.alpha <= 0.02f) {
                    hideView.visibility = View.GONE
                    hideView.setImageDrawable(null)
                }
            }.start()
        }
    }

    private fun applyMotionFrame(
        frameTimeSec: Float,
        kenScale: Float,
        kenPanX: Float,
        kenPanY: Float
    ) {
        if (!isOpen) return

        // A slow zoom can dip below the overscan needed by the current pan,
        // especially on high-density 720p TVs. Never expose a strip at the edge.
        val w = rootOverlay.width
        val h = rootOverlay.height
        val scale = if (w == 0 || h == 0) kenScale else max(kenScale, 1f + 2f * max(
            (kotlin.math.abs(kenPanX) + 1f) / w,
            (kotlin.math.abs(kenPanY) + 1f) / h
        ))
        if (ivPhotoA.visibility == View.VISIBLE) {
            ivPhotoA.scaleX = scale
            ivPhotoA.scaleY = scale
            ivPhotoA.translationX = kenPanX
            ivPhotoA.translationY = kenPanY
        }
        if (ivPhotoB.visibility == View.VISIBLE) {
            ivPhotoB.scaleX = scale + 0.01f
            ivPhotoB.scaleY = scale + 0.01f
            ivPhotoB.translationX = -kenPanX * 0.7f
            ivPhotoB.translationY = -kenPanY * 0.7f
        }

        if (musicVisible) {
            spectrumView.invalidate()
            val pulse = 1.0f + LiveOrbState.musicBass * 0.16f + 0.03f * sin(frameTimeSec * 2.1f)
            albumAuraView.scaleX = pulse
            albumAuraView.scaleY = pulse
        }
    }

    private fun bumpSceneChromeReveal() {
        handler.removeCallbacks(dimChromeRunnable)
        scenePillBox.animate().cancel()
        idleCuePill.animate().cancel()
        scenePillBox.alpha = 1f
        if (!musicVisible) {
            idleCuePill.alpha = 0.88f
        }
        handler.postDelayed(dimChromeRunnable, 4200L)
    }

    private fun syncIdleCueVisibility() {
        idleCuePill.visibility = if (musicVisible) View.GONE else View.VISIBLE
    }

    fun handleKeyEvent(event: KeyEvent): Boolean {
        if (!isOpen) return false
        when (event.keyCode) {
            KeyEvent.KEYCODE_VOLUME_UP,
            KeyEvent.KEYCODE_VOLUME_DOWN,
            KeyEvent.KEYCODE_VOLUME_MUTE,
            KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE,
            KeyEvent.KEYCODE_MEDIA_PLAY,
            KeyEvent.KEYCODE_MEDIA_PAUSE,
            KeyEvent.KEYCODE_MEDIA_NEXT,
            KeyEvent.KEYCODE_MEDIA_PREVIOUS,
            KeyEvent.KEYCODE_MEDIA_STOP -> return false

            KeyEvent.KEYCODE_DPAD_LEFT -> {
                if (event.action == KeyEvent.ACTION_DOWN) {
                    switchScene(ScreensaverScenes.stepVisualScene(currentScene.id, -1), saveChoice = true)
                }
                return true
            }
            KeyEvent.KEYCODE_DPAD_RIGHT -> {
                if (event.action == KeyEvent.ACTION_DOWN) {
                    switchScene(ScreensaverScenes.stepVisualScene(currentScene.id, +1), saveChoice = true)
                }
                return true
            }
        }
        if (event.action == KeyEvent.ACTION_DOWN) {
            onDismissRequested()
        }
        return true
    }

    fun updateClockAndWeather(
        @Suppress("UNUSED_PARAMETER") timeText: String,
        @Suppress("UNUSED_PARAMETER") dateText: String,
        weatherSummary: String?
    ) {
        // Always format HH:mm, :ss and date atomically from live Date() to prevent 10s HH:mm/:ss desync.
        customWeatherOverride = weatherSummary?.ifBlank { null }
        refreshLiveClockTelemetry()
    }

    private fun fetchSilentWeatherIfNeeded() {
        val nowMs = SystemClock.elapsedRealtime()
        if (LiveOrbState.weatherValid || (nowMs - lastWeatherFetchMs) < 120_000L) return
        lastWeatherFetchMs = nowMs
        thread(name = "SaverWeatherSync", isDaemon = true) {
            try {
                val conn = (URL("http://127.0.0.1:8080/api/weather?silent=1").openConnection() as HttpURLConnection).apply {
                    connectTimeout = 2500
                    readTimeout = 3500
                }
                if (conn.responseCode == 200) {
                    val txt = conn.inputStream.bufferedReader().use { it.readText() }
                    val j = org.json.JSONObject(txt)
                    val cur = j.optJSONObject("current") ?: j
                    val temp = if (cur.has("tempNum")) cur.optInt("tempNum", Int.MIN_VALUE) else cur.optInt("tempC", Int.MIN_VALUE)
                    if (temp != Int.MIN_VALUE) {
                        val cond = cur.optString("conditionCode", "").ifBlank { cur.optString("condition", "clear") }
                        val desc = cur.optString("condition", "").ifBlank { cur.optString("conditionText", "") }
                        val city = j.optString("city", cur.optString("city", ""))
                        LiveOrbState.updateWeather(true, temp, cond, desc, city)
                    }
                }
                conn.disconnect()
            } catch (_: Throwable) {}
        }
    }

    private fun refreshLiveClockTelemetry() {
        val tz = TimeZone.getDefault()
        if (hmFmt.timeZone != tz) {
            hmFmt.timeZone = tz
            secFmt.timeZone = tz
            fullDateFmt.timeZone = tz
        }
        val now = Date()
        val hm = hmFmt.format(now)
        if (tvBigClock.text?.toString() != hm) tvBigClock.text = hm
        val ss = secFmt.format(now)
        if (tvClockSec.text?.toString() != ss) tvClockSec.text = ss

        val dateFormatted = fullDateFmt.format(now).uppercase(Locale("ru", "RU"))
        if (tvDateBadge.text?.toString() != dateFormatted) tvDateBadge.text = dateFormatted

        val weatherTxt = customWeatherOverride ?: ScreensaverScenes.formatWeatherPill(
            LiveOrbState.weatherValid,
            LiveOrbState.weatherTemp,
            LiveOrbState.weatherCondition,
            LiveOrbState.weatherConditionText,
            LiveOrbState.weatherCity
        )
        if (!weatherTxt.isNullOrBlank()) {
            val wRes = SpriteIcons.weatherDrawableRes(LiveOrbState.weatherCondition)
            if (weatherPill.text?.toString() != weatherTxt || weatherPill.tag != wRes) {
                weatherPill.tag = wRes
                SpriteIcons.setBadge(weatherPill, wRes, weatherTxt, 17, 7)
            }
            if (weatherPill.visibility != View.VISIBLE) weatherPill.visibility = View.VISIBLE
        } else {
            if (weatherPill.visibility != View.GONE) weatherPill.visibility = View.GONE
        }

        val astState = LiveOrbState.assistantState
        if (astState in setOf("connecting", "listening", "thinking", "speaking")) {
            val (icoRes, label) = when (astState) {
                "listening" -> R.drawable.ic_hw_mic_on to "${LiveOrbState.effectiveName()} слушает..."
                "thinking" -> R.drawable.ic_sp_sparkle to "${LiveOrbState.effectiveName()} думает..."
                "speaking" -> R.drawable.ic_wave to "${LiveOrbState.effectiveName()} отвечает..."
                else -> R.drawable.ic_sp_hourglass to "Подключение ${LiveOrbState.effectiveName()}..."
            }
            if (tvAssistantPill.text?.toString() != label || tvAssistantPill.tag != icoRes) {
                tvAssistantPill.tag = icoRes
                SpriteIcons.setBadge(tvAssistantPill, icoRes, label, 15, 6)
            }
            if (assistantPill.visibility != View.VISIBLE) assistantPill.visibility = View.VISIBLE
        } else {
            if (assistantPill.visibility != View.GONE) assistantPill.visibility = View.GONE
        }
    }

    fun updateMusic(snap: YmPlayerSnapshot, coverBmp: Bitmap?) {
        val tr = snap.currentTrack
        atmosphereView.setMusicVisible(tr != null)
        if (tr == null) {
            musicVisible = false
            musicCard.visibility = View.GONE
            syncIdleCueVisibility()
            atmosphereView.setAlbumAccent(Color.TRANSPARENT)
            return
        }
        musicVisible = true
        musicCard.visibility = View.VISIBLE
        syncIdleCueVisibility()

        val stateLabel = when {
            snap.buffering -> "ЗАГРУЗКА"
            snap.playing -> "СЕЙЧАС ИГРАЕТ"
            else -> "НА ПАУЗЕ"
        }
        val dotColor = if (snap.playing) Color.parseColor("#86EFAC") else Color.parseColor("#E8C686")
        val dotIco = if (snap.playing) R.drawable.ic_sp_dot_ok else R.drawable.ic_sp_dot_idle
        SpriteIcons.setBadge(tvMusicBadge, dotIco, "$stateLabel · ${snap.sourceLabel.uppercase(Locale.getDefault())}", 10, 6)
        tvMusicBadge.setTextColor(dotColor)
        tvMusicTitle.text = tr.title.ifBlank { "Без названия" }
        tvMusicArtist.text = if (tr.album.isNotBlank()) "${tr.artists} · ${tr.album}" else tr.artists

        val dur = max(0L, snap.durationMs)
        val pos = max(0L, snap.positionMs).coerceAtMost(max(1L, dur))
        pbMusic.progress = if (dur > 0L) ((pos * 1000L) / dur).toInt().coerceIn(0, 1000) else 0
        tvMusicTime.text = "${formatMs(pos)} / ${formatMs(dur)}"

        if (coverBmp != null && !coverBmp.isRecycled) {
            if (coverBmp !== lastAccentCoverBitmap) {
                lastAccentCoverBitmap = coverBmp
                ivMusicCover.setImageBitmap(coverBmp)
                val sampled = extractDominantAccent(coverBmp)
                if (sampled != albumAccentColor) {
                    albumAccentColor = sampled
                    styleMusicCard(albumAccentColor)
                    atmosphereView.setAlbumAccent(albumAccentColor)
                    spectrumView.accentColor = albumAccentColor
                }
            }
        } else if (lastAccentCoverBitmap != null || albumAccentColor != UiTokens.ACCENT) {
            lastAccentCoverBitmap = null
            ivMusicCover.setSpriteDrawable(R.drawable.sprite_ym_emblem)
            albumAccentColor = UiTokens.ACCENT
            styleMusicCard(albumAccentColor)
            atmosphereView.setAlbumAccent(Color.TRANSPARENT)
            spectrumView.accentColor = albumAccentColor
        }
    }

    private fun extractDominantAccent(bmp: Bitmap): Int {
        var rSum = 0L
        var gSum = 0L
        var bSum = 0L
        var wSum = 0L
        val stepX = max(1, bmp.width / 8)
        val stepY = max(1, bmp.height / 8)
        for (y in 0 until bmp.height step stepY) {
            for (x in 0 until bmp.width step stepX) {
                val p = bmp.getPixel(x, y)
                val r = Color.red(p)
                val g = Color.green(p)
                val b = Color.blue(p)
                val maxC = max(r, max(g, b))
                val minC = min(r, min(g, b))
                val chroma = maxC - minC
                val weight = 1 + (chroma * 2)
                rSum += r * weight
                gSum += g * weight
                bSum += b * weight
                wSum += weight
            }
        }
        if (wSum <= 0L) return UiTokens.ACCENT
        val raw = Color.rgb((rSum / wSum).toInt().coerceIn(0, 255), (gSum / wSum).toInt().coerceIn(0, 255), (bSum / wSum).toInt().coerceIn(0, 255))
        return ScreensaverScenes.boostSaturationForGlow(raw)
    }

    fun onHostResume() {
        if (isOpen) {
            videoResForScene(currentScene.id)?.let { resId ->
                raiseVideoCurtain()
                videoBackground.setVideoRes(resId)
                videoBackground.setRunning(true)
            }
            atmosphereView.setRunning(true)
            handler.removeCallbacks(oneSecondTick)
            handler.post(oneSecondTick)
            handler.removeCallbacks(autoCycleRunnable)
            handler.postDelayed(autoCycleRunnable, AUTO_CYCLE_MS)
            handler.removeCallbacks(burnInDriftRunnable)
            handler.postDelayed(burnInDriftRunnable, 60_000L)
        }
    }

    fun onHostPause() {
        cancelCurtainFallback()
        fadeCurtain.animate().cancel()
        videoBackground.setRunning(false)
        atmosphereView.setRunning(false)
        handler.removeCallbacks(oneSecondTick)
        handler.removeCallbacks(autoCycleRunnable)
        handler.removeCallbacks(burnInDriftRunnable)
        handler.removeCallbacks(dimChromeRunnable)
        hudContainer.animate().cancel()
    }

    fun release() {
        photoGeneration++
        photoDecoder.shutdownNow()
        if (isOpen) onCovered?.invoke(false)
        onCovered = null
        cancelCurtainFallback()
        handler.removeCallbacksAndMessages(null)
        LiveOrbState.removeListener(orbStateListener)
        videoBackground.setRunning(false)
        atmosphereView.setRunning(false)
        isOpen = false
        rootOverlay.animate().cancel()
        fadeCurtain.animate().cancel()
        ivPhotoA.animate().cancel()
        ivPhotoB.animate().cancel()
        ivPhotoA.setImageDrawable(null)
        ivPhotoB.setImageDrawable(null)
        ivMusicCover.setImageDrawable(null)
        lastAccentCoverBitmap = null
        loadedBitmaps.clear()
    }

    private fun formatMs(ms: Long): String {
        val tot = max(0L, ms / 1000L)
        return "%d:%02d".format(tot / 60L, tot % 60L)
    }

    /**
     * Live 20-bar miniature audio spectrum rendered directly inside the screensaver Now Playing card.
     */
    private class ScreensaverSpectrumView(context: Context) : View(context) {
        private val barPaint = Paint(Paint.ANTI_ALIAS_FLAG)
        private val levels = FloatArray(14)
        var accentColor: Int = UiTokens.ACCENT

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            val w = width.toFloat()
            val h = height.toFloat()
            if (w <= 0f || h <= 0f) return

            val n = levels.size
            val slot = w / n
            val bw = max(2f, slot * 0.56f)
            val playing = LiveOrbState.musicPlaying
            val t = SystemClock.uptimeMillis() * 0.004f

            for (i in 0 until n) {
                val band = LiveOrbState.rawBands.getOrNull(i * 24 / n) ?: 0f
                val target = if (playing) {
                    (0.18f + band * 0.95f + 0.14f * (0.5f + 0.5f * sin(t + i * 0.65f))).coerceIn(0.14f, 1.0f)
                } else {
                    0.16f + 0.05f * (0.5f + 0.5f * sin(t * 0.5f + i * 0.5f))
                }
                levels[i] = levels[i] + (target - levels[i]) * 0.28f
                val bh = max(bw, levels[i] * h)
                val left = i * slot + (slot - bw) * 0.5f
                val top = (h - bh) * 0.5f

                val frac = i / (n - 1f)
                val gold = 0xfffde68a.toInt()
                val r = (Color.red(accentColor) * (1f - frac) + Color.red(gold) * frac).toInt()
                val g = (Color.green(accentColor) * (1f - frac) + Color.green(gold) * frac).toInt()
                val b = (Color.blue(accentColor) * (1f - frac) + Color.blue(gold) * frac).toInt()
                barPaint.color = Color.argb(if (playing) 235 else 130, r, g, b)
                canvas.drawRoundRect(left, top, left + bw, top + bh, bw * 0.5f, bw * 0.5f, barPaint)
            }
        }
    }

    /**
     * 60fps Choreographer-driven cinema atmosphere renderer:
     * vignette scrim, scene-tuned aurora curtains / stardust / bioluminescence / golden embers,
     * cosmic orbital audio pulsar, smooth Ken Burns math, and sub-pixel OLED burn-in drift.
     */
    // A primitive callback keeps four boxed Floats off the hot path.
    private fun interface MotionFrame {
        fun apply(timeSec: Float, kenScale: Float, kenPanX: Float, kenPanY: Float)
    }

    private class ScreensaverAtmosphereView(
        context: Context,
        private val onFrame: MotionFrame
    ) : View(context), Choreographer.FrameCallback {

        private data class Particle(
            var x: Float,
            var y: Float,
            var vx: Float,
            var vy: Float,
            var size: Float,
            var phase: Float,
            var alpha: Float
        )

        private var running = false
        private var queued = false
        private var lastFrameNs = 0L
        private var elapsedNs = 0L
        private var musicVisible = false
        private var photoVisible = false
        private var photoShaded = false
        private val density = resources.displayMetrics.density
        private var scene: ScreensaverScenes.SceneSpec = ScreensaverScenes.SCENES.first()
        private var albumAccent: Int = Color.TRANSPARENT

        private val particles = Array(42) {
            val rnd = Random(1337 + it * 97)
            Particle(
                x = rnd.nextFloat(),
                y = rnd.nextFloat(),
                vx = (rnd.nextFloat() - 0.5f) * 0.012f,
                vy = -(0.004f + rnd.nextFloat() * 0.012f),
                size = 2.2f + rnd.nextFloat() * 4.5f,
                phase = rnd.nextFloat() * (2f * PI.toFloat()),
                alpha = 0.25f + rnd.nextFloat() * 0.65f
            )
        }

        private val bokehSprite: Bitmap by lazy {
            val sz = 64
            val bmp = Bitmap.createBitmap(sz, sz, Bitmap.Config.ARGB_8888)
            val c = Canvas(bmp)
            val p = Paint(Paint.ANTI_ALIAS_FLAG)
            p.shader = RadialGradient(
                sz * 0.5f, sz * 0.5f, sz * 0.5f,
                intArrayOf(
                    Color.argb(255, 255, 255, 255),
                    Color.argb(145, 255, 255, 255),
                    Color.argb(36, 255, 255, 255),
                    Color.TRANSPARENT
                ),
                floatArrayOf(0f, 0.22f, 0.58f, 1f),
                Shader.TileMode.CLAMP
            )
            c.drawCircle(sz * 0.5f, sz * 0.5f, sz * 0.5f, p)
            bmp
        }

        private var bottomScrimShader: Shader? = null
        private var topScrimShader: Shader? = null
        private val scrimPaint = Paint(Paint.ANTI_ALIAS_FLAG)
        private val glowPaint = Paint(Paint.FILTER_BITMAP_FLAG)
        private val particlePaint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
        private val particleRect = RectF()
        private val ovalRect = RectF()

        private var auroraBlue: Bitmap? = null
        private var auroraViolet: Bitmap? = null
        private var musicHalo: Bitmap? = null

        // A filtered texture keeps the light soft without a per-pixel radial shader.
        private fun light(center: Int, middle: Int): Bitmap {
            val size = 160
            val radius = size * .5f
            val bitmap = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888)
            val paint = Paint().apply {
                shader = RadialGradient(radius, radius, radius,
                    intArrayOf(center, middle, Color.TRANSPARENT), floatArrayOf(0f, .55f, 1f),
                    Shader.TileMode.CLAMP)
            }
            Canvas(bitmap).drawPaint(paint)
            return bitmap
        }

        private fun tint(color: Int, alpha: Int) = (color and 0xffffff) or (alpha shl 24)

        fun setScene(next: ScreensaverScenes.SceneSpec) {
            scene = next
            if (next.id == ScreensaverScenes.SCENE_AURORA && auroraBlue == null) {
                val a = Color.parseColor(next.accentHex)
                val b = Color.parseColor(next.secondaryHex)
                auroraBlue = light(tint(a, 38), tint(b, 14))
                auroraViolet = light(tint(b, 28), tint(a, 10))
            }
            val color = when (next.id) {
                ScreensaverScenes.SCENE_DOLOMITES -> 0xfffde68a.toInt()
                ScreensaverScenes.SCENE_BIOLUMINESCENT -> 0xff67e8f9.toInt()
                ScreensaverScenes.SCENE_AURORA, ScreensaverScenes.SCENE_MIST_FOREST -> UiTokens.ACTIVE
                else -> UiTokens.TEXT_PRIMARY
            }
            particlePaint.colorFilter = PorterDuffColorFilter(color, PorterDuff.Mode.SRC_IN)
            syncFrames()
            invalidate()
        }

        fun setAlbumAccent(color: Int) {
            if (albumAccent == color) return
            albumAccent = color
            musicHalo = if (color == Color.TRANSPARENT) null else light(tint(color, 66), tint(color, 18))
            invalidate()
        }

        fun setMusicVisible(visible: Boolean) {
            if (musicVisible == visible) return
            musicVisible = visible
            syncFrames()
            invalidate()
        }

        fun setPhotoVisible(visible: Boolean, shaded: Boolean = false) {
            if (photoVisible == visible && photoShaded == shaded) return
            photoVisible = visible
            photoShaded = shaded
            syncFrames()
            invalidate()
        }

        fun setRunning(active: Boolean) {
            running = active
            syncFrames()
        }

        // SurfaceView supplies its own fireplace frames. There is no reason to wake
        // the launcher for them unless it is also animating a card or a fallback photo.
        private fun needsFrames() = running && isAttachedToWindow && windowVisibility == VISIBLE &&
            isShown && (scene.id != ScreensaverScenes.SCENE_FIREPLACE || musicVisible || photoVisible)

        private fun syncFrames() {
            if (needsFrames()) {
                if (!queued) {
                    queued = true
                    Choreographer.getInstance().postFrameCallback(this)
                }
            } else {
                if (queued) Choreographer.getInstance().removeFrameCallback(this)
                queued = false
                lastFrameNs = 0L
            }
        }

        override fun onAttachedToWindow() {
            super.onAttachedToWindow()
            syncFrames()
        }

        override fun onWindowVisibilityChanged(visibility: Int) {
            super.onWindowVisibilityChanged(visibility)
            syncFrames()
        }

        override fun onVisibilityChanged(changedView: View, visibility: Int) {
            super.onVisibilityChanged(changedView, visibility)
            if (running) syncFrames()
        }

        override fun doFrame(frameTimeNanos: Long) {
            queued = false
            if (!needsFrames()) {
                lastFrameNs = 0L
                return
            }
            val delta = if (lastFrameNs == 0L) 0L else (frameTimeNanos - lastFrameNs).coerceIn(0L, 100_000_000L)
            elapsedNs += delta
            lastFrameNs = frameTimeNanos
            val t = (elapsedNs / 1e9).toFloat()
            if (photoVisible) {
                onFrame.apply(t, 1.055f + 0.042f * sin(t * 0.21f),
                    sin(t * 0.17f) * 20f * density, cos(t * 0.13f) * 10f * density)
            } else if (musicVisible) {
                onFrame.apply(t, 1f, 0f, 0f)
            }
            if (scene.id != ScreensaverScenes.SCENE_FIREPLACE) {
                val speed = if (LiveOrbState.musicPlaying) 1f + LiveOrbState.musicBass * 1.4f else 1f
                val dt = delta * 1e-9f * speed
                for (p in particles) {
                    p.x += p.vx * dt
                    p.y += p.vy * dt
                    if (p.y < -0.04f) {
                        p.y = 1.04f
                        p.x = (p.x + 0.37f) % 1.0f
                    }
                    if (p.x < -0.02f) p.x += 1.04f
                    if (p.x > 1.02f) p.x -= 1.04f
                }
                invalidate()
            } else if (musicHalo != null) {
                invalidate()
            }
            syncFrames()
        }

        override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
            super.onSizeChanged(w, h, oldw, oldh)
            if (w > 0 && h > 0) {
                bottomScrimShader = bottomShade(h.toFloat())
                topScrimShader = topShade(h.toFloat())
            }
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            val w = width.toFloat()
            val h = height.toFloat()
            if (w <= 0f || h <= 0f) return

            val t = (elapsedNs / 1e9).toFloat()
            val dp = density
            val bass = LiveOrbState.musicBass

            if (scene.id == ScreensaverScenes.SCENE_AURORA) {
                drawAuroraRibbons(canvas, w, h, t)
            }

            // Video and shared user photos have no baked vignette.
            if (!photoShaded) {
                topScrimShader?.let {
                    scrimPaint.shader = it
                    canvas.drawRect(0f, 0f, w, h * 0.25f, scrimPaint)
                }
                bottomScrimShader?.let {
                    scrimPaint.shader = it
                    canvas.drawRect(0f, h * 0.48f, w, h, scrimPaint)
                }
            }

            // Music-reactive ambient glow halo in the bottom-right around the Now Playing dock
            if (LiveOrbState.musicPlaying) {
                musicHalo?.let { halo ->
                    val r = min(w, h) * (0.40f + bass * 0.14f)
                    drawLight(canvas, halo, w * .80f, h * .86f, r, r)
                }
            }

            // Fireplace 4K60 video already renders native embers & firelight — skip redundant bokeh overlay
            if (scene.id == ScreensaverScenes.SCENE_FIREPLACE) return

            // Living floating dust / bioluminescent sparks / forest mist wisps
            for (p in particles) {
                val twinkle = 0.50f + 0.50f * sin(t * 1.4f + p.phase)
                val alphaByte = (p.alpha * twinkle * 195f).toInt().coerceIn(22, 210)
                val px = p.x * w
                val py = p.y * h
                val rad = p.size * dp * (1.8f + bass * 0.5f)

                particlePaint.alpha = alphaByte
                particleRect.set(px - rad, py - rad, px + rad, py + rad)
                canvas.drawBitmap(bokehSprite, null, particleRect, particlePaint)
            }
        }

        private fun drawLight(canvas: Canvas, image: Bitmap, cx: Float, cy: Float, rx: Float, ry: Float) {
            ovalRect.set(cx - rx, cy - ry, cx + rx, cy + ry)
            canvas.drawBitmap(image, null, ovalRect, glowPaint)
        }

        private fun drawAuroraRibbons(canvas: Canvas, w: Float, h: Float, t: Float) {
            // Follow the two bright folds in the photograph. Most of the sky
            // stays untouched instead of blending two full-width translucent quads.
            auroraBlue?.let {
                drawLight(canvas, it, w * (.48f + .045f * sin(t * .19f)),
                    h * (.21f + .05f * cos(t * .23f)), w * .14f, h * .33f)
            }
            auroraViolet?.let {
                drawLight(canvas, it, w * (.40f + .055f * cos(t * .14f)),
                    h * (.61f + .045f * sin(t * .21f)), w * .17f, h * .16f)
            }
        }

        override fun onDetachedFromWindow() {
            setRunning(false)
            super.onDetachedFromWindow()
        }
    }
}
