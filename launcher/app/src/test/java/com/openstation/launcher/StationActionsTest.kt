package com.openstation.launcher

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class StationActionsTest {
    private val ledger = ActionLedger()

    private fun start(id: Long, tool: String) = JSONObject()
        .put("id", id).put("tool", tool).put("phase", "start")

    @Test fun backgroundTaskLastsThroughChildStepsAndEndsOnRealResult() {
        val task = start(1, "run_agent").put("pendingMs", 95000).put("role", "ARTIST")
        StationActions.applyEvent(ledger, task, 1000)
        StationActions.applyEvent(ledger, start(2, "launch_app"), 2000)
        StationActions.applyEvent(ledger, JSONObject().put("id", 2).put("phase", "done"), 2440)
        assertEquals(PixelCast.Role.ARTIST, ledger.visible(60000)?.role)
        StationActions.applyEvent(ledger, task.put("phase", "done"), 62000)
        assertEquals(62000L, ledger.visible(63000)?.end)
        assertNull(ledger.visible(64000))
    }

    @Test fun cancelledTaskDoesNotShowSuccessOrFailure() {
        val task = start(7, "run_agent").put("pendingMs", 9999999)
        StationActions.applyEvent(ledger, task, 1000)
        assertEquals(121000L, ledger.visible(1010)?.expires())
        StationActions.applyEvent(ledger, task.put("phase", "done").put("cancelled", true), 2000)
        assertNull(ledger.visible(2100))
    }

    @Test fun onlyConfirmedPairsOnInputToolsCanAimAtScreen() {
        val packet = start(1, "remote_control").put("x", .3)
        StationActions.applyEvent(ledger, packet, 1000)
        assertNull(ledger.visible(1010)?.x)
        StationActions.applyEvent(ledger, packet.put("id", 2).put("y", .4), 1100)
        assertEquals(.3f, ledger.visible(1110)?.x)
        assertEquals(.4f, ledger.visible(1110)?.y)
        StationActions.applyEvent(ledger, packet.put("id", 3).put("tool", "look_at_screen"), 1200)
        assertNull(ledger.visible(1210)?.x)
        assertNull(ledger.visible(1210)?.y)
    }
}
