package com.openstation.mobile

import org.junit.Assert.*
import org.junit.Test

class WifiDialogRequestsTest {
    @Test fun dismissWhileScanningDoesNotBlockReopening() {
        val requests = WifiDialogRequests()
        val old = requests.start(scan = true)!!
        requests.clear()
        val current = requests.start(scan = true)!!
        assertFalse(requests.finish(old))
        assertTrue(requests.scanning)
        assertTrue(requests.finish(current))
        assertFalse(requests.busy)
    }

    @Test fun timeoutThenManualEntryIgnoresOldScan() {
        val requests = WifiDialogRequests()
        val scan = requests.start(scan = true)!!
        assertTrue(requests.finish(scan))
        val connect = requests.start(scan = false)!!
        assertFalse(requests.scanning)
        assertNull(requests.start(scan = true))
        assertFalse(requests.finish(scan))
        assertTrue(requests.finish(connect))
        assertFalse(requests.finish(connect))
    }
}
