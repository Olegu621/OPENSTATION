package com.openstation.launcher

import android.animation.ValueAnimator
import android.content.res.ColorStateList
import android.graphics.*
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.os.Build
import android.provider.Settings
import android.view.View
import android.view.animation.DecelerateInterpolator
import android.widget.TextView
import kotlin.math.roundToInt

/** Common background, focus and navigation for full-screen TV pages. */
internal object TvStage {
    val INK = 0xff11141d.toInt()
    val WHITE = Color.WHITE
    val MUTED = 0xffc1c7d2.toInt()
    val BLUE = 0xff90d1ff.toInt()
    val GOLD = 0xffffd795.toInt()
    val DEEP_BLUE = 0xff285478.toInt()
    enum class Style { MUSIC, MARKET, RADIO, HOUSE, SETTINGS, STATION }

    private val focused = intArrayOf(android.R.attr.state_focused)
    private val pressed = intArrayOf(android.R.attr.state_pressed)
    private val selectedTab = intArrayOf(android.R.attr.state_selected)
    private val normal = intArrayOf()
    private val tabColors = ColorStateList(
        arrayOf(pressed, focused, selectedTab, normal), intArrayOf(INK, INK, WHITE, MUTED)
    )
    private class TabBackground(radius: Float) : StateListDrawable() {
        init {
            addState(pressed, face(0xffddeafe.toInt(), radius))
            addState(focused, face(WHITE, radius))
            addState(selectedTab, face(0x20ffffff, radius))
            addState(normal, face(Color.TRANSPARENT, radius))
        }
    }

