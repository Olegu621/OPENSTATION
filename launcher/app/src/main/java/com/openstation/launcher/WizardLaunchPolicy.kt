package com.openstation.launcher

import org.json.JSONObject

/**
 * Decides when the launcher should bring up the setup wizard automatically.
 * Kept pure so the reflash/OTA rules can be unit-tested without Android classes.
 */
internal object WizardLaunchPolicy {
    const val KEY_SEEN_UPDATE_TIME = "launcher_seen_update_time"

    // Unknown is distinct from an explicit first run. A partial response must
    // never remove dismissal history or acknowledge a pending update.
    fun confirmedSetup(status: JSONObject): Boolean? {
        if (status.opt("ok") == false ||
            (status.has("settingsReadFailed") && status.opt("settingsReadFailed") != false)) return null
        if (status.has("postOtaWizardPending")) {
            val pending = status.opt("postOtaWizardPending") as? Boolean ?: return null
            if (pending && ((status.opt("postOtaWizardVersion") as? String).isNullOrBlank() ||
                    (status.opt("firmwareVersion") as? String).isNullOrBlank())) return null
        }
        return status.optJSONObject("config")?.opt("setupCompleted") as? Boolean
    }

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
        setupComplete: Boolean,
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
