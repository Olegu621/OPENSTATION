package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class WizardChangesTest {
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
