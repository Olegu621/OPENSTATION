package com.openstation.launcher

import android.view.KeyEvent.*
import com.openstation.launcher.SaverKeys.Action.*
import org.junit.Assert.*
import org.junit.Test

class SaverKeysTest {
    private val keys = SaverKeys()

    @Test fun dismissingWithLongOkNeverOpensClockSettings() {
        for (key in listOf(KEYCODE_DPAD_CENTER, KEYCODE_ENTER, KEYCODE_BACK, KEYCODE_DPAD_UP, KEYCODE_DPAD_DOWN)) {
            assertEquals(DISMISS, keys.route(true, 5, key, ACTION_DOWN, 0))
            for (repeat in 1..12) assertEquals(CONSUME, keys.route(false, 5, key, ACTION_DOWN, repeat))
            assertEquals(CONSUME, keys.route(false, 5, key, ACTION_UP, 0))
            assertEquals(PASS, keys.route(false, 5, key, ACTION_DOWN, 0))
            assertEquals(PASS, keys.route(false, 5, key, ACTION_UP, 0))
        }
    }

    @Test fun differentRemoteAndMissingReleaseDoNotTrapInput() {
        assertEquals(DISMISS, keys.route(true, 5, KEYCODE_ENTER, ACTION_DOWN, 0))
        assertEquals(PASS, keys.route(false, 7, KEYCODE_ENTER, ACTION_DOWN, 0))
        assertEquals(PASS, keys.route(false, 7, KEYCODE_ENTER, ACTION_UP, 0))
        assertEquals(CONSUME, keys.route(false, 5, KEYCODE_ENTER, ACTION_DOWN, 1))
        assertEquals(PASS, keys.route(false, 5, KEYCODE_ENTER, ACTION_DOWN, 0))
        assertEquals(PASS, keys.route(false, 5, KEYCODE_ENTER, ACTION_UP, 0))
    }

    @Test fun aLongPressStepsOnlyOnceAndChordsDoNotLeak() {
        assertEquals(PREVIOUS, keys.route(true, -1, KEYCODE_DPAD_LEFT, ACTION_DOWN, 0))
        assertEquals(CONSUME, keys.route(true, -1, KEYCODE_DPAD_LEFT, ACTION_DOWN, 1))
        assertEquals(NEXT, keys.route(true, -1, KEYCODE_DPAD_RIGHT, ACTION_DOWN, 0))
        assertEquals(DISMISS, keys.route(true, -1, KEYCODE_BACK, ACTION_DOWN, 0))
        for (key in listOf(KEYCODE_DPAD_RIGHT, KEYCODE_DPAD_LEFT, KEYCODE_BACK))
            assertEquals(CONSUME, keys.route(false, -1, key, ACTION_UP, 0))
    }

    @Test fun volumeAndPlaybackStayAvailable() {
        for (key in listOf(KEYCODE_VOLUME_UP, KEYCODE_VOLUME_MUTE, KEYCODE_MEDIA_PLAY_PAUSE, KEYCODE_MEDIA_NEXT)) {
            assertEquals(PASS, keys.route(true, 4, key, ACTION_DOWN, 0))
            assertEquals(PASS, keys.route(true, 4, key, ACTION_DOWN, 1))
            assertEquals(PASS, keys.route(true, 4, key, ACTION_UP, 0))
        }
    }

    @Test fun steppingHandlesExtremeDeltasWithoutWrappingAndroidInt() {
        val scenes = ScreensaverScenes.SCENES
        for ((i, scene) in scenes.withIndex()) {
            for (delta in listOf(Int.MAX_VALUE, Int.MIN_VALUE, -1, 0, 1)) {
                val expected = Math.floorMod(i.toLong() + delta, scenes.size.toLong()).toInt()
                assertEquals(scenes[expected], ScreensaverScenes.stepVisualScene(scene.id, delta))
            }
        }
    }
}
