package com.openstation.launcher

import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.ServiceConnection
import android.media.AudioAttributes
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import android.speech.tts.Voice

/** Android can fall back to the default TTS even when passed a package.
 * Reject that bind, and require proof of the connected component before
 * sending any text. Unsupported connection paths get only packaged clips.
 */
internal class MenuVoice(
    app: Context, private val engine: String, private val report: (String, Long) -> Unit
) : ContextWrapper(app) {
    companion object {
        val audio: AudioAttributes = AudioAttributes.Builder()
            .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
            .setUsage(if (Build.VERSION.SDK_INT >= 26) AudioAttributes.USAGE_ASSISTANT
                else AudioAttributes.USAGE_ASSISTANCE_ACCESSIBILITY).build()
    }

    private val main = Handler(Looper.getMainLooper())
    private var tts: TextToSpeech? = null
    private var bound: ServiceConnection? = null
    @Volatile private var connected = false
    private var selected: String? = null

    override fun bindService(intent: Intent, conn: ServiceConnection, flags: Int): Boolean {
        if (intent.action != TextToSpeech.Engine.INTENT_ACTION_TTS_SERVICE ||
            intent.`package` != engine || bound != null) return false
        val guard = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName, binder: IBinder) {
                if (bound !== this || name.packageName != engine) return
                connected = true
                conn.onServiceConnected(name, binder)
            }
            override fun onServiceDisconnected(name: ComponentName) {
                connected = false
                conn.onServiceDisconnected(name)
            }
        }
        return super.bindService(intent, guard, flags).also { if (it) bound = guard }
    }

    override fun unbindService(conn: ServiceConnection) {
        val guard = bound ?: return
        bound = null
        connected = false
        super.unbindService(guard)
    }

    private val progress = object : UtteranceProgressListener() {
        override fun onStart(id: String) = Unit
        override fun onDone(id: String) { id.toLongOrNull()?.let { report("done", it) } }
        @Deprecated("Android TTS callback")
        override fun onError(id: String) { id.toLongOrNull()?.let { report("error", it) } }
    }

    private fun offline(voice: Voice) = voice.locale.language == "ru" &&
        !voice.isNetworkConnectionRequired && TextToSpeech.Engine.KEY_FEATURE_NOT_INSTALLED !in voice.features

    private fun configure(t: TextToSpeech): Boolean {
        if (!connected) return false
        val voice = t.voices.orEmpty().firstOrNull(::offline) ?: return false
        selected = voice.name
        return t.setVoice(voice) == TextToSpeech.SUCCESS && verified(t) &&
            t.setAudioAttributes(audio) == TextToSpeech.SUCCESS &&
            t.setOnUtteranceProgressListener(progress) == TextToSpeech.SUCCESS
    }

    private fun verified(t: TextToSpeech) =
        connected && t.voice?.let { it.name == selected && offline(it) } == true

    fun start(token: Long) {
        try {
            tts = TextToSpeech(this, { status ->
                main.post {
                    val t = tts ?: return@post
                    val ok = status == TextToSpeech.SUCCESS && runCatching { configure(t) }.getOrDefault(false)
                    report(if (ok) "ready" else "failed", token)
                }
            }, engine)
        } catch (_: Exception) { report("failed", token) }
    }

    fun speak(text: String, token: Long) {
        val ok = runCatching {
            val t = tts ?: return@runCatching false
            verified(t) && t.speak(text, TextToSpeech.QUEUE_FLUSH, null, token.toString()) == TextToSpeech.SUCCESS
        }.getOrDefault(false)
        if (!ok) report("error", token)
    }

    fun stop() { runCatching { tts?.stop() } }
    fun close() {
        runCatching { tts?.shutdown() }
        tts = null
        bound?.let { runCatching { unbindService(it) } }
    }
}
