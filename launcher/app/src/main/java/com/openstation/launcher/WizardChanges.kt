package com.openstation.launcher

/**
 * Main-thread state for the serial settings writer. A poll that started before
 * a click can finish after the save, so checking the pending count alone is insufficient.
 */
internal class WizardChanges {
    private var revision = 0L
    private var pending = 0
    // A successful retry clears only the fields it actually saved. Unknown
    // writes stay visible until acknowledged, as with the original writer.
    private val failed = mutableSetOf<String>()
    val hasFailure get() = failed.isNotEmpty()
    val saving get() = pending > 0

    fun begin() {
        revision++
        pending++
    }

    fun complete(success: Boolean, fields: Set<String> = emptySet()) {
        check(pending > 0)
        pending--
        when {
            success -> failed.removeAll(fields)
            fields.isEmpty() -> failed.add("")
            else -> failed.addAll(fields)
        }
    }

    fun acknowledgeFailure() {
        if (!saving) failed.clear()
    }

    fun pollRevision(): Long? = if (saving) null else revision
    fun accepts(poll: Long): Boolean = !saving && poll == revision
}
