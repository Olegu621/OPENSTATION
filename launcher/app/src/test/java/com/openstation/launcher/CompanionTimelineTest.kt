package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class CompanionTimelineTest {
    @Test fun musicOverlayEntersFromTheCoverSideAndCrossesOffScreen() {
        val dock = OverlayDock()
        dock.update(true, 0, false)
        assertTrue(dock.x(0f) > 960f)
        assertEquals(926f, dock.x(1f), .01f)
        for (now in 15L..420L step 15L) {
            dock.update(false, now, false)
            assertTrue(dock.x(1f) <= 34f || dock.x(1f) >= 926f)
            if (now == 165L || now == 195L) assertTrue(dock.visible < .03f)
        }
        assertEquals(34f, dock.x(1f), .01f)
        assertTrue(dock.x(0f) < 0f)
    }

    @Test fun rapidPageChangeReversesWithoutRestartingTheSlide() {
        val dock = OverlayDock()
        dock.update(false, 0, false)
        dock.update(true, 45, false)
        val midpoint = dock.x(1f)
        dock.update(false, 45, false)
        assertEquals(midpoint, dock.x(1f), .01f)
        dock.update(false, 90, false)
        assertEquals(34f, dock.x(1f), .01f)
        dock.update(true, 91, true)
        assertEquals(926f, dock.x(1f), .01f)
    }

    private fun step(id: Long, time: Long, tool: String = "launch_app") =
        StationStep(id, tool, "Система", PixelCast.Role.SYSTEM, time)

    @Test fun duplicateStartOrFinishDoesNotExtendVisibility() {
        val ledger = ActionLedger()
        val first = step(7, 1000)
        ledger.begin(first)
        ledger.begin(step(7, 1100, "web_search"))
        ledger.finish(111, 1300, true)
        assertSame(first, ledger.visible(1350))
        ledger.finish(7, 1400, false)
        ledger.finish(7, 1450, true)
        ledger.begin(step(7, 1600))
        val result = checkNotNull(ledger.visible(3249))
        assertEquals(1400L, result.end)
        assertFalse(result.failed)
        assertNull(ledger.visible(3250))
    }

    @Test fun cancellingAPendingClickRemovesOnlyThatStepAndIgnoresLatePackets() {
        val ledger = ActionLedger()
        val parent = step(1L, 500L, "run_agent")
        ledger.begin(parent)
        val tap = step(-1L, 600L, "remote_control")
        ledger.begin(tap)
        ledger.cancel(-1L)
        ledger.finish(-1L, 700L, true)
        ledger.begin(tap)
        assertSame(parent,ledger.visible(800L))
        ledger.cancel(1L)
        assertNull(ledger.visible(900L))
    }

    @Test fun nestedFailureSurvivesItsWrapperResult() {
        for (outerFailed in listOf(false,true)) {
            val ledger = ActionLedger()
            ledger.begin(step(10, 1000, "run_agent"))
            ledger.begin(step(11, 1200))
            assertNull(ledger.previous)
            ledger.finish(11, 1600, true)
            ledger.finish(10, 1700, outerFailed)
            val error = checkNotNull(ledger.visible(4299))
            assertEquals(11L, error.id)
            assertTrue(error.failed)
            assertNull(ledger.visible(4300))
        }
    }

    @Test fun unresolvedParentReappearsAfterChildAndExpiresEvenWithoutAnEndPacket() {
        val ledger = ActionLedger()
        ledger.begin(step(3, 100, "run_agent"))
        ledger.begin(step(4, 500))
        ledger.finish(4, 600, false)
        ledger.begin(step(5, 800, "remote_control"))
        assertEquals(4L, ledger.previous?.id)
        assertEquals(100L, ledger.began)
        ledger.finish(5, 900, false)
        assertEquals(3L, ledger.visible(3050)?.id)
        assertNull(ledger.visible(30100))
        ledger.finish(3, 30101, true)
        assertNull(ledger.visible(30102))
        ledger.begin(step(6, 30103))
        assertEquals(30103L, ledger.began)
        assertNull(ledger.previous)
    }

    @Test fun slowScreenReadBridgesTwoActionsWithoutReplayingTheEntrance() {
        val ledger = ActionLedger()
        ledger.begin(step(1, 100, "manage_apps"))
        ledger.begin(step(2, 2200, "remote_control"))
        ledger.finish(2, 2600, false)
        assertEquals(2L, ledger.visible(3000)?.id)
        assertEquals(1L, ledger.visible(5000)?.id)
        ledger.finish(1, 5100, false)
        assertEquals(1L, ledger.visible(5300)?.id)
        ledger.begin(step(3, 5600, "type_text"))
        assertEquals(100L, ledger.began)
        ledger.finish(3, 5700, false)
        assertNull(ledger.visible(7850))
    }

    @Test fun successfulArtKeepsTheBoardUpLongEnoughToFinishTheStroke() {
        val ledger = ActionLedger()
        ledger.begin(step(12, 1000, "draw_tv").copy(role=PixelCast.Role.ARTIST, drone=true))
        ledger.finish(12, 1010, false)
        assertTrue(checkNotNull(ledger.visible(8999)).art)
        assertNull(ledger.visible(9000))
        ledger.reset()
        ledger.begin(step(12, 9001))
        assertEquals(9001L, ledger.visible(9001)?.start)
    }

    @Test fun expiredUnrelatedActionDoesNotSuppressTheParentResult() {
        for (failed in listOf(false, true)) {
            val ledger = ActionLedger()
            ledger.begin(step(1, 1))
            ledger.begin(step(2, 31_000, "run_agent"))
            ledger.begin(step(3, 31_250, "remote_control"))
            ledger.finish(3, 31_500, false)
            assertTrue(ledger.hasContinuation(checkNotNull(ledger.visible(32_000)), 32_000))
            assertEquals(2L, ledger.visible(34_000)?.id)
            ledger.finish(2, 35_000, failed)
            val result = checkNotNull(ledger.visible(35_100))
            assertEquals(35_000L, result.end)
            assertEquals(failed, result.failed)
            assertNull(ledger.visible(38_000))
        }
    }

    @Test fun reversingPageMidJumpPreservesTheCurrentScale() {
        val path = CompanionPath()
        path.pageChanged(2, 100L)
        assertEquals(94f, path.height(100L, false), .001f)
        assertEquals(70.5f, path.height(100L, true), .001f)
        val middle = path.height(280L, false)
        assertEquals(82.25f, middle, .001f)
        path.pageChanged(0, 280L)
        assertEquals(middle, path.height(280L, false), .001f)
        assertEquals(94f, path.height(280L, true), .001f)
        assertEquals(94f, path.height(640L, false), .001f)
    }

    @Test fun steppingBetweenPagesDuringAJumpDoesNotTeleport() {
        val path = CompanionPath()
        path.pageChanged(2, 100L)
        path.tick(425L,false,.3f,.6f,false)
        val x = path.x
        val y = path.y
        assertTrue(x in .30f..0.70f && y < .9f)
        path.pageChanged(0,425L)
        path.tick(425L,false,.3f,.6f,false)
        assertEquals(x,path.x,.0001f)
        assertEquals(y,path.y,.0001f)
        path.tick(1200L,false,.3f,.6f,false)
        assertEquals(.17f,path.x,.0001f)
    }

    @Test fun enteringFromEitherEdgeIsMonotonicAndEndsOnTheFloor() {
        for (right in listOf(false,true)) {
            val path = CompanionPath()
            path.enter(0L,right)
            assertTrue(if (right) path.x > 1f else path.x < 0f)
            for (ms in 0L..430L step 10) {
                val last = path.x
                path.tick(ms,false,.4f,.7f,false)
                assertTrue(if (right) path.x <= last else path.x >= last)
            }
            assertEquals(if(right) .84f else .16f, path.x,.0001f)
            assertEquals(.962f,path.y,.0001f)
        }
    }

    @Test fun climbingAndReplanningUseFiniteVisibleCoordinates() {
        for (ledge in listOf(-1f,.33f,2f,Float.NaN,Float.POSITIVE_INFINITY)) {
            val path = CompanionPath()
            var perched = false
            for (ms in 0L..24000L step 40L) {
                path.tick(ms,false,ledge,ledge,false)
                assertTrue(path.x in .06f..0.94f && path.y in .21f..0.97f)
                if (path.pose == PixelCast.Pose.PERCH) {
                    perched = true
                    val y = path.y
                    path.tick(ms,true,ledge,ledge,false)
                    assertEquals(y,path.y,.0001f)
                    break
                }
            }
            assertTrue(perched)
        }
    }

    @Test fun homeClimbClearsTheHintBeforeCrossingItsEdge() {
        val path = CompanionPath()
        val sides = mutableSetOf<Boolean>()
        for (ms in 0L..52000L step 16L) {
            path.tick(ms,false,if (path.x < .5f) .244f else .756f,.73f,false)
            if (path.pose == PixelCast.Pose.PERCH) sides += path.x < .5f
            if (path.y > .731f && path.y < .95f) {
                assertTrue("Hint covered at $ms", path.x < .197f || path.x > .803f)
            }
        }
        assertEquals(2, sides.size)
    }

    @Test fun stationWalkStaysOnTheApplicationsSideOfTheScreen() {
        val path = CompanionPath()
        path.pageChanged(2,0)
        for (ms in 0L..54000L step 32L) {
            path.tick(ms,ms in 7300L..10900L,.51f,.53f,false)
            assertTrue(path.x <= .55f)
        }
    }

    @Test fun settingsHelperLeavesRoomForTheLastRowAndItsChevron() {
        for (reduced in listOf(false, true)) {
            val path = CompanionPath()
            path.pageChanged(2, 0)
            path.tick(500, true, .5f, .5f, reduced, settings = true)
            path.tick(1000, true, .5f, .5f, reduced, settings = true)
            assertTrue(path.x in .33f.. .38f)
            assertEquals(.962f, path.y, .001f)
        }
    }

    @Test fun artistGetsAnUnobstructedBoardEvenWhenAliceStartedOnTheRight() {
        val path = CompanionPath()
        path.enter(0L,true)
        path.tick(500L,true,.32f,.74f,false)
        path.tick(980L,true,.32f,.74f,false)
        assertTrue(path.x > .5f)
        path.tick(990L,true,.32f,.74f,false,board=true)
        path.tick(1440L,true,.32f,.74f,false,board=true)
        assertTrue(path.x < .23f)
    }

    @Test fun voiceFramesShareTexturesWithoutLosingAHeadOrMouthPosition() {
        for (level in listOf(-1f, 0f, .19999f, .2f, .39999f, .4f, .6f, .8f, 1f, Float.NaN)) {
            val old = (level * 5).toInt().coerceIn(0, 3)
            for (pose in PixelCast.Pose.values()) {
                val frame = pose.voiceFrame(level)
                when (pose) {
                    PixelCast.Pose.SPEAK -> {
                        assertEquals(old > 0, frame > 0)
                        assertEquals(old / 2, frame / 2)
                    }
                    PixelCast.Pose.LISTEN -> assertEquals(old / 2, frame / 2)
                    else -> assertEquals(0, frame)
                }
            }
        }
        val levels = listOf(0f, .2f, .4f, .6f)
        assertEquals(listOf(0, 0, 2, 2), levels.map(PixelCast.Pose.LISTEN::voiceFrame))
        assertEquals(listOf(0, 1, 2, 2), levels.map(PixelCast.Pose.SPEAK::voiceFrame))
    }

    @Test fun spriteWakeupsDoNotSkipAnyBlinkOrPoseFrame() {
        for (pose in PixelCast.Pose.values()) {
            var t = 0L
            while (t < 32_000L) {
                val dt = pose.nextFrameIn(t)
                assertTrue(dt in 1L..pose.frameMs)
                for (offset in 1L until dt) {
                    assertEquals(t / pose.frameMs, (t + offset) / pose.frameMs)
                    assertEquals(pose.blinking(t), pose.blinking(t + offset))
                }
                t += dt
            }
        }
        assertEquals(270L, PixelCast.Pose.IDLE.nextFrameIn(0L))
        assertEquals(1L, PixelCast.Pose.IDLE.nextFrameIn(2639L))
        assertEquals(1L, PixelCast.Pose.IDLE.nextFrameIn(2740L))
    }

    @Test fun samplingTheLedgeAtReplanningMatchesSamplingItEveryFrame() {
        val reference = CompanionPath()
        val optimized = CompanionPath()
        for (now in 0L..70_000L step 17L) {
            if (now == 15300L || now == 36550L) {
                val page = if (now == 15300L) 2 else 0
                reference.pageChanged(page, now)
                optimized.pageChanged(page, now)
            }
            val busy = now in 5580L..7100L || now in 41700L..44600L
            val sample = !busy && optimized.remainingMs(now) == 0L
            val x = if (reference.x < .5f) .235f else .765f
            reference.tick(now, busy, x, .71f, false)
            optimized.tick(now, busy, if (sample) x else .43f, if (sample) .71f else .82f, false)
            assertEquals(reference.x, optimized.x, .0001f)
            assertEquals(reference.y, optimized.y, .0001f)
            assertEquals(reference.pose, optimized.pose)
        }
    }

    @Test fun motionReductionCancelsAnInProgressPageTransition() {
        val path = CompanionPath()
        path.pageChanged(2,100L)
        path.tick(380L,false,.4f,.7f,false)
        path.tick(400L,false,.4f,.7f,true)
        val still = path.x
        assertEquals(PixelCast.Pose.IDLE,path.pose)
        path.tick(450L,false,.4f,.7f,false)
        assertEquals(still,path.x,.0001f)
        assertEquals(.962f,path.y,.0001f)
    }
}
