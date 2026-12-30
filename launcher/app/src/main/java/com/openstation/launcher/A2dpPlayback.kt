package com.openstation.launcher

/**
 * Tracks the active sink locally. Peer identity never leaves this process.
 * The daemon only receives a short-lived stream number and a playback state.
 */
internal class A2dpPlayback<T : Any>(private val clock: () -> Long) {
    companion object {
        const val ACTION_PLAYING = "android.bluetooth.a2dp-sink.profile.action.PLAYING_STATE_CHANGED"
        // BluetoothA2dpSink.STATE_PLAYING / STATE_NOT_PLAYING on Android TV.
        const val STARTED = 10
        const val STOPPED = 11
        const val DISCONNECTED = 0
        const val UNKNOWN = 1
        const val PAUSED = 2
        const val PLAYING = 3
    }

    class Snapshot<T>(val peer: T?, val mode: Int, val stream: Long)

    @Volatile
    var snapshot: Snapshot<T> = Snapshot(null, DISCONNECTED, 0)
        private set
    private var lastStream = 0L

    @Synchronized
    fun connected(peer: T?) {
        if (peer == snapshot.peer) return
        update(peer, if (peer == null) DISCONNECTED else UNKNOWN)
    }

    @Synchronized
    fun disconnected(peer: T?) {
        if (peer == null || peer == snapshot.peer) connected(null)
    }

    @Synchronized
    fun event(peer: T?, state: Int): Boolean {
        if (peer == null || peer != snapshot.peer) return false
        when (state) {
            STARTED -> update(peer, PLAYING)
            STOPPED -> update(peer, PAUSED)
            else -> return false
        }
        return true
    }

    // Never hold the state lock while querying the Bluetooth service. Discard
    // delayed replies after a handoff, a newer broadcast or a disconnect.
    fun refresh(query: (T) -> Boolean?) {
        val before = snapshot
        val peer = before.peer ?: return
        val playing = query(peer) ?: return
        synchronized(this) {
            if (snapshot === before) update(peer, if (playing) PLAYING else PAUSED)
        }
    }

    private fun update(peer: T?, mode: Int) {
        if (snapshot.peer == peer && snapshot.mode == mode) return
        if (peer != null) lastStream = maxOf(lastStream + 1, clock())
        snapshot = Snapshot(peer, mode, if (peer == null) 0 else lastStream)
    }
}
