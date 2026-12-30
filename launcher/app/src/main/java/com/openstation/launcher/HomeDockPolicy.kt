package com.openstation.launcher

internal object HomeDockPolicy {
    const val LIMIT = 6

    // Rise before the leading edge reaches the sprite and descend after it
    // clears the opposite edge. The coordinates are in the 960 x 540 stage.
    fun feet(x: Float, y: Float, halfWidth: Float, inset: Float, caption: Float): Float {
        if (NativeNavigation.enabled) return NativeNavigation.feet(x, y, halfWidth, inset, caption)
        if (halfWidth <= 0f || inset <= 0f) return y
        val outside = kotlin.math.abs(x - 480f) - halfWidth
        val phase = ((outside - 34f) / 78f).coerceIn(0f, 1f)
        val floor = 540f * .962f
        val ledge = 540f - inset - 7f - caption
        return minOf(y, ledge + (floor - ledge) * phase * phase * (3f - 2f * phase))
    }

    // The existing grid owns the order. Ignore missing, hidden and virtual packages.
    fun visible(installed: List<String>, favorites: Set<String>): List<String> =
        installed.asSequence().filter { it in favorites }.distinct().take(LIMIT).toList()

    fun toggle(current: Set<String>, pkg: String, installed: List<String>): Set<String>? {
        if (pkg !in installed) return null
        val selected = visible(installed, current).toSet()
        return when {
            pkg in selected -> selected - pkg
            selected.size < LIMIT -> selected + pkg
            else -> null
        }
    }

    // Keep focus on the nearest remaining app after removing a shortcut.
    fun restore(pkg: String?, previousIndex: Int, visible: List<String>): Int {
        if (visible.isEmpty()) return -1
        val index = if (pkg == null) -1 else visible.indexOf(pkg)
        return if (index >= 0) index else previousIndex.coerceIn(0, visible.lastIndex)
    }
}
