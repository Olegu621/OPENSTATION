package com.openstation.mobile

import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class MobileUpdaterTest {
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
