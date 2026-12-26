package com.openstation.launcher

import android.content.ContextWrapper
import com.openstation.launcher.market.CatalogSource
import com.openstation.launcher.market.MarketPrefs
import com.openstation.launcher.market.MarketRepository
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.util.concurrent.AbstractExecutorService
import java.util.concurrent.TimeUnit

class LauncherRegressionTest {
    @get:Rule val folder = TemporaryFolder()
    private val custom = "https://example.test/a.json"
    private fun catalog(pkg: String) = """
        {"schema":1,"apps":[{"name":"App","package":"$pkg","versionCode":1,
          "downloadUrl":"https://example.test/app.apk","sha256":"${"b".repeat(64)}"}]}
    """
    private fun load(url: String, refresh: Boolean, response: String? = null) =
        MarketRepository.resolveCatalog(
            folder.root, MarketRepository.parseCatalog(catalog("os.builtin"), CatalogSource.BUNDLED),
            url, refresh
        ) { response ?: throw IllegalStateException("offline") }

    @Test fun customSourceDoesNotSilentlyIncludeOtherApps() {
        assertEquals(listOf("test.one"), load(custom, true, catalog("test.one")).apps.map { it.packageName })
    }

    @Test fun cachedAppsCannotCrossCatalogUrls() {
        load(custom, true, catalog("test.one"))
        assertEquals(CatalogSource.CACHE, load(custom, false).source)
        assertEquals(CatalogSource.BUNDLED, load("https://example.test/b.json", true).source)
        assertEquals(CatalogSource.BUNDLED, load(MarketPrefs.DEFAULT_CATALOG_URL, false).source)
        assertEquals(CatalogSource.BUNDLED, load("", true).source)
    }

    @Test fun disabledAutoUpdateNeverDownloadsEvenOnCacheMiss() {
        assertEquals(CatalogSource.BUNDLED, load(custom, false, catalog("test.one")).source)
    }

    @Test fun unusableResponseDoesNotDestroyLastKnownGoodCatalog() {
        load(custom, true, catalog("test.one"))
        for (invalid in listOf("{}", """{"apps":[{}]}""", """{"apps":null}""")) {
            val result = load(custom, true, invalid)
            assertEquals(CatalogSource.CACHE, result.source)
            assertEquals("test.one", result.apps.single().packageName)
            assertTrue(result.warning.isNotEmpty())
        }
    }

    @Test fun officialUpdatesStillMergeWithBundledListAndSurviveSourceSwitches() {
        val url = MarketPrefs.DEFAULT_CATALOG_URL
        load(url, true, catalog("os.old"))
        load(url, true, catalog("os.latest"))
        load(custom, true, catalog("test.one"))
        assertEquals(setOf("os.latest", "os.builtin"), load(url, false).apps.map { it.packageName }.toSet())
    }

    @Test fun badBleSequenceDiscardsTheUnfinishedMessage() {
        val assembler = BluetoothRpcFraming.BleChunkAssembler()
        val frames = BluetoothRpcFraming.encodeBleChunks("abc".repeat(8), 3, 20)
        assertEquals(2, frames.size)
        assembler.feed(frames.first())
        assertNull(assembler.feed(byteArrayOf(1, 2)))
        assertNull(assembler.feed(frames.last()))
        assertEquals("recovered", assembler.feed(BluetoothRpcFraming.encodeBleChunks("recovered", 4, 20).single()))
    }

    @Test fun inconsistentCompressionFlagsCannotCompleteBleFrame() {
        val assembler = BluetoothRpcFraming.BleChunkAssembler()
        val frames = BluetoothRpcFraming.encodeBleChunks("abc".repeat(8), 3, 20)
        assembler.feed(frames.first())
        val last = frames.last()
        last[0] = (last[0].toInt() or BluetoothRpcFraming.FLAG_GZIP).toByte()
        assertNull(assembler.feed(last))
    }

    @Test fun rfcommRejectsUnsupportedFramingVersion() {
        val out = ByteArrayOutputStream()
        BluetoothRpcFraming.writeRfcommFrame(out, "message")
        val bytes = out.toByteArray()
        bytes[3] = 2
        assertThrows(IllegalArgumentException::class.java) {
            BluetoothRpcFraming.readRfcommFrame(ByteArrayInputStream(bytes))
        }
    }

    // Queue only. No Android media or network operation runs in these JVM tests.
    private class ManualExecutor : AbstractExecutorService() {
        val tasks = mutableListOf<Runnable>()
        private var stopped = false
        override fun execute(command: Runnable) { check(!stopped); tasks += command }
        override fun shutdown() { stopped = true }
        override fun shutdownNow(): List<Runnable> { shutdown(); return tasks.toList() }
        override fun isShutdown() = stopped
        override fun isTerminated() = stopped
        override fun awaitTermination(timeout: Long, unit: TimeUnit) = stopped
    }

    private fun stream(worker: ManualExecutor): DirectStreamPlayer =
        DirectStreamPlayer(ContextWrapper(null), worker).apply {
            playTracks("tidal", "", JSONObject().put("id", "1").put("coverUrl", "https://example.test/i"), null)
        }

    @Test fun pauseDuringStreamResolutionCancelsAutoplay() {
        val player = stream(ManualExecutor())
        assertTrue(player.getSnapshot().buffering)
        player.pause()
        val snap = player.getSnapshot()
        assertTrue(snap.paused)
        assertFalse(snap.buffering)
        assertEquals("1", snap.currentTrack?.id)
        player.resume()
        assertTrue(player.getSnapshot().buffering)
    }

    @Test fun toggleDuringBufferingPausesAndRepeatedPlayDoesNotRestart() {
        val worker = ManualExecutor()
        val player = stream(worker)
        val before = worker.tasks.size
        player.handleAction("tidal", "PLAY")
        assertEquals(before, worker.tasks.size)
        player.handleAction("tidal", "PLAY_PAUSE")
        assertTrue(player.getSnapshot().paused)
    }

    @Test fun delayedStreamCommandsAfterReleaseAreIgnored() {
        val player = stream(ManualExecutor())
        player.release()
        player.handleAction("tidal", "PLAY")
        player.handleAction("tidal", "STOP")
        assertFalse(player.isActiveOwner())
    }

    @Test fun trackRetainsLikeWhenRevisited() {
        val player = DirectStreamPlayer(ContextWrapper(null), ManualExecutor())
        val first = JSONObject().put("id", "1")
        val second = JSONObject().put("id", "2")
        player.playTracks("tidal", "", first, JSONArray().put(first).put(second))
        player.handleAction("tidal", "LIKE")
        player.handleAction("tidal", "NEXT")
        assertEquals("2", player.getSnapshot().currentTrack?.id)
        assertFalse(player.getSnapshot().currentTrack!!.liked)
        player.handleAction("tidal", "PREV")
        assertTrue(player.getSnapshot().currentTrack!!.liked)
    }
}
