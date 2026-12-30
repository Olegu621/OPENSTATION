package com.openstation.launcher

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Color
import android.graphics.ColorMatrixColorFilter
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.widget.ImageView
import kotlin.concurrent.thread

/** One shared raster of the original 416 strokes. The player never tessellates them on entry. */
internal class StationWaveCover(context: Context, service: String) : ImageView(context) {
    companion object {
        // Only accessed on the UI thread. The worker holds no Activity or View.
        private var raster: Bitmap? = null
        private var loading = false
        // The listening panel shares the browser's raster, including on a cold launch.
        val placeholder: Bitmap? get() = raster?.takeUnless { it.isRecycled }
        val pending: Boolean get() = loading
        private val waiting = mutableSetOf<StationWaveCover>()

        fun preload(context: Context) {
            if (raster != null || loading) return
            loading = true
            val resources = context.applicationContext.resources
            val width = resources.displayMetrics.widthPixels
            val height = resources.displayMetrics.heightPixels
            val main = Handler(Looper.getMainLooper())
            thread(name = "PlayerArtwork", isDaemon = true) {
                Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND)
                val image = BitmapFactory.decodeResource(resources, R.drawable.station_wave)
                image?.prepareToDraw()
                main.post {
                    raster = image
                    loading = false
                    waiting.forEach { it.setImageBitmap(image) }
                    waiting.clear()
                }
                TvStage.prepareBackdrop(TvStage.Style.MUSIC, width, height)
                TvStage.prepareBackdrop(TvStage.Style.STATION, width, height)
            }
        }
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        raster?.let { setImageBitmap(it); return }
        waiting.add(this)
        preload(context)
    }

    override fun onDetachedFromWindow() {
        waiting.remove(this)
        super.onDetachedFromWindow()
    }

    // Reuse the same illustration with a distinct tint on each player's empty cover.
    init {
        val tone = when (service) {
            "spotify" -> 0xff27db9e.toInt()
            "tidal" -> 0xff26dbff.toInt()
            "qobuz" -> 0xff737aff.toInt()
            "navidrome" -> 0xffce81fd.toInt()
            "radio" -> 0xff5d9ffa.toInt()
            "soundcloud" -> 0xffff8844.toInt()
            else -> 0
        }
        if (tone != 0) {
            val r = Color.red(tone) / 255f
            val g = Color.green(tone) / 255f
            val b = Color.blue(tone) / 255f
            colorFilter = ColorMatrixColorFilter(floatArrayOf(
                r, .18f, .08f, 0f, 0f,
                .77f * g, .46f, .07f, 0f, 0f,
                .74f * b, .19f, .54f, 0f, 0f,
                0f, 0f, 0f, 1f, 0f
            ))
        }
    }
}
