package com.openstation.launcher

import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.TextView
import com.openstation.launcher.market.MarketApp
import com.openstation.launcher.market.MarketImageLoader
import com.openstation.launcher.market.MarketRepository
import kotlin.math.roundToInt

/** Six stable focus targets. Only the visible page needs bitmaps and package lookups. */
internal class MarketCatalogStage(
    context: Context,
    private val apps: List<MarketApp>,
    private val section: String,
    initialPackage: String?,
    private val warning: String,
    private val status: (MarketApp) -> String,
    private val installedIcon: (String) -> Drawable?,
    private val onPreview: (MarketApp, View) -> Unit,
    private val onOpen: (MarketApp, View) -> Unit,
    private val onHeader: () -> Unit,
) : FrameLayout(context) {

    private companion object {
        const val PAGE_SIZE = 6
        const val DIVIDER = 0x38FFFFFF
    }

    private fun label(color: Int, bold: Boolean = false) = TextView(context).apply {
        setTextColor(color)
        includeFontPadding = false
        gravity = Gravity.CENTER_VERTICAL
        typeface = if (bold) Typeface.create("sans-serif-medium", Typeface.NORMAL) else Typeface.DEFAULT
        maxLines = 1
        ellipsize = TextUtils.TruncateAt.END
    }

    private fun iconView() = ImageView(context).apply {
        scaleType = ImageView.ScaleType.FIT_CENTER
        clipToOutline = true
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    private fun rounded(fill: Int, radius: Float) = GradientDrawable().apply {
        cornerRadius = radius
        setColor(fill)
    }

    private val category = label(TvStage.BLUE, true)
    private val title = label(TvStage.WHITE, true)
    private val description = label(TvStage.MUTED).apply {
        maxLines = 2
        setLineSpacing(0f, 1.16f)
    }
    private val version = label(TvStage.WHITE, true)
    private val divider = View(context).apply { setBackgroundColor(DIVIDER) }
    private val count = label(TvStage.MUTED)
    private val pageNumber = label(TvStage.MUTED).apply { gravity = Gravity.END or Gravity.CENTER_VERTICAL }
    private val layers = List(3) { View(context) }
    private val artwork = iconView()
    private var selected = apps.indexOfFirst { it.packageName == initialPackage }.coerceAtLeast(0)
    private var page = -1
    private var measuredForWidth = 0
    private var measuredForHeight = 0

    private inner class Slot(context: Context, val column: Int) : FrameLayout(context) {
        val icon = iconView()
        val outline = View(context).apply { visibility = INVISIBLE }
        val name = label(TvStage.MUTED, true).apply { gravity = Gravity.CENTER }
        var app: MarketApp? = null
        var fallback: Drawable? = null

        init {
            addView(outline)
            addView(icon)
            addView(name)
            isFocusable = true
            isClickable = true
            SpatialUiKit.disableSystemHighlight(this)
            setOnFocusChangeListener { _, focused ->
                if (focused && app != null) {
                    selected = page * PAGE_SIZE + column
                    preview(this)
                }
                outline.visibility = if (focused) VISIBLE else INVISIBLE
                name.setTextColor(if (focused) TvStage.WHITE else TvStage.MUTED)
            }
            setOnClickListener { app?.let { item -> onOpen(item, this) } }
            setOnKeyListener { _, key, event ->
                val index = page * PAGE_SIZE + column
                val next = when (key) {
                    KeyEvent.KEYCODE_DPAD_LEFT -> index - 1
                    KeyEvent.KEYCODE_DPAD_RIGHT -> index + 1
                    KeyEvent.KEYCODE_DPAD_DOWN, KeyEvent.KEYCODE_PAGE_DOWN ->
                        if ((page + 1) * PAGE_SIZE < apps.size) minOf(apps.lastIndex, index + PAGE_SIZE) else index
                    KeyEvent.KEYCODE_PAGE_UP -> index - PAGE_SIZE
                    KeyEvent.KEYCODE_DPAD_UP -> {
                        if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) onHeader()
                        return@setOnKeyListener true
                    }
                    else -> return@setOnKeyListener false
                }
                if (event.action == KeyEvent.ACTION_DOWN && next in apps.indices && next != index) {
                    select(next)
                }
                true
            }
        }

        fun bind(item: MarketApp?) {
            app = item
            if (item == null) {
                visibility = INVISIBLE
                icon.tag = null
                icon.setImageDrawable(null)
                fallback = null
                return
            }
            visibility = VISIBLE
            contentDescription = item.name
            name.text = item.name
            val placeholder = installedIcon(item.packageName) ?: MarketImageLoader.createMonogramDrawable(
                item.name, item.accentColorOrDefault(), resources.displayMetrics.density
            )
            fallback = placeholder
            MarketImageLoader.loadIcon(context, icon, item.iconUrl, placeholder)
        }
    }

    private val slots = List(PAGE_SIZE) { Slot(context, it) }

    init {
        require(apps.isNotEmpty())
        listOf(category, title, description, version, divider, count, pageNumber).forEach { addView(it) }
        layers.forEach { addView(it) }
        addView(artwork)
        slots.forEach { addView(it) }
        showPage(selected / PAGE_SIZE)
        preview(slots[selected % PAGE_SIZE])
    }

    fun focusSelection() = slots[selected % PAGE_SIZE].requestFocus()

    private fun select(index: Int) {
        val next = slots[index % PAGE_SIZE]
        if (index / PAGE_SIZE != page) showPage(index / PAGE_SIZE)
        selected = index
        if (next.hasFocus()) preview(next) else next.requestFocus()
    }

    private fun showPage(value: Int) {
        page = value
        slots.forEachIndexed { column, slot -> slot.bind(apps.getOrNull(page * PAGE_SIZE + column)) }
        val total = (apps.size + PAGE_SIZE - 1) / PAGE_SIZE
        pageNumber.text = "${page + 1}  /  $total"
        count.text = if (warning.isBlank()) "$section  ·  ${apps.size}" else "$section  ·  ${apps.size}    $warning"
        count.setTextColor(if (warning.isBlank()) TvStage.MUTED else TvStage.GOLD)
    }

    private fun preview(slot: Slot) {
        val app = slot.app ?: return
        val fallback = slot.fallback ?: return
        category.text = app.category.ifBlank { "Приложение" }
        title.text = app.name
        description.text = app.description.ifBlank { app.packageName }
        val facts = listOf(
            app.versionName.takeIf { it.isNotBlank() }?.let { "Версия $it" },
            app.sizeBytes.takeIf { it > 0 }?.let { MarketRepository.formatBytes(it) },
            status(app).takeIf { it.isNotEmpty() }
        )
        version.text = facts.filterNotNull().joinToString("    ·    ")
        val copy = fallback.constantState?.newDrawable(resources)?.mutate() ?: fallback
        MarketImageLoader.loadIcon(context, artwork, app.iconUrl, copy)
        onPreview(app, slot)
    }

    // Coordinates use the 1920 × 900 area below the header. Scale the typography
    // and square art by the shorter axis to stay legible on non-standard outputs.
    private fun position(w: Int, h: Int) {
        val sx = w / 1920f
        val sy = h / 900f
        val scale = minOf(sx, sy)
        fun x(v: Int) = (v * sx).roundToInt()
        fun y(v: Int) = (v * sy).roundToInt()
        fun s(v: Int) = (v * scale).roundToInt().coerceAtLeast(1)
        fun View.place(left: Int, top: Int, width: Int, height: Int) {
            layoutParams = LayoutParams(width, height).apply {
                leftMargin = left
                topMargin = top
            }
        }
        fun TextView.size(value: Int) = setTextSize(TypedValue.COMPLEX_UNIT_PX, value * scale)

        category.place(x(110), y(37), x(988), y(56))
        category.size(32)
        title.place(x(106), y(96), x(1030), y(112))
        title.size(87)
        description.place(x(110), y(228), x(968), y(132))
        description.size(39)
        version.place(x(110), y(396), x(1010), y(78))
        version.size(32)
        divider.place(x(106), y(503), x(1708), s(2))
        count.place(x(110), y(807), x(1464), y(48))
        count.size(29)
        pageNumber.place(x(1576), y(807), x(238), y(48))
        pageNumber.size(29)

        val cx = x(1468)
        val cy = y(232)
        val rotations = floatArrayOf(12f, 6f, 0f)
        val shifts = intArrayOf(34, 18, 0)
        val colors = listOf(
            intArrayOf(0xCF4FBDFF.toInt(), 0x99066098.toInt()),
            intArrayOf(0xED027EBB.toInt(), 0xDD084578.toInt()),
            intArrayOf(0xFF2887BF.toInt(), 0xFF194968.toInt(), 0xFF101A29.toInt())
        )
        layers.forEachIndexed { i, layer ->
            val offset = (shifts[i] * scale).roundToInt()
            layer.place(cx - s(174) + offset, cy - s(174) - offset, s(348), s(348))
            layer.rotation = rotations[i]
            layer.background = GradientDrawable(GradientDrawable.Orientation.TL_BR, colors[i]).apply {
                cornerRadius = s(85).toFloat()
                setStroke(s(2), 0x455CC1FE)
            }
        }
        artwork.place(cx - s(55), cy - s(55), s(110), s(110))
        artwork.background = rounded(Color.TRANSPARENT, s(24).toFloat())
        slots.forEachIndexed { i, slot ->
            val start = x(102 + i * 286)
            val end = x(102 + (i + 1) * 286)
            val mid = (end - start) / 2
            slot.place(start, y(524), end - start, y(269))
            slot.outline.place(mid - s(102), y(103) - s(102), s(204), s(204))
            slot.outline.background = rounded(Color.TRANSPARENT, s(53).toFloat()).apply {
                setStroke(s(5), TvStage.WHITE)
            }
            slot.icon.place(mid - s(84), y(103) - s(84), s(168), s(168))
            slot.icon.background = rounded(Color.TRANSPARENT, s(39).toFloat())
            slot.name.place(s(5), y(217), end - start - s(10), y(49))
            slot.name.size(30)
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec)
        val h = MeasureSpec.getSize(heightMeasureSpec)
        if (w != measuredForWidth || h != measuredForHeight) {
            measuredForWidth = w
            measuredForHeight = h
            position(w, h)
        }
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
    }
}
