package com.openstation.launcher

import android.animation.Animator
import android.animation.AnimatorListenerAdapter
import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.view.PixelCopy
import android.view.View
import android.view.animation.AccelerateDecelerateInterpolator
import android.widget.FrameLayout
import android.widget.ImageView
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.ThreadFactory
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import kotlin.math.max

/** Draw beneath the home wallpaper. On pre-Android 11 SurfaceView alpha cannot
 * mix video with a photo, so always dissolve the opaque layer ABOVE the decoder. */
internal class SaverBackdrop(context: Context) : FrameLayout(context) {
    var homeLayer: View? = null
    // Built-in photos get this gradient once on the decoder thread. For a live
    // SurfaceView it must be above the surface and below the incoming photo.
    private fun tint() = GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
        intArrayOf(0x87071122.toInt(), 0x47050b18, 0x56050913, 0xb9020610.toInt()))
    val loadingShade = View(context).apply {
        background = tint()
        alpha = 0f
        visibility = INVISIBLE
    }
    private val videoShade = View(context).apply {
        background = tint()
        visibility = INVISIBLE
    }
    private val main = Handler(Looper.getMainLooper())
    private val decoder = ThreadPoolExecutor(0, 1, 10L, TimeUnit.SECONDS, LinkedBlockingQueue<Runnable>(),
        ThreadFactory { task -> Thread(task, "SaverImage") })
    private val video = VideoBackdropView(context)
    private val a = photoView()
    private val b = photoView()
    private var photo: ImageView? = null
    private var showingVideo = false
    private var reveal = 0f
    private var available = 0f
    private var visibleId: String? = null
    private var goal: String? = null
    private var busy = false
    private var released = false
    private var animation: ValueAnimator? = null
    private var ready: Pair<String, Bitmap>? = null
    // If UP arrives during a warm decode, hand the same job to the transition.
    // Only the UI thread chooses the destination of the result.
    private var warming: String? = null
    @Volatile private var generation = 0L
    private val failedVideo = Runnable { video.onPlaybackError?.invoke() }

    init {
        visibility = INVISIBLE
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        addView(video, LayoutParams(-1, -1))
        addView(videoShade, LayoutParams(-1, -1))
        addView(a, LayoutParams(-1, -1))
        addView(b, LayoutParams(-1, -1))
    }

    private fun photoView() = object : ImageView(context) {
        override fun hasOverlappingRendering() = false
    }.apply {
        scaleType = ImageView.ScaleType.CENTER_CROP
        visibility = INVISIBLE
    }

    fun preload(id: String) {
        if (busy || released || visibility == VISIBLE || ready?.first == id || warming == id) return
        // Never start video playback or contact the station while preloading.
        if (id == ScreensaverScenes.SCENE_FIREPLACE || id == ScreensaverScenes.SCENE_PLANET_EARTH ||
            id == ScreensaverScenes.SCENE_CUSTOM) return
        discardPreload()
        warming = id
        loadPhoto(id, ++generation)
    }

    fun discardPreload() {
        if (!busy) {
            generation++
            warming = null
            decoder.queue.clear()
        }
        if (ready != null && photo !== a) hide(a)
        ready = null
    }

    fun setReveal(fraction: Float) {
        reveal = fraction.coerceIn(0f, 1f)
        homeLayer?.alpha = 1f - reveal * available
        loadingShade.alpha = reveal * (1f - available)
    }

    fun show(scene: ScreensaverScenes.SceneSpec) {
        if (released) return
        if ((ready != null && ready?.first != scene.id) || (warming != null && warming != scene.id))
            discardPreload()
        // The home photo and its scrim can fade independently. Avoid a 1080p
        // temporary render target while the clock and widgets are moving.
        if (Build.VERSION.SDK_INT >= 24) homeLayer?.forceHasOverlappingRendering(false)
        visibility = VISIBLE
        goal = scene.id
        advance()
    }

    // Coalesce held buttons. Keep at most one incoming and one outgoing frame.
    private fun advance() {
        val id = goal ?: return
        if (busy || visibleId == id) return
        busy = true
        if (warming == id) return
        val token = ++generation
        when (id) {
            ScreensaverScenes.SCENE_PLANET_EARTH -> changeVideo(id, rawResId("saver_earth"), token)
            ScreensaverScenes.SCENE_FIREPLACE -> changeVideo(id, rawResId("saver_fireplace"), token)
            else -> loadPhoto(id, token)
        }
    }

    private fun complete(id: String) {
        visibleId = id
        busy = false
        advance()
    }

    private fun fade(ms: Long, frame: (Float) -> Unit, done: () -> Unit) {
        if (!TvStage.motionEnabled(this)) {
            frame(1f)
            done()
            return
        }
        val animator = ValueAnimator.ofFloat(0f, 1f)
        animation = animator
        animator.duration = ms
        animator.interpolator = AccelerateDecelerateInterpolator()
        animator.addUpdateListener { frame(it.animatedFraction) }
        animator.addListener(object : AnimatorListenerAdapter() {
            override fun onAnimationEnd(anim: Animator) {
                if (animation !== anim) return
                animation = null
                done()
            }
        })
        animator.start()
    }

    private fun blend(frame: (Float) -> Unit, done: () -> Unit) {
        if (available == 1f) {
            fade(1650, frame, done)
        } else {
            // The first frame may arrive well into the home animation.
            frame(1f)
            if (reveal <= .01f) {
                available = 1f
                setReveal(reveal)
                done()
                return
            }
            val from = available
            fade(if (reveal < .25f) 450 else 1050, {
                available = from + (1f - from) * it
                setReveal(reveal)
            }, done)
        }
    }

    private fun preparePhoto(src: Bitmap, owned: Boolean, w: Int, h: Int): Bitmap {
        // A custom wallpaper may also be in use by the launcher or the editor.
        // Never paint into it, even when it happens to be mutable.
        val image = if (owned && src.isMutable && src.width == w && src.height == h) src
        else Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(image)
        if (image !== src) {
            val scale = max(w.toFloat() / src.width, h.toFloat() / src.height)
            val dx = (w - src.width * scale) * .5f
            val dy = (h - src.height * scale) * .5f
            canvas.drawBitmap(src, null, RectF(dx, dy, w - dx, h - dy),
                Paint(Paint.FILTER_BITMAP_FLAG or Paint.DITHER_FLAG))
        }
        tint().apply { setBounds(0, 0, w, h) }.draw(canvas)
        image.setHasAlpha(false)
        image.density = Bitmap.DENSITY_NONE
        image.prepareToDraw()
        return image
    }

    private fun loadPhoto(id: String, token: Long) {
        val cached = ready?.takeIf { it.first == id }?.second
        ready = null
        if (cached != null && !cached.isRecycled) {
            present(id, cached)
            return
        }
        val app = context.applicationContext
        val target = resources.displayMetrics.widthPixels.coerceIn(960, 1920)
        val targetHeight = resources.displayMetrics.heightPixels.coerceIn(540, 1080)
        val res = when (id) {
            ScreensaverScenes.SCENE_BIOLUMINESCENT -> R.drawable.saver_bioluminescent
            ScreensaverScenes.SCENE_DOLOMITES -> R.drawable.saver_dolomites
            ScreensaverScenes.SCENE_MIST_FOREST -> R.drawable.saver_forest
            else -> R.drawable.saver_aurora
        }
        decoder.execute {
            if (generation != token) return@execute
            val bitmap = try {
                val custom = if (id == ScreensaverScenes.SCENE_CUSTOM) {
                    if (LiquidGlassKit.syncCustomBackgroundFromDaemon(app)) MainActivity.refreshWallpaperFromService()
                    LiquidGlassKit.customScreensaverBitmap?.takeUnless { it.isRecycled }
                } else null
                val result = custom ?: run {
                    val options = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                    BitmapFactory.decodeResource(app.resources, res, options)
                    options.inJustDecodeBounds = false
                    options.inScaled = false
                    options.inMutable = true
                    options.inPreferredConfig = Bitmap.Config.RGB_565
                    options.inSampleSize = minOf(options.outWidth / target,
                        options.outHeight / targetHeight).coerceAtLeast(1)
                    BitmapFactory.decodeResource(app.resources, res, options)
                }
                if (generation != token) return@execute
                result?.let { preparePhoto(it, custom == null, target, targetHeight) }
            } catch (_: OutOfMemoryError) { null } catch (_: Exception) { null }
            main.post {
                if (generation != token) return@post
                warming = null
                if (!busy) {
                    if (bitmap != null) {
                        ready = id to bitmap
                        a.setImageBitmap(bitmap)
                    }
                    return@post
                }
                if (goal != id || bitmap == null || bitmap.isRecycled) {
                    if (goal == id) goal = visibleId
                    busy = false
                    advance()
                    return@post
                }
                present(id, bitmap)
            }
        }
    }

    private fun present(id: String, bitmap: Bitmap) {
        val previous = photo
        val next = if (previous === a) b else a
        if ((next.drawable as? android.graphics.drawable.BitmapDrawable)?.bitmap !== bitmap)
            next.setImageBitmap(bitmap)
        next.alpha = 0f
        next.visibility = VISIBLE
        // PixelCopy temporarily raises the video tint above the last frame.
        // The new photo already contains its own shade. Keep it above both.
        if (previous != null || showingVideo) next.bringToFront()
        blend({ next.alpha = it }) {
            previous?.let { hide(it) }
            photo = next
            if (showingVideo) stopVideo()
            complete(id)
        }
    }

    private fun hide(layer: ImageView) {
        layer.visibility = INVISIBLE
        layer.setImageDrawable(null)
    }

    private fun stopVideo() {
        main.removeCallbacks(failedVideo)
        video.onFirstFrameReady = null
        video.onPlaybackError = null
        video.stop()
        videoShade.visibility = INVISIBLE
        showingVideo = false
    }

    private fun rawResId(name: String): Int =
        resources.getIdentifier(name, "raw", context.packageName)

    private fun changeVideo(id: String, res: Int, token: Long) {
        if (res == 0) {
            if (token != generation) return
            busy = false
            if (goal == id) goal = ScreensaverScenes.SCENE_AURORA
            advance()
            return
        }
        fun start() {
            if (token != generation) return
            video.onFirstFrameReady = {
                if (token == generation) {
                    main.removeCallbacks(failedVideo)
                    video.onFirstFrameReady = null
                    showingVideo = true
                    videoShade.visibility = VISIBLE
                    val previous = photo
                    blend({ previous?.alpha = 1f - it }) {
                        previous?.let { hide(it) }
                        photo = null
                        complete(id)
                    }
                }
            }
            video.onPlaybackError = {
                if (token == generation) {
                    cancelFade()
                    if (photo != null) photo?.alpha = 1f else {
                        available = 0f
                        setReveal(reveal)
                    }
                    stopVideo()
                    visibleId = null
                    busy = false
                    if (goal == id) goal = ScreensaverScenes.SCENE_AURORA
                    advance()
                }
            }
            main.postDelayed(failedVideo, 6500)
            video.play(res)
        }
        if (!showingVideo) {
            start()
            return
        }
        // There is only one decoder. Keep the last frame above the surface
        // until MEDIA_INFO_VIDEO_RENDERING_START arrives for the new resource.
        video.onPlaybackError = null
        val copied: (Bitmap?) -> Unit = { image ->
            if (token == generation) {
                if (image != null) {
                    a.setImageBitmap(image)
                    a.alpha = 1f
                    a.visibility = VISIBLE
                    videoShade.bringToFront()
                    photo = a
                    postOnAnimation { start() }
                } else {
                    // Older or restricted video planes may not support PixelCopy.
                    fade(800, { available = 1f - it; setReveal(reveal) }) { start() }
                }
            }
        }
        if (Build.VERSION.SDK_INT >= 24) {
            try {
                val w = width.coerceIn(960, 1920)
                val image = Bitmap.createBitmap(w, w * 9 / 16, Bitmap.Config.RGB_565)
                PixelCopy.request(video, image, { status ->
                    copied(if (status == PixelCopy.SUCCESS) image else null)
                }, main)
                return
            } catch (_: IllegalArgumentException) {
                // Surface was invalidated before the copy started.
            } catch (_: OutOfMemoryError) {
                // Prefer a wallpaper dissolve when the extra frame cannot fit.
            }
        }
        copied(null)
    }

    private fun cancelFade() {
        val previous = animation
        animation = null
        previous?.cancel()
    }

    fun clear() {
        generation++
        warming = null
        ready = null
        decoder.queue.clear()
        cancelFade()
        goal = null
        visibleId = null
        busy = false
        available = 0f
        setReveal(0f)
        if (Build.VERSION.SDK_INT >= 24) homeLayer?.forceHasOverlappingRendering(true)
        hide(a)
        hide(b)
        photo = null
        stopVideo()
        visibility = INVISIBLE
    }

    fun release() {
        if (released) return
        released = true
        ready = null
        clear()
        video.release()
        decoder.shutdownNow()
        homeLayer = null
    }
}
