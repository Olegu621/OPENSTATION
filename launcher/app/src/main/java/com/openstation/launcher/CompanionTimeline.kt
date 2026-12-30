package com.openstation.launcher

import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin

/** No transcript or command arguments here. One execution may contain nested tools. */
internal data class StationStep(
    val id: Long, val tool: String, val label: String, val role: PixelCast.Role,
    val start: Long, val x: Float? = null, val y: Float? = null,
    val rows: List<String> = emptyList(), val drone: Boolean = false,
    val end: Long = 0, val failed: Boolean = false, val pendingMs: Long = 30_000L
) {
    val art get() = role == PixelCast.Role.ARTIST && (rows.isNotEmpty() || drone)
    internal val flags = (if (art) 1 else 0) or (if (tool == "run_agent") 2 else 0) or (if (failed) 4 else 0)
    private val deadline = if (NativeNavigation.enabled)
        NativeNavigation.expiry(start, end, pendingMs, flags) else compatibilityDeadline()
    fun expires(): Long = deadline
    internal fun compatibilityDeadline(): Long {
        fun after(at: Long, by: Long) = if (at > Long.MAX_VALUE - by) Long.MAX_VALUE else at + by
        return when {
            end == 0L -> after(start, pendingMs.coerceIn(1L, 120_000L))
            failed -> max(after(start, 2600L), after(end, 2700L))
            art -> max(after(start, 8000L), after(end, 4200L))
            else -> max(after(start, 2250L), after(end, 1450L))
        }
    }
}

/** Main thread. Events can cross activities and arrive before the character has entered. */
private class CompatibilityLedger {
    private val pending = linkedMapOf<Long, StationStep>()
    private val recent = ArrayDeque<Long>()
    private var last: StationStep? = null
    var began = 0L
        private set
    var previous: StationStep? = null
        private set
    fun begin(step: StationStep) {
        if (step.id in pending || step.id in recent) return
        val current = visible(step.start)
        if (current == null) {
            began = step.start
            previous = null
        } else if (current.tool != "run_agent") previous = current
        if (pending.size >= 16) take(pending.keys.first())
        pending[step.id] = step
        last = step
    }
    private fun take(id: Long): StationStep? {
        val step = pending.remove(id) ?: return null
        recent.addLast(id)
        if (recent.size > 48) recent.removeFirst()
        return step
    }

    /** Remote input preempted the animation. Do not report this as a failed operation. */
    fun cancel(id: Long) {
        take(id) ?: return
        if (last?.id == id) last = pending.values.lastOrNull()
        if (previous?.id == id) previous = null
    }

    fun finish(id: Long, now: Long, failed: Boolean) {
        val step = take(id) ?: return
        if (now >= step.expires()) return
        // A successful parent must not obscure the last actual tap or a failed child.
        // If a slow verification has outlived its tap, keep its result briefly so the
        // next operation can take over without a second exit and entrance.
        val current = last
        val noActive = pending.values.none { now < it.expires() }
        val resumed = current != null && now >= current.expires() && noActive
        if (resumed || current?.id == id || (failed && noActive && current?.failed != true)) {
            last = step.copy(end = now, failed = failed)
        }
    }
    fun visible(now: Long): StationStep? {
        val step = last
        if (step != null && now < step.expires()) return step
        if (pending.isEmpty()) return null
        return pending.values.lastOrNull { now < it.expires() }
    }
    /** A nested action giving control back to its parent must not run off screen first. */
    fun hasContinuation(step: StationStep, now: Long): Boolean =
        pending.isNotEmpty() && pending.values.any { it.id != step.id && now < it.expires() }
    fun reset() {
        pending.clear()
        recent.clear()
        last = null
        previous = null
        began = 0
    }
}

/** Android owns the labels and drawings. Rust sequences their display by slot
 * so a completed nested command never has to pass its strings across JNI. */
internal class ActionLedger(useNative: Boolean = NativeNavigation.enabled) {
    private val state = if (useNative) java.nio.ByteBuffer.allocateDirect(960)
        .order(java.nio.ByteOrder.nativeOrder()) else null
    private val compatibility = if (state == null) CompatibilityLedger() else null
    private val items = if (state != null) arrayOfNulls<StationStep>(16) else emptyArray()
    private var current: StationStep? = null
    private var prior: StationStep? = null
    val began: Long get() = state?.getLong(0) ?: compatibility!!.began
    val previous: StationStep? get() = if (state != null) prior else compatibility!!.previous

