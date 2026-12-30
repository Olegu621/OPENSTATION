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

    private fun hasPlayback(snap: YmPlayerSnapshot) = snap.playing || snap.paused || snap.buffering

    // The local Yandex engine reports its queue type ("my_wave", "search",
    // playlist IDs, etc.). A queue is not an independently routable provider.
    internal fun playbackProvider(source: String): String {
        val provider = normalizeProvider(source)
        return when (provider) {
            "radio", "soundcloud", "tidal", "qobuz", "navidrome", "spotify", "external" -> provider
            else -> if (provider.startsWith("plugin:")) provider else "yandex"
        }
    }

    // Mirrors playback.rs. Track IDs and credentials never leave the VM.
    private fun flags(s: YmPlayerSnapshot?, preferred: String, local: Boolean = false): Int {
        if (s == null) return 0
        val source = if (local) playbackProvider(s.sourceType) else normalizeProvider(s.sourceType)
        var result = when {
            local -> 0
            source == "spotify" -> 16
            source == "external" -> 32
            source.startsWith("plugin:") -> 48
            else -> return 0
        }
        if (s.playing || s.buffering) result = result or 1
        if (s.paused) result = result or 2
        if (s.currentTrack != null) result = result or 4
        if (source == preferred) result = result or 8
        return result
    }

    // STOP retains the queue for the player, but the screensaver should go idle.
    fun screensaverTrack(snap: YmPlayerSnapshot): YmTrack? =
        snap.currentTrack?.takeIf { hasPlayback(snap) }

    fun playbackLabel(snap: YmPlayerSnapshot): String = when {
        snap.buffering -> "ЗАГРУЗКА"
        snap.playing -> "СЕЙЧАС ИГРАЕТ"
        snap.paused -> "НА ПАУЗЕ"
        snap.lastError.isNotBlank() -> "ОШИБКА ВОСПРОИЗВЕДЕНИЯ"
        else -> "ОСТАНОВЛЕНО"
    }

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
        externalUpdatedMs: Long = 0L,
        native: Boolean = NativeNavigation.enabled
    ): YmPlayerSnapshot? {
        val pref = normalizeProvider(preferredProvider)
        if (native) {
            return when (NativeNavigation.remoteSource(flags(spotifySnap, pref), flags(externalSnap, pref),
                spotifyUpdatedMs, externalUpdatedMs)) {
                1 -> spotifySnap
                2 -> externalSnap
                else -> null
            }
        }
        val spActive = spotifySnap?.takeIf {
            isRemoteDaemonSource(it.sourceType) && hasPlayback(it)
        }
        val extActive = externalSnap?.takeIf {
            isRemoteDaemonSource(it.sourceType) && hasPlayback(it)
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
        if (pref == normalizeProvider(spActive.sourceType)) return spActive
        if (pref == normalizeProvider(extActive.sourceType)) return extActive
        return if (externalUpdatedMs > spotifyUpdatedMs) extActive else spActive
    }

    fun resolveSnapshot(
        localSnap: YmPlayerSnapshot,
        daemonSnap: YmPlayerSnapshot?,
        preferredProvider: String,
        spotifyLinked: Boolean,
        native: Boolean = NativeNavigation.enabled
    ): YmPlayerSnapshot {
        val pref = normalizeProvider(preferredProvider)
        val spLinked = spotifyLinked || (daemonSnap?.spotifyLinked == true)
        val localProv = playbackProvider(localSnap.sourceType)
        val owner = if (native) {
            NativeNavigation.displaySource(flags(localSnap, pref, local = true), flags(daemonSnap, pref))
        } else {
            val paused = localSnap.paused && localSnap.currentTrack != null
            val remote = daemonSnap?.takeIf { isRemoteDaemonSource(it.sourceType) }
            val type = normalizeProvider(remote?.sourceType)
            val pausedRemote = remote?.paused == true && remote.currentTrack != null && when (type) {
                "spotify" -> pref == type || !paused
                "external" -> !paused || localProv != pref
                else -> pref == type || !paused || localProv != pref
            }
            when {
                localSnap.playing || localSnap.buffering -> 1
                remote != null && (remote.playing || remote.buffering || pausedRemote) -> 2
                paused && localProv == pref -> 1
                else -> 0
            }
        }
        if (owner == 1) return if (localSnap.spotifyLinked == spLinked) localSnap else localSnap.copy(spotifyLinked = spLinked)
        if (owner == 2 && daemonSnap != null) {
            return if (daemonSnap.account == localSnap.account && daemonSnap.spotifyLinked == spLinked) daemonSnap
                else daemonSnap.copy(account = localSnap.account, spotifyLinked = spLinked)
        }

        // An idle source may still have a queue. Only the pinned player owns it.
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
        if (hasPlayback(displayedSnap) && displayedSnap.sourceType.isNotBlank() && displayedSnap.sourceType != "idle") {
            // Preserve the queue identifier on the existing transport. The local
            // Yandex player accepts all of its own queue identifiers here.
            return normalizeProvider(displayedSnap.sourceType)
        }
        return normalizeProvider(preferredProvider)
    }
}
