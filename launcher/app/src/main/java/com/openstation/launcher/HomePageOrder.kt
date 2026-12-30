package com.openstation.launcher

import android.view.KeyEvent

/** Logical page ids stay stable while their visual order is music (1), home (0), station (2). */
object HomePageOrder {
    private val pages = intArrayOf(1, 0, 2)

    // Unmapped Linux evdev scanCodes for Source / Input / Mode buttons on some BLE/IR remotes.
    private const val SCAN_CYCLEWINDOWS = 154
    private const val SCAN_SWITCHVIDEOMODE = 227
    private const val SCAN_MODE = 373

    internal enum class DockTarget { BAR, HOME_BUTTON, HOME_PAGE, STAY }

    // The dock sits outside the page's scroll container. At the outer screen edge stop here.
    private val targets = DockTarget.values()

    internal fun dockTarget(page: Int, homeButton: Boolean, right: Boolean) = when {
        NativeNavigation.enabled -> targets[NativeNavigation.dockTarget(page, homeButton, right)]
        right && !homeButton -> DockTarget.HOME_BUTTON
        !right && homeButton -> DockTarget.BAR
        adjacent(page, if (right) 1 else -1) == 0 -> DockTarget.HOME_PAGE
        else -> DockTarget.STAY
    }

    fun position(page: Int): Int =
        (if (NativeNavigation.enabled) NativeNavigation.position(page) else pages.indexOf(page))
            .also { require(it >= 0) }

    fun adjacent(page: Int, direction: Int): Int? {
        require(direction == -1 || direction == 1)
        require(page in 0..2)
        if (NativeNavigation.enabled) return NativeNavigation.step(page, direction, false).takeIf { it >= 0 }
        return pages.getOrNull(position(page) + direction)
    }

    fun cycle(page: Int, direction: Int = 1): Int {
        require(direction == -1 || direction == 1)
        require(page in 0..2)
        if (NativeNavigation.enabled) return NativeNavigation.step(page, direction, true)
        val idx = (position(page) + direction + pages.size) % pages.size
        return pages[idx]
    }

    /**
     * One-press page navigation for TV/BLE remotes (Source/Input button, CH+/-, Page+/-, L1/R1, 1/2/3).
     * Returns target page id (0, 1, or 2) when handled, or null if key is unrelated.
     */
    fun quickSwitchPage(
        currentPage: Int,
        keyCode: Int,
        scanCode: Int = 0,
        shiftPressed: Boolean = false
    ): Int? {
        return when (keyCode) {
            KeyEvent.KEYCODE_TV_INPUT,
            KeyEvent.KEYCODE_TV,
            KeyEvent.KEYCODE_APP_SWITCH,
            KeyEvent.KEYCODE_TAB -> cycle(currentPage, if (shiftPressed) -1 else 1)

            KeyEvent.KEYCODE_CHANNEL_UP,
            KeyEvent.KEYCODE_PAGE_DOWN,
            KeyEvent.KEYCODE_BUTTON_R1 -> adjacent(currentPage, 1)

            KeyEvent.KEYCODE_CHANNEL_DOWN,
            KeyEvent.KEYCODE_PAGE_UP,
            KeyEvent.KEYCODE_BUTTON_L1 -> adjacent(currentPage, -1)

            KeyEvent.KEYCODE_1 -> 1
            KeyEvent.KEYCODE_2 -> 0
            KeyEvent.KEYCODE_3 -> 2

            else -> when (scanCode) {
                SCAN_SWITCHVIDEOMODE, SCAN_MODE, SCAN_CYCLEWINDOWS -> cycle(currentPage, 1)
                else -> null
            }
        }
    }
}
