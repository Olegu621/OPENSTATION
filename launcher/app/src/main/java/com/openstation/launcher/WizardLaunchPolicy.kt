package com.openstation.launcher

/**
 * Decides when the launcher should bring up the setup wizard automatically.
 * Kept pure so the reflash/OTA rules can be unit-tested without Android classes.
 */
internal object WizardLaunchPolicy {
    const val KEY_SEEN_UPDATE_TIME = "launcher_seen_update_time"

    // Completing a manually opened wizard must leave the pending OTA notification intact.
    fun completionPayload(manual: Boolean): String = if (manual) """{"manual":true}""" else "{}"

    /** Only the first-run wizard follows a setup finished remotely. Local saves own their result. */
    fun shouldCloseAfterWebSetup(
        manual: Boolean,
        saving: Boolean,
        initiallyComplete: Boolean?,
        complete: Boolean,
        postOtaPending: Boolean,
    ): Boolean = !manual && !saving && initiallyComplete == false && complete && !postOtaPending

    /** A newer wizard layout opens once for users who already dismissed an older one. */
    fun shouldOpenWizard(
        dismissedWizardVersion: Int,
        currentWizardVersion: Int,
        postOtaPending: Boolean,
        setupComplete: Boolean = false,
    ): Boolean = !postOtaPending && dismissedWizardVersion < currentWizardVersion &&
        (!setupComplete || dismissedWizardVersion > 0)

    /** A package update must preserve a completed setup. A reflash with a fresh
     * daemon configuration still gets the wizard. OTA owns its confirmation. */
    fun shouldForceSetupAfterInstall(
        seenUpdateTime: Long,
        currentUpdateTime: Long,
        postOtaPending: Boolean,
        setupComplete: Boolean,
    ): Boolean = !setupComplete && !postOtaPending && currentUpdateTime > 0L && seenUpdateTime != currentUpdateTime
}
