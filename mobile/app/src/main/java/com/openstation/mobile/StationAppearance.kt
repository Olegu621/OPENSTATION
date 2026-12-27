package com.openstation.mobile

import android.app.Activity
import android.content.Context
import android.util.TypedValue

// The web panel owns the theme switch. Keep a local copy for the screens that
// run before it loads and for the station picker. No activity restart is needed.
private const val APPEARANCE = "station_appearance"
private const val PAPER = "paper"

internal val Context.usesPaperTheme: Boolean
    get() = getSharedPreferences(APPEARANCE, Context.MODE_PRIVATE).getBoolean(PAPER, false)

internal fun Activity.applyStationTheme(paper: Boolean = usesPaperTheme) {
    if (usesPaperTheme != paper) {
        getSharedPreferences(APPEARANCE, Context.MODE_PRIVATE).edit().putBoolean(PAPER, paper).apply()
    }
    setTheme(if (paper) R.style.Theme_OpenStation_Paper else R.style.Theme_OpenStation)
}

internal fun Context.stationColor(attr: Int): Int {
    val color = TypedValue()
    check(theme.resolveAttribute(attr, color, true))
    return color.data
}
