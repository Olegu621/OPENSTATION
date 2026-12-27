package com.openstation.launcher

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.media.MediaMetadata
import android.media.MediaPlayer
import android.media.session.MediaSession
import android.media.session.PlaybackState
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import org.json.JSONArray
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicLong

/**
 * Unified HTTPS FLAC/AAC/MP3 streaming player for Qobuz and Tidal.
 * Resolves fresh signed stream URLs via the local daemon right before playback
 * so CDN URLs never expire inside a queue.
 */
class DirectStreamPlayer(
    private val context: Context,
    private val worker: ExecutorService = Executors.newSingleThreadExecutor()
) {
    companion object {
        private const val TAG = "DirectStreamPlayer"
        private const val DAEMON_BASE = "http://127.0.0.1:8080"
    }

    data class StreamTrack(
        val id: String,
        val title: String,
        val artist: String,
        val album: String,
        val coverUrl: String,
        val durationMs: Long,
        val liked: Boolean,
        val badge: String
    )

    private val audioManager = context.getSystemService(AudioManager::class.java)
    private val mainHandler = Handler(Looper.getMainLooper())
    private val lock = Any()

    private var mediaPlayer: MediaPlayer? = null
    private var mediaSession: MediaSession? = null
    private var focusRequest: Any? = null

    @Volatile private var released = false
    @Volatile private var isPlaying = false
    private var isPaused = false
    private var isBuffering = false
    private var assistantDucked = false
    private var focusDucked = false

    private var provider = "" // "qobuz", "tidal", or "navidrome"
    private var sourceLabel = ""
    private var formatLabel = ""
    private var repeatMode = "off" // "off", "all", "track"
    private val queue = ArrayList<StreamTrack>()
    private var currentIndex = -1
    private var currentTrack: StreamTrack? = null
    private var lastError = ""
    private var lastDaemonPushMs = 0L
    private val playGen = AtomicLong(0L)
    private val snapshotSeq = AtomicLong(1L)

    @Volatile var onActivationRequested: (() -> Unit)? = null

    private fun enqueue(task: () -> Unit) {
        if (released) return
        try {
            worker.execute { if (!released) task() }
        } catch (e: RejectedExecutionException) {
            if (!released) throw e
        }
    }

    private val ticker = object : Runnable {
        override fun run() {
            if (released) return
            val p = synchronized(lock) { isPlaying && !isPaused }
            if (p) {
                emitSnapshot(forceDaemon = false)
                mainHandler.postDelayed(this, 1000L)
            }
        }
    }

    private val focusListener = AudioManager.OnAudioFocusChangeListener { change ->
        when (change) {
            AudioManager.AUDIOFOCUS_LOSS, AudioManager.AUDIOFOCUS_LOSS_TRANSIENT -> pause()
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK -> {
                synchronized(lock) {
                    focusDucked = true
                    applyVolumeLocked()
                }
            }
            AudioManager.AUDIOFOCUS_GAIN -> {
                synchronized(lock) {
                    focusDucked = false
                    applyVolumeLocked()
                }
            }
        }
    }

    fun isPlayingFast(): Boolean = isPlaying
    fun isActiveOwner(): Boolean = synchronized(lock) {
        provider.isNotEmpty() && currentTrack != null && (isPlaying || isPaused || isBuffering)
    }
    fun activeProvider(): String = synchronized(lock) { provider }

    fun setDuck(duck: Boolean) {
        synchronized(lock) {
            assistantDucked = duck
            applyVolumeLocked()
        }
    }

    private fun applyVolumeLocked() {
        val vol = when {
            assistantDucked -> 0.22f
            focusDucked -> 0.35f
            else -> 1.0f
        }
        try { mediaPlayer?.setVolume(vol, vol) } catch (_: Throwable) {}
    }

    fun playTracks(prov: String, label: String, trackObj: JSONObject, queueArr: JSONArray?) {
        if (released) return
        val cleanProv = prov.trim().lowercase()
        if (cleanProv != "qobuz" && cleanProv != "tidal" && cleanProv != "navidrome") return
        val first = parseTrack(trackObj) ?: return
        val list = ArrayList<StreamTrack>()
        if (queueArr != null) {
            for (i in 0 until queueArr.length()) {
                parseTrack(queueArr.optJSONObject(i))?.let { list.add(it) }
            }
        }
        var idx = list.indexOfFirst { it.id == first.id }
        if (idx < 0) {
            list.add(0, first)
            idx = 0
        }
        onActivationRequested?.invoke()
        synchronized(lock) {
            provider = cleanProv
            sourceLabel = label.ifBlank {
                when (cleanProv) {
                    "qobuz" -> "Qobuz"
                    "tidal" -> "Tidal"
                    "navidrome" -> "Navidrome"
                    else -> cleanProv
                }
            }
            queue.clear()
            queue.addAll(list)
            currentIndex = idx
            startTrack(first)
        }
    }

    fun handleAction(prov: String, action: String, obj: JSONObject? = null) {
        if (released) return
        val cleanProv = prov.trim().lowercase()
        val act = action.trim().uppercase()
        synchronized(lock) {
            if (cleanProv.isNotEmpty() && provider.isNotEmpty() && provider != cleanProv) return
        }
        when (act) {
            "PLAY_PAUSE", "TOGGLE" -> if (synchronized(lock) { isPlaying || isBuffering }) pause() else resume()
            "PAUSE" -> pause()
            "RESUME", "PLAY", "PLAY_ONLY" -> resume()
            "STOP" -> stop()
            "NEXT", "MOVE_FORWARD" -> skip(1)
            "PREV", "PREVIOUS", "MOVE_BACKWARD" -> skip(-1)
            "SEEK_TO", "SEEK_BY" -> {
                if (obj == null) return
                val target = MusicActionRouting.streamSeekMs(
                    act == "SEEK_BY", obj.optLong("positionMs", -1L),
                    obj.optLong("seconds", Long.MIN_VALUE), getSnapshot().positionMs
                ) ?: return
                seekTo(target)
            }
            "LIKE" -> updateLikedFlag(true)
            "UNLIKE", "DISLIKE" -> updateLikedFlag(false)
            "TOGGLE_LIKE" -> toggleLikeRemote()
            "REPEAT", "REPEAT_CYCLE", "REPEAT_TOGGLE" -> cycleRepeatMode()
            "REPEAT_OFF" -> setRepeatMode("off")
            "REPEAT_TRACK", "REPEAT_ONE" -> setRepeatMode("track")
            "REPEAT_ALL" -> setRepeatMode("all")
        }
    }

    fun cycleRepeatMode() {
        synchronized(lock) {
            repeatMode = when (repeatMode) {
                "off" -> "all"
                "all" -> "track"
                else -> "off"
            }
        }
        emitSnapshot(forceDaemon = true)
    }

    fun setRepeatMode(mode: String) {
        val norm = when (mode.trim().lowercase()) {
            "track", "one" -> "track"
            "all", "context" -> "all"
            else -> "off"
        }
        synchronized(lock) { repeatMode = norm }
        emitSnapshot(forceDaemon = true)
    }

    fun pause() {
        synchronized(lock) {
            if (released || (!isPlaying && !isBuffering)) return
            if (isBuffering) {
                // The resolver may not have created a player yet. Discard its
                // result and any pending onPrepared before it can autoplay.
                playGen.incrementAndGet()
                releasePlayerLocked()
                abandonFocusLocked()
            } else {
                try { mediaPlayer?.pause() } catch (_: IllegalStateException) { releasePlayerLocked() }
            }
            isPlaying = false
            isBuffering = false
            isPaused = true
            mainHandler.removeCallbacks(ticker)
        }
        emitSnapshot(forceDaemon = true)
    }

    fun resume() {
        synchronized(lock) {
            if (released || isPlaying || isBuffering) return
            val track = currentTrack ?: return
            val mp = mediaPlayer
            if (mp == null || !isPaused) {
                startTrack(track)
                return
            }
            if (!requestFocus()) return
            try {
                mp.start()
                isPlaying = true
                isPaused = false
                lastError = ""
                mainHandler.removeCallbacks(ticker)
                mainHandler.postDelayed(ticker, 1000L)
            } catch (_: IllegalStateException) {
                startTrack(track)
                return
            }
        }
        emitSnapshot(forceDaemon = true)
    }

    fun stop() {
        synchronized(lock) {
            playGen.incrementAndGet()
            releasePlayerLocked()
            isPlaying = false
            isPaused = false
            isBuffering = false
            currentTrack = null
            currentIndex = -1
            queue.clear()
            formatLabel = ""
            lastError = ""
            abandonFocusLocked()
            try { mediaSession?.isActive = false } catch (_: Throwable) {}
            mainHandler.removeCallbacks(ticker)
        }
        emitSnapshot(forceDaemon = true)
    }

    fun stopSilently(expectedProvider: String? = null) {
        synchronized(lock) {
            // These services share a player. Check ownership under the same lock as release.
            if (expectedProvider != null && provider != expectedProvider) return
            playGen.incrementAndGet()
            releasePlayerLocked()
            isPlaying = false
            isPaused = false
            isBuffering = false
            abandonFocusLocked()
            try { mediaSession?.isActive = false } catch (_: Throwable) {}
            mainHandler.removeCallbacks(ticker)
        }
    }

    fun release() {
        released = true
        stopSilently()
        synchronized(lock) {
            try { mediaSession?.release() } catch (_: Throwable) {}
            mediaSession = null
        }
        worker.shutdownNow()
    }

    fun seekTo(posMs: Long) {
        synchronized(lock) {
            if (isBuffering || released) return
            val mp = mediaPlayer ?: return
            try { mp.seekTo(posMs.coerceIn(0L, Int.MAX_VALUE.toLong()).toInt()) } catch (_: Throwable) {}
        }
        emitSnapshot(forceDaemon = true)
    }

    private fun skip(delta: Int) {
        synchronized(lock) {
            if (released || queue.isEmpty()) return
            currentIndex = Math.floorMod(currentIndex + delta, queue.size)
            startTrack(queue[currentIndex])
        }
    }

    private fun updateLikedFlag(liked: Boolean, expectedProvider: String? = null, expectedId: String? = null) {
        synchronized(lock) {
            val id = expectedId ?: currentTrack?.id ?: return
            if (released || (expectedProvider != null && provider != expectedProvider)) return
            for (i in queue.indices) if (queue[i].id == id) queue[i] = queue[i].copy(liked = liked)
            if (currentTrack?.id != id) return
            currentTrack = currentTrack?.copy(liked = liked)
        }
        emitSnapshot(forceDaemon = true)
    }

    private fun toggleLikeRemote() {
        val snap = synchronized(lock) { Pair(provider, currentTrack) }
        val prov = snap.first
        val tr = snap.second ?: return
        val nextLiked = !tr.liked
        enqueue {
            var conn: HttpURLConnection? = null
            try {
                val url = URL("$DAEMON_BASE/api/music/$prov/like")
                conn = (url.openConnection() as HttpURLConnection).apply {
                    requestMethod = "POST"
                    doOutput = true
                    connectTimeout = 4000
                    readTimeout = 4000
                    setRequestProperty("Content-Type", "application/json")
                }
                val payload = JSONObject().put("trackId", tr.id).put("liked", nextLiked).toString()
                conn.outputStream.use { it.write(payload.toByteArray(Charsets.UTF_8)) }
                if (conn.responseCode in 200..299) updateLikedFlag(nextLiked, prov, tr.id)
            } catch (_: Exception) {
            } finally { conn?.disconnect() }
        }
    }

    private fun failPlayback(gen: Long, error: String) {
        synchronized(lock) {
            if (released || gen != playGen.get()) return
            playGen.incrementAndGet()
            releasePlayerLocked()
            abandonFocusLocked()
            mainHandler.removeCallbacks(ticker)
            isBuffering = false
            isPlaying = false
            isPaused = false
            lastError = error
            try { mediaSession?.isActive = false } catch (_: IllegalStateException) {}
        }
        emitSnapshot(forceDaemon = true)
    }

    // All starts are serialized with queue changes, stop and focus loss.
    private fun startTrack(track: StreamTrack) {
        if (released) return
        val gen = playGen.incrementAndGet()
        val prov = provider
        releasePlayerLocked()
        mainHandler.removeCallbacks(ticker)
        isPlaying = false
        isPaused = false
        isBuffering = true
        lastError = ""
        currentTrack = track
        formatLabel = track.badge
        emitSnapshot(forceDaemon = true)
        // The home screen already loads coverUrl from the snapshot. Do not
        // block stream resolution on downloading and decoding a second copy.
        enqueue {
            if (gen != playGen.get()) return@enqueue
            var pending: MediaPlayer? = null
            try {
                val encId = URLEncoder.encode(track.id, "UTF-8")
                val conn = (URL("$DAEMON_BASE/api/music/$prov/resolve?id=$encId").openConnection() as HttpURLConnection).apply {
                    connectTimeout = 8000
                    readTimeout = 10000
                }
                val code: Int
                val body: String
                try {
                    code = conn.responseCode
                    body = (if (code in 200..299) conn.inputStream else conn.errorStream)
                        ?.bufferedReader()?.use { it.readText() }.orEmpty()
                } finally {
                    conn.disconnect()
                }
                if (released || gen != playGen.get()) return@enqueue
                val j = if (body.isNotBlank()) JSONObject(body) else JSONObject()
                val streamUrl = j.optString("url", "")
                if (code !in 200..299 || streamUrl.isBlank()) {
                    failPlayback(gen, j.optString("error", "Не удалось получить поток ($code)"))
                    return@enqueue
                }
                val fmt = j.optString("formatLabel", track.badge)
                val mp = MediaPlayer()
                pending = mp
                mp.setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build()
                )
                mp.setDataSource(streamUrl)
                mp.setOnPreparedListener { player ->
                    try {
                        synchronized(lock) {
                            if (released || gen != playGen.get() || mediaPlayer !== player) return@setOnPreparedListener
                            formatLabel = fmt
                            applyVolumeLocked()
                            player.start()
                            isBuffering = false
                            isPaused = false
                            isPlaying = true
                            ensureMediaSessionLocked()
                            mainHandler.removeCallbacks(ticker)
                            mainHandler.postDelayed(ticker, 1000L)
                        }
                        emitSnapshot(forceDaemon = true)
                    } catch (e: RuntimeException) {
                        mainHandler.post { failPlayback(gen, e.message ?: "Не удалось запустить поток") }
                    }
                }
                mp.setOnCompletionListener { player ->
                    // Keep the existing asynchronous release. An old callback
                    // must not skip the track that replaced it.
                    mainHandler.post {
                        synchronized(lock) {
                            if (released || gen != playGen.get() || mediaPlayer !== player || !isPlaying) return@post
                            when {
                                repeatMode == "track" -> startTrack(currentTrack ?: return@post)
                                currentIndex + 1 < queue.size || repeatMode == "all" -> skip(1)
                                else -> {
                                    isPlaying = false
                                    releasePlayerLocked()
                                    abandonFocusLocked()
                                    mediaSession?.isActive = false
                                    mainHandler.removeCallbacks(ticker)
                                    emitSnapshot(forceDaemon = true)
                                }
                            }
                        }
                    }
                }
                mp.setOnErrorListener { _, what, extra ->
                    Log.w(TAG, "$prov MediaPlayer error what=$what extra=$extra")
                    mainHandler.post { failPlayback(gen, "Ошибка воспроизведения потока ($what)") }
                    true
                }
                synchronized(lock) {
                    if (released || gen != playGen.get()) return@enqueue
                    if (!requestFocus()) {
                        failPlayback(gen, "Не удалось получить аудиофокус")
                        return@enqueue
                    }
                    mediaPlayer = mp
                    pending = null
                    mp.prepareAsync()
                }
            } catch (e: Exception) {
                failPlayback(gen, e.message ?: "Ошибка подключения к потоку")
            } finally {
                try { pending?.release() } catch (_: RuntimeException) {}
            }
        }
    }

    private fun releasePlayerLocked() {
        val mp = mediaPlayer
        mediaPlayer = null
        if (mp != null) {
            try { mp.reset() } catch (_: Throwable) {}
            try { mp.release() } catch (_: Throwable) {}
        }
    }

    private fun requestFocus(): Boolean {
        val am = audioManager ?: return true
        val (granted, tok) = am.requestMusicFocusCompat(focusRequest, focusListener, mainHandler)
        focusRequest = tok
        return granted
    }

    private fun abandonFocusLocked() {
        try { audioManager?.abandonMusicFocusCompat(focusRequest, focusListener) } catch (_: Throwable) {}
        focusRequest = null
        focusDucked = false
    }

    private fun ensureMediaSessionLocked() {
        if (mediaSession == null) {
            mediaSession = MediaSession(context, "OpenStationStream").apply {
                setCallback(object : MediaSession.Callback() {
                    override fun onPlay() { resume() }
                    override fun onPause() { pause() }
                    override fun onStop() { stop() }
                    override fun onSkipToNext() { skip(1) }
                    override fun onSkipToPrevious() { skip(-1) }
                    override fun onSeekTo(pos: Long) { seekTo(pos) }
                }, mainHandler)
            }
        }
        mediaSession?.isActive = true
    }

    fun getSnapshot(): YmPlayerSnapshot = synchronized(lock) {
        val t = currentTrack
        val pos = try { mediaPlayer?.currentPosition?.toLong()?.coerceAtLeast(0L) ?: 0L } catch (_: Throwable) { 0L }
        val dur = try {
            val md = mediaPlayer?.duration?.toLong() ?: 0L
            if (md > 0L) md else (t?.durationMs ?: 0L)
        } catch (_: Throwable) { t?.durationMs ?: 0L }
        val ymTrack = t?.let {
            YmTrack(
                id = it.id,
                realId = it.id,
                title = it.title,
                artists = it.artist,
                album = it.album,
                albumId = "",
                coverUri = it.coverUrl,
                durationMs = dur,
                liked = it.liked
            )
        }
        YmPlayerSnapshot(
            playing = isPlaying,
            paused = isPaused,
            buffering = isBuffering,
            sourceType = provider.ifBlank { "qobuz" },
            sourceLabel = sourceLabel.ifBlank {
                when (provider) {
                    "tidal" -> "Tidal"
                    "navidrome" -> "Navidrome"
                    else -> "Qobuz"
                }
            },
            codecLabel = formatLabel,
            currentTrack = ymTrack,
            positionMs = pos,
            durationMs = dur,
            queueSize = queue.size,
            currentIndex = currentIndex,
            repeatMode = repeatMode,
            account = YmAccount(loggedIn = true, login = "", fullName = ""),
            lastError = lastError,
            seq = snapshotSeq.get()
        )
    }

    fun emitSnapshot(forceDaemon: Boolean) {
        if (released) return
        val snap = getSnapshot()
        synchronized(lock) {
            mediaSession?.setMetadata(
                MediaMetadata.Builder()
                    .putString(MediaMetadata.METADATA_KEY_TITLE, snap.currentTrack?.title ?: "")
                    .putString(MediaMetadata.METADATA_KEY_ARTIST, snap.currentTrack?.artists ?: "")
                    .putString(MediaMetadata.METADATA_KEY_ALBUM, snap.currentTrack?.album ?: "")
                    .putLong(MediaMetadata.METADATA_KEY_DURATION, snap.durationMs)
                    .build()
            )
            val pbState = when {
                snap.playing -> PlaybackState.STATE_PLAYING
                snap.buffering -> PlaybackState.STATE_BUFFERING
                snap.paused -> PlaybackState.STATE_PAUSED
                else -> PlaybackState.STATE_STOPPED
            }
            mediaSession?.setPlaybackState(
                PlaybackState.Builder()
                    .setActions(
                        PlaybackState.ACTION_PLAY or PlaybackState.ACTION_PAUSE or
                            PlaybackState.ACTION_PLAY_PAUSE or PlaybackState.ACTION_STOP or
                            PlaybackState.ACTION_SKIP_TO_NEXT or PlaybackState.ACTION_SKIP_TO_PREVIOUS or
                            PlaybackState.ACTION_SEEK_TO
                    )
                    .setState(pbState, snap.positionMs, if (snap.playing) 1f else 0f)
                    .build()
            )
        }
        val now = SystemClock.elapsedRealtime()
        if (!forceDaemon && (now - lastDaemonPushMs) < 900L) return
        lastDaemonPushMs = now
        val payload = snap.toJson()
            .put("codec", snap.codecLabel)
            .put("seq", snapshotSeq.incrementAndGet())
            .toString()
        enqueue {
            var conn: HttpURLConnection? = null
            try {
                conn = (URL("$DAEMON_BASE/api/music/state").openConnection() as HttpURLConnection).apply {
                    requestMethod = "POST"
                    doOutput = true
                    connectTimeout = 800
                    readTimeout = 800
                    setRequestProperty("Content-Type", "application/json")
                }
                conn.outputStream.use { it.write(payload.toByteArray(Charsets.UTF_8)) }
                conn.responseCode
            } catch (_: Exception) {
            } finally { conn?.disconnect() }
        }
    }

    private fun parseTrack(obj: JSONObject?): StreamTrack? {
        if (obj == null) return null
        val id = obj.optString("id", "").trim()
        if (id.isEmpty()) return null
        return StreamTrack(
            id = id,
            title = obj.optString("title", "Трек"),
            artist = obj.optString("artist", ""),
            album = obj.optString("album", ""),
            coverUrl = obj.optString("coverUrl", ""),
            durationMs = obj.optLong("durationMs", 0L).coerceAtLeast(0L),
            liked = obj.optBoolean("liked", false),
            badge = obj.optString("badge", "")
        )
    }
}
