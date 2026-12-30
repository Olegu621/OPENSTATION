package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class WizardDnsTest {
    private val servers = listOf(
        WizardDns.Provider("dns.google", "Google"),
        WizardDns.Provider("DNS.Google", "Duplicate"),
        WizardDns.Provider("bad host", "Bad"),
        WizardDns.Provider("dns.comss.one", "Comss DNS"),
    )

    @Test fun autoIsDifferentFromTheSelectedProvider() {
        val state = WizardDns(true, false, "hostname", "dns.comss.one", servers)
        assertEquals(0, state.selected)
        assertEquals(true, state.choices.first().auto)
        assertNull(state.choices[1].auto)
        assertEquals("opportunistic", state.choices[1].mode)
        assertEquals("DNS · авто", state.badge)
        assertEquals(5, state.choices.size)
        val pin = state.copy(automatic = false)
        assertEquals("dns.comss.one", pin.choices[pin.selected].host)
        assertTrue(pin.subtitle.contains("dns.comss.one"))
    }

    @Test fun olderStationKeepsManualEndpoint() {
        val state = WizardDns(false, false, "hostname", "custom.example", emptyList())
        assertEquals("custom.example", state.choices[state.selected].host)
        assertEquals("hostname", state.choices[state.selected].mode)
        assertEquals(1, state.copy(mode = "opportunistic").selected)
        val off = state.copy(mode = "off")
        assertEquals("off", off.choices[off.selected].mode)
    }

    @Test fun androidSixNeverOffersSystemModes() {
        val state = WizardDns(false, true, "hostname", "dns.google", servers)
        assertEquals(2, state.choices.size)
        assertEquals(false, state.choices[state.selected].auto)
        assertEquals(true, state.choices[state.copy(automatic = true).selected].auto)
        assertTrue(state.choices.all { it.host.isEmpty() && it.mode.isEmpty() })
    }

    @Test fun invalidHostCannotBeAppliedAgain() {
        val state = WizardDns(false, false, "hostname", "bad..name", servers)
        assertEquals(-1, state.selected)
        assertFalse(state.subtitle.contains("bad..name"))
        assertTrue(state.choices.none { it.host == "bad..name" || it.host == "bad host" })
    }

    @Test fun savedResultNamesTheAppliedMode() {
        val max = WizardDns(true, false, "hostname", "dns.google", servers)
        assertEquals("Автоподбор DNS включён", max.choices.first().confirmation)
        assertEquals("Защищённый DNS выключен", max.choices.last().confirmation)
        assertEquals("Сервер DNS выбирает Android", max.choices[1].confirmation)
        assertEquals("Сервер DNS выбран · Google", max.choices[2].confirmation)
        assertEquals("Автоподбор DNS выключен", max.copy(routeOnly = true).choices.last().confirmation)
    }
}
