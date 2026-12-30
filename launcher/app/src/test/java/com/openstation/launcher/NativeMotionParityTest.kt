package com.openstation.launcher

import java.nio.ByteBuffer
import java.util.Random
import org.junit.Assert.*
import org.junit.Test

/** Also run with -Xcheck:jni and a real library on the host. */
class NativeMotionParityTest {
    @Test fun captionsRevealAndDropWholeGraphemes() {
        val glyphs = CaptionGlyphs()
        val parts = listOf("О", "к", " ", "е\u0301", "🙂", "👩‍💻", "✌️", "👍🏽", "!")
        val message = parts.joinToString("")
        glyphs.setText(message)
        assertEquals(parts.size, glyphs.size)
        for (i in parts.indices) {
            val a = glyphs.offset(i)
            val b = glyphs.offset(i + 1)
            assertEquals(parts[i], message.substring(a, b))
            assertEquals(i, glyphs.firstAtOrAfter(a))
            for (p in a + 1..b) assertEquals(i + 1, glyphs.firstAtOrAfter(p))
        }
        assertEquals("текст", CaptionGlyphs.tail("🙂текст", 6))
        assertEquals("🙂текст", CaptionGlyphs.tail("🙂текст", 7))
    }

    @Test fun captionsAreTimedIndependentlyOfDisplayRateAndStopTypingWhenDismissed() {
        val reference = CaptionClock(false)
        val actual = CaptionClock()
        fun frame(now: Long, length: Int, reset: Boolean, instant: Boolean, dismissing: Boolean) {
            reference.update(now, length, reset, instant, dismissing)
            actual.update(now, length, reset, instant, dismissing)
            assertEquals(reference.count, actual.count)
            assertEquals(reference.scale, actual.scale, .000001f)
            assertEquals(reference.lift, actual.lift, .000001f)
            assertEquals(reference.fall, actual.fall, .000001f)
            assertEquals(reference.opacity, actual.opacity)
        }
        for (interval in intArrayOf(8, 16, 17, 33, 41, 120)) {
            for (now in 0L until 1000L step interval.toLong()) frame(now, 60, now == 0L, false, false)
            frame(1000L, 60, false, false, false)
            assertEquals(41, actual.count)
            frame(1010L, 60, false, false, true)
            frame(1500L, 60, false, false, true)
            assertEquals(41, actual.count)
            frame(1590L, 60, false, false, true)
            assertEquals(1f, actual.fall, 0f)
        }
        val random = Random(281L)
        var now = 43210567L
        repeat(15000) { i ->
            now += random.nextInt(45)
            frame(now, 20 + i % 127 * 12, i % 127 == 0, i % 389 == 1, i % 127 > 120)
        }
        frame(now, 2500, true, false, false)
        frame(now + 2000, 2500, false, false, false)
        assertEquals(2500, actual.count)
        frame(now + 2000, 2500, false, true, true)
        assertEquals(1f, actual.fall, 0f)
    }

    @Test fun allCharacterFramesMatchEveryArgbPixel() {
        val kotlin = PixelRaster(false)
        val current = PixelRaster()
        var frames = 0
        for (role in PixelCast.Role.values()) for (pose in PixelCast.Pose.values()) {
            for (step in 0..7) for (blink in listOf(false, true)) for (voice in 0..2) {
                val a = kotlin.render(role, pose, step, blink, voice)
                val b = current.render(role, pose, step, blink, voice)
                if (!a.contentEquals(b)) {
                    val i = a.indices.first { a[it] != b[it] }
                    fail("Mismatch $role $pose $step $blink $voice at $i / ${a[i]} vs ${b[i]}")
                }
                frames++
            }
        }
        assertEquals(4896, frames)
    }

