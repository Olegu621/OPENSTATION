package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Test

class CompanionModeTest {
    @Test fun compatibleDefaultAndFullCycle() {
        assertEquals(CompanionMode.ALWAYS, CompanionMode.parse(null))
        assertEquals(CompanionMode.ALWAYS, CompanionMode.parse("unknown"))
        var current = CompanionMode.ALWAYS
        for (next in listOf("active", "alice", "alice_active", "off", "always")) {
            current = current.next()
            assertEquals(CompanionMode.parse(next), current)
            assertEquals(next, current.id)
        }
    }

    @Test fun hidingHelpersIsIndependentOfIdlePatrol() {
        val expected = mapOf(
            "always" to (true to true), "active" to (false to true),
            "alice" to (true to false), "alice_active" to (false to false),
            "off" to (false to false)
        )
        for ((id, policy) in expected) {
            val mode = CompanionMode.parse(id)
            assertEquals(id, mode.id)
            assertEquals(id, policy, mode.patrol to mode.helpers)
        }
    }
}
