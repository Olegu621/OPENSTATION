package com.openstation.launcher

/** Loaded once, outside the draw loop. Builds without the native library still run. */
internal object NativeNavigation {
    val loaded = try {
        System.loadLibrary("openstation_saver")
        true
    } catch (_: UnsatisfiedLinkError) {
        false
    } catch (_: SecurityException) {
        false
    }
    val enabled = loaded && try {
        version() == 12
    } catch (_: UnsatisfiedLinkError) {
        false
    }

    private external fun version(): Int
    external fun songMatch(data: java.nio.ByteBuffer, bytes: Int): Int
    external fun sleepPoseChanged(drawn: Float, next: Float, unit: Float): Boolean
    external fun remotePairing(current: Int, event: Int): Int
    external fun remoteTimeout(state: Int): Int
    external fun refreshRate(currentWidth: Int, currentHeight: Int, width: Int, height: Int, hz: Float): Int
    external fun tvMargin(margin: Int, direction: Int): Int
    external fun previewScale(current: Int, desired: Int): Float
    external fun transport(action: Int, requested: Int, owner: Int, pinned: Int, local: Int): Int
    external fun otherPlayers(selection: Int): Int
    external fun seek(relative: Boolean, pos: Long, seconds: Long, current: Long): Long
    external fun remoteSource(spotify: Int, other: Int, spotifyMs: Long, otherMs: Long): Int
    external fun displaySource(local: Int, daemon: Int): Int
    external fun musicConnection(ticket: Long, committed: Long, now: Long, since: Long, failed: Boolean): Int
    external fun overlayDeadline(mode: Int, active: Long, reply: Long, text: Boolean): Long
    external fun caption(state: java.nio.ByteBuffer, now: Long, length: Int, flags: Int): Boolean
    external fun equalizerStep(state: java.nio.ByteBuffer, input: Float, post: Int, mbc: Int, advance: Boolean): Float
    external fun equalizerProfile(profile: java.nio.ByteBuffer, count: Int): Boolean
    external fun loudnessStep(previous: Float, elapsedMs: Long, ageMs: Long, rmsMb: Int,
                              bidirectional: Boolean, newTrack: Boolean): Float
    external fun sprite(out: java.nio.ByteBuffer, role: Int, pose: Int, step: Int, blink: Boolean, voice: Int): Boolean
    external fun agentFrame(state: java.nio.ByteBuffer, id: Long, began: Long, start: Long, end: Long,
                            now: Long, expires: Long, x: Float, y: Float, dockX: Float, aliceX: Float, flags: Int): Boolean
    external fun expiry(start: Long, end: Long, pending: Long, flags: Int): Long
    external fun actions(state: java.nio.ByteBuffer, op: Int, id: Long, now: Long, pending: Long, flags: Int): Int
    external fun project(out: java.nio.ByteBuffer, progress: Float, width: Int, height: Int,
                         barHeight: Int, dockTop: Int, hintTop: Int, leftEdge: Int, rightEdge: Int,
                         clockTop: Int, clockW: Int, clockH: Int, compact: Boolean,
                         weatherInset: Int, playerInset: Int, x: Float, y: Float, start: Float): Boolean
    external fun path(state: java.nio.ByteBuffer, op: Int, now: Long, flags: Int, x: Float, y: Float): Boolean
    external fun route(state: java.nio.ByteBuffer, open: Boolean, device: Int, key: Int, action: Int, repeat: Int): Int
    external fun position(page: Int): Int
    external fun step(page: Int, direction: Int, wrap: Boolean): Int
    external fun dockTarget(page: Int, button: Boolean, right: Boolean): Int
    external fun scene(current: Int, delta: Int, count: Int): Int
    external fun delayMillis(minutes: Int): Int
    external fun nextMinutes(minutes: Int): Int
    external fun feet(x: Float, y: Float, halfWidth: Float, inset: Float, caption: Float): Float
}
