package com.openstation.launcher

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.media.MediaMetadata
import android.media.MediaPlayer
import android.media.session.MediaSession
import android.media.session.PlaybackState
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import android.util.Log
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicLong

class YandexMusicPlayer(private val context: Context) {

    // One instance per queue selection, shared by every decoder attempt for it.
    // A prepared decoder is not necessarily a new listen for the radio API.
    internal class TrackPlayback {
        var positionMs = 0L
            private set
        private var started = false
        private var seekingToMs: Long? = null
        val seeking: Boolean get() = seekingToMs != null

        fun observe(position: Long) {
            // Until the seek callback, even a positive sample may be from the old position.
            if (!seeking && position > 0) positionMs = position
        }

        // Android does not identify which seek just completed. Keep one in flight
        // and coalesce repeated remote presses into the latest requested position.
        fun seek(position: Long, dispatch: ((Int) -> Unit)? = null) {
            val target = position.coerceIn(0L, Int.MAX_VALUE.toLong())
            if (dispatch != null && !seeking) {
                dispatch(target.toInt())
                seekingToMs = target
            }
            positionMs = target
        }

        fun seekCompleted(dispatch: (Int) -> Unit) {
            val completed = seekingToMs ?: return
            seekingToMs = null
            if (completed != positionMs) seek(positionMs, dispatch)
        }

        fun detachDecoder() {
            // The new decoder must issue its own seek to the retained target.
            seekingToMs = null
        }

        fun markStarted(): Boolean {
            if (started) return false
            started = true
            return true
        }
    }

    companion object {
        private const val TRANSIENT_RESUME_WINDOW_MS = 3 * 60_000L
        private const val TAG = "YmNativePlayer"
        const val ACTION_MUSIC_STATE = "com.openstation.launcher.MUSIC_STATE"
        const val EXTRA_SNAPSHOT_JSON = "snapshot_json"

        internal fun shuffleQueuePreservingAnchor(
            tracks: List<YmTrack>,
            anchorIndex: Int
        ): Pair<List<YmTrack>, Int> {
            if (tracks.size <= 1) return tracks.toList() to (if (tracks.isEmpty()) -1 else 0)
            if (anchorIndex in tracks.indices) {
                val anchor = tracks[anchorIndex]
                val rest = ArrayList<YmTrack>(tracks.size - 1)
                for (i in tracks.indices) if (i != anchorIndex) rest.add(tracks[i])
                rest.shuffle()
                val out = ArrayList<YmTrack>(tracks.size)
                out.add(anchor)
                out.addAll(rest)
                return out to 0
            }
            val copy = tracks.toMutableList()
            copy.shuffle()
            return copy to 0
        }

        internal fun newWaveTracks(queue: List<YmTrack>, index: Int, batch: List<YmTrack>): List<YmTrack> {
            val seen = queue.subList(index.coerceIn(0, queue.size), queue.size).mapTo(HashSet()) { it.id }
            return batch.filter { seen.add(it.id) }
        }

        internal fun restoreQueuePreservingTrack(
            unshuffled: List<YmTrack>,
            currentQueue: List<YmTrack>,
            currentTrackId: String?
        ): Pair<List<YmTrack>, Int> {
            val likedMap = HashMap<String, Boolean>(currentQueue.size)
            for (t in currentQueue) likedMap[t.id] = t.liked
            val out = ArrayList<YmTrack>(unshuffled.size)
            for (t in unshuffled) {
                val l = likedMap[t.id]
                out.add(if (l != null && l != t.liked) t.copy(liked = l) else t)
            }
            val idx = if (!currentTrackId.isNullOrEmpty()) out.indexOfFirst { it.id == currentTrackId } else -1
            return out to idx
        }
    }

    val api = YandexMusicApi(context)
    private val proxyServer = AesCtrProxyServer()
    private val audioManager = context.getSystemService(AudioManager::class.java)
    private val mainHandler = Handler(Looper.getMainLooper())
    private val fkCensor = FkCensorManager(context, api::fetchMetadata).also { api.fk = it }
    private val fkPlugin = FkCensorPlugin(::fkCommand)
    internal fun fkCommand(op: String): JSONObject {
        val result = fkCensor.command(op)
        if (op == "show" || op == "hide") emitSnapshot(forceDaemon = true)
        return result
    }
    private var replacementTimeout: Runnable? = null
    private var currentPlayback = TrackPlayback()
    private val worker = Executors.newSingleThreadExecutor()
    private val netPool = Executors.newCachedThreadPool()
    private val daemonPushPool = Executors.newSingleThreadExecutor()

    private val lock = Any()
    private var mediaPlayer: MediaPlayer? = null
    private var mediaSession: MediaSession? = null
    private var focusRequest: Any? = null

    @Volatile
    private var isPlaying = false
    fun isPlayingFast(): Boolean = isPlaying

    internal fun currentTrackId(): String = synchronized(lock) { currentTrack?.id.orEmpty() }
    private var isPaused = false
    private var isBuffering = false
    private var assistantDucked = false
    private var focusDucked = false
    private var pausedByTransientFocus = false
    // When the transient loss began: a resume is only automatic right after a short interruption
    // (a notification, a dialog); hours later it would look like music starting by itself.
    private var transientLossAtMs = 0L

    private var sourceType = "idle"
    private var ymRequestId = 0L
    private var sourceLabel = "Яндекс Музыка"
    private var waveMood = "any"
    private var waveSeeds: List<String> = listOf("user:onyourwave")
    private var rotorSessionId = ""
    private var radioStartedSent = false
    private var refillSession: String? = null
    private val waveHistory = WaveHistory()
    private val musicPrefs by lazy { context.getSharedPreferences("music_tv", Context.MODE_PRIVATE) }
    internal var repeatWindow: Int
        get() = musicPrefs.getInt(WaveRepeatFilter.KEY, WaveRepeatFilter.DEFAULT)
            .takeIf { it in WaveRepeatFilter.windows } ?: WaveRepeatFilter.DEFAULT
        set(value) {
            require(value in WaveRepeatFilter.windows)
            musicPrefs.edit().putInt(WaveRepeatFilter.KEY, value).apply()
        }
    internal var alwaysShuffle: Boolean
        get() = musicPrefs.getBoolean("always_shuffle", false)
        set(value) {
            musicPrefs.edit().putBoolean("always_shuffle", value).apply()
        }

    private fun waveCandidates(batch: YmRotorBatch, tail: List<YmTrack>, starting: Boolean): List<YmTrack> {
        val window = repeatWindow
        if (window == 0) return if (starting) batch.tracks else newWaveTracks(tail, 0, batch.tracks)
        val filter = synchronized(lock) { waveHistory.snapshot(window) }
        return filter.select(tail, batch.tracks) { excluded ->
            if (released || yieldedToExternal) return@select emptyList()
            try {
                api.nextWaveTracks(batch.sessionId, excluded).tracks
            } catch (e: Exception) {
                Log.w(TAG, "Wave retry failed: " + e.javaClass.simpleName)
                emptyList()
            }
        }
    }
    private var consecutivePlaybackErrors = 0
    private val pendingFeedbacks = ArrayList<JSONObject>()

    private val queue = ArrayList<YmTrack>()
    private val unshuffledQueue = ArrayList<YmTrack>()
    private var shuffleEnabled = musicPrefs.getBoolean("always_shuffle", false)
    private var repeatMode = "off" // "off", "all", "track"
    private var currentIndex = -1
    private var currentTrack: YmTrack? = null
    private var currentTrackStartElapsed = 0L
    private var currentCodecLabel = ""
    private var currentAccount = api.getCachedAccount()
    private var lastError = ""
    private var lastReportedDurMs = 0L

    private val playTokenGen = AtomicLong(0L)
    private val snapshotSeq = AtomicLong(1L)
    private var lastDaemonPushMs = 0L
    private var lastTickerTrackId = ""
    private var savedPausedPosMs = 0L
    private var savedPausedTrackId = ""
    @Volatile private var released = false
    @Volatile
    private var yieldedToExternal = false
    private var sessionDeactivatedByFocusLoss = false
    @Volatile
    var onActivationRequested: (() -> Unit)? = null

    private val progressTicker = object : Runnable {
        override fun run() {
            if (released) return
            val playingNow = synchronized(lock) { isPlaying && !isPaused }
            if (playingNow) {
                emitSnapshot(forceDaemon = false)
                mainHandler.postDelayed(this, 1000L)
            }
        }
    }

