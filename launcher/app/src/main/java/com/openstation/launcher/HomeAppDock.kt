package com.openstation.launcher

import android.content.Context
import android.graphics.Color
import android.graphics.Outline
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.view.ViewOutlineProvider
import android.view.animation.DecelerateInterpolator
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import kotlin.math.roundToInt

/** A row of shortcuts using the launcher's existing package snapshot. */
internal class HomeAppDock(
    context: Context,
    private val open: (String, View) -> Unit,
    private val menu: (String, View) -> Unit
) : LinearLayout(context) {
    class Shortcut(val pkg: String, val label: String, val icon: Drawable)

    private fun px(dp: Int) = (dp * resources.displayMetrics.density).roundToInt()
    private val easing = DecelerateInterpolator(1.7f)
    private val keys = ArrayList<View>(HomeDockPolicy.LIMIT)
    private var selected = 0
    private var packages = emptyList<String>()
    private val caption = TextView(context).apply {
        gravity = Gravity.CENTER
        setTextColor(Color.WHITE)
        textSize = 13f
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setPadding(px(12), 0, px(12), 0)
        background = TvStage.face(0xe5111928.toInt(), px(14).toFloat())
        includeFontPadding = false
        maxLines = 1
        ellipsize = TextUtils.TruncateAt.END
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
        alpha = 0f
    }
    private val row = LinearLayout(context).apply {
        orientation = HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        clipChildren = false
        clipToPadding = false
        setPadding(px(8), px(7), px(8), px(7))
        background = GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
            intArrayOf(0xba344255.toInt(), 0xd60c1422.toInt())).apply {
            cornerRadius = px(21).toFloat()
            setStroke(px(1).coerceAtLeast(1), 0x4affffff)
        }
        elevation = px(5).toFloat()
    }

    init {
        orientation = VERTICAL
        gravity = Gravity.CENTER_HORIZONTAL
        visibility = GONE
        clipChildren = false
        clipToPadding = false
        addView(caption, LayoutParams(-2, px(25)).apply { bottomMargin = px(9) })
        addView(row, LayoutParams(-2, px(68)))
    }

    fun fit(width: Int, stageHeight: Int, screenHeight: Int, sideWidgets: Boolean, clock: View) {
        if (width <= 0 || stageHeight <= 0) return
        val clockBounds = clock.layoutParams as FrameLayout.LayoutParams
        val bottom = (12 * minOf(width / 960f, screenHeight / 540f)).roundToInt()
        val withDock = packages.isNotEmpty()
        if (withDock) {
            // Side widgets stop above the shelf. Keep full-size targets on the remote.
            val margins = if (sideWidgets) px(46) else px(24)
            val available = (width - 2 * margins).coerceAtLeast(px(210))
            val requested = keys.size * px(57) + row.paddingLeft + row.paddingRight
            val target = minOf(requested, available)
            if (row.layoutParams.width != target) {
                row.layoutParams = row.layoutParams.apply { this.width = target }
            }
            if ((layoutParams as FrameLayout.LayoutParams).bottomMargin != bottom) {
                layoutParams = (layoutParams as FrameLayout.LayoutParams).apply { bottomMargin = bottom }
            }
            val labelWidth = minOf(available, px(320))
            if (caption.maxWidth != labelWidth) caption.maxWidth = labelWidth
        }
        val room = stageHeight - bottom - px(102 + 60) - clockBounds.topMargin
        val faceHeight = if (withDock) room.coerceIn(px(100), px(272)) else px(272)
        if (clockBounds.height != faceHeight) clock.layoutParams = clockBounds.apply { height = faceHeight }
    }

    fun bind(items: List<Shortcut>) {
        val updated = items.map { it.pkg }
        if (updated != packages) {
            val restore = hasFocus()
            selected = HomeDockPolicy.restore(packages.getOrNull(selected), selected, updated).coerceAtLeast(0)
            packages = updated
            row.removeAllViews()
            keys.clear()
            caption.alpha = 0f
            visibility = if (items.isEmpty()) GONE else VISIBLE
            if (items.isEmpty()) return
            items.forEach { addKey(it.pkg) }
            if (restore) enter()
        }
        items.forEachIndexed { index, item ->
            val key = keys[index] as ImageView
            key.contentDescription = item.label
            key.setImageDrawable(item.icon.constantState?.newDrawable(resources)?.mutate() ?: item.icon)
        }
        if (hasFocus()) caption.text = keys[selected].contentDescription
    }

    private fun addKey(pkg: String) {
        val index = keys.size
        val key = ImageView(context).apply {
            tag = pkg
            isFocusable = true
            isClickable = true
            scaleType = ImageView.ScaleType.FIT_CENTER
            setPadding(px(4), px(4), px(4), px(4))
            SpatialUiKit.disableSystemHighlight(this)
            outlineProvider = object : ViewOutlineProvider() {
                override fun getOutline(view: View, outline: Outline) {
                    outline.setRoundRect(0, 0, view.width, view.height, px(13).toFloat())
                }
            }
            clipToOutline = true
            background = GradientDrawable().apply {
                cornerRadius = px(13).toFloat()
                setColor(0x17ffffff)
                setStroke(px(2), android.content.res.ColorStateList(
                    arrayOf(intArrayOf(android.R.attr.state_focused), intArrayOf()),
                    intArrayOf(Color.WHITE, Color.TRANSPARENT)
                ))
            }
            setOnClickListener { open(pkg, it) }
            setOnLongClickListener { menu(pkg, it); true }
            setOnFocusChangeListener { _, focused ->
                if (focused) {
                    selected = index
                    highlight(index)
                } else if (selected == index) highlight(-1)
            }
        }
        keys.add(key)
        row.addView(key, LayoutParams(0, -1, 1f).apply {
            marginStart = px(2)
            marginEnd = px(2)
        })
    }

    private fun highlight(index: Int) {
        val motion = TvStage.motionEnabled(this)
        if (index >= 0) caption.text = keys[index].contentDescription
        caption.alpha = if (index >= 0) 1f else 0f
        keys.forEachIndexed { i, key ->
            val distance = if (index < 0) 2 else kotlin.math.abs(index - i)
            val scale = when (distance) { 0 -> 1.12f; 1 -> 1.025f; else -> 1f }
            val y = when (distance) { 0 -> -px(5).toFloat(); 1 -> -px(1).toFloat(); else -> 0f }
            key.animate().cancel()
            if (motion) {
                key.animate().scaleX(scale).scaleY(scale).translationY(y)
                    .setDuration(155L).setInterpolator(easing).start()
            } else {
                key.scaleX = scale
                key.scaleY = scale
                key.translationY = y
            }
        }
    }

    fun item(pkg: String) = keys.firstOrNull { it.tag == pkg }
    val shelfWidth get() = row.width
    val shelfInset get() = row.height + (layoutParams as FrameLayout.LayoutParams).bottomMargin
    val labelInset get() = height - row.height
    fun enter(): Boolean = keys.getOrNull(selected)?.requestFocus() == true
    fun move(delta: Int) {
        keys.getOrNull(selected + delta)?.requestFocus()
    }
}
