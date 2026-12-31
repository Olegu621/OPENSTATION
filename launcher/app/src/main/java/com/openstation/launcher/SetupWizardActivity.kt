package com.openstation.launcher

import android.app.Activity
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.media.MediaPlayer
import android.net.Uri
import android.os.Bundle
import android.view.KeyEvent
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.VideoView

/** Only Android handles live here. State, timing, layout and actions live in rust-setup. */
class SetupWizardActivity : Activity() {
    companion object {
        const val PREFS_NAME = "openstation_launcher_prefs"
        const val KEY_WIZARD_DISMISSED_VER = "wizard_dismissed_ver"
        const val CURRENT_WIZARD_VER = 3
        const val EXTRA_MANUAL = "manual"
        const val EXTRA_POST_OTA_VER = "post_ota_version"

        init { System.loadLibrary("openstation_setup") }
    }

    private external fun createSetup(avatar: Bitmap, manual: Boolean): Long
    private external fun destroySetup(handle: Long)
    private external fun drawSetup(handle: Long, canvas: Canvas, width: Int, height: Int): Int
    private external fun heroBounds(width: Int, height: Int): IntArray
    private external fun drawHero(handle: Long, canvas: Canvas, width: Int): Boolean
    private external fun keySetup(handle: Long, code: Int, ch: Int, repeat: Int): Boolean
    private external fun videoReady(handle: Long, ok: Boolean)
    private external fun pairState(handle: Long, state: String)
    private external fun stopSetup(handle: Long)

    private var handle = 0L
    internal val narrationHandle get() = handle
    private lateinit var root: FrameLayout
    private var film: VideoView? = null
    private var cancelSearch: (() -> Unit)? = null
    private var scan = 0
    private var started = false
    private val hero by lazy {
        object : View(this@SetupWizardActivity) {
            override fun onDraw(canvas: Canvas) {
                if (started && drawHero(handle, canvas, width)) postInvalidateOnAnimation()
            }
        }
    }

    private val screen by lazy {
        object : View(this@SetupWizardActivity) {
            override fun onDraw(canvas: Canvas) {
                if (!started || handle == 0L) return
                val delay = drawSetup(handle, canvas, width, height)
                hero.postInvalidateOnAnimation()
                if (delay == 0) postInvalidateOnAnimation() else postInvalidateDelayed(delay.toLong())
            }
        }
    }

    @Suppress("DEPRECATION")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setBackgroundDrawable(null)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
            View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_FULLSCREEN
        root = object : FrameLayout(this) {
            override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
                super.onLayout(changed, l, t, r, b)
                val rect = heroBounds(r - l, b - t)
                hero.layout(rect[0], rect[1], rect[2], rect[3])
            }
        }
        root.setBackgroundColor(0xff0a0f1b.toInt())
        root.addView(screen, FrameLayout.LayoutParams(-1, -1))
        root.addView(hero, FrameLayout.LayoutParams(-1, -1))
        handle = createSetup(BitmapFactory.decodeResource(resources, R.drawable.openstation_avatar),
            intent.getBooleanExtra(EXTRA_MANUAL, false))
        setContentView(root)
    }

    override fun onStart() {
        super.onStart()
        StationAudioService.ensureStarted(this)
        StationAudioService.setWizardVisible(true)
        started = true
        screen.invalidate()
    }

    override fun onStop() {
        started = false
        stopSetup(handle)
        pairRemote(false)
        releaseFilm()
        StationAudioService.setWizardVisible(false)
        super.onStop()
    }

    override fun onDestroy() {
        destroySetup(handle)
        handle = 0L
        super.onDestroy()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean =
        MenuNarrator.key(event, hasWindowFocus()) || super.dispatchKeyEvent(event)

    override fun onKeyDown(code: Int, event: KeyEvent): Boolean {
        if (!keySetup(handle, code, event.unicodeChar, event.repeatCount)) return super.onKeyDown(code, event)
        screen.invalidate()
        return true
    }

    @Deprecated("Handled by the Rust input controller")
    override fun onBackPressed() {
        keySetup(handle, KeyEvent.KEYCODE_BACK, 0, 0)
        screen.invalidate()
    }

    @Suppress("unused")
    private fun pairRemote(start: Boolean) {
        val token = ++scan
        cancelSearch?.invoke()
        cancelSearch = null
        if (!start || !started) return
        fun forward(state: String) {
            screen.post {
                if (started && token == scan) {
                    pairState(handle, state)
                    screen.invalidate()
                }
            }
        }
        cancelSearch = StationAudioService.instance?.bleRemoteManager
            ?.startAutoScanAndPair(forceScan = false) { state, _ -> forward(state) }
        if (cancelSearch == null) forward("starting")
    }

    private fun releaseFilm() {
        val view = film ?: return
        film = null
        view.setOnErrorListener(null)
        view.setOnInfoListener(null)
        view.setOnPreparedListener(null)
        view.stopPlayback()
        root.removeView(view)
    }

    @Suppress("unused")
    private fun hideFilm() {
        val view = film ?: return
        screen.post { if (view === film) releaseFilm() }
    }

    @Suppress("unused")
    private fun playFilm(name: String, pos: Int) {
        screen.post {
            if (!started || isFinishing) return@post
            releaseFilm()
            val view = VideoView(this)
            film = view
            if (android.os.Build.VERSION.SDK_INT >= 26) {
                view.setAudioFocusRequest(android.media.AudioManager.AUDIOFOCUS_NONE)
            }
            view.isFocusable = false
            view.isFocusableInTouchMode = false
            val lp = FrameLayout.LayoutParams(-1, -1, android.view.Gravity.CENTER)
            root.addView(view, 0, lp)
            view.setOnInfoListener { _, what, _ ->
                if (view === film && what == MediaPlayer.MEDIA_INFO_VIDEO_RENDERING_START) {
                    videoReady(handle, true)
                    screen.invalidate()
                }
                true
            }
            view.setOnErrorListener { _, _, _ ->
                if (view === film) {
                    videoReady(handle, false)
                    screen.invalidate()
                }
                true
            }
            view.setOnPreparedListener { player ->
                if (view === film && pos > 0) player.seekTo(pos)
            }
            if (resources.getIdentifier(name, "raw", packageName) == 0) {
                videoReady(handle, false)
                screen.invalidate()
                return@post
            }
            view.setVideoURI(Uri.parse("android.resource://$packageName/raw/$name"))
            view.start()
        }
    }

    @Suppress("unused")
    private fun finishSetup() {
        screen.post {
            if (isFinishing || isDestroyed) return@post
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putInt(KEY_WIZARD_DISMISSED_VER, CURRENT_WIZARD_VER).apply()
            finish()
            @Suppress("DEPRECATION")
            overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
        }
    }
}
