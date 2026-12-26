package com.openstation.ime

import android.text.InputType

internal object DictationPolicy {
    fun accepts(currentSession: String, eventSession: String, password: Boolean): Boolean =
        currentSession.isNotEmpty() && currentSession == eventSession && !password

    // The daemon can time out /stop while the recogniser is still working.
    // A real empty "final" event also carries a more accurate reason than /stop.
    fun needsStatus(success: Boolean, text: String): Boolean = !success || text.isBlank()

    fun hideAfterEnter(inputType: Int, handled: Boolean): Boolean {
        val multiline = (inputType and InputType.TYPE_MASK_CLASS) == InputType.TYPE_CLASS_TEXT &&
            (inputType and InputType.TYPE_TEXT_FLAG_MULTI_LINE) != 0
        return if (multiline) handled else true
    }
}
