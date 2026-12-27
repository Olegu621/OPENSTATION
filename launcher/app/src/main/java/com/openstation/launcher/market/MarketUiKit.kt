package com.openstation.launcher.market

import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import com.openstation.launcher.R
import com.openstation.launcher.SpatialUiKit
import com.openstation.launcher.UiTokens

object MarketUiKit {

    fun dp(ctx: Context, v: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), ctx.resources.displayMetrics).toInt()

    fun surface(ctx: Context, color: Int): GradientDrawable {
        return GradientDrawable().apply {
            setColor(color)
            cornerRadius = UiTokens.TILE_RADIUS * ctx.resources.displayMetrics.density
        }
    }

    fun createPill(
        ctx: Context,
        label: String,
        style: PillStyle = PillStyle.STANDARD,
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
            SpatialUiKit.disableSystemHighlight(this)
            typeface = if (style == PillStyle.STANDARD) Typeface.create("sans-serif-medium", Typeface.NORMAL) else Typeface.DEFAULT_BOLD
            when (style) {
                PillStyle.PRIMARY -> {
                    setTextColor(UiTokens.BACKGROUND)
                    setBackgroundResource(R.drawable.bg_market_primary)
                }
                PillStyle.DANGER -> {
                    setTextColor(Color.parseColor("#FFB4A9"))
                    setBackgroundResource(R.drawable.bg_market_pill)
                }
                PillStyle.STANDARD, PillStyle.SECONDARY -> {
                    setTextColor(if (style == PillStyle.SECONDARY) UiTokens.ACCENT else UiTokens.TEXT_SECONDARY)
                    setBackgroundResource(R.drawable.bg_choice_tv)
                }
            }
            setOnClickListener { onClick() }
        }
    }

    fun createBadgeChip(
        ctx: Context,
        textStr: String,
        style: BadgeStyle = BadgeStyle.STANDARD
    ): TextView {
        return TextView(ctx).apply {
            text = textStr
            textSize = 11f
            maxLines = 1
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(style.textColor)
            setPadding(dp(ctx, 9), dp(ctx, 3), dp(ctx, 9), dp(ctx, 3))
            background = GradientDrawable().apply {
                setColor(style.fillColor)
                cornerRadius = dp(ctx, 5).toFloat()
            }
        }
    }

    fun makeHorizontalDivider(ctx: Context): View {
        return View(ctx).apply {
            setBackgroundColor(UiTokens.BORDER)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1).apply {
                topMargin = dp(ctx, 10)
                bottomMargin = dp(ctx, 10)
            }
        }
    }

    enum class BadgeStyle(val textColor: Int, val fillColor: Int) {
        STANDARD(UiTokens.TEXT_SECONDARY, Color.parseColor("#343736")),
        UPDATE(UiTokens.ACCENT, UiTokens.SELECTED),
        INSTALLED(UiTokens.ACTIVE, Color.parseColor("#203A32"))
    }

    enum class PillStyle {
        STANDARD,
        PRIMARY,
        SECONDARY,
        DANGER
    }
}
