package com.openstation.launcher

import android.os.SystemClock
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import kotlin.concurrent.thread

/** Shared by the clock, the widget and the screensaver. Only the foreground status poll starts I/O. */
internal class StationWeather(
    private val elapsedMs: () -> Long,
    private val epochSec: () -> Long
) {
    companion object {
        private const val REFRESH_MS = 15 * 60_000L
        private const val RETRY_MS = 120_000L
        private const val EXPIRE_MS = 60 * 60_000L
        val shared = StationWeather({ SystemClock.elapsedRealtime() }, { System.currentTimeMillis() / 1000 })
    }

    data class Reading(val temp: Int, val condition: String, val text: String, val city: String)
    class Request(val revision: Long)

    @Volatile var revision = 0L
        private set
    private var key = ""
    private var legacyCity: String? = null
    private var observedEpoch = 0L
    private var observedMs = 0L
    private var value: Reading? = null
    private var nextAttemptMs = 0L
    private var pending: Request? = null

    @get:Synchronized val current: Reading?
        get() = value?.takeIf { elapsedMs() - observedMs < EXPIRE_MS }

    @get:Synchronized val loading: Boolean
        get() = pending?.revision == revision

    private fun selectLocation(newKey: String, fallbackCity: String? = null) {
        if (newKey == key) return
        key = newKey
        legacyCity = fallbackCity
        revision++
        value = null
        observedEpoch = 0L
        nextAttemptMs = 0L
    }

    @Synchronized fun onStyleSync(style: JSONObject) {
        val id = style.optString("stationLocationKey")
        if (id.isNotBlank()) selectLocation(id)
    }

    // Older daemons have no location key. Ignore changes to IP metadata while a manual city is set.
    @Synchronized fun onStatus(status: JSONObject, startedAtRevision: Long, refresh: Boolean): Request? {
        if (startedAtRevision != revision) return null
        val loc = status.optJSONObject("config")?.optJSONObject("location")
        val id = status.optString("stationLocationKey")
        if (id.isBlank() && loc == null) return null
        val manual = loc?.optString("city")?.trim().orEmpty()
        val city = manual.ifBlank { loc?.optString("resolvedCity")?.trim().orEmpty() }
        val lat = loc?.optDouble("lat", 0.0) ?: 0.0
        val lon = loc?.optDouble("lon", 0.0) ?: 0.0
        val auto = loc?.optBoolean("autoDetect", true) != false
        if (id.isNotBlank()) selectLocation(id)
        else selectLocation(if (manual.isNotEmpty()) "manual:$manual" else "legacy:$auto:$lat:$lon:$city", city)
        status.optJSONObject("lastWeather")?.let { accept(it, direct = false) }
        if (!refresh || pending != null || (!auto && city.isEmpty() && lat == 0.0 && lon == 0.0)) return null
        val now = elapsedMs()
        if (now < nextAttemptMs || (value != null && now - observedMs < REFRESH_MS)) return null
        return Request(revision).also { pending = it }
    }

    @Synchronized fun onEvent(event: JSONObject) {
        accept(event, direct = false)
    }

    @Synchronized fun complete(request: Request, response: JSONObject?) {
        if (pending !== request) return
        pending = null
        if (revision != request.revision) return
        nextAttemptMs = elapsedMs() + RETRY_MS
        if (response != null) accept(response, direct = true)
    }

    private fun accept(data: JSONObject, direct: Boolean) {
        // A request for another city still gets a temporary overlay, never the station widget.
        val legacy = legacyCity
        if (key.isEmpty() || !data.optBoolean("stationLocation", direct && legacy != null) ||
            !data.optBoolean("ok", true)) return
        val id = data.optString("stationLocationKey")
        if (legacy == null && id != key) return
        if (legacy != null && (id.isNotBlank() || (!direct && legacy.isNotEmpty() &&
                !legacy.equals(data.optString("city").trim(), ignoreCase = true)))) return
        val now = epochSec()
        val epoch = data.optLong("updatedEpoch", if (direct) now else 0L)
        // Repeated /status snapshots must never prolong the lifetime of the same forecast.
        if (epoch > now + 60 || epoch <= now - EXPIRE_MS / 1000) return
        if (epoch <= observedEpoch && observedEpoch <= now + 60) return
        val cur = data.optJSONObject("current") ?: data
        val temp = cur.optInt("tempNum", cur.optInt("tempC", Int.MIN_VALUE))
        if (temp == Int.MIN_VALUE) return
        val condition = cur.optString("conditionCode").ifBlank { cur.optString("condition", "clear") }
        val text = cur.optString("condition").ifBlank { cur.optString("conditionText") }
        value = Reading(temp, condition, ScreensaverScenes.localizeWeatherRu(condition, text),
            data.optString("city").ifBlank { cur.optString("city") })
        observedEpoch = epoch
        observedMs = elapsedMs() - (now - epoch).coerceAtLeast(0) * 1000
        revision++
    }

    fun poll(status: JSONObject, startedAtRevision: Long, refresh: Boolean) {
        val request = onStatus(status, startedAtRevision, refresh) ?: return
        thread(name = "StationWeather", isDaemon = true) {
            var response: JSONObject? = null
            var conn: HttpURLConnection? = null
            try {
                conn = URL("http://127.0.0.1:8080/api/weather?silent=1").openConnection() as HttpURLConnection
                conn.connectTimeout = 1500
                conn.readTimeout = 15_000
                if (conn.responseCode == 200) {
                    response = conn.inputStream.bufferedReader().use { JSONObject(it.readText()) }
                }
            } catch (_: Exception) {
                // Keep a recent reading during a short outage and retry on a subsequent status poll.
            } finally {
                conn?.disconnect()
                complete(request, response)
            }
        }
    }
}
