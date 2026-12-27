package com.openstation.mobile

import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.ConcurrentLinkedQueue

/** Reconnects keep the page, while a manual selection must detach it and all its callbacks.
 * The JavaScript bridge starts numbering HTTP requests at 1 on every new page. */
internal class StationPanel {
    class Page {
        @Volatile var liveAssets: Boolean = false
        val responses = ConcurrentHashMap<Int, String>()
        val telemetry = ConcurrentLinkedQueue<String>()
    }

    @Volatile var current: Page? = null
        private set

    fun openIfNeeded(): Page? {
        if (current != null) return null
        return Page().also { current = it }
    }

    fun detach() {
        current = null
    }

    fun isCurrent(page: Page) = current === page
}

/** A manual choice binds both transports to one device, including permission retries. */
internal data class StationTarget(
    val baseUrl: String,
    val btAddress: String,
    val remember: Boolean = true,
) {
    fun acceptsBluetooth(address: String) = btAddress.isNotEmpty() && btAddress.equals(address, ignoreCase = true)

    companion object {
        fun selected(url: String?, bt: String?, remember: Boolean, saved: List<Station>): StationTarget {
            val base = url.orEmpty().trim().trimEnd('/')
            val mac = bt.orEmpty().trim().uppercase()
            // Only reuse a registered pair for the selected LAN station. A BT-only
            // connection must supply its own LAN address via hello after a move.
            val paired = if (base.isNotEmpty() && mac.isEmpty()) {
                saved.firstOrNull { it.baseUrl == base }?.btAddress.orEmpty()
            } else mac
            return StationTarget(base, paired, remember)
        }
    }
}

internal enum class ApiRoute { LAN, BLUETOOTH }

internal fun requestRoutes(method: String, path: String, lanVerified: Boolean, hasBluetooth: Boolean): List<ApiRoute> {
    val wifiSwitch = path.substringBefore('?') in setOf("/api/wifi/connect", "/api/wifi/forget")
    val primary = when {
        hasBluetooth && wifiSwitch -> ApiRoute.BLUETOOTH
        lanVerified -> ApiRoute.LAN
        hasBluetooth -> ApiRoute.BLUETOOTH
        else -> return emptyList()
    }
    // A timeout may mean a write reached the station but its response was lost.
    // Never replay switches, messages, toggles, uploads or other actions.
    val readOnly = method.equals("GET", true)
    return if (readOnly && primary == ApiRoute.LAN && hasBluetooth) {
        listOf(primary, ApiRoute.BLUETOOTH)
    } else listOf(primary)
}
