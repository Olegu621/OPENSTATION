package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class HomeDockPolicyTest {
    @Test fun walkAcrossBottomDockWithoutCoveringIconsOrCaption() {
        val floor = 540f * .962f
        for (x in 0..960) {
            val y = HomeDockPolicy.feet(x.toFloat(), floor, 212f, 80f, 34f)
            assertEquals(y, HomeDockPolicy.feet(960f - x, floor, 212f, 80f, 34f), .001f)
            if (x in 234..726) assertTrue(y <= 419f)
            if (x < 145 || x > 815) assertEquals(floor, y, .001f)
            assertEquals(330f, HomeDockPolicy.feet(x.toFloat(), 330f, 212f, 80f, 0f), .001f)
        }
        assertEquals(453f, HomeDockPolicy.feet(480f, floor, 212f, 80f, 0f), .001f)
        assertEquals(floor, HomeDockPolicy.feet(480f, floor, 0f, 80f, 0f), .001f)
    }
    @Test fun emptyOrStaleSelectionLeavesNoDock() {
        assertTrue(HomeDockPolicy.visible(listOf("browser"), emptySet()).isEmpty())
        assertTrue(HomeDockPolicy.visible(emptyList(), setOf("music")).isEmpty())
        assertNull(HomeDockPolicy.toggle(emptySet(), "unknown", listOf("browser")))
    }

    @Test fun usesGridOrderAndIgnoresMissingAndRepeatedPackages() {
        val pinned = linkedSetOf("tv", "browser", "video", "stale")
        val grid = listOf("video", "browser", "other", "browser", "tv")
        assertEquals(listOf("video", "browser", "tv"), HomeDockPolicy.visible(grid, pinned))
        assertEquals(listOf("browser", "tv", "video"), HomeDockPolicy.visible(grid.drop(1) + "video", pinned))
        assertEquals(setOf("tv", "video"), HomeDockPolicy.toggle(pinned, "browser", grid))
        assertEquals(4, pinned.size)
    }

    @Test fun aFullDockNeverSilentlyReplacesAnApp() {
        val grid = (1..7).map { "app.$it" }
        val full = grid.take(6).toSet()
        assertNull(HomeDockPolicy.toggle(full, grid.last(), grid))
        val smaller = HomeDockPolicy.toggle(full, grid[2], grid)!!
        assertFalse(grid[2] in smaller)
        assertEquals(smaller + grid.last(), HomeDockPolicy.toggle(smaller, grid.last(), grid))
        assertEquals(full, HomeDockPolicy.visible(grid, grid.toSet()).toSet())
    }

    @Test fun refreshPreservesFocusOrFindsTheNearestApp() {
        val grid = listOf("browser", "tv", "video")
        assertEquals(0, HomeDockPolicy.restore(null, 0, grid))
        assertEquals(0, HomeDockPolicy.restore("browser", 2, grid))
        assertEquals(1, HomeDockPolicy.restore("removed", 1, grid))
        assertEquals(2, HomeDockPolicy.restore("removed", 3, grid))
        assertEquals(0, HomeDockPolicy.restore(null, -1, grid))
        assertEquals(-1, HomeDockPolicy.restore("removed", 0, emptyList()))
    }

    @Test fun aliceWalksAcrossFavoritesAndCanClimbAfterRemoval() {
        val path = CompanionPath()
        val seen = mutableSetOf<PixelCast.Pose>()
        for (now in 0L..40_000L step 40L) {
            path.tick(now, false, .24f, .73f, false, groundPatrol = true)
            assertEquals(.962f, path.y, .001f)
            seen.add(path.pose)
        }
        assertTrue(PixelCast.Pose.WALK in seen)
        assertTrue(PixelCast.Pose.WAVE in seen)
        assertFalse(PixelCast.Pose.CLIMB in seen)
        for (now in 40_040L..80_000L step 40L) {
            path.tick(now, false, .24f, .73f, false)
            seen.add(path.pose)
        }
        assertTrue(PixelCast.Pose.CLIMB in seen)
    }

    @Test fun pinningWhilePerchedReturnsAliceToTheFloor() {
        val path = CompanionPath()
        var now = 0L
        while (now < 20_000L && path.pose != PixelCast.Pose.PERCH) {
            path.tick(now, false, .24f, .73f, false)
            now += 40
        }
        assertEquals(PixelCast.Pose.PERCH, path.pose)
        path.tick(now, false, .24f, .73f, false, groundPatrol = true)
        assertEquals(PixelCast.Pose.JUMP, path.pose)
        path.tick(now + 740, false, .24f, .73f, false, groundPatrol = true)
        assertEquals(.962f, path.y, .001f)
    }
}