    @Test fun agentApproachClickAndHandoffHaveTheSameFrames() {
        val kotlin = AgentMotion(false)
        val current = AgentMotion()
        val random = Random(70491L)
        val tools = arrayOf("look_at", "press station.settings", "type_text", "run_agent", "tap")
        val ticks = longArrayOf(0, 17, 100, 230, 315, 500, 699, 713, 735, 825, 870, 1100, 1900, 2570)
        var start = 1_000_000L
        var began = start
        repeat(2500) { i ->
            start += if (i % 3 == 2) 4000 else 700
            if (i % 3 == 0) began = start
            val role = if (i % 8 == 3) PixelCast.Role.ARTIST else PixelCast.Role.SYSTEM
            val x = when (i % 13) { 0 -> Float.NaN; 1 -> null; else -> random.nextFloat() * 1.3f - .15f }
            val y = if (i % 17 == 0) Float.POSITIVE_INFINITY else random.nextFloat()
            val base = StationStep(i.toLong(), tools[i % tools.size], "Test", role, start, x, y,
                drone = role == PixelCast.Role.ARTIST)
            val end = if (i % 4 == 0) start + 210L else start + 1230L
            val done = base.copy(end = end, failed = i % 5 == 0)
            val dockX = random.nextFloat() * 960f
            val aliceX = random.nextFloat() * 960f
            for (offset in ticks) {
                if (offset >= 700 && i % 3 == 1) break
                val now = start + offset
                val step = if (now < end) base else done
                fun render(m: AgentMotion) = m.update(step, began, now, i % 29 == 0, dockX,
                    i % 7 == 0, i % 6 == 0, aliceX, i % 19 == 0)
                render(kotlin)
                render(current)
                fun geometry(m: AgentMotion) = with(m) {
                    floatArrayOf(leave, fade, rise, opening, portalX, portalY, cx, cy,
                        consoleX, consoleY, terminal, m.x, m.y, artistOpening)
                }
                assertArrayEquals(geometry(kotlin), geometry(current), .00001f)
                with(current) {
                    assertEquals(kotlin.age, age)
                    assertEquals(kotlin.life, life)
                    assertEquals(kotlin.changed, changed)
                    assertEquals(kotlin.finished, finished)
                    assertEquals(kotlin.stamp, stamp)
                    assertEquals(kotlin.target, target)
                    assertEquals(kotlin.facing, facing)
                    assertEquals(kotlin.pose, pose)
                    assertEquals(kotlin.characters, characters)
                    assertEquals(kotlin.cursor, cursor)
                }
            }
        }
    }

    @Test fun cancellationsNestedActionsAndRetransmitsStayInSync() {
        val reference = ActionLedger(false)
        val active = ActionLedger()
        val random = Random(62191L)
        var index = -200L
        var now = 432100L
        val roles = arrayOf(PixelCast.Role.ARTIST, PixelCast.Role.SYSTEM)
        repeat(30000) { i ->
            now += when (i % 100) {
                8 -> 40000
                9 -> 128000
                else -> random.nextInt(75)
            }
            val id = index - random.nextInt(21)
            when (random.nextInt(100)) {
                in 0..52 -> {
                    val role = roles[random.nextInt(roles.size)]
                    val step = StationStep(if (i % 7 == 0) id else ++index,
                        if (i % 4 == 0) "run_agent" else "type_text", "Test", role, now,
                        drone = i % 2 == 0, pendingMs = if (i % 9 == 0) 30000 else random.nextInt(1800) - 25L)
                    assertEquals(step.compatibilityDeadline(), step.expires())
                    reference.begin(step)
                    active.begin(step)
                }
                in 53..72 -> { reference.cancel(id); active.cancel(id) }
                in 73..98 -> {
                    val fail = random.nextBoolean()
                    reference.finish(id, now, fail)
                    active.finish(id, now, fail)
                }
                else -> { reference.reset(); active.reset() }
            }
            assertEquals(reference.began, active.began)
            assertEquals(reference.previous, active.previous)
            for (at in longArrayOf(now, now + 1450, now + 4200, now + 31000)) {
                val expected = reference.visible(at)
                assertEquals(expected, active.visible(at))
                if (expected != null) {
                    assertEquals(expected.compatibilityDeadline(), expected.expires())
                    assertEquals(reference.hasContinuation(expected, at), active.hasContinuation(expected, at))
                }
            }
        }
    }

    @Test fun evictedCommandCannotRestartAnOldAnimation() {
        val ledger = ActionLedger()
        for (i in 0L..16L) ledger.begin(StationStep(i, "launch_app", "Test", PixelCast.Role.SYSTEM, i + 1))
        ledger.begin(StationStep(0, "launch_app", "Old", PixelCast.Role.SYSTEM, 100))
        ledger.finish(0, 101, true)
        assertEquals(16L, ledger.visible(110)?.id)
        assertEquals(15L, ledger.previous?.id)
        val far = StationStep(1L, "start", "", PixelCast.Role.SYSTEM, Long.MAX_VALUE - 500)
        assertEquals(Long.MAX_VALUE, far.expires())
    }

    @Test fun layoutsAcrossSizesAndInterruptedDrift() {
        val kotlin = SaverPhases(false)
        val current = SaverPhases()
        val random = Random(737L)
        fun frame(v: SaverPhases) = with(v) {
            floatArrayOf(background, clock, top, dock, widgets, details, alice, topY, dockY, hintY,
                leftX, rightX, zoom, shiftX, clockY, shiftY, weatherY, playerY, patrolAlpha, clockOffset)
        }
        repeat(15000) { i ->
            val w = if (i % 7 == 0) 0 else 480 + random.nextInt(3361)
            val h = w * 9 / 16
            val progress = when (i % 151) { 0 -> 0f; 1 -> 1f; 2 -> Float.NaN; else -> random.nextFloat() }
            val start = if (i % 17 == 0) 0f else random.nextFloat()
            val dx = random.nextFloat() * 26 - 13
            val dy = random.nextFloat() * 18 - 9
            fun apply(s: SaverPhases) = s.project(progress, w, h, h * 46 / 540, h * 4 / 5,
                h * 3 / 5, w / 4, w * 3 / 4, h / 20, w / 2, h / 2, i % 2 == 0,
                h / 54, h / 39, dx, dy, start)
            apply(kotlin)
            apply(current)
            assertArrayEquals(frame(kotlin), frame(current), .00001f)
        }
    }

