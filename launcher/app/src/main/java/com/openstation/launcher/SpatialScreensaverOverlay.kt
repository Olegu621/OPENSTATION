package com.openstation.launcher

import android.animation.Animator
import android.animation.AnimatorListenerAdapter
import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Typeface
import android.os.Handler
import android.os.Looper
import android.text.TextUtils
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.animation.LinearInterpolator
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import kotlin.math.abs

/** A reversible transition on the home view tree. Only the landscape and small
 * foreground details are new views. The clock keeps its style, time and raster. */
internal class SpatialScreensaverOverlay(
    private val context: Context,
    private val root: FrameLayout,
    background: View,
    private val clock: View,
    private val face: HomeTimepiece,
    private val top: View,
    private val left: View,
    private val right: View,
    private val dock: View,
    private val hint: View,
    private val companion: CompanionStage,
    private val decor: View,
    private val showAlice: () -> Boolean,
    private val onPatrolChanged: () -> Unit,
    private val onDismissRequested: () -> Unit,
    private val onRestored: () -> Unit,
    private val prepareDetails: () -> Unit
) {
    private val prefs = context.getSharedPreferences("openstation_ui", Context.MODE_PRIVATE)
    private val handler = Handler(Looper.getMainLooper())
    private val phases = SaverPhases()
    private val backdrop = SaverBackdrop(context).apply { homeLayer = background }
    private val shade = backdrop.loadingShade
    private val hud = FrameLayout(context).apply {
        visibility = View.INVISIBLE
        isFocusable = false
        clipChildren = false
    }
    private fun dp(v: Int): Int = SpatialUiKit.dp(context, v)
    private fun label(size: Float, color: Int = Color.WHITE) = TextView(context).apply {
        setTextColor(color)
        textSize = size
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setSingleLine()
        ellipsize = TextUtils.TruncateAt.END
        includeFontPadding = false
        setShadowLayer(dp(4).toFloat(), 0f, dp(1).toFloat(), 0xc0040914.toInt())
    }
    private val weather = label(20f).apply {
        gravity = Gravity.CENTER
        visibility = View.GONE
        maxWidth = dp(516)
        setLayerType(View.LAYER_TYPE_HARDWARE, null)
    }
    private val cue = label(14f, 0xddffffff.toInt()).apply { alpha = 0f }
    private val sleeper = SleepCompanionView(context)
    private val title = label(21f)
    private val artist = label(15f, 0xd7ffffff.toInt())
    private val source = label(11f, 0xffc7e9fd.toInt()).apply { letterSpacing = .11f }
    private val cover = ImageView(context).apply {
        this.background = TvStage.face(0x25000000, dp(12).toFloat())
        clipToOutline = true
        scaleType = ImageView.ScaleType.CENTER_CROP
    }
    private var coverBitmap: Bitmap? = null
    private val music = LinearLayout(context).apply {
        gravity = Gravity.CENTER_VERTICAL
        setLayerType(View.LAYER_TYPE_HARDWARE, null)
        visibility = View.GONE
        addView(cover, LinearLayout.LayoutParams(dp(72), dp(72)).apply { marginEnd = dp(16) })
        val lines = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            addView(source)
            addView(title, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(4) })
            addView(artist, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(2) })
        }
        addView(lines, LinearLayout.LayoutParams(0, -2, 1f))
    }

    var isOpen = false
        private set
    var patrolHidden = false
        private set
    private var active = true
    private var disposed = false
    private var progress = 0f
    private var transition: ValueAnimator? = null
    private var scene = ScreensaverScenes.SCENES.first()
    private var sleeping = false
    private var drift = false
    private fun firstScene(pref: String): ScreensaverScenes.SceneSpec {
        if (pref != ScreensaverScenes.SCENE_AUTO) return ScreensaverScenes.findScene(pref)
        val last = prefs.getString("screensaver_last_auto_id", null) ?: return ScreensaverScenes.SCENES.first()
        return ScreensaverScenes.stepVisualScene(last, 1)
    }

    private val preload = Runnable {
        if (!disposed && active && !isOpen && progress == 0f && root.isShown) {
            backdrop.preload(firstScene(preference()).id)
            // Do the first text layout off the transition path. Re-read the
            // latest track on open. The hidden HUD never starts playback.
            prepareDetails()
            handler.postDelayed(prepareLayers, 100L)
        }
    }

    // These are already cached small hardware layers. Prime their glyphs,
    // shaders and cover texture after layout, never during the key callback.
    private val prepareLayers = Runnable {
        if (!disposed && active && !isOpen && progress == 0f && root.isShown && root.isHardwareAccelerated) {
            if (weather.visibility == View.VISIBLE && weather.isLaidOut) weather.buildLayer()
            if (music.visibility == View.VISIBLE && music.isLaidOut) music.buildLayer()
            if (showAlice()) sleeper.prepareLayers()
        }
    }

    init {
        root.addView(backdrop, root.indexOfChild(background), FrameLayout.LayoutParams(-1, -1))
        root.addView(shade, root.indexOfChild(background) + 1, FrameLayout.LayoutParams(-1, -1))
        root.addView(hud, FrameLayout.LayoutParams(-1, -1))
        hud.addView(weather, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.CENTER_HORIZONTAL)
            .apply { topMargin = dp(39) })
        hud.addView(cue, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.END)
            .apply { topMargin = dp(43); marginEnd = dp(44) })
        hud.addView(sleeper, FrameLayout.LayoutParams(dp(128), dp(112), Gravity.BOTTOM or Gravity.END)
            .apply { bottomMargin = dp(30); marginEnd = dp(44) })
        hud.addView(music, FrameLayout.LayoutParams(dp(548), -2, Gravity.BOTTOM or Gravity.START)
            .apply { bottomMargin = dp(38); marginStart = dp(48) })
        root.addOnLayoutChangeListener { _, l, t, r, b, oldL, oldT, oldR, oldB ->
            if (progress > 0f && !disposed && (r - l != oldR - oldL || b - t != oldB - oldT))
                apply(progress)
        }
        handler.postDelayed(preload, 1400L)
        if (BuildConfig.DEBUG) android.util.Log.d("StationSaver", "Rust phases=" + phases.nativeEnabled)
    }

    private val stateListener = LiveOrbState.StateListener {
        if (isOpen && active) {
            when (LiveOrbState.assistantState) {
                "connecting", "listening", "thinking", "speaking" -> dismiss()
                else -> refreshSleeper()
            }
        }
    }

    fun refreshSleeper() {
        if (!isOpen) return
        sleeping = showAlice() && StationActions.live.visible(android.os.SystemClock.elapsedRealtime()) == null
        sleeper.setSleepProgress(if (sleeping && active) phases.alice else 0f)
    }

    private val driftStep = object : Runnable {
        override fun run() {
            if (!isOpen || !active || !TvStage.motionEnabled(root)) return
            drift = !drift
            val dx = dp(if (drift) 6 else -6).toFloat()
            val dy = dp(if (drift) -4 else 4).toFloat()
            clock.animate().translationX(dx).translationY(phases.clockOffset + dy).setDuration(5000L).start()
            hud.animate().translationX(dx).translationY(dy).setDuration(5000L).start()
            handler.postDelayed(this, 36_000L)
        }
    }
    private val rotate = object : Runnable {
        override fun run() {
            if (!isOpen || !active || preference() != ScreensaverScenes.SCENE_AUTO) return
            advance(1, manual = false)
            handler.postDelayed(this, 90_000L)
        }
    }
    private fun preference() = ScreensaverScenes.normalizePreference(
        prefs.getString(ScreensaverScenes.PREF_KEY_SCENE, null))
    private fun advance(delta: Int, manual: Boolean) {
        scene = ScreensaverScenes.stepVisualScene(scene.id, delta)
        if (manual) {
            handler.removeCallbacks(rotate)
            prefs.edit().putString(ScreensaverScenes.PREF_KEY_SCENE, scene.id).apply()
            cue.text = scene.title
            cue.animate().cancel()
            cue.alpha = 1f
            cue.animate().alpha(0f).setStartDelay(2000L).setDuration(650L).start()
        } else prefs.edit().putString("screensaver_last_auto_id", scene.id).apply()
        backdrop.show(scene)
    }
    private fun startScene() {
        backdrop.show(scene)
        backdrop.setReveal(phases.background)
        handler.removeCallbacks(rotate)
        handler.removeCallbacks(driftStep)
        if (preference() == ScreensaverScenes.SCENE_AUTO) handler.postDelayed(rotate, 90_000L)
        handler.postDelayed(driftStep, 36_000L)
    }

    fun open() {
        if (isOpen || disposed || !active) return
        isOpen = true
        handler.removeCallbacks(preload)
        handler.removeCallbacks(prepareLayers)
        val pref = preference()
        if (progress == 0f) {
            scene = firstScene(pref)
            if (pref == ScreensaverScenes.SCENE_AUTO)
                prefs.edit().putString("screensaver_last_auto_id", scene.id).apply()
        }
        hud.visibility = View.VISIBLE
        shade.visibility = View.VISIBLE
        refreshSleeper()
        LiveOrbState.addListener(stateListener)
        AnimatedSpriteHelper.setExclusiveVisibleRoot(hud)
        startScene()
        animateTo(1f)
    }

    fun dismiss() {
        if (isOpen) onDismissRequested()
    }

    private fun cancelMotion() {
        transition?.removeAllListeners()
        transition?.cancel()
        transition = null
        clock.animate().cancel()
        hud.animate().cancel()
        handler.removeCallbacks(driftStep)
        handler.removeCallbacks(rotate)
        cue.animate().cancel()
        cue.alpha = 0f
    }

    fun close(immediate: Boolean = false) {
        if (!isOpen && (!immediate || transition == null)) return
        isOpen = false
        cancelMotion()
        LiveOrbState.removeListener(stateListener)
        AnimatedSpriteHelper.setExclusiveVisibleRoot(null)
        if (immediate || !active) finishClose() else animateTo(0f)
    }

    private fun finishClose() {
        apply(0f)
        hud.visibility = View.INVISIBLE
        shade.visibility = View.INVISIBLE
        backdrop.clear()
        if (!disposed && active) handler.postDelayed(preload, 1700L)
        cover.setImageDrawable(null)
        coverBitmap = null
        if (!disposed) onRestored()
    }

    private val weatherInset = dp(10)
    private val playerInset = dp(14)
    private var startX = 0f
    private var startY = 0f
    private var startProgress = 0f

    private fun animateTo(target: Float) {
        transition?.removeAllListeners()
        transition?.cancel()
        startX = hud.translationX
        startY = hud.translationY
        startProgress = progress
        val distance = abs(target - progress)
        if (distance < .001f || !TvStage.motionEnabled(root)) {
            transition = null
            if (target == 0f) finishClose() else apply(target)
            return
        }
        transition = ValueAnimator.ofFloat(progress, target).apply {
            duration = (MotionPrefs.dur(context, if (target > 0f) 1120L else 760L) * distance).toLong().coerceAtLeast(1L)
            interpolator = LinearInterpolator()
            addUpdateListener { apply(it.animatedValue as Float) }
            addListener(object : AnimatorListenerAdapter() {
                override fun onAnimationEnd(animation: Animator) {
                    transition = null
                    if (!isOpen) finishClose()
                }
            })
            start()
        }
    }

    private fun apply(value: Float) {
        progress = value
        phases.project(value, root.width, root.height, top.height, dock.top, hint.top, left.right, right.left,
            clock.top, clock.width, clock.height, face.compact, weatherInset, playerInset,
            startX, startY, startProgress)
        top.translationY = phases.topY
        top.alpha = 1f - phases.top
        dock.translationY = phases.dockY
        dock.alpha = 1f - phases.dock
        hint.translationY = phases.hintY
        hint.alpha = 1f - phases.dock
        left.translationX = phases.leftX
        right.translationX = phases.rightX
        left.alpha = 1f - phases.widgets
        right.alpha = 1f - phases.widgets
        decor.alpha = 1f - phases.top
        clock.scaleX = phases.zoom
        clock.scaleY = phases.zoom
        clock.translationX = phases.shiftX
        clock.translationY = phases.clockY
        hud.translationX = phases.shiftX
        hud.translationY = phases.shiftY
        backdrop.setReveal(phases.background)
        val hide = phases.alice >= .45f
        if (patrolHidden != hide) {
            patrolHidden = hide
            onPatrolChanged()
        }
        companion.fadePatrol(phases.patrolAlpha)
        sleeper.setSleepProgress(if (sleeping && active) phases.alice else 0f)
        weather.alpha = phases.details
        music.alpha = phases.details
        weather.translationY = phases.weatherY
        music.translationY = phases.playerY
    }

    private val keys = SaverKeys()

    fun handleKeyEvent(event: KeyEvent): Boolean {
        when (keys.route(isOpen, event.deviceId, event.keyCode, event.action, event.repeatCount)) {
            SaverKeys.Action.PASS -> return false
            SaverKeys.Action.CONSUME -> return true
            SaverKeys.Action.PREVIOUS -> advance(-1, manual = true)
            SaverKeys.Action.NEXT -> advance(1, manual = true)
            SaverKeys.Action.DISMISS -> dismiss()
        }
        return true
    }

    fun updateWeather() {
        val w = StationWeather.shared.current
        if (w == null) {
            weather.visibility = View.GONE
            return
        }
        val text = ScreensaverScenes.formatWeatherPill(true, w.temp, w.condition, w.text, w.city) ?: return
        val icon = SpriteIcons.weatherDrawableRes(w.condition)
        if (weather.text != text || weather.tag != icon) {
            weather.tag = icon
            SpriteIcons.setBadge(weather, icon, text, 24, 10)
        }
        weather.visibility = View.VISIBLE
    }

    fun updateMusic(snap: YmPlayerSnapshot, coverBmp: Bitmap?) {
        val track = MusicHomeDisplayPolicy.screensaverTrack(snap)
        music.visibility = if (track == null) View.GONE else View.VISIBLE
        if (track == null) {
            cover.setImageDrawable(null)
            coverBitmap = null
            return
        }
        val state = MusicHomeDisplayPolicy.playbackLabel(snap)
        val label = if (snap.sourceLabel.isBlank()) state else state + "   ·   " + snap.sourceLabel
        if (source.text != label) source.text = label
        val name = track.title.ifBlank { "Без названия" }
        if (title.text != name) title.text = name
        if (artist.text != track.artists) artist.text = track.artists
        artist.visibility = if (track.artists.isBlank()) View.GONE else View.VISIBLE
        val bmp = coverBmp?.takeUnless { it.isRecycled }
        if (bmp !== coverBitmap) {
            coverBitmap = bmp
            cover.setImageBitmap(bmp)
        }
        cover.visibility = if (bmp == null) View.GONE else View.VISIBLE
    }

    fun onHostResume() {
        if (active || disposed) return
        active = true
        if (isOpen) {
            startScene()
            apply(1f)
            updateWeather()
            refreshSleeper()
        } else handler.postDelayed(preload, 1700L)
    }

    fun onHostPause() {
        active = false
        handler.removeCallbacks(preload)
        handler.removeCallbacks(prepareLayers)
        backdrop.discardPreload()
        if (!isOpen) {
            cover.setImageDrawable(null)
            coverBitmap = null
        }
        cancelMotion()
        if (isOpen) {
            apply(1f)
            backdrop.clear()
        } else if (progress > 0f || hud.visibility == View.VISIBLE) finishClose()
    }

    fun release() {
        disposed = true
        handler.removeCallbacks(preload)
        handler.removeCallbacks(prepareLayers)
        cancelMotion()
        LiveOrbState.removeListener(stateListener)
        AnimatedSpriteHelper.setExclusiveVisibleRoot(null)
        sleeper.setSleepProgress(0f)
        backdrop.release()
    }
}
