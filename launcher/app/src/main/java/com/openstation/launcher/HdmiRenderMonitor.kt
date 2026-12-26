package com.openstation.launcher

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.Handler
import android.os.HandlerThread
import java.io.File

/** Observes HDMI without changing Android power state or the audio service. */
internal class HdmiRenderMonitor(
    private val context: Context,
    private val handler: Handler,
    private val onChanged: (Boolean) -> Unit
) {
    @Volatile
    private var started = false
    private var registered = false
    private var lastDecision: Boolean? = null
    private var ioThread: HandlerThread? = null
    @Volatile private var ioHandler: Handler? = null
    private val poll = Runnable { refreshOnIo() }
    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            // Read hardware rather than trusting a stale sticky broadcast.
            scheduleRefreshNow()
        }
    }

    fun start() {
        if (started) return
        started = true
        lastDecision = null
        val t = HandlerThread("HdmiRenderIo").apply { start() }
        ioThread = t
        ioHandler = Handler(t.looper)
        try {
            context.registerReceiverCompat(receiver, IntentFilter("android.intent.action.HDMI_PLUGGED"), exported = true)
            registered = true
        } catch (_: RuntimeException) {
            // Some firmware does not expose the broadcast; the slow poll remains.
        }
        scheduleRefreshNow()
    }

    fun stop() {
        started = false
        ioHandler?.removeCallbacksAndMessages(null)
        try { ioThread?.quitSafely() } catch (_: Throwable) {}
        ioHandler = null
        ioThread = null
        if (registered) {
            try { context.unregisterReceiver(receiver) } catch (_: IllegalArgumentException) {}
            registered = false
        }
    }

    private fun scheduleRefreshNow() {
        val io = ioHandler ?: return
        io.removeCallbacks(poll)
        io.post(poll)
    }

    private fun refreshOnIo() {
        val io = ioHandler ?: return
        if (!started || io.looper.thread !== Thread.currentThread()) return
        io.removeCallbacks(poll)
        val render = HdmiRenderPolicy.shouldRender(
            readState("/sys/class/amhdmitx/amhdmitx0/hpd_state"),
            readState("/sys/class/switch/hdmi/state")
        )
        handler.post {
            if (!started || io !== ioHandler) return@post
            if (render != lastDecision) {
                lastDecision = render
                onChanged(render)
            }
        }
        // Covers missed hotplug events. Unknown/unsupported hardware keeps its UI.
        if (started && io === ioHandler) io.postDelayed(poll, 2000L)
    }

    private fun readState(path: String): String? = try {
        File(path).bufferedReader().use { it.readLine() }
    } catch (_: Exception) {
        null
    }
}
