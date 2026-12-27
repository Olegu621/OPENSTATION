package com.openstation.launcher

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Rect
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.text.TextUtils
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.animation.DecelerateInterpolator
import android.widget.*
import kotlin.math.min
import kotlin.math.roundToInt

internal class StationSettingsPage(
    context: Context,
    onPhone: () -> Unit,
    onAndroid: () -> Unit,
) : LinearLayout(context) {
    private val metrics = resources.displayMetrics
    private val scale = min(metrics.widthPixels / 960f, metrics.heightPixels / 540f)
    private fun px(v: Int) = (scale * v).roundToInt()
    private fun text(label: String, size: Int, bold: Boolean = false) = TextView(context).apply {
        text = label
        setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, scale * size)
        typeface = Typeface.create(if (bold) "sans-serif-medium" else "sans-serif", Typeface.NORMAL)
        setTextColor(if (bold) TvStage.WHITE else TvStage.MUTED)
        includeFontPadding = false
        gravity = Gravity.CENTER
        ellipsize = TextUtils.TruncateAt.END
        maxLines = 1
    }
    private val picture = ImageView(context).apply { scaleType = ImageView.ScaleType.FIT_CENTER }
    private var pictureSource: Drawable? = null
    private val title = text("", 23, true)
    private val description = text("", 17).apply { maxLines = 2 }
    private val values = FrameLayout(context)
    private val details = LinearLayout(context).apply {
        orientation = VERTICAL
        addView(title, LayoutParams(-1,px(33)))
        addView(description, LayoutParams(-1,px(49)))
        addView(values, LayoutParams(-1,px(31)))
    }
    private val footer = text("", 15)
    private val position = text("", 15).apply { gravity = Gravity.END or Gravity.CENTER_VERTICAL }
    private val rows = LinearLayout(context).apply { orientation = VERTICAL }
    private val easing = DecelerateInterpolator(1.5f)
    private var activeIndex = -1
    private var scrollStart = 0
    private var scrollTarget = 0
    private var alignOnLayout = true
    private val scroller: ScrollView = object : ScrollView(context) {
        // D-pad navigation owns the offset. Suppress ScrollView's immediate jump on focus.
        override fun computeScrollDeltaToGetChildRectOnScreen(rect: Rect): Int =
            if (isInTouchMode) super.computeScrollDeltaToGetChildRectOnScreen(rect) else 0

        override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
            if (ev.actionMasked == MotionEvent.ACTION_DOWN) scrollMotion.cancel()
            return super.dispatchTouchEvent(ev)
        }
    }.apply {
        isFocusable = false
        isVerticalScrollBarEnabled = false
        overScrollMode = OVER_SCROLL_NEVER
        addView(rows, FrameLayout.LayoutParams(-1,-2))
    }
    private val scrollMotion: ValueAnimator = ValueAnimator.ofFloat(0f, 1f).apply {
        interpolator = easing
        duration = 155L
        addUpdateListener {
            scroller.scrollTo(0, scrollStart + ((scrollTarget - scrollStart) * it.animatedFraction).roundToInt())
        }
    }
    private val phone = action("Управление с телефона", onPhone)
    private val androidSettings = action("Настройки Android", onAndroid)
    private var lastItem: View? = null
    var anchor: View? = null
        private set

    private fun action(caption: String, run: () -> Unit) = text(caption, 16, true).apply {
        isFocusable = true
        setPadding(px(12), 0, px(12), 0)
        TvStage.tab(this, false)
        setOnClickListener { run() }
        setOnFocusChangeListener { v, active -> if (active) anchor = v }
    }

    init {
        orientation = VERTICAL
        isClickable = true
        setPadding(px(53), 0, px(53), 0)
        TvStage.backdrop(this, TvStage.Style.SETTINGS)
        addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(text("Настройки станции", 24, true).apply {
                gravity = Gravity.START or Gravity.CENTER_VERTICAL
            }, LayoutParams(0,-1,1f))
            addView(phone, LayoutParams(-2,px(41)))
            addView(androidSettings, LayoutParams(-2,px(41)))
        }, LayoutParams(-1,px(98)))
        addView(LinearLayout(context).apply {
            addView(scroller, LayoutParams(0,-1,1f))
            addView(LinearLayout(context).apply {
                orientation = VERTICAL
                gravity = Gravity.CENTER_HORIZONTAL
                addView(picture, LayoutParams(-1,0,1f).apply { bottomMargin = px(15) })
                addView(details, LayoutParams(-1,px(113)))
            }, LayoutParams(0,-1,1f).apply { marginStart = px(45) })
        }, LayoutParams(-1,0,1f))
        addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(footer)
            addView(View(context), LayoutParams(0,1,1f))
            addView(position, LayoutParams(px(95), -1))
        }, LayoutParams(-1,px(56)))
    }

    fun addRow(row: LinearLayout, icon: ImageView, value: TextView, detail: String) {
        val label = row.contentDescription.toString()
        val index = rows.childCount
        row.gravity = Gravity.CENTER_VERTICAL
        row.setPadding(px(16), 0, px(15), 0)
        TvStage.focus(row)
        icon.imageTintList = TvStage.colors(TvStage.BLUE, TvStage.DEEP_BLUE)
        icon.isDuplicateParentStateEnabled = true
        row.addView(icon, LayoutParams(px(24),px(24)).apply { marginEnd = px(15) })
        row.addView(text(label, 19, true).apply {
            isDuplicateParentStateEnabled = true
            gravity = Gravity.CENTER_VERTICAL
            setTextColor(TvStage.colors(TvStage.WHITE))
        }, LayoutParams(0,-1,1f))
        val chevron = text("›", 28).apply {
            isDuplicateParentStateEnabled = true
            setTextColor(TvStage.colors(TvStage.BLUE))
        }
        row.addView(chevron, LayoutParams(px(19), -1))
        value.setTextColor(TvStage.GOLD)
        value.setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, 15f * scale)
        value.gravity = Gravity.CENTER
        value.maxLines = 1
        value.ellipsize = TextUtils.TruncateAt.END
        value.visibility = INVISIBLE
        values.addView(value, FrameLayout.LayoutParams(-1,-1))
        row.setOnFocusChangeListener { v, active ->
            if (active) {
                anchor = v
                lastItem = v
                val animate = !alignOnLayout && isLaidOut && TvStage.motionEnabled(this)
                if (activeIndex != index) {
                    if (activeIndex >= 0) values.getChildAt(activeIndex).visibility = INVISIBLE
                    value.visibility = VISIBLE
                    title.text = label
                    description.text = detail
                    position.text = "${index+1}  /  ${rows.childCount}"
                    if (animate) {
                        reveal(details, if (index > activeIndex) 6 else -6)
                        chevron.animate().cancel()
                        chevron.translationX = -px(5).toFloat()
                        chevron.animate().translationX(0f).setDuration(145L).setInterpolator(easing).start()
                    }
                    activeIndex = index
                }
                showRow(animate)
            }
        }
        rows.addView(row, LayoutParams(-1,px(57)).apply {
            topMargin = px(3)
            bottomMargin = px(4)
        })
    }

    private fun showRow(animate: Boolean) {
        if (activeIndex < 0 || scroller.height == 0) return
        val row = rows.getChildAt(activeIndex) ?: return
        val stride = row.height + px(3) + px(4)
        val target = TvMotion.settingsOffset(activeIndex, stride, scroller.height, rows.height)
        if (animate && scrollMotion.isRunning && target == scrollTarget) return
        scrollMotion.cancel()
        if (!animate || scroller.scrollY == target) {
            scroller.scrollTo(0, target)
            return
        }
        // On key repeat, keep the newly focused row visible even if the previous slide is unfinished.
        scrollStart = scroller.scrollY.coerceIn((row.bottom - scroller.height).coerceIn(0, row.top), row.top)
        scrollTarget = target
        scrollMotion.start()
    }

    private fun reveal(view: View, offset: Int) {
        view.animate().cancel()
        view.translationY = px(offset).toFloat()
        view.animate().translationY(0f).setDuration(175L).setInterpolator(easing).start()
    }

    fun enter(returning: Boolean) {
        if (!TvStage.motionEnabled(this)) return
        val direction = if (returning) -1 else 1
        reveal(scroller, 10 * direction)
        reveal(details, 14 * direction)
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        super.onLayout(changed, left, top, right, bottom)
        if (alignOnLayout || changed) {
            alignOnLayout = false
            showRow(false)
        }
    }

    override fun onDetachedFromWindow() {
        scrollMotion.cancel()
        scroller.animate().cancel()
        scroller.translationY = 0f
        details.animate().cancel()
        details.translationY = 0f
        alignOnLayout = true
        super.onDetachedFromWindow()
    }

    fun removeLastRow() {
        rows.removeViewAt(rows.childCount - 1)
        values.removeViewAt(values.childCount - 1)
    }

    fun display(drawable: Drawable?, volume: Int) {
        if (pictureSource !== drawable) {
            pictureSource = drawable
            picture.setImageDrawable(drawable?.constantState?.newDrawable(resources) ?: drawable)
        }
        val label = "Громкость  $volume%"
        if (footer.text != label) footer.text = label
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val key = event.keyCode
        if (key !in KeyEvent.KEYCODE_DPAD_UP..KeyEvent.KEYCODE_DPAD_RIGHT) return super.dispatchKeyEvent(event)
        if (event.action != KeyEvent.ACTION_DOWN) return true
        val focus = findFocus()
        val idx = rows.indexOfChild(focus)
        if (idx >= 0) {
            when (key) {
                KeyEvent.KEYCODE_DPAD_DOWN -> if (idx+1 < rows.childCount) rows.getChildAt(idx+1).requestFocus()
                KeyEvent.KEYCODE_DPAD_UP -> if (idx == 0) phone.requestFocus() else rows.getChildAt(idx-1).requestFocus()
                KeyEvent.KEYCODE_DPAD_RIGHT -> if (event.repeatCount == 0) phone.requestFocus()
            }
        } else {
            when (key) {
                KeyEvent.KEYCODE_DPAD_RIGHT -> androidSettings.requestFocus()
                KeyEvent.KEYCODE_DPAD_LEFT -> phone.requestFocus()
                KeyEvent.KEYCODE_DPAD_DOWN -> (lastItem ?: rows.getChildAt(0))?.requestFocus()
            }
        }
        return true
    }
}
