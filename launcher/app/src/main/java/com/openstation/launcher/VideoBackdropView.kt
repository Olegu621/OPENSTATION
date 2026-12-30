package com.openstation.launcher

import android.content.Context
import android.media.MediaPlayer
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.util.Log
import android.view.SurfaceHolder
import android.view.SurfaceView

/** One hardware decoder. All MediaPlayer calls, including release, run on the same looper. */
internal class VideoBackdropView(context: Context) : SurfaceView(context), SurfaceHolder.Callback {
    private val ui = Handler(Looper.getMainLooper())
    private var thread: HandlerThread? = null
    private var worker: Handler? = null
    private var player: MediaPlayer? = null // worker only
    private var ready = false
    private var resource = 0
    @Volatile private var generation = 0L
    var onFirstFrameReady: (() -> Unit)? = null
    var onPlaybackError: (() -> Unit)? = null

    init {
        visibility = GONE
        holder.addCallback(this)
    }

    fun play(resId: Int) {
        if (worker == null) {
            val t = HandlerThread("SaverVideo")
            thread = t
            t.start()
            worker = Handler(t.looper)
        }
        resource = resId
        if (visibility != VISIBLE) visibility = VISIBLE else if (ready) prepare()
    }

    fun stop() {
        resource = 0
        generation++
        visibility = GONE
        worker?.post { dispose() }
    }

    fun release() {
        stop()
        thread?.quitSafely()
        thread = null
        worker = null
    }

    private fun dispose() {
        val old = player ?: return
        player = null
        try { old.release() } catch (_: RuntimeException) {}
    }

    private fun prepare() {
        val id = resource
        if (id == 0) return
        val token = ++generation
        val surface = holder.surface
        worker?.post {
            if (token != generation) return@post
            dispose()
            fun fail() {
                if (token != generation) return
                dispose()
                ui.post { if (token == generation) onPlaybackError?.invoke() }
            }
            try {
                val p = MediaPlayer()
                player = p
                p.setSurface(surface)
                resources.openRawResourceFd(id).use { fd ->
                    p.setDataSource(fd.fileDescriptor, fd.startOffset, fd.length)
                }
                p.setVolume(0f, 0f)
                p.isLooping = true
                p.setOnPreparedListener {
                    if (token == generation && it === player) {
                        try { it.start() } catch (_: RuntimeException) { fail() }
                    }
                }
                p.setOnInfoListener { mp, what, _ ->
                    if (token == generation && mp === player && what == MediaPlayer.MEDIA_INFO_VIDEO_RENDERING_START) {
                        ui.post { if (token == generation) onFirstFrameReady?.invoke() }
                    }
                    false
                }
                p.setOnErrorListener { mp, what, extra ->
                    if (mp === player && token == generation) {
                        Log.w("SaverVideo", "Playback error $what ($extra)")
                        fail()
                    }
                    true
                }
                p.prepareAsync()
            } catch (e: Exception) {
                Log.w("SaverVideo", "Cannot start video $id", e)
                fail()
            }
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        ready = true
        prepare()
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) = Unit

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        ready = false
        generation++
        worker?.post { dispose() }
    }

    override fun onDetachedFromWindow() {
        stop()
        super.onDetachedFromWindow()
    }
}
