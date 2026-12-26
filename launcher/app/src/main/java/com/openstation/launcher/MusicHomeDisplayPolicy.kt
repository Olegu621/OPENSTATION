package com.openstation.launcher

import java.util.Locale

/**
 * Decides which music source/player the TV Launcher's left "Музыка" screen displays
 * and which backend receives transport commands:
 * - Active playback (Yandex / SoundCloud / Radio / Spotify / any third-party external player)
 *   always takes precedence so the user sees and controls whatever is currently playing.
 * - When idle (or when only a non-preferred player has an old paused track), the screen reflects
 *   the preferred music service selected in the Web UI (/api/music/provider).
 */
internal object MusicHomeDisplayPolicy {

    fun isRemoteDaemonSource(sourceType: String?): Boolean {
        val clean = sourceType?.trim()?.lowercase(Locale.ROOT).orEmpty()
        return clean == "spotify" || clean == "external" || clean.startsWith("plugin:")
    }

    fun normalizeProvider(raw: String?): String {
        val clean = raw?.trim()?.lowercase(Locale.ROOT).orEmpty()
        return when (clean) {
            "", "idle", "ym", "yandex_music", "yandex-music" -> "yandex"
            "yandex", "soundcloud", "spotify", "qobuz", "tidal", "radio", "external" -> clean
            else -> clean
        }
    }

    fun sourceLabel(provider: String): String = when (normalizeProvider(provider)) {
        "spotify" -> "Spotify"
        "soundcloud" -> "SoundCloud"
        "qobuz" -> "Qobuz"
        "tidal" -> "Tidal"
        "radio" -> "Интернет-радио"
        "yandex" -> "Яндекс Музыка"
        "external" -> "Плеер"
        else -> provider.removePrefix("plugin:").replaceFirstChar { it.uppercase(Locale.getDefault()) }
    }

    fun idleTitle(provider: String): String = when (normalizeProvider(provider)) {
        "spotify" -> "Spotify — музыка на станции"
        "soundcloud" -> "SoundCloud — поток и тренды"
        "qobuz" -> "Qobuz — Hi-Res FLAC на станции"
        "tidal" -> "Tidal — FLAC и Lossless на станции"
        "radio" -> "Интернет-радио — прямой эфир"
        "yandex" -> "Моя волна — поток музыки"
        else -> "${sourceLabel(provider)} — музыка на станции"
    }

    fun idleSubtitle(provider: String, assistantName: String): String = when (normalizeProvider(provider)) {
        "spotify" -> "Выберите «${StationCapabilities.editionName}» в Spotify на телефоне или нажмите «Полный плеер»"
        "soundcloud" -> "Скажите «$assistantName, включи музыку» или выберите подборку ниже"
        "qobuz" -> "Войдите в Qobuz в полном плеере или веб-панели — поток в FLAC"
        "tidal" -> "Войдите в Tidal в полном плеере или веб-панели — поток в Lossless"
        "radio" -> "Выберите станцию ниже или скажите «$assistantName, включи радио»"
        "yandex" -> "Скажите «$assistantName, включи музыку» или выберите подборку ниже"
        else -> "Скажите «$assistantName, включи музыку» или выберите действие ниже"
    }

    fun selectDaemonSnapshot(
        spotifySnap: YmPlayerSnapshot?,
        externalSnap: YmPlayerSnapshot?,
        preferredProvider: String,
        spotifyUpdatedMs: Long = 0L,
        externalUpdatedMs: Long = 0L
    ): YmPlayerSnapshot? {
        val spActive = spotifySnap?.takeIf {
            isRemoteDaemonSource(it.sourceType) && (it.playing || it.paused || it.buffering)
        }
        val extActive = externalSnap?.takeIf {
            isRemoteDaemonSource(it.sourceType) && (it.playing || it.paused || it.buffering)
        }
        if (spActive == null) return extActive
        if (extActive == null) return spActive
        val spPlaying = spActive.playing || spActive.buffering
        val extPlaying = extActive.playing || extActive.buffering
        if (spPlaying && !extPlaying) return spActive
        if (extPlaying && !spPlaying) return extActive
        if (spPlaying && extPlaying) {
            return if (externalUpdatedMs > spotifyUpdatedMs) extActive else spActive
        }
        val pref = normalizeProvider(preferredProvider)
        if (pref == "spotify") return spActive
        if (pref == normalizeProvider(extActive.sourceType)) return extActive
        return if (externalUpdatedMs > spotifyUpdatedMs) extActive else spActive
    }