    init { if (state != null) reset() }

    private fun command(op: Int, id: Long, time: Long, pending: Long = 0L, flags: Int = 0): Int {
        val result = NativeNavigation.actions(state!!, op, id, time, pending, flags)
        check(result >= -1)
        return result
    }

    private fun resolve(slot: Int): StationStep? = when (slot) {
        -1 -> null
        16 -> current
        else -> items[slot]
    }

    fun begin(step: StationStep) {
        if (state == null) return compatibility!!.begin(step)
        val slot = command(1, step.id, step.start, step.pendingMs, step.flags)
        if (slot < 0) return
        val old = state.getInt(8)
        if (old != -2) prior = resolve(old)
        items[slot] = step
        current = step
    }

    fun finish(id: Long, now: Long, failed: Boolean) {
        if (state == null) return compatibility!!.finish(id, now, failed)
        val slot = command(2, id, now, flags = if (failed) 4 else 0)
        if (slot < 0) return
        if (state.getInt(12) == 17) current = checkNotNull(items[slot]).copy(end = now, failed = failed)
        items[slot] = null
    }

    fun cancel(id: Long) {
        if (state == null) return compatibility!!.cancel(id)
        val slot = command(3, id, 0)
        if (slot < 0) return
        val replacement = state.getInt(12)
        if (replacement != -2) current = resolve(replacement)
        if (prior?.id == id) prior = null
        items[slot] = null
    }

    fun visible(now: Long): StationStep? =
        if (state != null) resolve(command(4, 0, now)) else compatibility!!.visible(now)

    fun hasContinuation(step: StationStep, now: Long): Boolean =
        if (state != null) command(5, step.id, now) != 0 else compatibility!!.hasContinuation(step, now)

    fun reset() {
        if (state == null) return compatibility!!.reset()
        command(0, 0, 0)
        items.fill(null)
        current = null
        prior = null
    }
}

internal fun ease(t: Float): Float {
    val u = t.coerceIn(0f,1f)
    return u*u*(3f-2f*u)
}

/** Cross the screen only while hidden. A reversal reuses the current distance from the edge. */
internal class OverlayDock {
    private var last = -1L
    private var position = -1f
    val right get() = position > 0f
    val visible get() = ease(kotlin.math.abs(position))

    fun update(controlsOnLeft: Boolean, now: Long, reduced: Boolean) {
        val target = if (controlsOnLeft) 1f else -1f
        val step = (now - last).coerceIn(0L, 60L) / 180f
        position = when {
            last < 0L || reduced -> target
            target > position -> (position + step).coerceAtMost(target)
            else -> (position - step).coerceAtLeast(target)
        }
        last = now
    }

    fun x(reveal: Float): Float {
        val left = -74f + 108f * reveal * visible
        return if (right) 960f - left else left
    }
}

/** A continuous path in fractions of the TV viewport. Replanning always starts at the current foot. */
private class CompatibilityPath {
    private val floor = .962f
    private var fromX = .17f
    private var fromY = floor
    private var goalX = fromX
    private var goalY = fromY
    var x = fromX
        private set
    var y = fromY
        private set
    var facingRight = true
        private set
    private var started = 0L
    private var duration = 0L
    private var round = 0
    private var page = 0
    private var speaking = false
    private var pageAt = 0L
    private var startHeight = 94f
    /** Anchor the agent's portal to the destination, never to a passing sprite. */
    val dockX get() = goalX
    fun height(now: Long, reduced: Boolean): Float {
        val target = if (page == 0) 94f else 70.5f
        if (reduced || target == startHeight || now >= pageAt + 360L) return target
        return startHeight + (target - startHeight) * ease((now - pageAt) / 360f)
    }
    var pose = PixelCast.Pose.IDLE
        private set
    private fun go(now: Long, action: PixelCast.Pose, dx: Float, dy: Float, ms: Long) {
        fromX = x
        fromY = y
        goalX = if (dx.isFinite()) dx.coerceIn(.066f,.934f) else .43f
        goalY = if (dy.isFinite()) dy.coerceIn(.255f,floor) else .82f
        if (abs(goalX-x) > .005f) facingRight = goalX > x
        pose = action
        started = now
        duration = ms
    }
    /** Ledge coordinates are sampled once, when a new movement is planned. */
    fun remainingMs(now: Long) = (started + duration - now).coerceAtLeast(0L)

