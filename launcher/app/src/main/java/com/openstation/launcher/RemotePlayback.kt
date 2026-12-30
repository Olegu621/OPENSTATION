package com.openstation.launcher

/**
 * One remote playback snapshot for the audio service, launcher, full screen player and saver.
 * Reserve a ticket BEFORE dispatching a request. A later push, including a stop, supersedes
 * that request even if it completes successfully. No work is scheduled just to age a track.
 */
internal class RemotePlayback(private val native: Boolean = NativeNavigation.enabled) {
    data class Snapshot(
        val spotify: YmPlayerSnapshot? = null,
        val external: YmPlayerSnapshot? = null,
        val selected: YmPlayerSnapshot? = null
    ) {
        val playing get() = selected?.let { it.playing || it.buffering } == true
    }

    @Volatile var current = Snapshot()
        private set
    private var sequence = 0L
    private var committed = 0L
    private var failedSince = -1L
    private var spotifyMs = 0L
    private var externalMs = 0L

    @Synchronized fun beginRead(): Long = ++sequence

    private fun decision(ticket: Long, now: Long, failed: Boolean): Int {
        if (native) return NativeNavigation.musicConnection(ticket, committed, now, failedSince, failed)
        return when {
            ticket <= committed -> IGNORE
            !failed -> ACCEPT
            failedSince >= 0L && now >= failedSince && now - failedSince >= 15_000L -> CLEAR
            else -> HOLD
        }
    }

    // Only missing status updates start a grace period. A long pause or turning
    // off the TV by itself is never evidence that a player has stopped.
    @Synchronized fun failed(ticket: Long, now: Long): Boolean {
        val result = decision(ticket, now, true)
        if (result == IGNORE) return false
        committed = ticket
        if (failedSince < 0L) failedSince = now
        if (result == CLEAR) {
            if (current.selected != null) current = Snapshot()
            return true
        }
        return false
    }

    private fun YmPlayerSnapshot.remote() = MusicHomeDisplayPolicy.isRemoteDaemonSource(sourceType) &&
        (playing || buffering || paused)

    // A status reply contains the winning player. It can correct a missed
    // stop. Preserve another paused slot when it cannot compete for playback.
    @Synchronized fun status(ticket: Long, record: YmPlayerSnapshot, now: Long): Boolean {
        if (decision(ticket, now, false) != ACCEPT) return false
        committed = ticket
        failedSince = -1L
        if (!record.remote()) {
            if (current.selected != null) current = Snapshot()
        } else if (MusicHomeDisplayPolicy.normalizeProvider(record.sourceType) == "spotify") {
            spotifyMs = now
            current = Snapshot(record, current.external?.takeIf { it.onlyPaused() }, record)
        } else {
            externalMs = now
            current = Snapshot(current.spotify?.takeIf { it.onlyPaused() }, record, record)
        }
        return true
    }

    private fun YmPlayerSnapshot.onlyPaused() = paused && !playing && !buffering

    // In contrast to /status, a push is scoped to just one channel.
    @Synchronized fun push(spotify: Boolean, record: YmPlayerSnapshot, preferred: String, now: Long): Boolean {
        committed = ++sequence
        failedSince = -1L
        val incoming = record.takeIf { it.remote() &&
            (MusicHomeDisplayPolicy.normalizeProvider(it.sourceType) == "spotify") == spotify }
        if (spotify) spotifyMs = now else externalMs = now
        val first = if (spotify) incoming else current.spotify
        val other = if (spotify) current.external else incoming
        val selected = MusicHomeDisplayPolicy.selectDaemonSnapshot(
            first, other, preferred, spotifyMs, externalMs, native)
        current = Snapshot(first, other, selected)
        return incoming != null && (incoming.playing || incoming.buffering)
    }

    private companion object {
        const val IGNORE = 0
        const val ACCEPT = 1
        const val HOLD = 2
        const val CLEAR = 3
    }
}
