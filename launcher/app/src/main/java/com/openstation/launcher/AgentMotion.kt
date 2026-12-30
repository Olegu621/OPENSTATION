package com.openstation.launcher

import com.openstation.launcher.PixelCast.Pose
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min

/** One scene per display. The buffer only contains numeric presentation state. */
internal class AgentMotion(private val native: Boolean = NativeNavigation.enabled) {
    private val frame = (if (native) ByteBuffer.allocateDirect(144) else ByteBuffer.allocate(144))
        .order(ByteOrder.nativeOrder())
    private val legacy = if (native) null else CompatibilityMotion()
    val age get() = frame.getLong(0)
    val life get() = frame.getLong(8)
    val stamp get() = frame.getLong(16)
    val leave get() = frame.getFloat(24)
    val fade get() = frame.getFloat(28)
    val rise get() = frame.getFloat(32)
    val opening get() = frame.getFloat(36)
    val portalX get() = frame.getFloat(40)
    val portalY get() = frame.getFloat(44)
    val cx get() = frame.getFloat(48)
    val cy get() = frame.getFloat(52)
    val consoleX get() = frame.getFloat(56)
    val consoleY get() = frame.getFloat(60)
    val terminal get() = frame.getFloat(64)
    val x get() = frame.getFloat(68)
    val y get() = frame.getFloat(72)
    val artistOpening get() = frame.getFloat(76)
    val pose get() = poses[frame.getInt(80)]
    val facing get() = frame.getInt(84) and 1 != 0
    val target get() = frame.getInt(84) and 2 != 0
    val changed get() = frame.getInt(84) and 4 != 0
    val cursor get() = frame.getInt(84) and 8 != 0
    val finished get() = frame.getInt(84) and 16 != 0
    val characters get() = frame.getInt(88)

    fun update(step: StationStep, began: Long, now: Long, still: Boolean, dockX: Float,
               tutorial: Boolean, external: Boolean, aliceX: Float, continuation: Boolean) {
        if (legacy != null) return legacy.update(frame, step, began, now, still, dockX, tutorial,
            external, aliceX, continuation)
        var flags = if (still) 1 else 0
        if (tutorial) flags = flags or 2
        if (external) flags = flags or 4
        if (step.tool == "press station.settings") flags = flags or 8
        if (step.failed) flags = flags or 16
        if (step.art) flags = flags or 32
        if (continuation) flags = flags or 64
        if (step.tool.startsWith("type_text")) flags = flags or 128
        if (step.tool.startsWith("look_at")) flags = flags or 256
        if (step.x != null && step.y != null) flags = flags or 512
        check(NativeNavigation.agentFrame(frame, step.id, began, step.start, step.end, now, step.expires(),
            step.x ?: Float.NaN, step.y ?: Float.NaN, dockX, aliceX, flags))
    }

    private companion object {
        val poses = arrayOf(Pose.RUN, Pose.ERROR, Pose.WAVE, Pose.TYPE, Pose.PRESS, Pose.LOOK)
    }

    private class CompatibilityMotion {
        private var bound = false
        private var lastId = 0L
        private var fromX = 0f
        private var fromY = 0f
        private var ax = 0f
        private var ay = 0f
        private var arrive = 0L
        private var born = 0L
        private var portalX = 551f
        private var terminalAt = 0L
        private var terminalSlot = -1