    private val pauseReleaseRunnable = Runnable {
        if (released) return@Runnable
        submitWorker {
            val releasedIdle = synchronized(lock) {
                val mp = mediaPlayer
                if (mp != null && isPaused && !isPlaying && !isBuffering) {
                    savedPausedPosMs = positionLocked()
                    savedPausedTrackId = currentTrack?.id ?: ""
                    releaseMediaPlayerLocked()
                    if (!pausedByTransientFocus) abandonFocusLocked()
                    updateMediaSessionLocked()
                    true
                } else {
                    false
                }
            }
            if (releasedIdle) {
                Log.i(TAG, "Released idle paused MediaPlayer to cool audio HAL (savedPos=${savedPausedPosMs}ms)")
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    private fun schedulePauseRelease() {
        mainHandler.removeCallbacks(pauseReleaseRunnable)
        if (!released) {
            mainHandler.postDelayed(pauseReleaseRunnable, 25_000L)
        }
    }

    private fun cancelPauseRelease() {
        mainHandler.removeCallbacks(pauseReleaseRunnable)
    }

    private fun submitWorker(task: () -> Unit) {
        if (released) return
        try {
            worker.submit(Runnable { task() })
        } catch (_: RejectedExecutionException) {
        }
    }

    private fun submitNet(task: () -> Unit) {
        if (released) return
        try {
            netPool.submit(Runnable { task() })
        } catch (_: RejectedExecutionException) {
        }
    }

    init {
        setupMediaSession()
        fkPlugin.start()
        submitNet {
            if (api.hasToken()) {
                try {
                    val acct = api.refreshAccount()
                    synchronized(lock) { currentAccount = acct }
                } catch (t: Throwable) {
                    Log.w(TAG, "Initial account refresh failed: ${t.message}")
                }
            }
            publishAccountOrSnapshot()
        }
    }

    fun release() {
        released = true
        fkPlugin.close()
        fkCensor.close()
        playTokenGen.incrementAndGet()
        mainHandler.removeCallbacks(progressTicker)
        mainHandler.removeCallbacks(pauseReleaseRunnable)
        synchronized(lock) {
            savedPausedPosMs = 0L
            savedPausedTrackId = ""
            releaseMediaPlayerLocked()
            abandonFocusLocked()
        }
        try {
            mediaSession?.isActive = false
            mediaSession?.release()
        } catch (_: Throwable) {}
        proxyServer.stop()
        worker.shutdownNow()
        netPool.shutdownNow()
        daemonPushPool.shutdownNow()
    }

    // Both the TV and Android media session must retain the last position
    // while a replacement decoder prepares or reports a transient zero.
    private fun positionLocked(): Long {
        if (!isPlaying && !isPaused && !isBuffering) return 0L
        val mp = mediaPlayer
        if (!isBuffering && mp != null) {
            if (currentPlayback.seeking) return currentPlayback.positionMs
            val position = try { mp.currentPosition.toLong() } catch (_: Throwable) { 0L }
            if (isPlaying) currentPlayback.observe(position)
            if (position > 0) return position
        }
        return when {
            isPlaying -> currentPlayback.positionMs
            currentTrack?.id == savedPausedTrackId -> savedPausedPosMs
            else -> 0L
        }
    }

    fun getSnapshot(): YmPlayerSnapshot {
        synchronized(lock) {
            val pos = positionLocked()
            val dur = try {
                val mp = mediaPlayer
                val d = if (mp != null && (isPlaying || isPaused) && !isBuffering) mp.duration.toLong() else 0L
                if (d > 0L) d else (currentTrack?.durationMs ?: lastReportedDurMs)
            } catch (_: Throwable) { currentTrack?.durationMs ?: 0L }
            if (dur > 0L) lastReportedDurMs = dur

            val startIdx = currentIndex.coerceIn(0, queue.size)
            val preview = queue.subList(startIdx, minOf(queue.size, startIdx + 15)).toList()
            return YmPlayerSnapshot(
                playing = isPlaying && !isPaused,
                paused = isPaused,
                buffering = isBuffering,
                ducked = assistantDucked,
                sourceType = sourceType,
                sourceLabel = sourceLabel,
                waveMood = waveMood,
                quality = api.getPreferredQuality(),
                codecLabel = if (currentCodecLabel == "F_ckCensor" && !fkCensor.showBadge) "" else currentCodecLabel,
                currentTrack = currentTrack,
                positionMs = pos.coerceAtLeast(0L),
                durationMs = dur.coerceAtLeast(0L),
                queueSize = queue.size,
                currentIndex = currentIndex,
                shuffle = shuffleEnabled,
                alwaysShuffle = alwaysShuffle,
                repeatMode = repeatMode,
                queuePreview = preview,
                account = currentAccount,
                lastError = lastError,
                seq = snapshotSeq.get(),
                ymRequestId = ymRequestId
            )
        }
    }

    private fun setupMediaSession() {
        try {
            val ms = MediaSession(context, "OpenStationMusic")
            ms.setCallback(object : MediaSession.Callback() {
                override fun onPlay() { play() }
                override fun onPause() { pause() }
                override fun onSkipToNext() { next() }
                override fun onSkipToPrevious() { prev() }
                override fun onFastForward() { next() }
                override fun onRewind() { prev() }
                override fun onStop() { stop() }
                override fun onSeekTo(pos: Long) { seekTo(pos) }
            }, mainHandler)
            ms.setFlags(
                MediaSession.FLAG_HANDLES_MEDIA_BUTTONS or
                    MediaSession.FLAG_HANDLES_TRANSPORT_CONTROLS
            )
            mediaSession = ms
        } catch (t: Throwable) {
            Log.w(TAG, "MediaSession init failed: ${t.message}")
        }
    }

    private fun updateMediaSessionLocked(coverBmp: Bitmap? = null) {
        val ms = mediaSession ?: return
        try {
            val st = when {
                isBuffering -> PlaybackState.STATE_BUFFERING
                isPlaying && !isPaused -> PlaybackState.STATE_PLAYING
                isPaused -> PlaybackState.STATE_PAUSED
                else -> PlaybackState.STATE_STOPPED
            }
            val pos = positionLocked()
            val pb = PlaybackState.Builder()
                .setActions(
                    PlaybackState.ACTION_PLAY or
                        PlaybackState.ACTION_PAUSE or
                        PlaybackState.ACTION_PLAY_PAUSE or
                        PlaybackState.ACTION_SKIP_TO_NEXT or
                        PlaybackState.ACTION_SKIP_TO_PREVIOUS or
                        PlaybackState.ACTION_FAST_FORWARD or
                        PlaybackState.ACTION_REWIND or
                        PlaybackState.ACTION_STOP or
                        PlaybackState.ACTION_SEEK_TO
                )
                .setState(st, pos, if (st == PlaybackState.STATE_PLAYING) 1.0f else 0f)
                .build()
            ms.setPlaybackState(pb)
            ms.isActive = (!yieldedToExternal && !sessionDeactivatedByFocusLoss && st != PlaybackState.STATE_STOPPED)

            val tr = currentTrack
            if (tr != null) {
                val mb = MediaMetadata.Builder()
                    .putString(MediaMetadata.METADATA_KEY_TITLE, tr.title)
                    .putString(MediaMetadata.METADATA_KEY_ARTIST, tr.artists)
                    .putString(MediaMetadata.METADATA_KEY_ALBUM, tr.album)
                    .putLong(MediaMetadata.METADATA_KEY_DURATION, lastReportedDurMs.takeIf { it > 0 } ?: tr.durationMs)
                if (coverBmp != null) {
                    mb.putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, coverBmp)
                }
                ms.setMetadata(mb.build())
            }
        } catch (_: Throwable) {}
    }

    private val focusListener = AudioManager.OnAudioFocusChangeListener { change ->
        when (change) {
            AudioManager.AUDIOFOCUS_LOSS -> {
                synchronized(lock) {
                    focusDucked = false
                    pausedByTransientFocus = false
                    sessionDeactivatedByFocusLoss = true
                    abandonFocusLocked()
                    try { mediaSession?.isActive = false } catch (_: Throwable) {}
                    if (isBuffering) playTokenGen.incrementAndGet()
                }
                pauseInternal(keepFocus = false, deactivateSession = true)
            }
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT -> {
                val shouldResume = synchronized(lock) {
                    val active = (isPlaying || isBuffering) && !isPaused
                    if (active) {
                        pausedByTransientFocus = true
                        transientLossAtMs = SystemClock.elapsedRealtime()
                        if (isBuffering) playTokenGen.incrementAndGet()
                    }
                    active
                }
                if (shouldResume) {
                    pauseInternal(keepFocus = true)
                }
            }
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK -> {
                synchronized(lock) {
                    focusDucked = true
                    applyPlayerVolumeLocked()
                }
            }
            AudioManager.AUDIOFOCUS_GAIN -> {
                val resume = synchronized(lock) {
                    focusDucked = false
                    val r = !released && !yieldedToExternal && pausedByTransientFocus &&
                        SystemClock.elapsedRealtime() - transientLossAtMs <= TRANSIENT_RESUME_WINDOW_MS
                    pausedByTransientFocus = false
                    applyPlayerVolumeLocked()
                    r
                }
                if (resume) play()
            }
        }
    }

    private fun requestFocusLocked(): Boolean {
        return try {
            val (granted, tok) = audioManager.requestMusicFocusCompat(focusRequest, focusListener)
            focusRequest = tok
            if (granted) focusDucked = false
            granted
        } catch (_: Throwable) {
            focusDucked = false
            true
        }
    }

    private fun abandonFocusLocked() {
        focusDucked = false
        try {
            audioManager.abandonMusicFocusCompat(focusRequest, focusListener)
        } catch (_: Throwable) {}
    }

    private fun applyPlayerVolumeLocked() {
        val mp = mediaPlayer ?: return
        val g = AssistantMusicDuck.gain(assistantDucked, focusDucked)
        try {
            mp.setVolume(g, g)
        } catch (_: Throwable) {}
    }

    fun setDuck(ducked: Boolean) {
        synchronized(lock) {
            if (assistantDucked == ducked) return
            assistantDucked = ducked
            applyPlayerVolumeLocked()
        }
    }

    fun playMyWave(moodKey: String = "any", extraSeed: String = "", openUiOnAuthNeeded: Boolean = true,
                   refill: Boolean = false, afterSelection: YmTrack? = null, requestId: Long = 0L) {
        activatePlayer()
        submitWorker {
            if (afterSelection != null && synchronized(lock) {
                    sourceType != SearchTrackWave.SOURCE || currentTrack?.id != afterSelection.id || repeatMode != "off"
                }) return@submitWorker
            val mood = YmWaveMood.fromKey(moodKey)
            val pureSeed = extraSeed.startsWith("genre:") || extraSeed.startsWith("track:") ||
                extraSeed.startsWith("artist:") || extraSeed.startsWith("album:")
            val seeds = ArrayList<String>()
            if (!pureSeed) seeds.add("user:onyourwave")
            if (extraSeed.isNotBlank() && !seeds.contains(extraSeed)) seeds.add(extraSeed)
            mood.seed?.let { if (!seeds.contains(it)) seeds.add(it) }
            val genreLbl = if (extraSeed.startsWith("genre:")) {
                YandexMusicSearchPolicy.genreSeedLabel(extraSeed).ifBlank { extraSeed.removePrefix("genre:") }
            } else ""

            val recentPlayed = synchronized(lock) {
                lastError = ""
                if (!refill) {
                    repeatMode = "off"
                    waveHistory.reset()
                    if (sourceType == "recent_then_wave" || afterSelection != null) currentTrack?.let(waveHistory::visit)
                }
                sourceType = "my_wave"
                ymRequestId = requestId
                waveMood = mood.key
                waveSeeds = seeds
                sourceLabel = when {
                    genreLbl.isNotEmpty() -> "Жанр · $genreLbl"
                    afterSelection != null -> "Моя волна по треку · ${afterSelection.title} — ${afterSelection.artists}"
                    extraSeed.startsWith("track:") -> "Похожее"
                    mood == YmWaveMood.ANY -> "Моя волна"
                    else -> "Моя волна · ${mood.label}"
                }
                isBuffering = true
                queue.take(maxOf(0, currentIndex + 1)).takeLast(12).map { it.rotorTrackKey }
            }
            emitSnapshot(forceDaemon = true)

            try {
                if (!api.hasToken()) {
                    throw YandexMusicApi.AuthException(401, "Требуется вход в аккаунт Яндекс")
                }
                if (!api.getCachedAccount().loggedIn) {
                    val acct = api.refreshAccount()
                    synchronized(lock) { currentAccount = acct }
                }
                val batch = if (afterSelection != null) {
                    val (activeSeeds, first) = SearchTrackWave.start(afterSelection) { api.startMyWave(it, recentPlayed) }
                    synchronized(lock) {
                        waveSeeds = activeSeeds
                        if (activeSeeds != seeds) sourceLabel = "Моя волна"
                    }
                    first
                } else api.startMyWave(seeds, recentPlayed)
                if (batch.promoBan) {
                    throw Exception("Моя волна временно ограничена для аккаунта (теневой бан). Попробуйте поиск или Мне нравится.")
                }
                if (batch.tracks.isEmpty()) {
                    throw Exception("Моя волна вернула пустую очередь")
                }
                val initial = waveCandidates(batch, emptyList(), starting = true)
                synchronized(lock) {
                    rotorSessionId = batch.sessionId
                    radioStartedSent = false
                    pendingFeedbacks.clear()
                    setFiniteQueueLocked(initial, 0)
                    lastError = ""
                }
                // Send radioStarted feedback async
                val startFb = api.buildFeedbackPayload("radioStarted", null, null)
                submitNet { api.sendFeedback(batch.sessionId, startFb) }
                synchronized(lock) { radioStartedSent = true }

                if (!refill) tvStarts.incrementAndGet()
                startTrackAtLocked(0)
            } catch (ae: YandexMusicApi.AuthException) {
                handleAuthFailure(ae.message ?: "Нужна авторизация в Яндекс Музыке", openUiOnAuthNeeded)
            } catch (t: Throwable) {
                Log.w(TAG, "playMyWave error: ${t.message}")
                synchronized(lock) {
                    isBuffering = false
                    isPlaying = try { mediaPlayer?.isPlaying == true } catch (_: Throwable) { false }
                    lastError = t.message ?: "Не удалось запустить Мою волну"
                }
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    fun playQuery(
        query: String,
        openUiOnAuthNeeded: Boolean = true,
        trackTitle: String = "",
        artist: String = "",
        requestId: Long = 0L
    ) {
        val q = YandexMusicSearchPolicy.buildStructuredQuery(query, trackTitle, artist)
        if (q.isEmpty()) {
            playMyWave("any", "", openUiOnAuthNeeded, requestId = requestId)
            return
        }
        if (YandexMusicSearchPolicy.isLikedTracksQuery(q, trackTitle, artist)) {
            playLikedTracks(openUiOnAuthNeeded, requestId)
            return
        }
        val kids = YandexMusicSearchPolicy.wantsKidsPlaylist(q, trackTitle, artist)
        val genreSeed = if (!kids) YandexMusicSearchPolicy.detectGenreSeed(q, trackTitle, artist) else ""
        if (genreSeed.isNotEmpty()) {
            playMyWave("any", genreSeed, openUiOnAuthNeeded, requestId = requestId)
            return
        }
        activatePlayer()
        submitWorker {
            synchronized(lock) {
                lastError = ""
                repeatMode = "off"
                isBuffering = true
                sourceType = if (kids) "playlist" else "search"
                ymRequestId = requestId
                sourceLabel = if (kids) "Детская музыка" else "Поиск: $q"
                rotorSessionId = ""
            }
            emitSnapshot(forceDaemon = true)
            try {
                val tracks = if (kids) {
                    val (title, items) = api.kidsPlaylist()
                    synchronized(lock) { sourceLabel = title }
                    items
                } else {
                    api.searchTracks(q, limit = 25, trackTitle = trackTitle, artist = artist, forPlayback = true)
                }
                if (tracks.isEmpty()) {
                    throw Exception("По запросу «$q» ничего не найдено")
                }
                val singleSong = !kids && YandexMusicSearchPolicy.isSingleSongResultSet(q, tracks, trackTitle, artist)
                val queueTracks = if (singleSong) listOf(tracks.first()) else tracks
                val startIdx = synchronized(lock) {
                    lastError = ""
                    if (singleSong) sourceType = "search_single"
                    setFiniteQueueLocked(queueTracks, 0)
                }
                tvStarts.incrementAndGet()
                startTrackAtLocked(startIdx)
            } catch (ae: YandexMusicApi.AuthException) {
                handleAuthFailure(ae.message ?: "Нужна авторизация в Яндекс Музыке", openUiOnAuthNeeded)
            } catch (t: Throwable) {
                Log.w(TAG, "playQuery($q) error: ${t.message}")
                synchronized(lock) {
                    isBuffering = false
                    isPlaying = try { mediaPlayer?.isPlaying == true } catch (_: Throwable) { false }
                    lastError = t.message ?: "Ошибка поиска"
                }
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    internal val tvStarts = AtomicLong()
    internal fun insertTvTrack(track: YmTrack, next: Boolean) {
        submitWorker {
            synchronized(lock) {
                val at = TvNavigation.insertionIndex(currentIndex,queue.size,next) ?: return@submitWorker
                queue.add(at,track)
                if (unshuffledQueue.isNotEmpty()) unshuffledQueue.add(track)
            }
            emitSnapshot(forceDaemon = true)
        }
    }

    internal fun tvQueue() = synchronized(lock) { queue.toList() }

    fun playQueueIndex(index: Int, expectedId: String? = null) {
        activatePlayer()
        submitWorker {
            val valid = synchronized(lock) { index in queue.indices && (expectedId == null || queue[index].stableId == expectedId) }
            if (valid) startTrackAtLocked(index)
        }
    }

    fun playLocalLibrary(query: String) {
        val generation = playTokenGen.get()
        submitWorker {
            val root = android.os.Environment.getExternalStoragePublicDirectory(android.os.Environment.DIRECTORY_MUSIC)
            val tracks = try { LocalMusic.find(root, query) } catch (_: Exception) { emptyList() }
            if (released || generation != playTokenGen.get()) return@submitWorker
            if (tracks.isEmpty()) {
                synchronized(lock) { lastError = "В папке Music нет подходящих файлов или нет доступа к ним" }
                emitSnapshot(forceDaemon = true)
                mainHandler.post { android.widget.Toast.makeText(context, "В папке Music ничего не найдено", android.widget.Toast.LENGTH_SHORT).show() }
                return@submitWorker
            }
            activatePlayer()
            val index = synchronized(lock) {
                lastError = ""
                rotorSessionId = ""
                sourceType = "local"
                ymRequestId = 0L
                sourceLabel = "Музыка на станции"
                setFiniteQueueLocked(tracks, 0)
            }
            startTrackAtLocked(index)
        }
    }

    internal fun playRecent(track:YmTrack) {
        playTrackList(listOf(track),0,"recent_then_wave",track.title)
    }

    private fun recordRecent(track:YmTrack) {
        if(track.id.isBlank() || !track.id.all{it.isDigit()})return
        val uid=currentAccount.uid.ifBlank{api.getCachedAccount().uid}
        if(uid.isBlank())return
        val prefs=context.getSharedPreferences("music_tv",Context.MODE_PRIVATE)
        val key="recent"+uid
        val arr=runCatching{org.json.JSONArray(prefs.getString(key,"[]"))}.getOrNull()
        val old=List(arr?.length() ?: 0){arr!!.optString(it)}
        val ids=TvNavigation.recentIds(track.id,old)
        prefs.edit().putString(key,org.json.JSONArray(ids).toString()).apply()
    }

    fun playTrackList(tracks: List<YmTrack>, startIndex: Int, srcType: String, srcLabel: String) {
        if (tracks.isEmpty()) return
        activatePlayer()
        submitWorker {
            val idx = startIndex.coerceIn(0, tracks.size - 1)
            val startIdx = synchronized(lock) {
                lastError = ""
                repeatMode = "off"
                sourceType = srcType
                ymRequestId = 0L
                sourceLabel = srcLabel
                rotorSessionId = if (srcType == "my_wave") rotorSessionId else ""
                setFiniteQueueLocked(tracks, idx)
            }
            tvStarts.incrementAndGet()
            startTrackAtLocked(startIdx)
        }
    }

    /**
     * Exact ID-based playback for the Yandex Music specialist agent (tracks, fairy-tale / audiobook /
     * podcast collections, playlists, artists, My Wave, or Liked).
     */
    fun playExact(
        kind: String,
        id: String = "",
        uid: String = "",
        startIndex: Int = 0,
        startTrackId: String = "",
        trackIds: List<String> = emptyList(),
        newestFirst: Boolean = false,
        label: String = "",
        mood: String = "any",
        openUiOnAuthNeeded: Boolean = false,
        trackWave: Boolean = false,
        requestId: Long = 0L
    ) {
        val normKind = kind.trim().lowercase()
        if (normKind == "my_wave" || normKind == "wave") {
            playMyWave(mood.ifBlank { "any" }, "", openUiOnAuthNeeded, requestId = requestId)
            return
        }
        if (normKind == "liked" || normKind == "likes") {
            playLikedTracks(openUiOnAuthNeeded, requestId)
            return
        }
        activatePlayer()
        submitWorker {
            synchronized(lock) {
                lastError = ""
                repeatMode = "off"
                isBuffering = true
                sourceType = normKind
                ymRequestId = requestId
                sourceLabel = label.ifBlank { "Яндекс Музыка" }
                rotorSessionId = ""
            }
            emitSnapshot(forceDaemon = true)
            try {
                val (defaultLabel, tracks) = api.loadTracksForExactPlay(
                    kind = normKind,
                    id = id,
                    uid = uid,
                    trackIds = trackIds,
                    newestFirst = newestFirst
                )
                if (tracks.isEmpty()) throw Exception("Не найдено доступных треков для воспроизведения")
                val resolvedIdx = when {
                    startTrackId.isNotBlank() -> {
                        val found = tracks.indexOfFirst { it.id == startTrackId || it.realId == startTrackId }
                        if (found >= 0) found else startIndex.coerceIn(0, tracks.size - 1)
                    }
                    else -> startIndex.coerceIn(0, tracks.size - 1)
                }
                val forceSequential = normKind in setOf("podcast", "audiobook", "album")
                val startIdx = synchronized(lock) {
                    lastError = ""
                    if (SearchTrackWave.eligible(trackWave, normKind, id, trackIds, tracks)) {
                        sourceType = SearchTrackWave.SOURCE
                        sourceLabel = SearchTrackWave.NEXT
                    } else {
                        sourceLabel = label.ifBlank { defaultLabel }
                    }
                    setFiniteQueueLocked(tracks, resolvedIdx, forceSequential = forceSequential)
                }
                tvStarts.incrementAndGet()
                startTrackAtLocked(startIdx)
            } catch (ae: YandexMusicApi.AuthException) {
                handleAuthFailure(ae.message ?: "Нужна авторизация в Яндекс Музыке", openUiOnAuthNeeded)
            } catch (t: Throwable) {
                Log.w(TAG, "playExact($normKind, $id) error: ${t.message}")
                synchronized(lock) {
                    isBuffering = false
                    isPlaying = try { mediaPlayer?.isPlaying == true } catch (_: Throwable) { false }
                    lastError = t.message ?: "Не удалось запустить выбранный элемент"
                }
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    fun playLikedTracks(openUiOnAuthNeeded: Boolean = true, requestId: Long = 0L) {
        activatePlayer()
        submitWorker {
            synchronized(lock) {
                lastError = ""
                repeatMode = "off"
                isBuffering = true
                sourceType = "likes"
                ymRequestId = requestId
                sourceLabel = "Мне нравится"
                rotorSessionId = ""
            }
            emitSnapshot(forceDaemon = true)
            try {
                if (!api.hasToken()) throw YandexMusicApi.AuthException(401, "Требуется вход в Яндекс Музыку")
                var acct = api.getCachedAccount()
                if (!acct.loggedIn) {
                    acct = api.refreshAccount()
                    synchronized(lock) { currentAccount = acct }
                }
                val tracks = api.getLikedCollection(acct.uid).tracks
                if (tracks.isEmpty()) throw Exception("Список «Мне нравится» пуст")
                val startIdx = synchronized(lock) {
                    lastError = ""
                    setFiniteQueueLocked(tracks, 0)
                }
                tvStarts.incrementAndGet()
                startTrackAtLocked(startIdx)
            } catch (ae: YandexMusicApi.AuthException) {
                handleAuthFailure(ae.message ?: "Нужна авторизация в Яндекс Музыке", openUiOnAuthNeeded)
            } catch (t: Throwable) {
                synchronized(lock) {
                    isBuffering = false
                    lastError = t.message ?: "Не удалось загрузить Мне нравится"
                }
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    fun playChartTracks() {
        activatePlayer()
        submitWorker {
            synchronized(lock) {
                lastError = ""
                isBuffering = true
                sourceType = "chart"
                ymRequestId = 0L
                sourceLabel = "Топ Чарт"
                rotorSessionId = ""
            }
            emitSnapshot(forceDaemon = true)
            try {
                val (title, tracks) = api.getChartTracks()
                if (tracks.isEmpty()) throw Exception("Чарт пуст")
                val startIdx = synchronized(lock) {
                    sourceLabel = title
                    lastError = ""
                    setFiniteQueueLocked(tracks, 0)
                }
                tvStarts.incrementAndGet()
                startTrackAtLocked(startIdx)
            } catch (t: Throwable) {
                synchronized(lock) {
                    isBuffering = false
                    lastError = t.message ?: "Не удалось загрузить Чарт"
                }
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    /** Updating the account must not take playback ownership from radio, a stream or an external app. */
    internal fun publishAccountOrSnapshot() {
        if (released) return
        if (!yieldedToExternal) {
            emitSnapshot(forceDaemon = true)
            return
        }
        val payload = YandexAccountSync.accountUpdate(synchronized(lock) { currentAccount }).toString()
        submitNet { postJsonToDaemon("http://127.0.0.1:8080/api/music/state", payload) }
    }

    fun setOAuthToken(rawToken: String, autoResumeMyWave: Boolean = false, onResult: ((Boolean) -> Unit)? = null) {
        submitWorker {
            val tok = YandexMusicApi.normalizeOAuthToken(rawToken)
            if (tok.isEmpty()) {
                synchronized(lock) { lastError = "Пустой OAuth токен" }
                emitSnapshot(forceDaemon = true)
                onResult?.invoke(false)
                return@submitWorker
            }
            try {
                val acct = api.refreshAccount(candidate = tok)
                synchronized(lock) {
                    currentAccount = acct
                    lastError = ""
                }
                publishAccountOrSnapshot()
                onResult?.invoke(acct.loggedIn)
                if (autoResumeMyWave) {
                    playMyWave(waveMood, "", openUiOnAuthNeeded = false)
                }
            } catch (t: Throwable) {
                synchronized(lock) {
                    lastError = t.message ?: "Токен не принят Яндексом"
                }
                publishAccountOrSnapshot()
                onResult?.invoke(false)
            }
        }
    }

    fun logout(onComplete: (() -> Unit)? = null) {
        submitWorker {
            stopInternalLocked()
            api.clearAuth()
            synchronized(lock) {
                currentAccount = YmAccount(loggedIn = false)
                waveHistory.reset()
                unshuffledQueue.clear()
                queue.clear()
                currentTrack = null
                currentIndex = -1
                rotorSessionId = ""
                lastError = ""
            }
            publishAccountOrSnapshot()
            onComplete?.invoke()
        }
    }

    private fun activatePlayer() {
        yieldedToExternal = false
        synchronized(lock) { sessionDeactivatedByFocusLoss = false }
        onActivationRequested?.invoke()
    }

    fun yieldToOtherPlayer() {
        yieldedToExternal = true
        cancelPauseRelease()
        playTokenGen.incrementAndGet()
        stopProgressTicker()
        synchronized(lock) {
            releaseMediaPlayerLocked()
            abandonFocusLocked()
            isPlaying = false
            isPaused = false
            isBuffering = false
            pausedByTransientFocus = false
            focusDucked = false
            savedPausedPosMs = 0L
            savedPausedTrackId = ""
            try { mediaSession?.isActive = false } catch (_: Throwable) {}
            updateMediaSessionLocked()
        }
    }

    fun play() {
        activatePlayer()
        cancelPauseRelease()
        submitWorker {
            var resumeIdx = -1
            var resumePlayback: TrackPlayback? = null
            val action = synchronized(lock) {
                val mp = mediaPlayer
                if (isBuffering) {
                    0
                } else if (mp != null && isPaused) {
                    if (!requestFocusLocked()) {
                        updateMediaSessionLocked()
                        0
                    } else {
                        try {
                            mp.start()
                            isPlaying = true
                            isPaused = false
                            savedPausedPosMs = 0L
                            savedPausedTrackId = ""
                            applyPlayerVolumeLocked()
                            updateMediaSessionLocked()
                            1
                        } catch (_: Throwable) {
                            resumeIdx = currentIndex
                            resumePlayback = pausedPlaybackLocked()
                            releaseMediaPlayerLocked()
                            if (resumeIdx in queue.indices) 2 else 0
                        }
                    }
                } else if (currentTrack != null && currentIndex in queue.indices && mp == null) {
                    resumeIdx = currentIndex
                    if (isPaused) resumePlayback = pausedPlaybackLocked()
                    2
                } else if (queue.isEmpty()) {
                    3
                } else {
                    0
                }
            }
            when (action) {
                1 -> {
                    startProgressTicker()
                    emitSnapshot(forceDaemon = true)
                }
                2 -> startTrackAtLocked(resumeIdx, playback = resumePlayback ?: TrackPlayback())
                3 -> playMyWave("any", "", openUiOnAuthNeeded = true)
            }
        }
    }

    private fun pausedPlaybackLocked(): TrackPlayback {
        if (currentTrack?.id == savedPausedTrackId) currentPlayback.observe(savedPausedPosMs)
        return currentPlayback
    }

    fun releaseMediaSessionFocus() {
        yieldedToExternal = true
        synchronized(lock) {
            pausedByTransientFocus = false
            focusDucked = false
            abandonFocusLocked()
        }
        try {
            mediaSession?.isActive = false
        } catch (_: Throwable) {}
    }

    fun pause() {
        // An explicit pause (voice, remote, panel) wins over a pending auto-resume.
        synchronized(lock) { pausedByTransientFocus = false }
        pauseInternal(keepFocus = false, deactivateSession = false)
    }

    private fun pauseInternal(keepFocus: Boolean = false, deactivateSession: Boolean = false) {
        submitWorker {
            val changed = synchronized(lock) {
                if (deactivateSession) sessionDeactivatedByFocusLoss = true
                val mp = mediaPlayer
                if (isBuffering && !isPlaying) {
                    // Pause must cancel any pending URL lookup, search, or prepareAsync(),
                    // even before currentTrack is populated.
                    playTokenGen.incrementAndGet()
                    releaseMediaPlayerLocked()
                    if (!keepFocus) abandonFocusLocked()
                    isBuffering = false
                    isPaused = (currentTrack != null)
                    updateMediaSessionLocked()
                    true
                } else if (mp != null && isPlaying && !isPaused) {
                    savedPausedPosMs = positionLocked()
                    savedPausedTrackId = currentTrack?.id ?: ""
                    try {
                        mp.pause()
                    } catch (_: Throwable) {}
                    if (!keepFocus) abandonFocusLocked()
                    isPlaying = false
                    isPaused = true
                    updateMediaSessionLocked()
                    true
                } else {
                    if (!keepFocus) abandonFocusLocked()
                    if (deactivateSession) updateMediaSessionLocked()
                    false
                }
            }
            if (changed) {
                stopProgressTicker()
                schedulePauseRelease()
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    fun togglePlayPause() {
        val activePlaying = synchronized(lock) { (isPlaying || isBuffering) && !isPaused }
        if (activePlaying) pause() else play()
    }

    fun stop() {
        synchronized(lock) { pausedByTransientFocus = false }
        cancelPauseRelease()
        submitWorker {
            stopInternalLocked()
            emitSnapshot(forceDaemon = true)
        }
    }

    private fun stopInternalLocked() {
        cancelPauseRelease()
        playTokenGen.incrementAndGet()
        stopProgressTicker()
        synchronized(lock) {
            releaseMediaPlayerLocked()
            abandonFocusLocked()
            isPlaying = false
            isPaused = false
            isBuffering = false
            savedPausedPosMs = 0L
            savedPausedTrackId = ""
            lastReportedDurMs = 0L
            updateMediaSessionLocked()
        }
    }

    fun next() = advanceQueue()

    private fun advanceQueue(expectedGeneration: Long? = null, skipped: Boolean = true) {
        submitWorker {
            if (released || yieldedToExternal ||
                (expectedGeneration != null && playTokenGen.get() != expectedGeneration)) return@submitWorker
            cancelPauseRelease()
            val prevTrack: YmTrack?
            val sid: String
            val playedSec: Double
            val nextIdx: Int
            synchronized(lock) {
                prevTrack = currentTrack
                sid = rotorSessionId
                playedSec = ((SystemClock.elapsedRealtime() - currentTrackStartElapsed).coerceAtLeast(0L)) / 1000.0
                if (queue.isEmpty()) {
                    nextIdx = -1
                } else if (currentIndex + 1 < queue.size) {
                    nextIdx = currentIndex + 1
                } else {
                    nextIdx = -1
                }
            }
            if (skipped && prevTrack != null && sid.isNotEmpty()) {
                enqueueRotorFeedback(sid, "skip", prevTrack, playedSec = playedSec)
            }
            if (nextIdx >= 0) {
                startTrackAtLocked(nextIdx)
            } else if (synchronized(lock) { sourceType == SearchTrackWave.SOURCE && repeatMode == "off" } && prevTrack != null) {
                playMyWave("any", "track:${prevTrack.id}", openUiOnAuthNeeded = false, afterSelection = prevTrack)
            } else if (synchronized(lock) { sourceType == "search_single" && repeatMode == "off" } && prevTrack != null) {
                playMyWave("any", "track:${prevTrack.id}", openUiOnAuthNeeded = false)
            } else if (synchronized(lock) { sourceType == "recent_then_wave" && queue.isNotEmpty() }) {
                playMyWave()
            } else if (synchronized(lock) { sourceType == "my_wave" }) {
                // Force refill or restart wave while preserving active genre/track/artist seed
                val (moodNow, seedNow) = synchronized(lock) {
                    waveMood to (waveSeeds.firstOrNull {
                        it.startsWith("genre:") || it.startsWith("track:") ||
                            it.startsWith("artist:") || it.startsWith("album:")
                    } ?: "")
                }
                playMyWave(moodNow, seedNow, openUiOnAuthNeeded = true, refill = true)
            } else if (synchronized(lock) { queue.isNotEmpty() && repeatMode == "all" }) {
                startTrackAtLocked(0)
            } else {
                synchronized(lock) {
                    isPlaying = false
                    isPaused = false
                    isBuffering = false
                    releaseMediaPlayerLocked()
                    updateMediaSessionLocked()
                }
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    fun prev() {
        cancelPauseRelease()
        submitWorker {
            if (released || yieldedToExternal) return@submitWorker
            val curPos = synchronized(lock) { if (isBuffering) 0L else positionLocked() }
            if (curPos > 4500) {
                seekTo(0L)
                return@submitWorker
            }
            val prevIdx = synchronized(lock) {
                if (currentIndex > 0) currentIndex - 1 else -1
            }
            if (prevIdx >= 0) {
                startTrackAtLocked(prevIdx)
            } else {
                seekTo(0L)
            }
        }
    }

    fun seekTo(posMs: Long) = seek(posMs, relative = false)

    fun seekBy(deltaMs: Long) = seek(deltaMs, relative = true)

    fun toggleShuffle() {
        submitWorker {
            synchronized(lock) {
                setShuffleLocked(!shuffleEnabled)
            }
            emitSnapshot(forceDaemon = true)
        }
    }

    fun setShuffle(enabled: Boolean) {
        submitWorker {
            synchronized(lock) {
                setShuffleLocked(enabled)
            }
            emitSnapshot(forceDaemon = true)
        }
    }

    fun setAlwaysShuffle(enabled: Boolean) {
        alwaysShuffle = enabled
        submitWorker {
            synchronized(lock) {
                if (enabled || shuffleEnabled) setShuffleLocked(enabled)
            }
            emitSnapshot(forceDaemon = true)
        }
    }

    fun cycleRepeatMode() {
        submitWorker {
            synchronized(lock) {
                repeatMode = when (repeatMode) {
                    "off" -> "all"
                    "all" -> "track"
                    else -> "off"
                }
            }
            emitSnapshot(forceDaemon = true)
        }
    }

    fun setRepeatMode(mode: String) {
        val norm = when (mode.trim().lowercase()) {
            "track", "one" -> "track"
            "all", "context" -> "all"
            else -> "off"
        }
        submitWorker {
            synchronized(lock) {
                repeatMode = norm
            }
            emitSnapshot(forceDaemon = true)
        }
    }

    private fun setFiniteQueueLocked(
        tracks: List<YmTrack>,
        startIndex: Int,
        forceSequential: Boolean = false
    ): Int {
        consecutivePlaybackErrors = 0
        unshuffledQueue.clear()
        queue.clear()
        val doShuffle = (shuffleEnabled || alwaysShuffle) && !forceSequential && tracks.size > 1
        if (doShuffle) unshuffledQueue.addAll(tracks)
        if (doShuffle) {
            val (shuffled, idx) = shuffleQueuePreservingAnchor(tracks, startIndex.coerceIn(0, tracks.size - 1))
            queue.addAll(shuffled)
            currentIndex = idx
            return idx
        }
        queue.addAll(tracks)
        currentIndex = startIndex.coerceIn(0, queue.size - 1)
        return currentIndex
    }

    private fun setShuffleLocked(enabled: Boolean) {
        if (shuffleEnabled == enabled) return
        shuffleEnabled = enabled
        if (enabled) {
            unshuffledQueue.clear()
            unshuffledQueue.addAll(queue)
        }
        if (queue.size > 1) {
            if (enabled) {
                val (shuffled, idx) = shuffleQueuePreservingAnchor(queue, currentIndex)
                queue.clear()
                queue.addAll(shuffled)
                if (currentIndex in shuffled.indices) currentIndex = idx
            } else if (unshuffledQueue.isNotEmpty()) {
                val (restored, idx) = restoreQueuePreservingTrack(unshuffledQueue, queue, currentTrack?.id)
                queue.clear()
                queue.addAll(restored)
                unshuffledQueue.clear()
                if (idx >= 0) currentIndex = idx
            }
        } else if (!enabled) {
            unshuffledQueue.clear()
        }
    }

    private fun seek(posMs: Long, relative: Boolean) {
        submitWorker {
            var updated = false
            synchronized(lock) {
                val mp = mediaPlayer
                if (mp != null && !isBuffering) {
                    try {
                        val dur = mp.duration.toLong()
                        val requested = if (relative) positionLocked() + posMs else posMs
                        val tgt = if (dur > 0L) requested.coerceIn(0L, dur) else requested.coerceIn(0L, Int.MAX_VALUE.toLong())
                        currentPlayback.seek(tgt) { mp.seekTo(it) }
                        if (isPaused) {
                            savedPausedPosMs = tgt
                            savedPausedTrackId = currentTrack?.id ?: ""
                        }
                        updateMediaSessionLocked()
                        updated = true
                    } catch (_: Throwable) {}
                } else if (isPaused && currentTrack != null) {
                    val dur = lastReportedDurMs.coerceAtLeast(currentTrack?.durationMs ?: 0L)
                    val requested = if (relative) savedPausedPosMs + posMs else posMs
                    savedPausedPosMs = if (dur > 0L) requested.coerceIn(0L, dur) else requested.coerceIn(0L, Int.MAX_VALUE.toLong())
                    currentPlayback.seek(savedPausedPosMs)
                    savedPausedTrackId = currentTrack?.id ?: ""
                    updateMediaSessionLocked()
                    updated = true
                }
            }
            if (updated) {
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    fun toggleLikeCurrent() {
        submitWorker {
            val tr: YmTrack?
            val sid: String
            var uid: String
            synchronized(lock) {
                tr = currentTrack
                sid = rotorSessionId
                uid = currentAccount.uid
            }
            if (tr == null || tr.localPath != null) return@submitWorker
            if (!api.hasToken()) {
                handleAuthFailure("Войдите в аккаунт для оценки треков", openUiOnAuthNeeded = true)
                return@submitWorker
            }
            if (uid.isBlank()) {
                try {
                    val acct = api.refreshAccount()
                    synchronized(lock) { currentAccount = acct }
                    uid = acct.uid
                } catch (_: Throwable) {}
            }
            val newLiked = !tr.liked
            val ok = api.setTrackLiked(uid, tr.id, newLiked)
            if (ok) {
                val updated = tr.copy(liked = newLiked)
                synchronized(lock) {
                    currentTrack = updated
                    for (i in queue.indices) {
                        if (queue[i].id == updated.id) queue[i] = queue[i].copy(liked = newLiked)
                    }
                }
                if (sid.isNotEmpty()) {
                    enqueueRotorFeedback(sid, if (newLiked) "like" else "unlike", updated)
                }
                pushTickerToDaemon(if (newLiked) "ЛАЙК: ${updated.artists} - ${updated.title}" else "ЛАЙК СНЯТ")
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    fun dislikeCurrent() {
        submitWorker {
            val tr: YmTrack?
            val sid: String
            var uid: String
            val playedSec: Double
            synchronized(lock) {
                tr = currentTrack
                sid = rotorSessionId
                uid = currentAccount.uid
                playedSec = ((SystemClock.elapsedRealtime() - currentTrackStartElapsed).coerceAtLeast(0L)) / 1000.0
            }
            if (tr == null || tr.localPath != null) return@submitWorker
            if (!api.hasToken()) {
                handleAuthFailure("Войдите в аккаунт для настройки волны", openUiOnAuthNeeded = true)
                return@submitWorker
            }
            if (uid.isBlank()) {
                try {
                    val acct = api.refreshAccount()
                    synchronized(lock) { currentAccount = acct }
                    uid = acct.uid
                } catch (_: Throwable) {}
            }
            api.dislikeTrack(uid, tr.id)
            if (sid.isNotEmpty()) {
                enqueueRotorFeedback(sid, "dislike", tr, playedSec = playedSec)
            }
            advanceQueue(playTokenGen.get(), skipped = false)
        }
    }

    private fun startTrackAtLocked(
        index: Int,
        forceNormalQuality: Boolean = false,
        skipReplacement: Boolean = false,
        playback: TrackPlayback = TrackPlayback()
    ) {
        if (released || yieldedToExternal) return
        cancelPauseRelease()
        val tok = playTokenGen.incrementAndGet()
        val track: YmTrack
        val sid: String
        val resumeSeekMs: Long
        val needMore: Boolean
        val queueTailIds: List<String>

        synchronized(lock) {
            if (index !in queue.indices) {
                isPlaying = false
                isPaused = false
                isBuffering = false
                savedPausedPosMs = 0L
                savedPausedTrackId = ""
                return
            }
            track = queue[index]
            currentIndex = index
            currentTrack = track
            isPlaying = false
            currentTrackStartElapsed = SystemClock.elapsedRealtime()
            lastReportedDurMs = track.durationMs
            releaseMediaPlayerLocked()
            currentPlayback = playback
            resumeSeekMs = playback.positionMs
            savedPausedPosMs = resumeSeekMs
            savedPausedTrackId = if (resumeSeekMs > 0) track.id else ""
            currentCodecLabel = ""
            lastError = ""
            isBuffering = true
            isPaused = false
            sid = rotorSessionId
            if (sourceType == "my_wave") waveHistory.visit(track)
            needMore = (sourceType == "my_wave" && sid.isNotEmpty() &&
                queue.size - 1 - index <= WaveRepeatFilter.threshold(repeatWindow) && refillSession != sid)
            if (needMore) refillSession = sid
            queueTailIds = queue.drop(index).map { it.rotorTrackKey }
            updateMediaSessionLocked()
        }

        emitSnapshot(forceDaemon = true)

        if (needMore) {
            submitNet { refillRotorQueue(sid, queueTailIds) }
        }

        val replacement = if (skipReplacement || forceNormalQuality) null else fkCensor.lookup(track)
        fun skipRestored() {
            submitWorker {
                val nextToken = synchronized(lock) {
                    if (released || yieldedToExternal || tok != playTokenGen.get() || isPaused) return@submitWorker
                    val invalidated = playTokenGen.incrementAndGet()
                    releaseMediaPlayerLocked()
                    isBuffering = false
                    isPlaying = false
                    if (++consecutivePlaybackErrors >= queue.size) {
                        abandonFocusLocked()
                        lastError = "Нет доступных треков для восстановления"
                        updateMediaSessionLocked()
                        emitSnapshot(forceDaemon = true)
                        return@submitWorker
                    }
                    invalidated
                }
                advanceQueue(nextToken, skipped = false)
            }
        }
        if (track.restored && replacement == null) {
            skipRestored()
            return
        }
        fun fallback(timeout: Runnable? = null) {
            submitWorker {
                synchronized(lock) {
                    if (released || yieldedToExternal || tok != playTokenGen.get() || isPaused ||
                        (timeout != null && timeout !== replacementTimeout) ||
                        queue.getOrNull(currentIndex)?.id != track.id) return@submitWorker
                    if (replacement != null) {
                        if (track.restored) {
                            skipRestored()
                            return@submitWorker
                        }
                        fkCensor.recordPlayback(fallback = true)
                        startTrackAtLocked(currentIndex, skipReplacement = true, playback = playback)
                    } else if (!forceNormalQuality && track.localPath == null) {
                        Log.w(TAG, "Stream prepare timed out for ${track.id}; retrying with classic MP3 fallback")
                        startTrackAtLocked(currentIndex, forceNormalQuality = true, playback = playback)
                    } else {
                        Log.w(TAG, "Stream prepare timed out on fallback for ${track.id}; advancing queue")
                        val advance = ++consecutivePlaybackErrors < minOf(queue.size, 5)
                        isBuffering = advance
                        isPlaying = false
                        isPaused = false
                        releaseMediaPlayerLocked()
                        lastError = if (advance) "" else "Таймаут загрузки (${track.title})"
                        if (!advance) abandonFocusLocked()
                        updateMediaSessionLocked()
                        emitSnapshot(forceDaemon = true)
                        if (advance) advanceQueue(tok, skipped = false)
                    }
                }
            }
        }
        fun armTimeout(delayMs: Long = if (replacement != null) 10_000L else 15_000L) {
            cancelReplacementTimeout()
            val timer = object : Runnable {
                override fun run() = fallback(this)
            }
            replacementTimeout = timer
            mainHandler.postDelayed(timer, delayMs)
        }

        submitNet {
            try {
                if (playTokenGen.get() != tok || released) return@submitNet
                val resolveT0 = SystemClock.elapsedRealtime()
                val stream = if (track.localPath == null && replacement == null) api.resolveStream(track.id, forceNormalQuality = forceNormalQuality) else null
                if (playTokenGen.get() != tok || released) return@submitNet

                val playUrl = track.localPath ?: replacement?.url ?: if (stream != null && stream.keyHex.length == 32) {
                    proxyServer.registerStream(stream.url, stream.keyHex, stream.codec)
                } else {
                    stream?.url ?: return@submitNet
                }
                Log.i(TAG, "Prepared URL for ${track.id} in ${SystemClock.elapsedRealtime() - resolveT0}ms (fk=${replacement != null}, codec=${stream?.codec ?: "ext"})")

                val focused = synchronized(lock) {
                    if (playTokenGen.get() != tok || released || yieldedToExternal) return@submitNet
                    currentCodecLabel = if (replacement != null) "" else
                        stream?.label ?: track.localPath.orEmpty().substringAfterLast('.').uppercase()
                    if (!requestFocusLocked()) {
                        isBuffering = false
                        isPlaying = false
                        isPaused = true
                        updateMediaSessionLocked()
                        false
                    } else true
                }
                if (!focused) {
                    emitSnapshot(forceDaemon = true)
                    return@submitNet
                }

                // Create and configure MediaPlayer off-lock so synchronous Binder/DNS calls in
                // setDataSource() never block getSnapshot(), pause(), stop(), or the UI thread.
                val mp = MediaPlayer()
                mp.setOnInfoListener { source, what, _ ->
                    synchronized(lock) {
                        if (mediaPlayer === source && !isBuffering) {
                            when (what) {
                                MediaPlayer.MEDIA_INFO_BUFFERING_START -> armTimeout()
                                MediaPlayer.MEDIA_INFO_BUFFERING_END -> cancelReplacementTimeout()
                                else -> Unit
                            }
                        }
                    }
                    false
                }
                mp.setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build()
                )
                mp.setWakeMode(context, PowerManager.PARTIAL_WAKE_LOCK)
                mp.setOnSeekCompleteListener { source ->
                    synchronized(lock) {
                        if (playTokenGen.get() != tok || released || mediaPlayer !== source) return@setOnSeekCompleteListener
                        try {
                            playback.seekCompleted { source.seekTo(it) }
                        } catch (_: IllegalStateException) {
                            fallback()
                        }
                    }
                }
                mp.setOnPreparedListener { readyMp ->
                    val firstStart: Boolean
                    synchronized(lock) {
                        if (playTokenGen.get() != tok || released || yieldedToExternal || mediaPlayer !== readyMp) return@setOnPreparedListener
                        cancelReplacementTimeout()
                        isBuffering = false
                        isPlaying = true
                        isPaused = false
                        lastError = ""
                        currentTrackStartElapsed = SystemClock.elapsedRealtime()
                        val durMs = runCatching { readyMp.duration.toLong() }.getOrNull()?.takeIf { it > 0 }
                            ?: replacement?.durationMs ?: track.durationMs
                        lastReportedDurMs = durMs
                        applyPlayerVolumeLocked()
                        try {
                            if (resumeSeekMs > 0L) {
                                val tgt = if (durMs > 1200L) resumeSeekMs.coerceIn(0L, durMs - 1000L) else resumeSeekMs
                                playback.seek(tgt) { readyMp.seekTo(it) }
                            }
                            readyMp.start()
                        } catch (e: IllegalStateException) {
                            // Preparation is asynchronous. A stale native player must
                            // follow the bounded retry path, not escape on the main looper.
                            Log.w(TAG, "Player start failed for ${track.id}", e)
                            isPlaying = false
                            fallback()
                            return@setOnPreparedListener
                        }
                        firstStart = playback.markStarted()
                        if (replacement != null) {
                            currentCodecLabel = "F_ckCensor"
                            if (firstStart) fkCensor.recordPlayback(fallback = false, restored = track.restored)
                        }
                        consecutivePlaybackErrors = 0
                        updateMediaSessionLocked()
                    }
                    if (firstStart) runCatching { recordRecent(track) }
                    startProgressTicker()
                    emitSnapshot(forceDaemon = true)
                    lastTickerTrackId = track.id
                    if (sid.isNotEmpty() && firstStart) {
                        enqueueRotorFeedback(sid, "trackStarted", track)
                    }
                    loadCoverForMediaSession(track, tok)
                }
                mp.setOnCompletionListener { completed ->
                    synchronized(lock) {
                        if (playTokenGen.get() != tok || released || mediaPlayer !== completed) return@setOnCompletionListener
                    }
                    val playedSec = ((SystemClock.elapsedRealtime() - currentTrackStartElapsed).coerceAtLeast(0L)) / 1000.0
                    val totalSec = track.durationMs / 1000.0
                    if (sid.isNotEmpty()) {
                        enqueueRotorFeedback(sid, "trackFinished", track, playedSec = playedSec, totalSec = totalSec)
                    }
                    val rep = synchronized(lock) { repeatMode }
                    if (rep == "track") {
                        synchronized(lock) {
                            if (playTokenGen.get() != tok || released || mediaPlayer !== completed) return@setOnCompletionListener
                            val replayed = runCatching {
                                playback.seek(0L) { completed.seekTo(it) }
                                completed.start()
                                true
                            }.getOrDefault(false)
                            if (replayed) {
                                currentTrackStartElapsed = SystemClock.elapsedRealtime()
                                isPlaying = true
                                isPaused = false
                                emitSnapshot(true)
                                return@setOnCompletionListener
                            }
                        }
                        submitWorker {
                            synchronized(lock) {
                                if (playTokenGen.get() == tok && !released && !yieldedToExternal && currentIndex in queue.indices) {
                                    startTrackAtLocked(currentIndex)
                                }
                            }
                        }
                        return@setOnCompletionListener
                    }
                    advanceQueue(tok, skipped = false)
                }
                mp.setOnErrorListener { _, what, extra ->
                    Log.w(TAG, "MediaPlayer error what=$what extra=$extra for ${track.id}")
                    if (playTokenGen.get() != tok || released) return@setOnErrorListener true
                    if (replacement != null) {
                        fallback()
                        return@setOnErrorListener true
                    }
                    submitWorker {
                        // A skip, stop or shuffle can run while the callback waits for the worker.
                        var pausedHandled = false
                        val retryIndex = synchronized(lock) {
                            if (playTokenGen.get() != tok || released || mediaPlayer !== mp) return@submitWorker
                            if (isPaused) {
                                if (savedPausedTrackId != currentTrack?.id) {
                                    savedPausedPosMs = positionLocked()
                                    savedPausedTrackId = currentTrack?.id ?: ""
                                }
                                releaseMediaPlayerLocked()
                                if (!pausedByTransientFocus) abandonFocusLocked()
                                updateMediaSessionLocked()
                                pausedHandled = true
                                -1
                            } else {
                                currentIndex
                            }
                        }
                        if (pausedHandled) {
                            emitSnapshot(forceDaemon = true)
                            return@submitWorker
                        }
                        if (!forceNormalQuality) {
                            startTrackAtLocked(retryIndex, forceNormalQuality = true, playback = playback)
                        } else {
                            val tryNext = synchronized(lock) {
                                val next = ++consecutivePlaybackErrors < minOf(queue.size, 5)
                                isBuffering = next
                                isPlaying = false
                                isPaused = false
                                releaseMediaPlayerLocked()
                                if (!next) abandonFocusLocked()
                                lastError = if (next) "" else "Ошибка воспроизведения (${track.title})"
                                updateMediaSessionLocked()
                                next
                            }
                            emitSnapshot(forceDaemon = true)
                            if (tryNext) advanceQueue(tok, skipped = false)
                        }
                    }
                    true
                }
                try {
                    mp.setDataSource(playUrl)
                } catch (t: Throwable) {
                    runCatching { mp.release() }
                    throw t
                }
                val attached = synchronized(lock) {
                    if (playTokenGen.get() != tok || released || yieldedToExternal) {
                        false
                    } else {
                        releaseMediaPlayerLocked()
                        mediaPlayer = mp
                        armTimeout()
                        true
                    }
                }
                if (!attached) {
                    runCatching { mp.release() }
                    return@submitNet
                }
                mp.prepareAsync()
            } catch (ae: YandexMusicApi.AuthException) {
                if (playTokenGen.get() == tok) {
                    handleAuthFailure(ae.message ?: "Нужен вход в Яндекс Музыку", openUiOnAuthNeeded = false, expectedGeneration = tok)
                }
            } catch (t: Throwable) {
                Log.w(TAG, "resolveStream(${track.id}) failed: ${t.message}")
                if (replacement != null) {
                    fallback()
                    return@submitNet
                }
                val tryNext = synchronized(lock) {
                    if (playTokenGen.get() != tok || released) return@submitNet
                    releaseMediaPlayerLocked()
                    val next = ++consecutivePlaybackErrors < minOf(queue.size, 5) && (currentIndex + 1 < queue.size || sourceType == "my_wave")
                    if (!next) abandonFocusLocked()
                    isBuffering = next
                    isPlaying = false
                    lastError = if (next) "" else (t.message ?: "Ошибка загрузки трека")
                    updateMediaSessionLocked()
                    next
                }
                emitSnapshot(forceDaemon = true)
                if (tryNext) advanceQueue(tok, skipped = false)
            }
        }
    }

    private fun cancelReplacementTimeout() {
        replacementTimeout?.let { mainHandler.removeCallbacks(it) }
        replacementTimeout = null
    }

    private fun releaseMediaPlayerLocked() {
        cancelReplacementTimeout()
        val mp = mediaPlayer
        mediaPlayer = null
        currentPlayback.detachDecoder()
        if (mp != null) {
            try { mp.setOnSeekCompleteListener(null) } catch (_: Throwable) {}
            try { mp.setOnPreparedListener(null) } catch (_: Throwable) {}
            try { mp.setOnCompletionListener(null) } catch (_: Throwable) {}
            try { mp.setOnErrorListener(null) } catch (_: Throwable) {}
            try { mp.setOnInfoListener(null) } catch (_: Throwable) {}
            try { if (mp.isPlaying) mp.stop() } catch (_: Throwable) {}
            try { mp.reset() } catch (_: Throwable) {}
            try { mp.release() } catch (_: Throwable) {}
        }
    }

    private fun refillRotorQueue(sessionId: String, currentTailIds: List<String>) {
        try {
            val fbs = synchronized(lock) {
                if (rotorSessionId != sessionId) {
                    if (refillSession == sessionId) refillSession = null
                    return
                }
                val copy = ArrayList(pendingFeedbacks)
                pendingFeedbacks.clear()
                copy
            }
            val batch = api.nextWaveTracks(sessionId, currentTailIds, fbs)
            val tail = synchronized(lock) {
                if (rotorSessionId != sessionId) {
                    if (refillSession == sessionId) refillSession = null
                    return
                }
                queue.drop(currentIndex.coerceAtLeast(0))
            }
            val candidates = waveCandidates(batch, tail, starting = false)
            synchronized(lock) {
                if (rotorSessionId == sessionId && candidates.isNotEmpty()) {
                    // Manual inserts and skips can change the tail during a network call.
                    val additions = newWaveTracks(queue, currentIndex, candidates)
                    val doRefillShuffle = shuffleEnabled || alwaysShuffle
                    if (doRefillShuffle) unshuffledQueue.addAll(additions)
                    queue.addAll(if (doRefillShuffle) additions.shuffled() else additions)
                }
                if (refillSession == sessionId) refillSession = null
            }
            emitSnapshot(forceDaemon = false)
        } catch (t: Throwable) {
            Log.w(TAG, "refillRotorQueue failed: ${t.message}")
            synchronized(lock) { if (refillSession == sessionId) refillSession = null }
        }
    }

    private fun enqueueRotorFeedback(
        sessionId: String,
        type: String,
        track: YmTrack,
        playedSec: Double? = null,
        totalSec: Double? = null
    ) {
        val fb = api.buildFeedbackPayload(type, track.batchId, track.rotorTrackKey, playedSec, totalSec)
        synchronized(lock) {
            if (rotorSessionId != sessionId) return
            pendingFeedbacks.add(fb)
            if (pendingFeedbacks.size > 20) pendingFeedbacks.removeAt(0)
        }
        submitNet {
            api.sendFeedback(sessionId, fb)
        }
    }

    private fun handleAuthFailure(msg: String, openUiOnAuthNeeded: Boolean, expectedGeneration: Long? = null) {
        // A rejected track or stream may be unavailable even when the account token is valid.
        val checkedToken = api.getToken()
        val outcome = classifyMusicAuthFailure(checkedToken, { api.getToken() }) {
            api.isTokenRejected()
        }
        if (outcome == MusicAuthFailure.STALE || (expectedGeneration != null && playTokenGen.get() != expectedGeneration)) return
        if (outcome == MusicAuthFailure.STREAM_ERROR) {
            Log.w(TAG, "Track or stream access failed; preserving account state")
            val tryNext = synchronized(lock) {
                isBuffering = false
                var skip = false
                if (expectedGeneration != null) {
                    releaseMediaPlayerLocked()
                    abandonFocusLocked()
                    isPlaying = false
                    isPaused = false
                    updateMediaSessionLocked()
                    skip = ++consecutivePlaybackErrors < minOf(queue.size, 5) &&
                        (currentIndex + 1 < queue.size || sourceType == "my_wave")
                }
                lastError = msg
                skip
            }
            emitSnapshot(forceDaemon = true)
            if (tryNext && expectedGeneration != null) advanceQueue(expectedGeneration, skipped = false)
            return
        }
        synchronized(lock) {
            releaseMediaPlayerLocked()
            abandonFocusLocked()
            isBuffering = false
            isPlaying = false
            isPaused = false
            currentAccount = currentAccount.copy(loggedIn = false)
            lastError = "AUTH_REQUIRED: $msg"
            updateMediaSessionLocked()
        }
        pushTickerToDaemon("Войдите в Я.Музыку")
        emitSnapshot(forceDaemon = true)
        if (openUiOnAuthNeeded) {
            try {
                val classic = musicPrefs.getBoolean("classic",false)
                val target = if(classic) YandexMusicActivity::class.java else MusicTvActivity::class.java
                val i = Intent(context, target).apply {
                    if(!classic) putExtra("tv_account",true)
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                    putExtra("tab", "auth")
                }
                context.startActivity(i)
            } catch (t: Throwable) {
                Log.w(TAG, "Cannot open YandexMusicActivity for auth: ${t.message}")
            }
        }
    }

    private fun loadCoverForMediaSession(track: YmTrack, tok: Long) {
        val url = track.coverUrl(300)
        if (url.isBlank()) return
        submitNet {
            val bmp = api.loadCoverBitmap(url, 300) ?: return@submitNet
            synchronized(lock) {
                if (playTokenGen.get() == tok && !released) updateMediaSessionLocked(bmp)
            }
        }
    }

    private fun startProgressTicker() {
        mainHandler.removeCallbacks(progressTicker)
        mainHandler.postDelayed(progressTicker, 1000L)
    }

    private fun stopProgressTicker() {
        mainHandler.removeCallbacks(progressTicker)
    }

    fun emitSnapshot(forceDaemon: Boolean) {
        if (released || yieldedToExternal) return
        snapshotSeq.incrementAndGet()
        val snap = getSnapshot()
        val jsonStr = snap.toJson().toString()

        try {
            context.sendBroadcast(Intent(ACTION_MUSIC_STATE).apply {
                setPackage(context.packageName)
                putExtra(EXTRA_SNAPSHOT_JSON, jsonStr)
            })
        } catch (_: Throwable) {}

        val now = SystemClock.elapsedRealtime()
        if (forceDaemon || (now - lastDaemonPushMs) >= 3000L) {
            lastDaemonPushMs = now
            val state = if (snap.currentTrack?.restored == true)
                snap.toJson().put("title", snap.currentTrack.displayTitle).toString()
            else if (snap.codecLabel == "F_ckCensor" && snap.currentTrack != null)
                snap.toJson().put("title", "★ " + snap.currentTrack.title).toString() else jsonStr
            try {
                daemonPushPool.submit { postJsonToDaemon("http://127.0.0.1:8080/api/music/state", state) }
            } catch (_: Throwable) {}
        }
    }

    private fun pushTickerToDaemon(text: String) {
        if (text.isBlank()) return
        submitNet {
            val payload = JSONObject()
                .put("text", text)
                .put("durationMs", 4800)
                .put("r", 0)
                .put("g", 220)
                .put("b", 255)
                .toString()
            postJsonToDaemon("http://127.0.0.1:8080/api/screen/text", payload)
        }
    }

    private fun postJsonToDaemon(urlStr: String, jsonBody: String) {
        try {
            val conn = (URL(urlStr).openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                connectTimeout = 500
                readTimeout = 600
                setRequestProperty("Content-Type", "application/json")
            }
            conn.outputStream.use { it.write(jsonBody.toByteArray(Charsets.UTF_8)) }
            conn.responseCode
            conn.disconnect()
        } catch (_: Throwable) {}
    }
}
