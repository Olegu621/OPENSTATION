package com.openstation.launcher

import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.view.View
import kotlin.math.roundToInt

/** Keep text legible over both bright custom wallpapers and the default night sky. */
object UiTokens {
    const val CARD_RADIUS = 12f
    const val TILE_RADIUS = 8f
    const val GAP = 14
    val TEXT_PRIMARY = Color.parseColor("#FFFFFF")
    val TEXT_SECONDARY = Color.parseColor("#DBE3F0")
    val TEXT_MUTED = Color.parseColor("#C1C7D2")
    val TEXT_SECTION = Color.parseColor("#E4EAF4")
    val ACCENT = Color.parseColor("#90D1FF")
    val ACTIVE = Color.parseColor("#9CDBBF")
    private val PANEL = Color.parseColor("#FA191F2E")
    private val TILE = Color.parseColor("#ED232C3C")
    val BACKGROUND = Color.parseColor("#11141D")
    val SURFACE = Color.parseColor("#1B2030")
    val BRAND = Color.parseColor("#90D1FF")
    val BORDER = Color.parseColor("#454E62")
    private val FOCUS = Color.parseColor("#354258")
    val SELECTED = Color.parseColor("#284264")

    /** Use an inset focus line so a grid or a scrolling parent never crops the cue. */
    fun surface(view: View, panel: Boolean = false, marked: Boolean = false, clear: Boolean = false) {
        val density = view.resources.displayMetrics.density
        fun face(fill: Int, line: Int, thickness: Int) = GradientDrawable().apply {
            cornerRadius = density * (if (panel) CARD_RADIUS else TILE_RADIUS)
            setColor(fill)
            setStroke((density * thickness).roundToInt().coerceAtLeast(1), line)
        }
        val fill = when {
            clear -> Color.TRANSPARENT
            panel -> PANEL
            marked -> SELECTED
            else -> TILE
        }
        val edge = when {
            marked -> ACCENT
            clear -> Color.TRANSPARENT
            else -> BORDER
        }
        view.background = if (panel) face(fill, edge, 1) else StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_pressed), face(SELECTED, ACCENT, 2))
            addState(intArrayOf(android.R.attr.state_focused), face(if (marked) SELECTED else FOCUS, TEXT_PRIMARY, 2))
            addState(intArrayOf(android.R.attr.state_selected), face(SELECTED, ACCENT, 1))
            addState(intArrayOf(), face(fill, edge, 1))
        }
        SpatialUiKit.disableSystemHighlight(view)
    }
}