    fun motionEnabled(view: View): Boolean =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) ValueAnimator.areAnimatorsEnabled()
        else Settings.Global.getFloat(view.context.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) > 0f

    private val easing = DecelerateInterpolator(1.5f)
    fun enterPanel(view: View, offsetPx: Int) {
        view.animate().cancel()
        if (!motionEnabled(view)) {
            view.translationY = 0f
            return
        }
        view.translationY = offsetPx.toFloat()
        view.animate().translationY(0f).setDuration(175L).setInterpolator(easing).start()
    }

    fun colors(base: Int, active: Int = INK) = ColorStateList(
        arrayOf(pressed, focused, normal), intArrayOf(active, active, base)
    )

    fun face(fill: Int, radiusPx: Float) = GradientDrawable().apply {
        cornerRadius = radiusPx
        setColor(fill)
    }

    fun focus(view: View, base: Int = Color.TRANSPARENT, radius: Float = 14f) {
        val r = radius * view.resources.displayMetrics.density
        view.background = StateListDrawable().apply {
            addState(pressed, face(0xffddeafe.toInt(), r))
            addState(focused, face(WHITE, r))
            addState(normal, face(base, r))
        }
        SpatialUiKit.disableSystemHighlight(view)
    }

    fun tab(view: TextView, selected: Boolean) {
        if (view.background !is TabBackground) {
            view.background = TabBackground(32f * view.resources.displayMetrics.density)
            view.setTextColor(tabColors)
            SpatialUiKit.disableSystemHighlight(view)
        }
        view.isSelected = selected
    }

    fun backdrop(root: View, style: Style) {
        root.background = Atmosphere(style)
    }

    // At most four 480×270 textures (~2 MiB). Keys include the original
    // bounds because the radial lights are sized by viewport width.
    private data class BackdropKey(val style: Style, val width: Int, val height: Int)
    private val backdropCache = android.util.LruCache<BackdropKey, Bitmap>(4)

    /** Worker thread. Only the finished, immutable-in-use bitmap crosses threads. */
    fun prepareBackdrop(style: Style, width: Int, height: Int) {
        if (width <= 0 || height <= 0 || backdropCache.get(BackdropKey(style, width, height)) != null) return
        val background = Atmosphere(style)
        background.setBounds(0, 0, width, height)
        background.raster(width.toFloat(), height.toFloat()).prepareToDraw()
    }

    private class Atmosphere(private val style: Style) : Drawable() {
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.DITHER_FLAG)
        private class Light(val shader: Shader, val area: RectF)
        private val lights = ArrayList<Light>(3)
        private val contours = ArrayList<RectF>()
        private val texturePaint = Paint(Paint.FILTER_BITMAP_FLAG or Paint.DITHER_FLAG)
        private val target = RectF()
        private var texture: Bitmap? = null
        override fun onBoundsChange(bounds: Rect) {
            val w = bounds.width().toFloat()
            val h = bounds.height().toFloat()
            if (w <= 0f || h <= 0f) return
            texture = null
            lights.clear()
            contours.clear()
            texture = backdropCache.get(BackdropKey(style, bounds.width(), bounds.height()))
            if (texture != null && style != Style.MARKET) return
            fun glow(x: Float, y: Float, r: Float, color: Int) {
                val cx = w*x
                val cy = h*y
                val radius = w*r
                val gradient = RadialGradient(cx, cy, radius, intArrayOf(
                    color, Color.argb((Color.alpha(color)*.42f).roundToInt(), Color.red(color),
                        Color.green(color), Color.blue(color)), color and 0xffffff
                ), floatArrayOf(0f,.52f,1f), Shader.TileMode.CLAMP)
                // The gradient is transparent beyond its radius. Don't shade those pixels.
                val area = RectF(cx - radius, cy - radius, cx + radius, cy + radius)
                if (area.intersect(0f, 0f, w, h)) lights.add(Light(gradient, area))
            }
            when (style) {
                Style.MUSIC -> {
                    glow(.68f,.03f,.64f,0xeb485995.toInt())
                    glow(.61f,.85f,.72f,0xc5783946.toInt())
                    glow(.84f,.67f,.42f,0x80622c20.toInt())
                }
                Style.MARKET -> {
                    glow(.63f,-.1f,.62f,0xb4375186.toInt())
                    glow(.80f,.37f,.49f,0xde0d6793.toInt())
                    for (i in 0..31) {
                        val rx = w*(.151f+i*.0066f)
                        val ry = h*(.238f+i*.0067f)
                        val cx = w*(.795f-i*.001f)
                        contours.add(RectF(cx-rx,.40f*h-ry,cx+rx,.40f*h+ry))
                    }
                }
                Style.RADIO -> {
                    glow(.22f,.55f,.5f,0xff204681.toInt())
                    glow(-.03f,.20f,.43f,0xb765387b.toInt())
                }
                Style.HOUSE -> {
                    glow(.23f,.47f,.44f,0xca204e73.toInt())
                    glow(.05f,.17f,.32f,0x8c543c5d.toInt())
                }
                Style.SETTINGS -> {
                    glow(.73f,.42f,.41f,0xcc3e3966.toInt())
                    glow(.83f,.54f,.28f,0x724b3945)
                }
                Style.STATION -> {
                    glow(.12f,.1f,.56f,0x99404272.toInt())
                    glow(.63f,.28f,.47f,0x90355471.toInt())
                }
            }
        }
        // Only low-frequency light is rasterized. Thin market rings stay at TV resolution.
        fun raster(w: Float, h: Float): Bitmap = texture ?: run {
            val key = BackdropKey(style, bounds.width(), bounds.height())
            // An invisible page may receive its bounds before preloading completes.
            backdropCache.get(key)?.let { texture = it; return@run it }
            val tw = (w / 4).roundToInt().coerceIn(1, 480)
            val th = (h / 4).roundToInt().coerceIn(1, 270)
            val bitmap = Bitmap.createBitmap(tw, th, Bitmap.Config.ARGB_8888)
            bitmap.setHasAlpha(false)
            val buf = Canvas(bitmap)
            buf.drawColor(INK)
            buf.scale(tw / w, th / h)
            paint.style = Paint.Style.FILL
            paint.color = INK
            for (light in lights) {
                paint.shader = light.shader
                buf.drawRect(light.area, paint)
            }
            paint.shader = null
            texture = bitmap
            backdropCache.put(key, bitmap)
            bitmap
        }
        override fun draw(canvas: Canvas) {
            val w = bounds.width().toFloat()
            val h = bounds.height().toFloat()
            if (w <= 0f || h <= 0f) return
            val count = canvas.save()
            canvas.translate(bounds.left.toFloat(), bounds.top.toFloat())
            val back = raster(w, h)
            target.set(0f, 0f, w, h)
            canvas.drawBitmap(back, null, target, texturePaint)
            if (contours.isNotEmpty()) {
                canvas.rotate(-27f,.786f*w,.40f*h)
                paint.style = Paint.Style.STROKE
                paint.strokeWidth = w / 1430f
                paint.color = 0x1291dbff
                // A compound path creates a screen-sized software mask on older TV GPUs.
                for (i in contours.indices) canvas.drawOval(contours[i], paint)
            }
            canvas.restoreToCount(count)
        }
        override fun setAlpha(alpha: Int) {}
        override fun setColorFilter(filter: ColorFilter?) {}
        @Suppress("DEPRECATION")
        override fun getOpacity() = PixelFormat.OPAQUE
    }
}