    fun resolveSnapshot(
        localSnap: YmPlayerSnapshot,
        daemonSnap: YmPlayerSnapshot?,
        preferredProvider: String,
        spotifyLinked: Boolean
    ): YmPlayerSnapshot {
        val pref = normalizeProvider(preferredProvider)
        val spLinked = spotifyLinked || (daemonSnap?.spotifyLinked == true)

        // 1. Active local Android playback (Yandex / SoundCloud / Radio) always wins.
        if (localSnap.playing || localSnap.buffering) {
            return localSnap.copy(spotifyLinked = spLinked)
        }

        // 2. Active daemon-tracked playback (Spotify Connect/TV or any third-party external player)
        //    always wins over paused local players.
        val remoteSource = daemonSnap != null && isRemoteDaemonSource(daemonSnap.sourceType)
        if (remoteSource && (daemonSnap!!.playing || daemonSnap.buffering)) {
            return daemonSnap.copy(
                account = localSnap.account,
                spotifyLinked = spLinked
            )
        }

        // 3. Paused remote player (Spotify, plugin:*, or third-party app) with track metadata:
        //    - Paused Spotify wins when preferred is Spotify or local has no paused track.
        //    - Paused external/plugin player wins when local has no paused track (or local is not preferred).
        val localHasPausedTrack = localSnap.paused && localSnap.currentTrack != null
        val localProv = normalizeProvider(localSnap.sourceType)
        val remoteHasPausedTrack = remoteSource && daemonSnap!!.paused && daemonSnap.currentTrack != null
        if (remoteHasPausedTrack) {
            val remoteType = normalizeProvider(daemonSnap!!.sourceType)
            val preferRemote = (remoteType == "spotify" && (pref == "spotify" || !localHasPausedTrack)) ||
                (remoteType == "external" && (!localHasPausedTrack || localProv != pref)) ||
                (remoteType.startsWith("plugin:") && (pref == remoteType || !localHasPausedTrack || localProv != pref))
            if (preferRemote) {
                return daemonSnap.copy(
                    account = localSnap.account,
                    spotifyLinked = spLinked
                )
            }
        }

        // 4. Paused local player with a track is kept when it matches the user's preferred provider.
        if (localHasPausedTrack && localProv == pref) {
            return localSnap.copy(spotifyLinked = spLinked)
        }

        // 5. Idle / switched preferred provider -> show clean screen for preferredProvider.
        if (pref == "yandex") {
            return if (localProv == "yandex") {
                localSnap.copy(sourceType = "yandex", sourceLabel = sourceLabel("yandex"), spotifyLinked = spLinked)
            } else {
                YmPlayerSnapshot(
                    sourceType = "yandex",
                    sourceLabel = sourceLabel("yandex"),
                    account = localSnap.account,
                    spotifyLinked = spLinked
                )
            }
        }
        return YmPlayerSnapshot(
            sourceType = pref,
            sourceLabel = sourceLabel(pref),
            account = localSnap.account,
            spotifyLinked = spLinked
        )
    }

    /**
     * Resolves which backend service ID should handle a transport button press
     * (PLAY_PAUSE, NEXT, PREV, LIKE) so Spotify and external players stay playing
     * instead of falling back to Yandex Music.
     */
    fun resolveTransportService(
        displayedSnap: YmPlayerSnapshot,
        preferredProvider: String
    ): String {
        val active = displayedSnap.playing || displayedSnap.paused || displayedSnap.buffering
        if (active && displayedSnap.sourceType.isNotBlank() && displayedSnap.sourceType != "idle") {
            return normalizeProvider(displayedSnap.sourceType)
        }
        return normalizeProvider(preferredProvider)
    }
}