    fun pageChanged(next: Int, now: Long) {
        if (next == page) return
        val toRight = next == 2 || page == 1
        startHeight = height(now, false)
        pageAt = now
        page = next
        round = 0
        speaking = false
        go(now, PixelCast.Pose.JUMP, if (next == 2) .515f else if (toRight) .81f else .17f, floor, 690)
    }
    fun enter(now: Long, right: Boolean) {
        x = if (right) 1.07f else -.07f
        y = floor
        go(now,PixelCast.Pose.RUN, if (right) .84f else .16f, floor, 430)
    }
    fun tick(now: Long, busy: Boolean, ledgeX: Float, ledgeY: Float, reduce: Boolean,
             board: Boolean = false, settings: Boolean = false, groundPatrol: Boolean = false) {
        if (reduce) {
            x = if (settings) .357f else .16f
            y = floor
            pose = PixelCast.Pose.IDLE
            facingRight = true
            fromX = x
            fromY = y
            goalX = x
            goalY = y
            speaking = busy
            round = 0
            duration = 0
            return
        }
        if (busy != speaking || (board && busy && goalX > .5f) || (settings && busy && goalX != .357f)) {
            speaking = busy
            if (busy) {
                val target = when {
                    settings -> .357f // clear the label and arrow of the bottom settings row
                    !board && page != 2 && x>.5f -> .81f
                    else -> .18f
                }
                go(now, if (y<.85f) PixelCast.Pose.JUMP else PixelCast.Pose.RUN, target,floor,420)
            } else {
                round = 0
                go(now,if (y<.85f) PixelCast.Pose.JUMP else PixelCast.Pose.WAVE,x,floor,if (y<.85f) 620 else 980)
            }
        }
        if (groundPatrol && page == 0 && !busy && goalY < floor) {
            go(now, PixelCast.Pose.JUMP, if (x < .5f) .13f else .87f, floor, 690)
            round = 0
        }
        val ratio = if (duration<=0) 1f else ((now-started).toFloat()/duration).coerceIn(0f,1f)
        val t = if (pose==PixelCast.Pose.WALK || pose==PixelCast.Pose.RUN) ratio else ease(ratio)
        // Pull up at the end of the hint rail. Only move over its edge once
        // both feet have cleared the text. Leave over the same side.
        val rail = page == 0 && pose == PixelCast.Pose.CLIMB
        val sideways = if (rail) ease((ratio-.72f)/.28f) else t
        x = fromX+(goalX-fromX)*sideways
        // A second jump can interrupt the first at its apex. Keep the hair inside the viewport.
        val lift = if (pose == PixelCast.Pose.JUMP) {
            min(if (page == 0 && fromY < .85f) .038f else .112f, (min(fromY,goalY)-.21f).coerceAtLeast(0f))*sin(Math.PI.toFloat()*t)
        } else 0f
        val vertical = when {
            rail -> ease(ratio/.72f)
            page == 0 && pose == PixelCast.Pose.JUMP && fromY < .85f -> ease((ratio-.43f)/.57f)
            else -> t
        }
        y = (fromY+(goalY-fromY)*vertical-lift).coerceIn(.21f,floor)
        if (ratio < 1f) return
        if (busy) { facingRight = x < .5f; pose = PixelCast.Pose.IDLE; return }
        val left = (.12f + (round/8%3)*.035f)
        val right = (if (page == 2) .535f else .86f) - (round/8%2)*.06f
        val point = if (round/8%2==0) right else left
        val edge = if (ledgeX.isFinite()) ledgeX.coerceIn(.09f,.91f) else .43f
        val ledge = if (page == 2) min(.55f, edge) else edge
        val outward = if (ledge > .5f) 1f else -1f
        fun walk(to: Float) = go(now,PixelCast.Pose.WALK,to,floor, max(620L,(abs(x-to)*11100).toLong()))
        if (groundPatrol && page == 0) {
            when (round++ % 4) {
                0 -> go(now, PixelCast.Pose.LOOK, x, floor, 2100)
                2 -> go(now, PixelCast.Pose.WAVE, x, floor, 1240)
                else -> walk(if (x < .5f) right else left)
            }
            return
        }
        when (round++%8) {
            0 -> go(now,PixelCast.Pose.LOOK,x,floor,1850)
            1 -> walk(if (page == 0) ledge + .062f*outward else ledge)
            2 -> go(now,PixelCast.Pose.CLIMB,ledge,ledgeY,when (page) { 2 -> 1460; 0 -> 990; else -> 680 })
            3 -> go(now,PixelCast.Pose.PERCH,x,y,3050)
            4 -> go(now,PixelCast.Pose.LOOK,x,y,1660)
            5 -> go(now,PixelCast.Pose.JUMP,if (page == 0) x+.129f*outward else if (point>x) min(x+.14f,point) else max(x-.14f,point),floor,780)
            6 -> walk(point)
            else -> { facingRight = x<.5f; go(now,PixelCast.Pose.IDLE,x,y,2820) }
        }
    }
}

