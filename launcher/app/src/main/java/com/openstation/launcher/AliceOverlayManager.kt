package com.openstation.launcher

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.PixelFormat
import android.hardware.display.DisplayManager
import android.hardware.input.InputManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import android.provider.Settings
import android.util.Log
import android.view.Display
import android.view.Gravity
import android.view.WindowManager

/** The external stage exists only while a turn is visible. All window work runs on the main thread. */
internal class AliceOverlayManager(private val context: Context) {
    private val windows = context.getSystemService(WindowManager::class.java)
    private val displays = context.getSystemService(DisplayManager::class.java)
    private val power = context.getSystemService(PowerManager::class.java)
    private val main = Handler(Looper.getMainLooper())
    private var hdmi = false
    private val monitor = HdmiRenderMonitor(context, main) { enabled ->
        hdmi = enabled
        evaluateVisibility()
    }
    private var foreground = false
    private var started = false
    private var leaving = false
    private var stage: CompanionStage? = null
    private val stateListener = LiveOrbState.StateListener { evaluateVisibility() }
    private val checkDeadline = Runnable { evaluateVisibility() }
    private val removeAfterExit = Runnable { if (leaving) removeNow() }

    fun start() {
        if (started) return
        started = true
        LiveOrbState.addListener(stateListener)
        monitor.start()
    }

    fun stop() {
        started = false
        monitor.stop()
        LiveOrbState.removeListener(stateListener)
        main.removeCallbacksAndMessages(null)
        removeNow()
        StationActions.live.reset()
    }

    fun setLauncherForeground(fg: Boolean) {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            main.post { setLauncherForeground(fg) }
            return
        }
        foreground = fg
        evaluateVisibility()
    }

    fun televisionActive(): Boolean = started && hdmi && power?.isInteractive == true &&
        displays?.getDisplay(Display.DEFAULT_DISPLAY)?.state == Display.STATE_ON

    /** The deadlines are based on event timestamps, never on refreshes or wallpaper notifications. */
    private fun voiceDeadline(): Long = AssistantDisplayPolicy.overlayDeadline(
        LiveOrbState.assistantState, LiveOrbState.lastActiveAtMs, LiveOrbState.lastReplyAtMs,
        LiveOrbState.assistantState == "idle" && LiveOrbState.bestDisplayText().isNotBlank()
    )

    fun evaluateVisibility() {
        if (!started) return
        main.removeCallbacks(checkDeadline)
        val mode = CompanionMode.parse(context.getSharedPreferences("openstation_ui", Context.MODE_PRIVATE)
            .getString(CompanionMode.KEY, null))
        if (foreground || !televisionActive() || mode == CompanionMode.OFF) {
            removeNow()
            return
        }
        stage?.showHelpers(mode.helpers)
        val now = SystemClock.elapsedRealtime()
        val until = maxOf(voiceDeadline(), StationActions.live.visible(now)?.expires() ?: 0L)
        if (until <= now) {
            val current = stage ?: return
            if (leaving) return
            if (Build.VERSION.SDK_INT >= 26 && !ValueAnimator.areAnimatorsEnabled()) {
                removeNow()
                return
            }
            leaving = true
            current.exit()
            main.postDelayed(removeAfterExit, 600L)
            return
        }
        main.removeCallbacks(removeAfterExit)
        leaving = false
        if (stage == null) attachStage(mode.helpers)
        stage?.resumeTurn()
        if (stage != null) main.postDelayed(checkDeadline, until - now)
    }

    @Suppress("DEPRECATION")
    private fun attachStage(helpers: Boolean) {
        val wm = windows ?: return
        try {
            if (!Settings.canDrawOverlays(context)) return
            val lp = WindowManager.LayoutParams(
                WindowManager.LayoutParams.MATCH_PARENT,
                WindowManager.LayoutParams.MATCH_PARENT,
                if (Build.VERSION.SDK_INT >= 26) WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY
                else WindowManager.LayoutParams.TYPE_PHONE,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or
                    WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE or
                    WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN or
                    WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED,
                PixelFormat.TRANSLUCENT
            ).apply {
                gravity = Gravity.TOP or Gravity.START
                if (Build.VERSION.SDK_INT >= 31) {
                    val limit = context.getSystemService(InputManager::class.java)
                        ?.maximumObscuringOpacityForTouch ?: 0.8f
                    alpha = (limit - 0.01f).coerceIn(0f, 0.79f)
                }
                title = "OpenStation Assistant"
            }
            val scene = CompanionStage(context, external = true)
            ScreenPreferences.applyOverlay(scene)
            scene.showHelpers(helpers)
            wm.addView(scene, lp)
            stage = scene
        } catch (failure: RuntimeException) {
            Log.w("AliceOverlay", "Could not attach the assistant window", failure)
        }
    }

    private fun removeNow() {
        main.removeCallbacks(removeAfterExit)
        leaving = false
        val scene = stage ?: return
        stage = null
        scene.activate(false)
        try {
            windows?.removeViewImmediate(scene)
        } catch (_: IllegalArgumentException) {
            // The display may already have removed the window during an HDMI disconnect.
        }
    }
}
