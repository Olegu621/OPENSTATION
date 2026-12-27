package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Test

class CompanionModeTest {
    @Test fun compatibleDefaultAndFullCycle() {
        assertEquals(CompanionMode.ALWAYS, CompanionMode.parse(null))
        assertEquals(CompanionMode.ALWAYS, CompanionMode.parse("unknown"))
        var current = CompanionMode.ALWAYS
        for (next in listOf("active", "off", "always")) {
            current = current.next()
            assertEquals(CompanionMode.parse(next), current)
            assertEquals(next, current.id)
        }
    }
}
