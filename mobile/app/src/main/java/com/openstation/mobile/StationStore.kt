package com.openstation.mobile

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject

/**
 * One station saved by the user (reachable via Bluetooth, Wi-Fi LAN, or both).
 */
data class Station(
    val address: StationAddress?,
    val btAddress: String = "",
    val name: String,
    val firmware: String,
    val lastSeen: Long,
    val platform: String = "",
    val edition: String = "",
    val isBeta: Boolean = false,
) {
    val baseUrl: String get() = address?.baseUrl.orEmpty()

    val resolvedPlatform: String
        get() = platform.ifBlank {
            BluetoothRpcFraming.inferStationPlatform("$edition $name ${address?.host.orEmpty()}")
        }

    val resolvedBeta: Boolean
        get() = isBeta || resolvedPlatform == "midi" || resolvedPlatform == "one"

    val key: String
        get() = when {
            btAddress.isNotBlank() -> "bt:${btAddress.uppercase()}"
            baseUrl.isNotBlank() -> baseUrl
            else -> name
        }

    val displayName: String
        get() {
            val base = edition.ifBlank { name.ifBlank { "OpenStation" } }
            return if (resolvedBeta && !base.contains("БЕТА", ignoreCase = true) && !base.contains("BETA", ignoreCase = true)) {
                "$base · БЕТА"
            } else {
                base
            }
        }

    val displaySubtitle: String
        get() = when {
            baseUrl.isNotBlank() && btAddress.isNotBlank() -> "$baseUrl · BT $btAddress"
            baseUrl.isNotBlank() -> baseUrl
            btAddress.isNotBlank() -> "Bluetooth · $btAddress"
            else -> "Bluetooth"
        }

    fun toJson(): JSONObject = JSONObject().apply {
        if (address != null) {
            put("scheme", address.scheme)
            put("host", address.host)
            put("port", address.port)
            put("baseUrl", address.baseUrl)
        }
        if (btAddress.isNotBlank()) put("btAddress", btAddress.uppercase())
        put("name", name)
        if (platform.isNotBlank()) put("platform", platform)
        if (edition.isNotBlank()) put("edition", edition)
        put("isBeta", resolvedBeta)
        put("firmware", firmware)
        put("lastSeen", lastSeen)
    }

    companion object {
        fun fromJson(json: JSONObject): Station? {
            return try {
                val scheme = json.optString("scheme", "http")
                val host = json.optString("host")
                val port = json.optInt("port", StationAddress.DEFAULT_PORT)
                val rawUrl = json.optString("baseUrl")
                val bt = json.optString("btAddress").trim().uppercase()
                val address = when {
                    host.isNotBlank() -> StationAddress(scheme, host, port)
                    rawUrl.isNotBlank() -> StationAddress.parse(rawUrl, StationAddress.DEFAULT_PORT)
                    else -> null
                }
                if (address == null && bt.isBlank()) return null
                val plat = json.optString("platform").trim().lowercase()
                Station(
                    address = address,
                    btAddress = bt,
                    name = json.optString("name"),
                    platform = plat,
                    edition = json.optString("edition"),
                    isBeta = json.optBoolean("isBeta", plat == "midi" || plat == "one"),
                    firmware = json.optString("firmware"),
                    lastSeen = json.optLong("lastSeen", 0L),
                )
            } catch (_: Exception) {
                null
            }
        }
    }
}

/**
 * Tiny JSON-backed station list storing both LAN URLs and Bluetooth MACs.
 */
class StationStore(context: Context) {
    private val prefs = context.applicationContext
        .getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    fun all(): List<Station> {
        val raw = prefs.getString(KEY_STATIONS, null) ?: return emptyList()
        return try {
            val array = JSONArray(raw)
            buildList {
                for (i in 0 until array.length()) {
                    val item = array.optJSONObject(i) ?: continue
                    Station.fromJson(item)?.let { add(it) }
                }
            }.sortedByDescending { it.lastSeen }
        } catch (_: Exception) {
            emptyList()
        }
    }

