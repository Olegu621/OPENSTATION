package com.openstation.launcher.market

import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.text.TextUtils
import android.util.StateSet
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import com.openstation.launcher.R

object MarketUiKit {

    fun dp(ctx: Context, v: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), ctx.resources.displayMetrics).toInt()

    fun attachFocusScale(view: View, scale: Float = 1.03f, durationMs: Long = 85L) {
        view.setOnFocusChangeListener { v, hasFocus ->
            v.animate()
                .scaleX(if (hasFocus) scale else 1f)
                .scaleY(if (hasFocus) scale else 1f)
                .setDuration(durationMs)
                .start()
        }
    }

    fun makeGlassSurface(
        ctx: Context,
        bgColorHex: String = "#E6121821",
        strokeColorHex: String = "",
        radiusDp: Int = 14
    ): GradientDrawable {
        return GradientDrawable().apply {
            setColor(Color.parseColor(bgColorHex))
            if (strokeColorHex.isNotEmpty()) {
                setStroke(dp(ctx, 1), Color.parseColor(strokeColorHex))
            }
            cornerRadius = dp(ctx, radiusDp).toFloat()
        }
    }

    fun makeFocusableGlassSelector(
        ctx: Context,
        normalStart: String = "#1E2633",
        @Suppress("UNUSED_PARAMETER") normalEnd: String = "#1E2633",
        @Suppress("UNUSED_PARAMETER") normalStroke: String = "",
        focusStroke: String = "#E2E8F0",
        radiusDp: Int = 12
    ): StateListDrawable {
        val r = dp(ctx, radiusDp).toFloat()
        val focused = GradientDrawable().apply {
            setColor(Color.parseColor("#2B3648"))
            setStroke(dp(ctx, 2), Color.parseColor(focusStroke))
            cornerRadius = r
        }
        val pressed = GradientDrawable().apply {
            setColor(Color.parseColor("#334155"))
            cornerRadius = r
        }
        val normal = GradientDrawable().apply {
            setColor(Color.parseColor(normalStart))
            cornerRadius = r
        }
        return StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_focused), focused)
            addState(intArrayOf(android.R.attr.state_pressed), pressed)
            addState(StateSet.WILD_CARD, normal)
        }
    }

    fun makeDangerPillSelector(ctx: Context): StateListDrawable {
        val r = dp(ctx, 999).toFloat()
        val focused = GradientDrawable().apply {
            setColor(Color.parseColor("#991B1B"))
            setStroke(dp(ctx, 2), Color.parseColor("#FECACA"))
            cornerRadius = r
        }
        val normal = GradientDrawable().apply {
            setColor(Color.parseColor("#5C1D24"))
            cornerRadius = r
        }
        return StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_focused), focused)
            addState(StateSet.WILD_CARD, normal)
        }
    }

    fun makeCyanPillSelector(ctx: Context): StateListDrawable {
        val r = dp(ctx, 999).toFloat()
        val focused = GradientDrawable().apply {
            setColor(Color.parseColor("#0284C7"))
            setStroke(dp(ctx, 2), Color.WHITE)
            cornerRadius = r
        }
        val normal = GradientDrawable().apply {
            setColor(Color.parseColor("#0369A1"))
            cornerRadius = r
        }
        return StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_focused), focused)
            addState(StateSet.WILD_CARD, normal)
        }
    }

    fun createPill(
        ctx: Context,
        label: String,
        style: PillStyle = PillStyle.GLASS,
        onClick: () -> Unit
    ): TextView {
        return TextView(ctx).apply {
            contentDescription = label
            text = label
            textSize = 12.5f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            gravity = Gravity.CENTER
            isFocusable = true
            isClickable = true
            setPadding(dp(ctx, 16), dp(ctx, 9), dp(ctx, 16), dp(ctx, 9))
            when (style) {
                PillStyle.GOLD -> {
                    setTextColor(Color.parseColor("#0F172A"))
                    typeface = Typeface.DEFAULT_BOLD
                    setBackgroundResource(R.drawable.bg_market_primary)
                }
                PillStyle.CYAN -> {
                    setTextColor(Color.WHITE)
                    typeface = Typeface.DEFAULT_BOLD
                    background = makeCyanPillSelector(ctx)
                }
                PillStyle.DANGER -> {
                    setTextColor(Color.parseColor("#FEE2E2"))
                    typeface = Typeface.DEFAULT_BOLD
                    background = makeDangerPillSelector(ctx)
                }
                PillStyle.GLASS -> {
                    setTextColor(Color.parseColor("#E5E7EB"))
                    typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                    setBackgroundResource(R.drawable.bg_market_pill)
                }
            }
            attachFocusScale(this, 1.03f, 80L)
            setOnClickListener { onClick() }
        }
    }

    fun createBadgeChip(
        ctx: Context,
        textStr: String,
        textColorHex: String,
        bgColorHex: String,
        @Suppress("UNUSED_PARAMETER") borderColorHex: String = ""
    ): TextView {
        return TextView(ctx).apply {
            text = textStr
            textSize = 11f
            maxLines = 1
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.parseColor(textColorHex))
            setPadding(dp(ctx, 9), dp(ctx, 3), dp(ctx, 9), dp(ctx, 3))
            background = GradientDrawable().apply {
                setColor(Color.parseColor(bgColorHex))
                cornerRadius = dp(ctx, 999).toFloat()
            }
        }
    }

    fun makeHorizontalDivider(ctx: Context): View {
        return View(ctx).apply {
            setBackgroundColor(Color.parseColor("#1FFFFFFF"))
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1).apply {
                topMargin = dp(ctx, 10)
                bottomMargin = dp(ctx, 10)
            }
        }
    }

    enum class PillStyle {
        GLASS,
        GOLD,
        CYAN,
        DANGER
    }
}