    @Test fun changingScreensAndInterruptingJumps() {
        val reference = CompanionPath(false)
        val actual = CompanionPath()
        val random = Random(4965L)
        var now = 12345678L
        fun verify() {
            assertEquals(reference.x, actual.x, .000001f)
            assertEquals(reference.y, actual.y, .000001f)
            assertEquals(reference.dockX, actual.dockX, .000001f)
            assertEquals(reference.facingRight, actual.facingRight)
            assertEquals(reference.pose, actual.pose)
            assertEquals(reference.remainingMs(now), actual.remainingMs(now))
            assertEquals(reference.height(now, false), actual.height(now, false), .00001f)
            assertEquals(reference.height(now + 83, true), actual.height(now + 83, true), 0f)
        }
        verify()
        repeat(54000) { i ->
            if (i % 181 == 0 || i % 613 == 1) {
                val page = random.nextInt(3)
                reference.pageChanged(page, now)
                actual.pageChanged(page, now)
                verify()
            }
            if (i % 557 == 10) {
                val right = random.nextBoolean()
                reference.enter(now, right)
                actual.enter(now, right)
                verify()
            }
            val busy = i % 503 < 44
            val reduced = i % 1441 in 904..946
            val x = if (i % 17 == 0) Float.NaN else random.nextFloat() * 1.5f - .25f
            val y = if (i % 13 == 0) Float.POSITIVE_INFINITY else random.nextFloat()
            val board = i / 369 % 2 == 0
            val settings = i / 353 % 2 == 0
            val ground = i / 709 % 3 == 2
            reference.tick(now, busy, x, y, reduced, board, settings, ground)
            actual.tick(now, busy, x, y, reduced, board, settings, ground)
            verify()
            now += when (i % 20) {
                1 -> reference.remainingMs(now)
                4 -> 0L
                7 -> 1260L
                else -> random.nextInt(64).toLong()
            }
        }
    }

    @Test fun remoteKeysAcrossDismissAndReopen() {
        val reference = SaverKeys(false)
        val actual = SaverKeys()
        val random = Random(73051L)
        val keys = intArrayOf(21, 22, 23, 19, 20, 23, 4, 25, 85, 86, 87, 88, 126, 127, 24, 164)
        repeat(30000) { i ->
            val device = random.nextInt(4) - 1
            val code = keys[random.nextInt(keys.size)]
            val open = (i / 9) % 2 == 0
            val down = random.nextInt(5)
            val action = when (down) { 0 -> 1; 1 -> 2; else -> 0 }
            val repeats = if (down == 2) 3 else 0
            assertEquals(reference.route(open, device, code, action, repeats),
                actual.route(open, device, code, action, repeats))
        }
    }

    @Test fun wrongBufferDoesNotTouchAdjacentMemory() {
        if (!NativeNavigation.enabled) {
            assertFalse(NativeNavigation.loaded)
            return
        }
        for (invalid in listOf(ByteBuffer.allocate(128), ByteBuffer.allocateDirect(71),
            ByteBuffer.allocateDirect(73).apply { position(1) }.slice(),
            ByteBuffer.allocateDirect(81).apply { position(1) }.slice(),
            ByteBuffer.allocateDirect(961).apply { position(1) }.slice())) {
            assertFalse(NativeNavigation.path(invalid, 0, 0, 0, 0f, 0f))
            assertEquals(-1, NativeNavigation.route(invalid, true, 0, 21, 0, 0))
            assertEquals(-3, NativeNavigation.actions(invalid, 0, 0, 0, 0, 0))
            assertFalse(NativeNavigation.sprite(invalid, 0, 0, 0, false, 0))
            assertFalse(NativeNavigation.caption(invalid, 0, 20, 1))
            assertFalse(NativeNavigation.agentFrame(invalid, 1, 0, 0, 0, 1, 5000, .5f, .5f, 50f, 25f, 0))
            assertFalse(NativeNavigation.project(invalid, 1f, 960, 540, 46, 440, 380, 222,
                738, 18, 480, 272, true, 10, 14, 0f, 0f, 0f))
            for (i in 0 until invalid.capacity()) assertEquals(0, invalid.get(i).toInt())
        }
    }
}