    fun current(): Station? {
        val currentKey = prefs.getString(KEY_CURRENT, null).orEmpty()
        val stations = all()
        return stations.firstOrNull { it.key == currentKey || it.baseUrl == currentKey }
            ?: stations.firstOrNull()
    }

    fun lastBtAddress(): String = prefs.getString(KEY_LAST_BT, "").orEmpty().trim().uppercase()

    fun lastHost(): String {
        val host = prefs.getString(KEY_LAST_HOST, "").orEmpty()
        return if (host.contains(':') && !host.startsWith("[")) "[$host]" else host
    }

    fun lastPort(): Int = prefs.getInt(KEY_LAST_PORT, StationAddress.DEFAULT_PORT)

    fun remember(station: Station) {
        val now = System.currentTimeMillis()
        val existing = all().firstOrNull {
            (station.btAddress.isNotBlank() && it.btAddress.equals(station.btAddress, ignoreCase = true)) ||
                (station.baseUrl.isNotBlank() && it.baseUrl == station.baseUrl)
        }
        val merged = Station(
            address = station.address ?: existing?.address,
            btAddress = station.btAddress.ifBlank { existing?.btAddress.orEmpty() }.uppercase(),
            name = station.name.ifBlank { existing?.name.orEmpty() },
            platform = station.platform.ifBlank { existing?.platform.orEmpty() },
            edition = station.edition.ifBlank { existing?.edition.orEmpty() },
            isBeta = station.isBeta || (station.platform.isBlank() && existing?.isBeta == true),
            firmware = station.firmware.ifBlank { existing?.firmware.orEmpty() },
            lastSeen = now,
        )
        val list = all()
            .filterNot {
                (merged.btAddress.isNotBlank() && it.btAddress.equals(merged.btAddress, ignoreCase = true)) ||
                    (merged.baseUrl.isNotBlank() && it.baseUrl == merged.baseUrl)
            }
            .toMutableList()
        list.add(0, merged)
        while (list.size > MAX_STATIONS) {
            list.removeAt(list.lastIndex)
        }
        save(list)
        val edit = prefs.edit().putString(KEY_CURRENT, merged.key)
        if (merged.address != null) {
            edit.putString(KEY_LAST_HOST, merged.address.host)
                .putInt(KEY_LAST_PORT, merged.address.port)
        }
        if (merged.btAddress.isNotBlank()) {
            edit.putString(KEY_LAST_BT, merged.btAddress)
        }
        edit.apply()
    }

    fun forget(stationKeyOrUrl: String) {
        val list = all().filterNot { it.key == stationKeyOrUrl || it.baseUrl == stationKeyOrUrl }
        save(list)
        val cur = prefs.getString(KEY_CURRENT, null)
        if (cur == stationKeyOrUrl) {
            val next = list.firstOrNull()
            if (next == null) {
                prefs.edit().remove(KEY_CURRENT).apply()
            } else {
                prefs.edit().putString(KEY_CURRENT, next.key).apply()
            }
        }
    }

    fun setCurrent(keyOrUrl: String) {
        prefs.edit().putString(KEY_CURRENT, keyOrUrl).apply()
    }

    private fun save(list: List<Station>) {
        val array = JSONArray()
        list.forEach { array.put(it.toJson()) }
        prefs.edit().putString(KEY_STATIONS, array.toString()).apply()
    }

    companion object {
        private const val PREFS_NAME = "openstation_mobile"
        private const val KEY_STATIONS = "stations"
        private const val KEY_CURRENT = "current"
        private const val KEY_LAST_HOST = "last_host"
        private const val KEY_LAST_PORT = "last_port"
        private const val KEY_LAST_BT = "last_bt_addr"
        private const val MAX_STATIONS = 12
    }
}