/** Each overlay owns one fixed-size motion state. The renderer samples its
 * first 32 bytes. No native handle, global lookup or per-frame allocation. */
internal class CompanionPath(useNative: Boolean = NativeNavigation.enabled) {
    private val state = if (useNative) java.nio.ByteBuffer.allocateDirect(80)
        .order(java.nio.ByteOrder.nativeOrder())
        .takeIf { NativeNavigation.path(it, 0, 0, 0, 0f, 0f) } else null
    internal val nativeEnabled get() = state != null
    private val legacy = if (state == null) CompatibilityPath() else null
    private var sampleTime = -1L
    private var sampleReduced = false

    val x: Float get() = if (state != null) state.getFloat(0) else legacy!!.x
    val y: Float get() = if (state != null) state.getFloat(4) else legacy!!.y
    val dockX: Float get() = if (state != null) state.getFloat(8) else legacy!!.dockX
    val pose: PixelCast.Pose get() = if (state != null) poses[state.getInt(16)] else legacy!!.pose
    val facingRight: Boolean get() = if (state != null) state.getInt(20) != 0 else legacy!!.facingRight

    fun height(now: Long, reduced: Boolean): Float {
        if (state == null) return legacy!!.height(now, reduced)
        if (sampleTime != now || sampleReduced != reduced) {
            check(NativeNavigation.path(state, 4, now, if (reduced) 2 else 0, 0f, 0f))
            sampleTime = now
            sampleReduced = reduced
        }
        return state.getFloat(12)
    }
    fun remainingMs(now: Long) = if (state != null) (state.getLong(24) - now).coerceAtLeast(0L)
                                else legacy!!.remainingMs(now)

    fun pageChanged(next: Int, now: Long) {
        if (state == null) return legacy!!.pageChanged(next, now)
        check(NativeNavigation.path(state, 1, now, next, 0f, 0f))
        sampleTime = now
        sampleReduced = false
    }

    fun enter(now: Long, right: Boolean) {
        if (state == null) return legacy!!.enter(now, right)
        check(NativeNavigation.path(state, 2, now, if (right) 1 else 0, 0f, 0f))
        sampleTime = now
        sampleReduced = false
    }

    fun tick(now: Long, busy: Boolean, ledgeX: Float, ledgeY: Float, reduce: Boolean,
             board: Boolean = false, settings: Boolean = false, groundPatrol: Boolean = false) {
        if (state == null) return legacy!!.tick(now, busy, ledgeX, ledgeY, reduce, board, settings, groundPatrol)
        var flags = if (busy) 1 else 0
        if (reduce) flags = flags or 2
        if (board) flags = flags or 4
        if (settings) flags = flags or 8
        if (groundPatrol) flags = flags or 16
        check(NativeNavigation.path(state, 3, now, flags, ledgeX, ledgeY))
        sampleTime = now
        sampleReduced = reduce
    }

    private companion object {
        val poses = arrayOf(PixelCast.Pose.IDLE, PixelCast.Pose.WALK, PixelCast.Pose.RUN,
            PixelCast.Pose.CLIMB, PixelCast.Pose.PERCH, PixelCast.Pose.LOOK, PixelCast.Pose.JUMP, PixelCast.Pose.WAVE)
    }
}
