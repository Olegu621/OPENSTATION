package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class VpnClientsTest {
    @Test fun noClientOrNoSettings() {
        val menu = VpnClients.menu(emptyMap(), false, null, true)
        assertEquals(listOf(VpnClients.MARKET),menu.entries.keys.toList())
        assertTrue(menu.description.contains("неизвестен"))
        assertTrue(menu.description.contains("свой профиль"))
        assertTrue(VpnClients.menu(emptyMap(),true,false,false).description.contains("Не удалось"))
    }

    @Test fun installedClientsComeFirstAndDuplicatesAreDistinct() {
        val clients = mapOf("test.b" to "zeta", "llc.itdev.incy" to "INCY", "test.a" to "Zeta")
        val menu = VpnClients.menu(clients, true, true, true)
        assertEquals(listOf("llc.itdev.incy","test.b","test.a",VpnClients.MARKET,VpnClients.SETTINGS),menu.entries.keys.toList())
        assertEquals("Открыть INCY",menu.entries.values.first())
        assertTrue(menu.entries["test.b"]!!.contains("test.b"))
        assertTrue(menu.entries["test.a"]!!.contains("test.a"))
        assertTrue(menu.description.contains("через VPN"))
        assertTrue(VpnClients.menu(clients,false,false,true).description.contains("без VPN"))
    }
}
