package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class OverlayDeadlineTest {
    @Test fun voiceNeedsNoTranscriptAndContinuesPastTheFirstTimeout() {
        for (state in listOf("connecting", "listening", "thinking", "speaking")) {
            assertTrue(AssistantDisplayPolicy.overlayDeadline(state, 900L, 0L, false) > 900L)
        }
        // The text stopped changing at 1200 ms but TTS is still playing after one minute.
        assertTrue(AssistantDisplayPolicy.overlayDeadline("speaking", 61000L, 1200L, false) > 61000L)
        assertTrue(AssistantDisplayPolicy.overlayDeadline("speaking", 900L, 1200L, true) < 61000L)
    }

    @Test fun onlyARecentReplyKeepsTheWindowAfterSpeech() {
        assertEquals(0L, AssistantDisplayPolicy.overlayDeadline("idle", 600L, 0L, true))
        assertEquals(0L, AssistantDisplayPolicy.overlayDeadline("idle", 600L, 1100L, false))
        assertEquals(5300L, AssistantDisplayPolicy.overlayDeadline("idle", 600L, 1100L, true))
        assertEquals(6700L, AssistantDisplayPolicy.overlayDeadline("error", 600L, 1100L, true))
        assertEquals(0L, AssistantDisplayPolicy.overlayDeadline("disabled", 2000L, 1100L, true))
    }
}
