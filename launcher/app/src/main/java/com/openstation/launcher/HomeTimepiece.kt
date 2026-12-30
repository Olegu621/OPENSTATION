package com.openstation.launcher

import android.content.Context
import android.graphics.*
import android.graphics.drawable.GradientDrawable
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import java.util.concurrent.Executors
import kotlin.math.min
import kotlin.math.roundToInt

/** TV-only preference. Changing the living room clock must not alter the LED matrix. */
internal class HomeTimepiece(context: Context, private val sample: Boolean = false) : View(context) {
    enum class Style(val title: String) {
        SKY("Горизонт"), LIGHT("Воздух"), PIXELS("Аркада"), FLIP("Перекидные"), DIAL("Циферблат")
    }
    private companion object {
        val rasterizer = Executors.newSingleThreadExecutor { task ->
            Thread({
                Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND)
                task.run()
            }, "HomeClock").apply { isDaemon = true }
        }
        val main = Handler(Looper.getMainLooper())
        val regular = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        val white = 0xfffcfcfe.toInt()
        val ink = 0xff111a28.toInt()
    }

    private val prefs = context.getSharedPreferences("openstation_ui", Context.MODE_PRIVATE)
    var style = Style.values().firstOrNull { it.name == prefs.getString("tv_face", "") } ?: Style.SKY
        set(value) { if (field != value) { field = value; refreshFace() } }
    fun choose(face: Style) {
        style = face
        prefs.edit().putString("tv_face", face.name).apply()
    }

    private var time = "00:00"
    private var date = ""
    var compact = false
        set(value) {
            if (value == field) return
            field = value
            // The cached face is full size. Compact mode only scales its destination.
            if (raster != null && !preparing) {
                current = current?.copy(compact = value)
                invalidate()
            } else refreshFace()
        }
    fun update(value: String, day: String) {
        if (time == value && date == day) return
        if (value.length != 5 || value[2] != ':' || value.indices.any { it != 2 && !value[it].isDigit() }) return
        time = value
        date = day
        contentDescription = "$value, $day"
        refreshFace()
    }

    // One high-resolution raster per minute for the clock and its shadows.
    private data class Face(val w: Int, val h: Int, val time: String, val date: String,
                            val style: Style, val compact: Boolean, val sample: Boolean)
    private val destination = RectF()
    private val filtered = Paint(Paint.FILTER_BITMAP_FLAG)
    private var current: Face? = null
    private var raster: Bitmap? = null
    private var preparing = false
    private val direct by lazy { Painter() }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        refreshFace()
    }

    override fun onDetachedFromWindow() {
        current = null
        raster = null
        super.onDetachedFromWindow()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        refreshFace()
    }

    private fun refreshFace() {
        if (!isAttachedToWindow) return
        current = Face(width, height, time, date, style, compact, sample)
        // Keep the last complete frame across a minute change.
        if (sample || raster == null || width.toLong() * height > 2_100_000L) {
            raster = null
            invalidate()
        }
        prepareFace()
    }

    private fun prepareFace() {
        val spec = current ?: return
        // At 1080p this costs 3.5 MiB. Keep previews and unusually large views live.
        if (preparing || sample || spec.w <= 0 || spec.h <= 0 || spec.w.toLong() * spec.h > 2_100_000L) return
        preparing = true
        rasterizer.execute {
            val result = try {
                // Render large digits directly, without scaling up the compact widget face.
                val ratio = (min(spec.w / 480f, spec.h / 272f) * 1.36f).coerceAtMost(3.2f)
                val output = spec.copy(
                    w = (480 * ratio).roundToInt(), h = (272 * ratio).roundToInt(), compact = false
                )
                Bitmap.createBitmap(output.w, output.h, Bitmap.Config.ARGB_8888).also {
                    Painter().draw(Canvas(it), output)
                    it.prepareToDraw()
                }
            } catch (_: OutOfMemoryError) {
                null // The direct draw path remains usable under memory pressure.
            }
            main.post {
                preparing = false
                if (spec == current) {
                    raster = result
                    invalidate()
                } else {
                    // A change during drawing only needs the most recent request.
                    prepareFace()
                }
            }
        }
    }

    override fun onDraw(canvas: Canvas) {
        val image = raster
        if (image == null) current?.let { direct.draw(canvas, it) }
        else {
            val ratio = min(width / 480f, height / 272f) * if (compact) .66f else 1f
            val x = width * .5f
            val y = height * .5f
            destination.set(x - 240 * ratio, y - 136 * ratio, x + 240 * ratio, y + 136 * ratio)
            canvas.drawBitmap(image, null, destination, filtered)
        }
    }

    // The worker never reads Views or shares mutable Paint state with the UI.
    private class Painter {
        private val face = Paint(Paint.ANTI_ALIAS_FLAG).apply { textAlign = Paint.Align.CENTER }
        private val thin = Typeface.create("sans-serif-thin", Typeface.NORMAL)
        private val strong = Typeface.create("sans-serif-condensed", Typeface.BOLD)
        private val blue = 0xffa4defb.toInt()
        private val gold = 0xffffce87.toInt()
        // The clock raster is 480 × 272 in design coordinates. Fade inside it
        // on both axes so bright wallpaper has no visible rectangular seam.
        private val glow = RadialGradient(
            0f, 0f, 1f, intArrayOf(0x99061120.toInt(), 0x7a061120, 0x20061120, 0x00061120),
            floatArrayOf(0f, .34f, .76f, 1f), Shader.TileMode.CLAMP
        )
        private val ice = LinearGradient(0f,-88f,0f,54f,white,0xffc7e9ff.toInt(),Shader.TileMode.CLAMP)
        private val glyphs = arrayOf(
            "69996","26227","e168f","e161e","99f11","f8e1e","78e96","f1244","69696","6971e"
        ).map { s -> s.map { it.digitToInt(16) } }
        private fun pixelTime(canvas: Canvas, time: String) {
            val cell = 19f
            var x = -cell * 10.5f
            for (i in time.indices) {
                if (i == 2) {
                    face.color = gold
                    for (j in 1..3 step 2) canvas.drawRect(x, -66f+j*cell, x+cell-2, -68f+(j+1)*cell,face)
                    x += cell * 2
                    continue
                }
                face.color = white
                val bits = glyphs[time[i].digitToInt()]
                for (row in 0..4) for (col in 0..3) {
                    if (bits[row] and (8 shr col) == 0) continue
                    val left = x + cell * col
                    val top = -66f + cell * row
                    canvas.drawRect(left,top,left+cell-1,top+cell-1,face)
                }
                x += cell * 5
            }
        }

        fun draw(canvas: Canvas, spec: Face): Unit = with(canvas) {
            val (w, h, time, date, style, compact, sample) = spec
            val factor = min(w / 480f, h / 272f) * if (compact) .66f else 1f
            save()
            translate(w / 2f, h / 2f)
            scale(factor, factor)
            if (!sample) {
                save()
                scale(238f, 134f)
                face.color = white
                face.shader = glow
                drawCircle(0f, 0f, 1f, face)
                face.shader = null
                restore()
            }
            face.letterSpacing = 0f
            face.color = white
            face.typeface = regular
            when (style) {
                Style.SKY, Style.LIGHT -> {
                    val light = style == Style.LIGHT
                    face.textSize = if (light) 172f else 154f
                    face.typeface = if (light) thin else regular
                    face.letterSpacing = -.04f
                    face.textSize *= min(1f, 450f/face.measureText(time))
                    face.setShadowLayer(9f,0f,3f,0x66000915)
                    if (!light) face.shader = ice
                    drawText(time,0f,34f,face)
                    face.clearShadowLayer()
                    face.shader = null
                }
                Style.PIXELS -> pixelTime(canvas, time)
                Style.FLIP -> {
                    face.typeface = strong
                    face.textSize = 119f
                    for (i in 0..3) {
                        val x = (i-1.5f)*95f + if (i>1) 9f else -9f
                        face.color = 0xff233147.toInt()
                        drawRoundRect(x-44f,-85f,x+44f,45f,11f,11f,face)
                        face.color = white
                        val at = if (i>1) i+1 else i
                        drawText(time,at,at+1,x,22f,face)
                        face.color = ink
                        drawRect(x-44f,-21f,x+44f,-18f,face)
                    }
                    face.color = gold
                    drawCircle(0f,-36f,5f,face)
                    drawCircle(0f,-4f,5f,face)
                }
                Style.DIAL -> {
                    val hour = time.substring(0,2).toInt()
                    val minute = time.substring(3).toInt()
                    save()
                    translate(0f,-18f)
                    face.color = 0xdd101a2b.toInt()
                    drawCircle(0f,0f,110f,face)
                    for (i in 0 until 60) {
                        val major = i%5 == 0
                        face.color = if (major) white else 0x779ebed5
                        face.strokeWidth = if (major) 4f else 1.5f
                        drawLine(0f,-101f,0f,if (major) -90f else -97f,face)
                        rotate(6f)
                    }
                    fun hand(angle: Float, length: Float, stroke: Float, color: Int) {
                        save()
                        rotate(angle)
                        face.color = color
                        face.strokeWidth = stroke
                        drawLine(0f,7f,0f,-length,face)
                        restore()
                    }
                    face.strokeCap = Paint.Cap.ROUND
                    hand(hour*30f+minute*.5f,52f,10f,white)
                    hand(minute*6f,81f,6f,blue)
                    face.strokeCap = Paint.Cap.BUTT
                    face.color = gold
                    drawCircle(0f,0f,6f,face)
                    restore()
                }
            }
            if (!sample) {
                face.typeface = regular
                face.textSize = if (style == Style.DIAL) 19f else 22f
                face.letterSpacing = .025f
                if (date.isNotEmpty()) face.textSize *= min(1f, 442f/face.measureText(date))
                face.color = white
                face.setShadowLayer(6f,0f,1f,0xff06101b.toInt())
                drawText(date,0f,if (style == Style.DIAL) 125f else 87f,face)
                face.clearShadowLayer()
            }
            restore()
        }
    }

    fun picker(onDone: () -> Unit, onWallpaper: () -> Unit, onPreview: () -> Unit,
               mode: CompanionMode, onMode: (TextView) -> Unit): Pair<View, View> {
        val ctx = context
        fun dp(n: Int) = (resources.displayMetrics.density*n).roundToInt()
        fun column() = LinearLayout(ctx).apply { orientation = LinearLayout.VERTICAL; gravity = Gravity.CENTER }
        fun label(s: String, size: Float) = TextView(ctx).apply {
            text = s
            gravity = Gravity.CENTER
            typeface = regular
            textSize = size
            setTextColor(white)
            maxLines = 1
        }
        fun option(view: View, name: TextView, action: () -> Unit) {
            val bg = GradientDrawable().apply { cornerRadius = dp(15).toFloat() }
            fun show(focused: Boolean) {
                bg.setColor(if (focused) white else 0xff202c40.toInt())
                name.setTextColor(if (focused) ink else white)
            }
            view.background = bg
            view.isFocusable = true
            SpatialUiKit.disableSystemHighlight(view)
            view.contentDescription = name.text
            view.setOnClickListener { action() }
            view.setOnFocusChangeListener { _, has -> show(has) }
            show(false)
        }
        val host = FrameLayout(ctx).apply { setBackgroundColor(0xf9101522.toInt()); isClickable = true }
        val panel = column()
        host.addView(panel, FrameLayout.LayoutParams(-1,-1,Gravity.CENTER))
        panel.addView(label("Часы на главном экране",27f), -1,dp(64))
        val strip = LinearLayout(ctx)
        panel.addView(strip, LinearLayout.LayoutParams(-1,dp(164)).apply { setMargins(dp(39),dp(13),dp(39),dp(28)) })
        var initial: View = strip
        for (f in Style.values()) {
            val box = column()
            val sample = HomeTimepiece(ctx,true).apply {
                style = f
                update(this@HomeTimepiece.time, "")
                setBackgroundColor(ink)
            }
            val title = label(f.title, 15f)
            if (style == f) initial = box
            box.addView(sample, -1, dp(91))
            box.addView(title,-1,dp(40))
            box.setPadding(dp(6),dp(10),dp(6),0)
            option(box,title) { choose(f); onDone() }
            strip.addView(box, LinearLayout.LayoutParams(0,-1,1f).apply { setMargins(dp(5),0,dp(5),0) })
        }
        val actions = LinearLayout(ctx).apply { gravity = Gravity.CENTER_HORIZONTAL }
        for ((name, click) in listOf("Обои и виджеты" to onWallpaper,"Алиса и помощники" to onPreview)) {
            val item = label(name,16f)
            option(item,item,click)
            actions.addView(item,LinearLayout.LayoutParams(dp(223),dp(56)).apply {setMargins(dp(6),0,dp(6),0)})
        }
        val modeButton = label(mode.title, 15f)
        option(modeButton, modeButton) { onMode(modeButton) }
        actions.addView(modeButton, LinearLayout.LayoutParams(dp(260),dp(56)).apply { setMargins(dp(6),0,dp(6),0) })
        panel.addView(actions, -1, dp(56))
        panel.addView(label("Чтобы изменить видимость персонажей, выберите их режим и нажмите ОК", 13f), -1, dp(44))
        return host to initial
    }
}
