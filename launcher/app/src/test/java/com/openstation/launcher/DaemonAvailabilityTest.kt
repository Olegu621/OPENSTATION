package com.openstation.launcher

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DaemonAvailabilityTest {
    @Test
    fun `a slow boot gets a grace period and long outages stay visible`() {
        val state = DaemonAvailability()
        assertFalse(state.showWarning)
        state.failed(0)
        state.failed(14_999)
        assertFalse(state.showWarning)
        state.failed(15_000)
        assertTrue(state.showWarning)
        state.failed(600_000)
        assertTrue(state.showWarning)
    }

    @Test
    fun `a successful poll clears the warning and restarts the grace period`() {
        val state = DaemonAvailability()
        state.failed(5_000)
        state.restored()
        state.failed(23_000)
        assertFalse(state.showWarning)
        state.failed(39_000)
        assertTrue(state.showWarning)
        state.restored()
        assertFalse(state.showWarning)
        state.failed(40_000)
        assertFalse(state.showWarning)
    }

    @Test
    fun `the phone receives a distinct reason for an unreachable local service`() {
        val body = JSONObject(DaemonAvailability.BLUETOOTH_ERROR)
        assertFalse(body.getBoolean("ok"))
        assertEquals("daemon_unavailable", body.getString("reason"))
        assertTrue(body.getString("error").contains("OpenStation"))
    }
}
