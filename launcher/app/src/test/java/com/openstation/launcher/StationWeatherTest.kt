package com.openstation.launcher

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class StationWeatherTest {
    private var ms = 0L
    private val now get() = 1_800_000_000L + ms / 1_000L
    private val weather = StationWeather({ ms }, { now })

    private fun forecast(key: String = "home", city: String = "Казань", temp: Int = 6) = JSONObject()
        .put("stationLocation", true).put("stationLocationKey", key).put("city", city)
        .put("ok", true).put("updatedEpoch", now)
        .put("current", JSONObject().put("tempNum", temp).put("condition", "Ясно"))

    private fun status(last: JSONObject? = null, key: String = "home", city: String = "Казань") =
        JSONObject().put("stationLocationKey", key).put("lastWeather", last)
            .put("config", JSONObject().put("location", JSONObject().put("city", city).put("autoDetect", false)))

    private fun poll(data: JSONObject = status()) = weather.onStatus(data, weather.revision, true)

    @Test fun widgetAndSaverShareOneRequestAndRetryAfterTwoMinutes() {
        val first = poll()!!
        assertTrue(weather.loading)
        assertNull(poll())
        weather.complete(first, null)
        assertFalse(weather.loading)
        ms = 119_999
        assertNull(poll())
        ms++
        weather.complete(poll()!!, forecast())
        assertEquals("Казань", weather.current?.city)
        assertNull(poll())
    }

    @Test fun repeatingStatusDoesNotExtendFreshnessOrPreventExpiry() {
        val oldStatus = status(forecast())
        assertNull(poll(oldStatus))
        ms = 899_999
        assertNull(poll(oldStatus))
        ms++
        weather.complete(poll(oldStatus)!!, null)
        assertEquals(6, weather.current?.temp)
        ms = 3_600_000
        assertNotNull(poll(oldStatus))
        assertNull(weather.current)
    }

    @Test fun unrelatedWeatherAndOutOfOrderEventsCannotReplaceTheHomeCity() {
        assertNull(poll(status(forecast())))
        ms += 5_000
        val away = forecast(city = "Самара").put("stationLocation", false)
        weather.onEvent(away)
        assertNull(poll(status(away)))
        weather.onEvent(forecast(key = "away", city = "Самара"))
        weather.onEvent(forecast(key = "", city = "Самара"))
        assertEquals("Казань", weather.current?.city)
        weather.onEvent(forecast(temp = 7))
        weather.onEvent(forecast(temp = 5).put("updatedEpoch", now - 1))
        assertEquals(7, weather.current?.temp)
    }

    @Test fun locationChangeRejectsBothPendingStatusAndLateSilentResponse() {
        val original = poll()!!
        val before = weather.revision
        weather.onStyleSync(JSONObject().put("stationLocationKey", "new"))
        assertNull(weather.onStatus(status(forecast()), before, true))
        weather.complete(original, forecast())
        assertNull(weather.current)
        val next = poll(status(forecast(), "new", "Омск"))!!
        weather.complete(next, forecast("new", "Омск", 0))
        assertEquals("Омск", weather.current?.city)
        assertEquals(0, weather.current?.temp)
        assertNotNull(poll(status(key = "new-coordinates", city = "Омск")))
        assertNull(weather.current)
    }

    @Test fun anEventCanSupersedeTheSilentRequest() {
        val request = poll()!!
        weather.onEvent(forecast(temp = -3))
        ms += 5_000
        weather.complete(request, forecast(temp = 8))
        assertEquals(-3, weather.current?.temp)
    }

    @Test fun oldFirmwareUsesLocationAndAcceptsDirectResponsesWithoutTimestamps() {
        val legacy = status(key = "")
        val response = forecast(key = "").apply { remove("updatedEpoch") }
        weather.complete(poll(legacy)!!, response)
        assertEquals("Казань", weather.current?.city)
        legacy.getJSONObject("config").getJSONObject("location").put("resolvedCity", "Самара")
        assertNull(poll(legacy))
        assertEquals("Казань", weather.current?.city)
        ms += 5_000
        assertNotNull(poll(status(forecast(key = ""), key = "", city = "Омск")))
        assertNull(weather.current)
    }

    @Test fun noSilentLookupBeforeSetupOrWithLocationDisabled() {
        assertNull(weather.onStatus(status(), weather.revision, false))
        assertNull(poll(status(key = "disabled", city = "")))
        assertNull(poll(JSONObject()))
    }
}
