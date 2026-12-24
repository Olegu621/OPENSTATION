package com.openstation.mobile

import android.graphics.Bitmap
import android.os.Handler
import android.os.Looper
import org.json.JSONObject
import java.util.concurrent.CopyOnWriteArraySet

/** Extra station state that is not part of the media session itself. */
data class StationMeta(
    val volumePercent: Int? = null,
    val micMuted: Boolean = false,
    val micHardwareMuted: Boolean = false,
    val firmwareVersion: String = "",
    val stationName: String = "",
)

/** Merges /api/status (or a telemetry payload) into the current StationMeta. */
fun parseStationMeta(root: JSONObject, previous: StationMeta): StationMeta {
    var meta = previous
    root.optString("firmwareVersion").takeIf { it.isNotBlank() }?.let {
        if (it != meta.firmwareVersion) meta = meta.copy(firmwareVersion = it)
    }
    root.optString("device").takeIf { it.isNotBlank() }?.let {
        if (it != meta.stationName) meta = meta.copy(stationName = it)
    }
    root.optJSONObject("audio")?.let { audio ->
        if (audio.has("volumePercent")) {
            val pct = audio.optInt("volumePercent", -1)
            if (pct in 0..100 && pct != meta.volumePercent) {
                meta = meta.copy(volumePercent = pct)
            }
        }
        if (audio.has("micHardwareMuted")) {
            val muted = audio.optBoolean("micHardwareMuted", false)
            if (muted != meta.micHardwareMuted) {
                meta = meta.copy(micHardwareMuted = muted)
            }
        }
    }
    root.optJSONObject("config")?.optJSONObject("audio")?.let { audioCfg ->
        if (audioCfg.has("micMuted")) {
            val muted = audioCfg.optBoolean("micMuted", false)
            if (muted != meta.micMuted) {
                meta = meta.copy(micMuted = muted)
            }
        }
    }
    return meta
}

/** Complete in-process snapshot used by the native quick panel and widget. */
data class StationSnapshot(
    val music: StationMusic = StationMusic(),
    val assistant: StationAssistant = StationAssistant(),
    val meta: StationMeta = StationMeta(),
    val connected: Boolean = false,
    val baseUrl: String = "",
    val updatedAtElapsedMs: Long = 0L,
) {
    val micEffectivelyMuted: Boolean get() = meta.micHardwareMuted || meta.micMuted
}

/**
 * Tiny process-wide state bus. PlaybackService is the single owner of the
 * station WebSocket; QuickPanelActivity and the home-screen widget subscribe
 * to its latest snapshot instead of opening another connection.
 */
object StationStateBus {
    interface Listener {
        fun onStationState(snapshot: StationSnapshot, cover: Bitmap?)
    }

    @Volatile
    var snapshot: StationSnapshot = StationSnapshot()
        private set

    @Volatile
    var cover: Bitmap? = null
        private set

    private val listeners = CopyOnWriteArraySet<Listener>()
    private val main = Handler(Looper.getMainLooper())

    fun addListener(listener: Listener) {
        listeners.add(listener)
        val snap = snapshot
        val art = cover
        main.post { if (listeners.contains(listener)) listener.onStationState(snap, art) }
    }

    fun removeListener(listener: Listener) {
        listeners.remove(listener)
    }

    fun updateSnapshot(snapshot: StationSnapshot) {
        this.snapshot = snapshot
        notifyListeners()
    }

    fun updateCover(bitmap: Bitmap?) {
        if (cover === bitmap) return
        cover = bitmap
        notifyListeners()
    }

    private fun notifyListeners() {
        val snap = snapshot
        val art = cover
        main.post {
            for (listener in listeners) listener.onStationState(snap, art)
        }
    }
}
