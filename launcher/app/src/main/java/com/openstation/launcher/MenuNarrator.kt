package com.openstation.launcher

import android.accessibilityservice.AccessibilityServiceInfo
import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.content.Context
import android.content.Intent
import android.database.ContentObserver
import android.media.MediaPlayer
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.speech.tts.TextToSpeech
import android.view.KeyEvent
import android.view.View
import android.view.Window
import android.view.WindowManager
import android.view.accessibility.AccessibilityManager
import android.widget.AdapterView
import java.util.WeakHashMap

/** Android handles for rust-setup/narration. All JNI calls run on the main looper. */
internal object MenuNarrator {
    init { System.loadLibrary("openstation_setup") }
    private external fun event(kind: String, token: Long, bits: Int, data: String?, target: View?): String?
    private external fun gesture(key: Int, action: Int, repeat: Int, cancelled: Boolean, eligible: Boolean, now: Long): Boolean

    private const val KEY = "local_menu_narrator"
    private lateinit var app: Context
    private val prefs by lazy { app.getSharedPreferences("openstation_ui", Context.MODE_PRIVATE) }
    val enabled get() = prefs.getBoolean(KEY, false)
    private val main = Handler(Looper.getMainLooper())
    private val access by lazy { app.getSystemService(AccessibilityManager::class.java) }
    private val service by lazy {
        Intent(TextToSpeech.Engine.INTENT_ACTION_TTS_SERVICE).setPackage(event("engine", 0, 0, null, null)!!)
    }
    private var installed = false
    private var ducked = false
    private var host: Activity? = null
    private var active: Window? = null
    private val observed = WeakHashMap<Window, Unit>()
    private var clip: MediaPlayer? = null
    private var voice: MenuVoice? = null

    fun init(context: Context) {
        app = context.applicationContext
        signal("init", if (enabled) 1 else 0)
        access?.addAccessibilityStateChangeListener { environmentChanged() }
        app.contentResolver.registerContentObserver(
            Settings.Secure.getUriFor(Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES), false,
            object : ContentObserver(main) {
                override fun onChange(selfChange: Boolean) = environmentChanged()
            })
        LiveOrbState.addListener { environmentChanged() }
    }

    fun audioFocus(duck: Boolean) {
        ducked = duck
        environmentChanged()
    }

    private fun environmentChanged() {
        if (enabled || clip != null) signal("environment")
    }

    private fun signal(kind: String, token: Long = 0, data: String? = null, target: View? = null): String? {
        if (kind == "toggle" || kind == "remote" || kind == "resume" && enabled) {
            installed = runCatching { app.packageManager.queryIntentServices(service, 0).isNotEmpty() }.getOrDefault(false)
        }
        val spoken = runCatching {
            access?.getEnabledAccessibilityServiceList(AccessibilityServiceInfo.FEEDBACK_SPOKEN)?.isNotEmpty() == true
        }.getOrDefault(true)
        val dialogue = ducked || host is VoiceAssistActivity || host is VoiceSearchActivity ||
            LiveOrbState.assistantState in listOf("connecting", "listening", "thinking", "speaking")
        val bits = (if (spoken) 1 else 0) or (if (dialogue) 2 else 0) or (if (installed) 4 else 0)
        return event(kind, token, bits, data, target)
    }

    fun remote(raw: String) = signal("remote", data = raw)
    fun toggle() { signal("toggle") }
    fun key(e: KeyEvent, eligible: Boolean) =
        gesture(e.keyCode, e.action, e.repeatCount, e.isCanceled, eligible, e.eventTime)

    fun resume(activity: Activity) {
        host = activity
        watch(activity, activity.window)
    }

    fun pause(activity: Activity) {
        if (host !== activity) return
        host = null
        active = null
        signal("pause")
    }

    fun dialog(dialog: Dialog) {
        val owner = host ?: return
        val window = dialog.window ?: return
        watch(owner, window)
        (dialog as? AlertDialog)?.listView?.let { list ->
            if (list.onItemSelectedListener == null) list.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
                override fun onItemSelected(parent: AdapterView<*>, item: View?, index: Int, id: Long) = focus(window)
                override fun onNothingSelected(parent: AdapterView<*>) = focus(window)
            }
        }
    }

    private fun watch(owner: Activity, window: Window) {
        fun windowFocus(gained: Boolean) {
            if (host !== owner) return
            if (gained && active !== window) {
                active = window
                signal("resume", (owner as? SetupWizardActivity)?.narrationHandle ?: 0L)
            } else if (!gained && active === window) {
                active = null
                signal("blur")
            }
        }
        val root = window.decorView
        if (observed.put(window, Unit) == null) {
            root.viewTreeObserver.addOnWindowFocusChangeListener(::windowFocus)
            root.viewTreeObserver.addOnGlobalFocusChangeListener { _, _ -> focus(window) }
            root.addOnAttachStateChangeListener(object : View.OnAttachStateChangeListener {
                override fun onViewAttachedToWindow(view: View) = Unit
                override fun onViewDetachedFromWindow(view: View) = windowFocus(false)
            })
        }
        if (root.hasWindowFocus()) windowFocus(true)
    }

    private fun focus(window: Window) {
        if (!enabled || active !== window || !window.decorView.hasWindowFocus()) return
        if (host is SetupWizardActivity) {
            signal("wizard")
        } else {
            val secure = window.attributes.flags and WindowManager.LayoutParams.FLAG_SECURE != 0
            signal("focus", target = if (secure) null else window.currentFocus)
        }
    }

    @Suppress("unused")
    private fun timer(token: Long, delay: Int) {
        main.postDelayed({ signal("timer", token) }, delay.toLong())
    }

    @Suppress("unused", "DEPRECATION")
    private fun perform(command: String, value: String, token: Long) {
        when (command) {
            "enable", "disable" -> {
                prefs.edit().putBoolean(KEY, command == "enable").apply()
                (host as? MainActivity)?.syncMenuVisibility()
            }
            "focus" -> main.post { active?.let(::focus) }
            "back" -> (host as? SetupWizardActivity)?.onBackPressed()
            "announce" -> active?.decorView?.announceForAccessibility(value)
            "stop" -> {
                clip?.release()
                clip = null
                voice?.stop()
            }
            "release" -> {
                voice?.close()
                voice = null
            }
            "start" -> {
                voice = MenuVoice(app, value) { kind, id -> main.post { signal(kind, id) } }
                voice?.start(token)
            }
            "say" -> voice?.speak(value, token)
            "clip" -> playClip(value, token)
        }
    }

    private fun playClip(name: String, token: Long) {
        fun finish(player: MediaPlayer?, ok: Boolean) {
            main.post {
                if (clip === player) {
                    clip = null
                    player?.release()
                    signal(if (ok) "done" else "error", token)
                }
            }
        }
        try {
            val id = app.resources.getIdentifier("narrator_$name", "raw", app.packageName)
            val player = MediaPlayer().also { clip = it }
            player.setAudioAttributes(MenuVoice.audio)
            app.resources.openRawResourceFd(id).use { player.setDataSource(it.fileDescriptor, it.startOffset, it.length) }
            player.setOnPreparedListener { if (clip === it) it.start() }
            player.setOnCompletionListener { finish(it, true) }
            player.setOnErrorListener { p, _, _ -> finish(p, false); true }
            player.prepareAsync()
        } catch (_: Exception) { finish(clip, false) }
    }
}
