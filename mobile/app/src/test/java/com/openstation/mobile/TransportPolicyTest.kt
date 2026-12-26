package com.openstation.mobile

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class TransportPolicyTest {
    private val saved = listOf(Station(StationAddress.parse("alpha.local", 8080), "AA", "A", "", 0L))

    @Test fun reconnectingSameStationKeepsPanelAndDrafts() {
        val panel = StationPanel()
        val first = checkNotNull(panel.openIfNeeded())
        assertNull(panel.openIfNeeded())
        assertTrue(panel.isCurrent(first))
    }

    @Test fun manualSwitchRetiresPageAndIsolatesReusedRequestIds() {
        val panel = StationPanel()
        val old = checkNotNull(panel.openIfNeeded())
        panel.detach()
        assertNull(panel.current)
        val current = checkNotNull(panel.openIfNeeded())
        current.responses[1] = "new"
        old.responses[1] = "late"
        old.telemetry.offer("old station")
        assertFalse(panel.isCurrent(old))
        assertTrue(panel.isCurrent(current))
        assertEquals("new", current.responses.remove(1))
        assertNull(current.telemetry.poll())
    }

    @Test fun commandsAreNeverReplayedAfterTimeout() {
        for (method in listOf("POST", "PUT", "DELETE", "PATCH")) {
            assertEquals(listOf(ApiRoute.LAN), requestRoutes(method, "/api/intercom/send", true, true))
        }
        assertEquals(listOf(ApiRoute.LAN, ApiRoute.BLUETOOTH), requestRoutes("GET", "/api/status", true, true))
        assertTrue(requestRoutes("POST", "/api/intercom/send", false, false).isEmpty())
    }

    @Test fun wifiChangesPreferBluetooth() {
        for (path in listOf("/api/wifi/forget?network=1", "/api/wifi/connect")) {
            assertEquals(listOf(ApiRoute.BLUETOOTH), requestRoutes("POST", path, true, true))
            assertEquals(listOf(ApiRoute.LAN), requestRoutes("POST", path, true, false))
        }
    }

    @Test fun selectingAnotherHostCannotReuseLastBluetoothAddress() {
        val other = StationTarget.selected("http://bravo.local:8080", null, false, saved)
        assertFalse(other.acceptsBluetooth("AA"))
        assertFalse(other.remember)
        assertTrue(StationTarget.selected(saved[0].baseUrl, null, true, saved).acceptsBluetooth("aa"))
    }

    @Test fun bluetoothOnlySelectionDoesNotInheritAnOldLanRoute() {
        val target = StationTarget.selected(null, "BB", true, saved)
        assertTrue(target.baseUrl.isEmpty())
        assertTrue(target.acceptsBluetooth("bb"))
        assertFalse(target.acceptsBluetooth("AA"))
    }
}
