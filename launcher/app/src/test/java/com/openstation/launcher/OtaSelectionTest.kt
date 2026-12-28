package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class OtaSelectionTest {
    @Test fun changingTrackOrBuildInvalidatesConfirmation() {
        val stable = OtaSelection("2.0.46", "stable", "2026-12-27T18:00:00Z")
        val beta = stable.copy(track = "beta")
        assertTrue(beta.beta)
        assertFalse(stable.beta)
        assertTrue(stable.installable && beta.installable)
        assertNotEquals(stable, beta)
        assertNotEquals(stable, stable.copy(buildTime = "2026-12-27T18:01:00Z"))
        assertNotEquals(stable, stable.copy(version = "2.0.47"))
    }

    @Test fun noTargetNoInstallOnNewServers() {
        assertFalse(OtaSelection("", "beta", "").installable)
        assertFalse(OtaSelection(" ", "stable", "").installable)
        assertFalse(OtaSelection("2.0.46", "unknown", "").installable)
        assertTrue(OtaSelection.from(null).installable)
        assertFalse(OtaSelection.from(null).known)
    }
}
