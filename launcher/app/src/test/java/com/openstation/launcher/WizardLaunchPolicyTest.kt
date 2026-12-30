package com.openstation.launcher

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class WizardLaunchPolicyTest {
    @Test
    fun `missing or invalid setup state cannot stand in for a fresh station`() {
        for (body in listOf(
            """{}""", """{"config":{}}""", """{"config":{"setupCompleted":null}}""",
            """{"config":{"setupCompleted":"false"}}""", """{"config":{"setupCompleted":0}}""",
            """{"ok":false,"config":{"setupCompleted":false}}""",
            """{"settingsReadFailed":true,"config":{"setupCompleted":false}}""",
            """{"settingsReadFailed":true,"config":{"setupCompleted":true}}""",
            """{"settingsReadFailed":null,"config":{"setupCompleted":false}}"""
        )) assertNull(body, WizardLaunchPolicy.confirmedSetup(JSONObject(body)))
    }

    @Test
    fun `delayed service distinguishes completed setup from genuine first installation`() {
        for (complete in listOf(false, true)) {
            val reply = JSONObject().put("config", JSONObject().put("setupCompleted", complete))
            val state = WizardLaunchPolicy.confirmedSetup(reply) ?: error("Expected explicit setup flag")
            assertEquals(complete, state)
            assertEquals(!complete, WizardLaunchPolicy.shouldForceSetupAfterInstall(0L, 2000L, false, state))
            assertEquals(!complete, WizardLaunchPolicy.shouldOpenWizard(0, 3, false, state))
        }
    }

    @Test
    fun `partial OTA status must wait for both versions before any acknowledgement`() {
        val reply = JSONObject("""{"config":{"setupCompleted":false},"postOtaWizardPending":true}""")
        assertNull(WizardLaunchPolicy.confirmedSetup(reply))
        reply.put("postOtaWizardVersion", "2.0.42")
        assertNull(WizardLaunchPolicy.confirmedSetup(reply))
        reply.put("firmwareVersion", "2.0.42")
        assertEquals(false, WizardLaunchPolicy.confirmedSetup(reply))
        reply.put("postOtaWizardPending", "false")
        assertNull(WizardLaunchPolicy.confirmedSetup(reply))
    }

    @Test
    fun `after OTA dismissal use current setup even if launcher preferences were cleared`() {
        val status = JSONObject("""{"config":{"setupCompleted":true},"postOtaWizardPending":false}""")
        val complete = WizardLaunchPolicy.confirmedSetup(status) ?: error("Missing setup status")
        assertFalse(WizardLaunchPolicy.shouldOpenWizard(0, 3, false, complete))
        assertTrue(WizardLaunchPolicy.shouldOpenWizard(2, 3, false, complete))
        assertFalse(WizardLaunchPolicy.shouldOpenWizard(3, 3, false, complete))
    }

    @Test
    fun `only manual setup asks the daemon to preserve a pending OTA notice`() {
        assertEquals("""{"manual":true}""", WizardLaunchPolicy.completionPayload(manual = true))
        assertEquals("{}", WizardLaunchPolicy.completionPayload(manual = false))
    }

    @Test
    fun `web completion must not close a manual wizard or interrupt a local save`() {
        assertTrue(WizardLaunchPolicy.shouldCloseAfterWebSetup(false, false, false, true, false))
        assertFalse(WizardLaunchPolicy.shouldCloseAfterWebSetup(true, false, false, true, false))
        assertFalse(WizardLaunchPolicy.shouldCloseAfterWebSetup(false, true, false, true, false))
        assertFalse(WizardLaunchPolicy.shouldCloseAfterWebSetup(false, false, true, true, false))
        assertFalse(WizardLaunchPolicy.shouldCloseAfterWebSetup(false, false, null, true, false))
        assertFalse(WizardLaunchPolicy.shouldCloseAfterWebSetup(false, false, false, false, false))
        assertFalse(WizardLaunchPolicy.shouldCloseAfterWebSetup(false, false, false, true, true))
    }

    @Test
    fun `reinstall preserves setup while a fresh station still enters the wizard`() {
        assertFalse(WizardLaunchPolicy.shouldForceSetupAfterInstall(1_000L, 2_000L, false, true))
        assertFalse(WizardLaunchPolicy.shouldForceSetupAfterInstall(0L, 2_000L, false, true))
        assertTrue(WizardLaunchPolicy.shouldForceSetupAfterInstall(0L, 1_000L, postOtaPending = false, setupComplete = false))
        assertTrue(WizardLaunchPolicy.shouldForceSetupAfterInstall(1_000L, 2_000L, postOtaPending = false, setupComplete = false))
        assertFalse(WizardLaunchPolicy.shouldForceSetupAfterInstall(1_000L, 1_000L, postOtaPending = false, setupComplete = false))
        assertFalse(WizardLaunchPolicy.shouldForceSetupAfterInstall(0L, 0L, postOtaPending = false, setupComplete = false))
    }

    @Test
    fun `post ota confirmation owns the launch even after apk replacement`() {
        assertFalse(WizardLaunchPolicy.shouldForceSetupAfterInstall(1_000L, 2_000L, postOtaPending = true, setupComplete = false))
        assertFalse(WizardLaunchPolicy.shouldOpenWizard(2, 3, postOtaPending = true, setupComplete = true))
        assertFalse(WizardLaunchPolicy.shouldOpenWizard(0, 3, postOtaPending = true, setupComplete = false))
    }

    @Test
    fun `wizard version bump reopens wizard once`() {
        assertTrue(WizardLaunchPolicy.shouldOpenWizard(0, 3, postOtaPending = false, setupComplete = false))
        assertTrue(WizardLaunchPolicy.shouldOpenWizard(2, 3, postOtaPending = false, setupComplete = true))
        assertFalse(WizardLaunchPolicy.shouldOpenWizard(3, 3, postOtaPending = false, setupComplete = true))
    }

    @Test
    fun `completed setup survives missing local wizard preferences`() {
        assertFalse(WizardLaunchPolicy.shouldOpenWizard(0, 3, postOtaPending = false, setupComplete = true))
    }
}
