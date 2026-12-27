package com.openstation.launcher

/**
 * Main-thread state for the serial settings writer. A poll that started before
 * a click can finish after the save, so checking the pending count alone is insufficient.
 */
internal class WizardChanges {
    private var revision = 0L
    private var pending = 0
    var hasFailure = false
        private set
    val saving get() = pending > 0

    fun begin() {
        revision++
        pending++
    }

    fun complete(success: Boolean) {
        check(pending > 0)
        pending--
        if (!success) hasFailure = true
    }

    fun acknowledgeFailure() {
        if (!saving) hasFailure = false
    }

    fun pollRevision(): Long? = if (saving) null else revision
    fun accepts(poll: Long): Boolean = !saving && poll == revision
}