        fun update(out: ByteBuffer, step: StationStep, began: Long, now: Long, still: Boolean,
                   dockX: Float, tutorial: Boolean, external: Boolean, aliceX: Float, continuation: Boolean) {
            val life = if (still) 5000L else (now - began).coerceAtLeast(0L)
            val age = if (still) 5000L else (now - step.start).coerceAtLeast(0L)
            val remaining = step.expires() - now
            val leave = if (still || remaining >= 470L || (!tutorial && continuation)) 0f
                else ease(1f - remaining / 470f)
            val enter = if (still) 1f else ease(life / 315f)
            val newScene = !bound || began != born
            if (newScene) portalX = if (dockX < 480f) 551f else 404f
            val portalY = if (tutorial) 436f else 505f
            val touch = step.x != null && step.y != null
            val settings = step.tool == "press station.settings"
            val cx = (step.x?.takeIf { it.isFinite() } ?: .61f).coerceIn(0f, 1f) * 960
            val cy = (step.y?.takeIf { it.isFinite() } ?: .69f).coerceIn(0f, 1f) * 540
            val right = cx > 116
            val destX = if (touch) (cx + if (right) -35f else 35f).coerceIn(42f,916f) else portalX
            val destY = if (touch) (cy + 33).coerceIn(85f,528f) else portalY
            val changed = step.id != lastId || newScene
            if (changed) {
                fromX = if (newScene) portalX else ax
                fromY = if (newScene) portalY else ay
                born = began
                arrive = if (!touch && !newScene) now + 315L
                    else max(began + 735, step.start + if (touch) 320 else 110)
                lastId = step.id
                bound = true
            }
            val moving = if (still) 1f else ease((now - arrive + 315L) / 315f)
            ax = fromX + (destX - fromX) * moving
            ay = fromY + (destY - fromY) * moving
            val rise = if (still) 1f else ease((life - 215) / 490f)
            val finished = step.end > 0L && now >= step.end
            var status = (if (changed) 4 else 0) or (if (finished) 16 else 0)
            out.putLong(0, age)
            out.putLong(8, life)
            out.putFloat(24, leave)
            out.putFloat(28, enter * (1f - leave))
            out.putFloat(32, rise)
            out.putFloat(36, ease(life / 300f) * (1 - ease((life - 680) / 420f)))
            out.putFloat(40, portalX)
            out.putFloat(44, portalY)
            out.putFloat(48, cx)
            out.putFloat(52, cy)
            out.putFloat(76, if (still) 0f else ease(age / 245f) * (1 - ease((age - 425) / 325f)))
            out.putInt(84, status)
            if (step.art && !step.failed) {
                terminalSlot = -1
                return
            }
            val left = if (touch) cx > 480f else dockX > 480f
            val consoleY = when {
                touch -> 110f
                tutorial -> 244f
                external && aliceX > 480f -> 184f
                else -> 310f
            }
            val slot = (if (left) 2 else 0) + (if (touch) 1 else 0)
            if (newScene || slot != terminalSlot) {
                terminalAt = if (newScene) began else now
                terminalSlot = slot
            }
            val terminal = rise * (1f - leave) * if (still) 1f else ease((now - terminalAt) / 165f)
            out.putFloat(56, if (left) 41f else 555f)
            out.putFloat(60, consoleY + 50f * (1 - terminal))
            out.putFloat(64, terminal)
            val typing = min(age, (life - 500L).coerceAtLeast(0L))
            out.putInt(88, if (still || finished) Int.MAX_VALUE
                else min(Int.MAX_VALUE.toLong(), 1L + typing / 32).toInt())
            if (!still && !finished && life % 880 < 490) status = status or 8
            val contact = max(arrive, step.end)
            if (touch && (!finished || (!settings && now - contact < 125L))) status = status or 2
            val retreat = if (touch && finished) {
                if (still) 1f else ease((now - contact - (if (settings) 0 else 125)) / 300f)
            } else 0f
            ax += ((if (settings) 499f else portalX) - ax) * retreat
            ay += ((if (settings) 480f else portalY) - ay) * retreat
            val action = when {
                retreat > 0 && retreat < 1 -> Pose.RUN
                step.failed -> Pose.ERROR
                moving < 1f && touch -> Pose.RUN
                touch && finished && now - contact >= 220L -> Pose.WAVE
                step.tool.startsWith("type_text") -> Pose.TYPE
                touch -> Pose.PRESS
                step.end > 0L && now - step.end > 820 -> Pose.WAVE
                step.tool.startsWith("look_at") -> Pose.LOOK
                else -> Pose.TYPE
            }
            val facing = when {
                retreat > 0 && retreat < 1 -> (if (settings) 499f else portalX) > destX
                moving < 1f && abs(destX - fromX) > 4f -> destX > fromX
                touch -> right
                else -> !left
            }
            val exitX = if (ax < 480f) -58f else 1018f
            ax += (exitX - ax) * leave
            if (if (leave > 0f) exitX > ax else facing) status = status or 1
            out.putLong(16, if (still) 480L else if (action == Pose.PRESS) max(0L, now - arrive) + 380L else age)
            out.putFloat(68, ax)
            out.putFloat(72, ay + 96 * (1 - rise))
            out.putInt(80, poses.indexOf(if (leave > 0f) Pose.RUN else action))
            out.putInt(84, status)
        }
    }
}
