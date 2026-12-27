package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class YandexAccountSyncTest {
    @Test fun validatesFlatAndNestedAccountResponses() {
        val direct = YandexAccountSync.verifiedAccount(200, """{"uid":42,"login":"demo","displayName":"Test"}""")
        assertEquals(YmAccount(true, "42", "demo", "Test", false), direct)
        val wrapped = YandexAccountSync.verifiedAccount(200,
            """{"result":{"account":{"uid":"42","login":"demo"},"plus":{"hasPlus":true}}}""")
        assertEquals(YmAccount(true, "42", "demo", "demo", true), wrapped)
    }

    @Test fun rejectsErrorsAndUnconfirmedAccounts() {
        for (code in listOf(401, 403, 429, 500))
            assertThrows(Exception::class.java) { YandexAccountSync.verifiedAccount(code, """{"uid":"42"}""") }
        for (response in listOf("", "{}", """{"uid":null}""", """{"uid":0}""", """{"error":"unauthorized"}"""))
            assertThrows(Exception::class.java) { YandexAccountSync.verifiedAccount(200, response) }
    }

    @Test fun accountOnlyUpdatesCarryNoPlaybackStateOrPrivateProfile() {
        val update = YandexAccountSync.accountUpdate(YmAccount(true, "42", "demo", "Real Name", true))
        assertEquals(setOf("accountOnly", "hasAuth", "userLogin", "hasPlus"), update.keys().asSequence().toSet())
        assertTrue(update.getBoolean("accountOnly"))
        assertTrue(update.getBoolean("hasAuth"))
        assertTrue(update.getBoolean("hasPlus"))
        assertEquals("demo", update.getString("userLogin"))
        val signedOut = YandexAccountSync.accountUpdate(YmAccount(false, login = "stale", hasPlus = true))
        assertFalse(signedOut.getBoolean("hasAuth"))
        assertEquals("", signedOut.getString("userLogin"))
        assertFalse(signedOut.getBoolean("hasPlus"))
    }
}
