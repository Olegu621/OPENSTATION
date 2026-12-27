package com.openstation.mobile

import org.junit.Assert.*
import org.junit.Test
import com.openstation.mobile.WifiForm.Problem

class WifiFormTest {
    private fun problem(pass: String = "", security: String = "WPA2", saved: Boolean = false,
                        platform: String = "max", ssid: String = "Гостиная") =
        WifiForm.problem(ssid, pass, security, saved, platform)

    @Test fun emptyPasswordOnlyForSavedOrExplicitlyOpen() {
        assertEquals(Problem.PASSWORD, problem())
        assertNull(problem(saved = true))
        assertEquals(Problem.LENGTH, problem("12345", saved = true))
        assertNull(problem(security = "OPEN"))
    }

    @Test fun keyFormatAndByteLengthOfNameAreChecked() {
        assertEquals(Problem.NAME, problem(ssid = "  "))
        assertEquals(Problem.NAME, problem(ssid = "ы".repeat(17)))
        assertNull(problem("12345678", ssid = "ы".repeat(16)))
        assertNull(problem("9a".repeat(32)))
        assertEquals(Problem.LENGTH, problem("z".repeat(64)))
        assertNull(problem("12345", "WEP"))
    }

    @Test fun doNotRequestCredentialsForUnsupportedSecurity() {
        assertEquals(Problem.ENTERPRISE, problem(security = "EAP"))
        assertEquals(Problem.WPA3, problem(security = "WPA3", platform = "one"))
        assertNull(problem("12345678", "WPA2/WPA3"))
        assertNull(problem("12345678", "WPA3", platform = "midi"))
    }
}
