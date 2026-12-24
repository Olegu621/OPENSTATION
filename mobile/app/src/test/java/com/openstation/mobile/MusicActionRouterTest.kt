package com.openstation.mobile

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class MusicActionRouterTest {

    private fun music(
        sourceType: String = "my_wave",
        preferredProvider: String = "yandex",
        playing: Boolean = true,
        paused: Boolean = false,
        liked: Boolean = false,
        trackId: String = "",
        externalPackage: String = "",
    ) = StationMusic(
        sourceType = sourceType,
        sourceLabel = "Source",
        preferredProvider = preferredProvider,
        playing = playing,
        paused = paused,
        liked = liked,
        trackId = trackId,
        externalPackage = externalPackage,
    )

    @Test
    fun yandexUsesMusicCommand() {
        val plan = MusicActionRouter.plan("PLAY_PAUSE", music()) as MusicActionPlan.Post
        assertEquals("/api/music/command", plan.path)
        assertEquals("music_action", plan.body.getString("cmd"))
        assertEquals("PLAY_PAUSE", plan.body.getString("action"))
    }

    @Test
    fun activeRadioUsesRadioCommand() {
        val plan = MusicActionRouter.plan("PLAY_PAUSE", music(sourceType = "radio")) as MusicActionPlan.Post
        assertEquals("/api/radio/command", plan.path)
        assertEquals("toggle", plan.body.getString("action"))

        val next = MusicActionRouter.plan("NEXT", music(sourceType = "radio")) as MusicActionPlan.Post
        assertEquals("next", next.body.getString("action"))
    }

    @Test
    fun radioLikeIsFavoriteToggle() {
        val plan = MusicActionRouter.plan("LIKE", music(sourceType = "radio", trackId = "radio:ru_vanya"))
        assertTrue(plan is MusicActionPlan.ToggleRadioFavorite)
        assertEquals("radio:ru_vanya", (plan as MusicActionPlan.ToggleRadioFavorite).trackId)
    }

    @Test
    fun soundCloudLikeCarriesTrackId() {
        val plan = MusicActionRouter.plan(
            "LIKE",
            music(sourceType = "soundcloud", liked = false, trackId = "sc:42"),
        ) as MusicActionPlan.Post
        assertEquals("/api/music/soundcloud/command", plan.path)
        assertEquals("like", plan.body.getString("action"))
        assertEquals("sc:42", plan.body.getString("trackId"))
    }

    @Test
    fun soundCloudPausedUsesPlayPause() {
        val plan = MusicActionRouter.plan(
            "PLAY_PAUSE",
            music(sourceType = "soundcloud", playing = false, paused = true),
        ) as MusicActionPlan.Post
        assertEquals("play_pause", plan.body.getString("action"))
    }

    @Test
    fun spotifyActiveUsesMusicControlAndDislikesWhenLiked() {
        val plan = MusicActionRouter.plan(
            "LIKE",
            music(sourceType = "spotify", liked = true),
        ) as MusicActionPlan.Post
        assertEquals("/api/music/control", plan.path)
        assertEquals("dislike", plan.body.getString("action"))
        assertEquals("spotify", plan.body.getString("service"))
        assertTrue(plan.body.getBoolean("fromUi"))
    }

    @Test
    fun pluginPreferredStartsWithPlayMyWave() {
        val plan = MusicActionRouter.plan(
            "PLAY_PAUSE",
            music(sourceType = "idle", preferredProvider = "plugin:music", playing = false),
        ) as MusicActionPlan.Post
        assertEquals("/api/music/control", plan.path)
        assertEquals("play_my_wave", plan.body.getString("action"))
        assertEquals("plugin:music", plan.body.getString("service"))
    }

    @Test
    fun externalNextUsesExternalEndpointWithPackage() {
        val plan = MusicActionRouter.plan(
            "NEXT",
            music(sourceType = "external", externalPackage = "com.example.tvplayer"),
        ) as MusicActionPlan.Post
        assertEquals("/api/music/external/command", plan.path)
        assertEquals("next", plan.body.getString("action"))
        assertEquals("com.example.tvplayer", plan.body.getString("package"))
    }

    @Test
    fun externalLikeIsIgnored() {
        assertNull(MusicActionRouter.plan("LIKE", music(sourceType = "external")))
    }
}
