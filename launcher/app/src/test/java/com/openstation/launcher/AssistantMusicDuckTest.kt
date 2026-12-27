package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Test

class AssistantMusicDuckTest {
    @Test fun focusAndVoiceDoNotAttenuateTwice() {
        assertEquals(1f, AssistantMusicDuck.gain(false, false), 0f)
        assertEquals(0.25f, AssistantMusicDuck.gain(false, true), 0f)
        assertEquals(0.16f, AssistantMusicDuck.gain(true, false), 0f)
        assertEquals(0.16f, AssistantMusicDuck.gain(true, true), 0f)
    }

    @Test fun lostFocusReleaseExpiresEvenWithoutVoiceEvents() {
        val changes = mutableListOf<Boolean>()
        val duck = AssistantMusicDuck { changes.add(it) }
        duck.focus(true, 100L)
        duck.focus(true, 3_100L)
        assertEquals(3_000L, duck.refresh(4_100L))
        assertEquals(0L, duck.refresh(7_100L))
        assertEquals(listOf(true, false), changes)
    }

    @Test fun restoresMusicDuringSilentFollowUpEvenWithVoiceHeartbeats() {
        val changes = mutableListOf<Boolean>()
        val duck = AssistantMusicDuck { changes.add(it) }
        duck.voice("listening", 100L, true)
        duck.focus(true, 110L)
        duck.voice("speaking", 2_000L, true)
        duck.focus(false, 2_100L)
        repeat(400) { duck.voice("listening", 2_101L + 50L * it, false) }
        assertEquals(listOf(true, false), changes)
        duck.voice("thinking", 22_120L, true)
        duck.voice("speaking", 22_900L, true)
        duck.voice("idle", 23_500L, false)
        assertEquals(listOf(true, false, true, false), changes)
    }

    @Test fun followUpCannotReleaseSeparateDictationFocus() {
        val changes = mutableListOf<Boolean>()
        val duck = AssistantMusicDuck { changes.add(it) }
        duck.focus(true, 100L)
        duck.voice("listening", 200L, false)
        assertEquals(listOf(true), changes)
        duck.focus(false, 300L)
        assertEquals(listOf(true, false), changes)
    }

    @Test fun legacyDaemonKeepsVolumeDuringMultiTurnDialogue() {
        val changes = mutableListOf<Boolean>()
        val duck = AssistantMusicDuck { changes.add(it) }
        listOf("connecting", "listening", "thinking", "speaking", "listening").forEachIndexed { i, state ->
            duck.voice(state, 1_000L + i * 1_000L)
        }
        duck.voice("unrecognized", 5_010L)
        assertEquals(listOf(true), changes)
        duck.voice("idle", 5_100L)
        duck.voice("idle", 5_101L)
        assertEquals(listOf(true, false), changes)
    }

    @Test fun lostIdleDatagramReleasesMusicAfterLastHeartbeat() {
        val changes = mutableListOf<Boolean>()
        val duck = AssistantMusicDuck { changes.add(it) }
        duck.voice("listening", 100L)
        duck.voice("speaking", 2_100L)
        assertEquals(2_000L, duck.refresh(4_100L))
        assertEquals(0L, duck.refresh(6_100L))
        assertEquals(listOf(true, false), changes)
    }

    @Test fun explicitRequestSurvivesVoiceErrorAndViceVersa() {
        val changes = mutableListOf<Boolean>()
        val duck = AssistantMusicDuck { changes.add(it) }
        duck.focus(true, 100L)
        duck.voice("listening", 200L)
        duck.voice("error", 300L)
        duck.voice("listening", 400L)
        duck.focus(false, 500L)
        assertEquals(listOf(true), changes)
        duck.voice("error", 600L)
        assertEquals(listOf(true, false), changes)
    }
}
