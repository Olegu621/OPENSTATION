package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class WizardChangesTest {
    @Test fun retryClearsOnlyItsOwnError() {
        val changes = WizardChanges()
        fun save(success: Boolean, vararg fields: String) {
            changes.begin()
            changes.complete(success, fields.toSet())
        }
        save(false, "network.dns")
        save(true, "audio.route")
        assertTrue(changes.hasFailure)
        save(true, "network.dns")
        assertFalse(changes.hasFailure)
        save(false, "assistant.mode", "assistant.voice")
        save(false, "network.dns")
        save(true, "network.dns")
        save(true, "assistant.voice")
        assertTrue(changes.hasFailure)
        save(true, "assistant.mode")
        assertFalse(changes.hasFailure)
    }

    @Test fun pollingCannotOverwriteRapidChanges() {
        val changes = WizardChanges()
        val before = changes.pollRevision()!!
        changes.begin()
        changes.begin()
        assertNull(changes.pollRevision())
        changes.complete(true)
        assertTrue(changes.saving)
        assertFalse(changes.accepts(before))
        changes.complete(true)
        assertFalse(changes.saving)
        assertFalse(changes.accepts(before))
        assertTrue(changes.accepts(changes.pollRevision()!!))
    }

    @Test fun laterSuccessDoesNotHideEarlierSaveFailure() {
        val changes = WizardChanges()
        changes.begin()
        changes.begin()
        changes.complete(false)
        changes.acknowledgeFailure()
        changes.complete(true)
        assertTrue(changes.hasFailure)
        changes.acknowledgeFailure()
        assertFalse(changes.hasFailure)
    }
}
