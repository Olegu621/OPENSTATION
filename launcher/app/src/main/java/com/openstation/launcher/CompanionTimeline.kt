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
    fun expires(): Long = when {
        end == 0L -> start + pendingMs.coerceIn(1L, 120_000L)
        failed -> max(start + 2600L, end + 2700L)
        art -> max(start + 8000L, end + 4200L)
        else -> max(start + 2250L, end + 1450L)
    }
}

/** Main thread. Events can cross activities and arrive before the character has entered. */
internal class ActionLedger {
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
        if (pending.size >= 16) pending.remove(pending.keys.first())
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

internal fun ease(t: Float): Float {
    val u = t.coerceIn(0f,1f)
    return u*u*(3f-2f*u)
}

/** A continuous path in fractions of the TV viewport. Replanning always starts at the current foot. */
internal class CompanionPath {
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
             board: Boolean = false, settings: Boolean = false) {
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
