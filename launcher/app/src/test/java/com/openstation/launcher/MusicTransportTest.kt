package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class MusicTransportTest {
    private val sources = listOf("", "radio", "spotify", "tidal", "qobuz", "navidrome", "soundcloud",
        "external", "plugin:one", "plugin:two", "yandex", "my_wave", "track", "playlist", "missing", "plugin:")
    private val actions = listOf("PLAY", "TOGGLE", "PLAY_PAUSE", "NEXT", "PREV", "STOP", "PAUSE", "LIKE",
        "DISLIKE", "REPEAT", "UNLIKE", "SEEK_TO", "SEEK_BY", "PLAY_CHART", "PLAY_MY_WAVE", "SHUFFLE", "INVALID")

    @Test fun explicitProvidersOverrideThePinnedServiceWithoutRepinningIt() {
        val radio = MusicActionRouting.route("PLAY", "radio", "my_wave", "yandex", "my_wave")
        assertEquals(MusicActionRouting.Route("radio", "play"), radio)
        assertEquals(MusicActionRouting.Route("yandex"),
            MusicActionRouting.route("PLAY", "", "", "yandex", ""))
        assertEquals(MusicActionRouting.Route("plugin:two"),
            MusicActionRouting.route("next", "plugin:two", "plugin:one", "spotify", ""))
        assertEquals(MusicActionRouting.Route("navidrome", "play_wave"),
            MusicActionRouting.route("PLAY", "", "", "navidrome", ""))
        assertEquals(MusicActionRouting.Route("tidal", "next"),
            MusicActionRouting.route("NEXT", "Tidal", "Qobuz", "yandex", "qobuz"))
    }

    @Test fun unsupportedCommandsCannotTouchYandexOrStartAnotherStream() {
        for (provider in listOf("qobuz", "tidal", "navidrome", "radio", "soundcloud", "spotify", "plugin:one")) {
            for (action in listOf("STOP", "PAUSE", "DISLIKE", "LIKE", "REPEAT", "SEEK_TO", "SHUFFLE")) {
                assertNull(MusicActionRouting.route(action, "", "", provider, ""))
            }
        }
        for (target in listOf("external", "radio", "unknown", "plugin:", "plugin:../bad"))
            assertNull(MusicActionRouting.route("SEEK_BY", target, "yandex", "yandex", "yandex"))
        assertTrue(MusicActionRouting.otherLocalProviders("plugin:../bad").isEmpty())
        assertNull(MusicActionRouting.route("SHUFFLE", "", "tidal", "yandex", "tidal"))
        assertNull(MusicActionRouting.route("REPEAT", "", "radio", "yandex", "radio"))
        assertEquals("yandex", MusicActionRouting.route("PLAY_LIKED", "", "radio", "radio", "radio")?.provider)
    }

    @Test fun seekDoesNotWrapOrAcceptInvalidMillisecondValues() {
        assertEquals(36_000_000L, MusicActionRouting.streamSeekMs(true, -1, 1, Long.MAX_VALUE))
        assertEquals(0L, MusicActionRouting.streamSeekMs(true, -1, -1, Long.MIN_VALUE))
        assertNull(MusicActionRouting.streamSeekMs(false, -2, 1, 0))
        assertNull(MusicActionRouting.streamSeekMs(false, Long.MAX_VALUE, 1, 0))
        assertNull(MusicActionRouting.streamSeekMs(true, 0, 0, 12000))
    }

    @Test fun routeAndSeekMatchWithoutNativeLibrary() {
        if (!NativeNavigation.enabled) return
        val r = java.util.Random(6181L)
        fun source() = sources[r.nextInt(sources.size)]
        for (src in sources) {
            assertEquals(MusicActionRouting.otherLocalProviders(src, false), MusicActionRouting.otherLocalProviders(src, true))
        }
        val offsets = longArrayOf(Long.MIN_VALUE, Long.MAX_VALUE, -600, 600, 601, 0, 36000, -12, 4320)
        repeat(30_000) {
            val a = actions[r.nextInt(actions.size)]
            val request = source()
            val owner = source()
            val pref = source()
            val local = source()
            assertEquals(MusicActionRouting.route(a, request, owner, pref, local, false),
                MusicActionRouting.route(a, request, owner, pref, local, true))
            val pos = if (r.nextBoolean()) -1L else r.nextInt(50_000_000).toLong()
            val sec = offsets[r.nextInt(offsets.size)]
            val now = if (r.nextBoolean()) r.nextLong() else r.nextInt(36_000_000).toLong()
            val rel = r.nextBoolean()
            assertEquals(MusicActionRouting.streamSeekMs(rel, pos, sec, now, false),
                MusicActionRouting.streamSeekMs(rel, pos, sec, now, true))
        }
    }
}
