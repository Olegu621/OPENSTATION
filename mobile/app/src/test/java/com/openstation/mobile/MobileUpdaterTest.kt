package com.openstation.mobile

import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.assertThrows
import org.junit.Test

class MobileUpdaterTest {
    private fun release(version: String, digest: String? = null): JSONObject {
        val name = "OpenStationMobile-$version.apk"
        val asset = JSONObject()
            .put("name", name)
            .put("size", 1_750_000L)
            .put("browser_download_url", "https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.33/$name")
            .put("digest", digest ?: JSONObject.NULL)
        return JSONObject().put("tag_name", "v2.0.33").put("assets", JSONArray().put(asset))
    }

    @Test fun ignoresDraftsAndPrereleases() {
        for (flag in listOf("prerelease", "draft")) {
            assertNull(MobileUpdater.findMobileApkAsset(release("1.2.0").put(flag, true), "1.0.6"))
        }
    }

    @Test fun neverDowngradesInvalidDigestToMissingDigest() {
        assertNull(MobileUpdater.findMobileApkAsset(release("1.1.0", "sha256:bad"), "1.0.6"))
        assertNotNull(MobileUpdater.findMobileApkAsset(release("1.1.0"), "1.0.6"))
    }

    @Test fun skipsFirmwareOnlyPageAndFindsLatestStablePhoneApk() {
        val requested = mutableListOf<Int>()
        val firstPage = JSONArray().apply {
            repeat(30) { put(JSONObject().put("assets", JSONArray())) }
        }
        val update = MobileUpdater.findUpdate("1.0.4") { page ->
            requested += page
            if (page == 1) firstPage else JSONArray()
                .put(release("2.0.0").put("prerelease", true))
                .put(release("1.0.5")).put(release("1.0.10")).put(release("1.0.6"))
        }
        assertEquals(listOf(1, 2), requested)
        assertEquals("1.0.10", update?.version)
        assertNull(MobileUpdater.findUpdate("1.0.10") { JSONArray().put(release("1.0.10")) })
    }

    @Test fun emptyOrInvalidCatalogueCannotReportUpToDate() {
        assertThrows(IllegalStateException::class.java) {
            MobileUpdater.findUpdate("1.0.4") { JSONArray().put(JSONObject()) }
        }
    }

    @Test fun repostedOlderApkCannotHideNewerVersionOnAnotherPage() {
        val first = JSONArray().put(release("1.0.4"))
        repeat(29) { first.put(JSONObject()) }
        for (installed in listOf("1.0.3", "1.0.4")) {
            val update = MobileUpdater.findUpdate(installed) { page ->
                if (page == 1) first else JSONArray().put(release("1.0.7"))
            }
            assertEquals("1.0.7", update?.version)
        }
    }

    @Test fun rejectsInconsistentOrForeignApkUrl() {
        val candidate = release("1.0.7")
        val asset = candidate.getJSONArray("assets").getJSONObject(0)
        val url = asset.getString("browser_download_url")
        for (invalid in listOf(url.replace("github.com", "example.com"), url.replace("1.0.7", "1.0.9"))) {
            asset.put("browser_download_url", invalid)
            assertNull(MobileUpdater.findMobileApkAsset(candidate, "1.0.6"))
        }
    }

    @Test fun comparesSemverProperly() {
        assertTrue(MobileUpdater.isNewerVersion("1.0.6", "1.0.5"))
        assertTrue(MobileUpdater.isNewerVersion("1.1.0", "1.0.9"))
        assertTrue(MobileUpdater.isNewerVersion("2.0.0", "1.99.99"))
        assertFalse(MobileUpdater.isNewerVersion("1.0.5", "1.0.5"))
        assertFalse(MobileUpdater.isNewerVersion("1.0.4", "1.0.5"))
        assertFalse(MobileUpdater.isNewerVersion("bad", "1.0.5"))
    }

    @Test fun selectsNewestValidMobileApkAndParsesDigest() {
        val digest = "sha256:d9bed91c2e0758c7f310c210a8709e37ec2536f9b080cf77dd9004a49a68e9ec"
        val release = JSONObject()
            .put("tag_name", "v2.0.30")
            .put("body", "# OpenStation Max v2.0.30\nИсправлен 16-полосный EQ\nИсправлены лайки")
            .put(
                "assets",
                JSONArray()
                    .put(
                        JSONObject()
                            .put("name", "OpenStationLauncher.apk")
                            .put("size", 30_000_000L)
                            .put("browser_download_url", "https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.30/OpenStationLauncher.apk"),
                    )
                    .put(
                        JSONObject()
                            .put("name", "OpenStationMobile-1.0.6.apk")
                            .put("size", 1_750_000L)
                            .put("digest", digest)
                            .put("browser_download_url", "https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.30/OpenStationMobile-1.0.6.apk"),
                    ),
            )
        val found = MobileUpdater.findMobileApkAsset(release, "1.0.5")
        assertNotNull(found)
        assertEquals("1.0.6", found!!.version)
        assertEquals("OpenStationMobile-1.0.6.apk", found.assetName)
        assertEquals("d9bed91c2e0758c7f310c210a8709e37ec2536f9b080cf77dd9004a49a68e9ec", found.sha256Hex)
        assertTrue(found.notes.contains("16-полосный EQ"))
        assertNull(MobileUpdater.findMobileApkAsset(release, "1.0.6"))
        assertNull(MobileUpdater.findMobileApkAsset(release, "1.0.7"))
    }
}
