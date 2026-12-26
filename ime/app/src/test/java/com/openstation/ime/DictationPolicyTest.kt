package com.openstation.ime

import android.text.InputType
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DictationPolicyTest {
    @Test fun lateUdpOrHttpCannotWriteIntoAnotherSession() {
        assertTrue(DictationPolicy.accepts("one", "one", false))
        assertFalse(DictationPolicy.accepts("two", "one", false))
        assertFalse(DictationPolicy.accepts("", "", false))
    }

    @Test fun passwordEditorRejectsEvenCurrentTranscript() {
        assertFalse(DictationPolicy.accepts("one", "one", true))
    }

    @Test fun stopTimeoutOrEmptyReplyNeedsAuthoritativeStatus() {
        assertTrue(DictationPolicy.needsStatus(false, "not final"))
        assertTrue(DictationPolicy.needsStatus(true, ""))
        assertFalse(DictationPolicy.needsStatus(true, "Готово"))
    }

    @Test fun enterKeepsMultilineEditorOpenUnlessActionHandled() {
        val multi = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE
        assertFalse(DictationPolicy.hideAfterEnter(multi, false))
        assertTrue(DictationPolicy.hideAfterEnter(multi, true))
        assertTrue(DictationPolicy.hideAfterEnter(InputType.TYPE_CLASS_TEXT, false))
    }
}
