package com.openstation.launcher

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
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
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicLong

/**
 * Unified HTTPS FLAC/AAC/MP3 streaming player for Qobuz and Tidal.
 * Resolves fresh signed stream URLs via the local daemon right before playback
 * so CDN URLs never expire inside a queue.
 */
class DirectStreamPlayer(private val context: Context) {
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
    private val worker = Executors.newSingleThreadExecutor()
    private val lock = Any()

    private var mediaPlayer: MediaPlayer? = null
    private var mediaSession: MediaSession? = null
    private var focusRequest: AudioFocusRequest? = null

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
    private var currentArtwork: Bitmap? = null
    private var artworkTrackId = ""
    private var lastError = ""
    private var lastDaemonPushMs = 0L
    private val playGen = AtomicLong(0L)
    private val snapshotSeq = AtomicLong(1L)

    @Volatile var onActivationRequested: (() -> Unit)? = null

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
            currentTrack = first
            formatLabel = first.badge
            lastError = ""
        }
        startTrack(first)
    }

    fun handleAction(prov: String, action: String, obj: JSONObject? = null) {
        val cleanProv = prov.trim().lowercase()
        val act = action.trim().uppercase()
        synchronized(lock) {
            if (cleanProv.isNotEmpty() && provider.isNotEmpty() && provider != cleanProv) return
        }
        when (act) {
            "PLAY_PAUSE", "TOGGLE" -> if (isPlaying) pause() else resume()
            "PAUSE" -> pause()
            "RESUME", "PLAY", "PLAY_ONLY" -> resume()
            "STOP" -> stop()
            "NEXT", "MOVE_FORWARD" -> skip(1)
            "PREV", "PREVIOUS", "MOVE_BACKWARD" -> skip(-1)
            "SEEK_TO" -> seekTo(obj?.optLong("positionMs", 0L) ?: 0L)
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
            val mp = mediaPlayer ?: return
            if (!isPlaying && !isBuffering) return
            try { if (mp.isPlaying) mp.pause() } catch (_: Throwable) {}
            isPlaying = false
            isBuffering = false
            isPaused = true
            mainHandler.removeCallbacks(ticker)
        }
        emitSnapshot(forceDaemon = true)
    }

    fun resume() {
        val mp = synchronized(lock) { mediaPlayer }
        if (mp != null && synchronized(lock) { isPaused }) {
            if (requestFocus()) {
                synchronized(lock) {
                    try {
                        mp.start()
                        isPlaying = true
                        isPaused = false
                        lastError = ""
                    } catch (_: Throwable) {
                        val t = currentTrack ?: return
                        startTrack(t)
                        return
                    }
                }
                mainHandler.removeCallbacks(ticker)
                mainHandler.postDelayed(ticker, 1000L)
                emitSnapshot(forceDaemon = true)
            }
            return
        }
        val t = synchronized(lock) { currentTrack }
        if (t != null) startTrack(t)
    }

    fun stop() {
        playGen.incrementAndGet()
        synchronized(lock) {
            releasePlayerLocked()
            isPlaying = false
            isPaused = false
            isBuffering = false
            currentTrack = null
            formatLabel = ""
            abandonFocusLocked()
            try { mediaSession?.isActive = false } catch (_: Throwable) {}
            mainHandler.removeCallbacks(ticker)
        }
        emitSnapshot(forceDaemon = true)
    }

    fun stopSilently() {
        playGen.incrementAndGet()
        synchronized(lock) {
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
            val mp = mediaPlayer ?: return
            try { mp.seekTo(posMs.coerceAtLeast(0L).toInt()) } catch (_: Throwable) {}
        }
        emitSnapshot(forceDaemon = true)
    }

    private fun skip(delta: Int) {
        val next = synchronized(lock) {
            if (queue.isEmpty()) null else {
                var i = currentIndex + delta
                if (i >= queue.size) i = 0
                if (i < 0) i = queue.size - 1
                currentIndex = i
                currentTrack = queue[i]
                queue[i]
            }
        } ?: return
        startTrack(next)
    }

    private fun updateLikedFlag(liked: Boolean) {
        synchronized(lock) {
            currentTrack = currentTrack?.copy(liked = liked)
        }
        emitSnapshot(forceDaemon = true)
    }

    private fun toggleLikeRemote() {
        val snap = synchronized(lock) { Pair(provider, currentTrack) }
        val prov = snap.first
        val tr = snap.second ?: return
        val nextLiked = !tr.liked
        worker.execute {
            try {
                val url = URL("$DAEMON_BASE/api/music/$prov/like")
                val conn = (url.openConnection() as HttpURLConnection).apply {
                    requestMethod = "POST"
                    doOutput = true
                    connectTimeout = 4000
                    readTimeout = 4000
                    setRequestProperty("Content-Type", "application/json")
                }
                val payload = JSONObject().put("trackId", tr.id).put("liked", nextLiked).toString()
                conn.outputStream.use { it.write(payload.toByteArray(Charsets.UTF_8)) }
                if (conn.responseCode in 200..299) updateLikedFlag(nextLiked)
                conn.disconnect()
            } catch (_: Throwable) {}
        }
    }

    private fun startTrack(track: StreamTrack) {
        val gen = playGen.incrementAndGet()
        val prov = synchronized(lock) {
            releasePlayerLocked()
            isPlaying = false
            isPaused = false
            isBuffering = true
            lastError = ""
            currentTrack = track
            provider
        }
        emitSnapshot(forceDaemon = true)
        loadArtworkAsync(track)
        worker.execute {
            if (released || gen != playGen.get()) return@execute
            try {
                val encId = URLEncoder.encode(track.id, "UTF-8")
                val conn = (URL("$DAEMON_BASE/api/music/$prov/resolve?id=$encId").openConnection() as HttpURLConnection).apply {
                    connectTimeout = 8000
                    readTimeout = 10000
                }
                val code = conn.responseCode
                val body = (if (code in 200..299) conn.inputStream else conn.errorStream)
                    ?.bufferedReader()?.use { it.readText() }.orEmpty()
                conn.disconnect()
                if (released || gen != playGen.get()) return@execute
                val j = if (body.isNotBlank()) JSONObject(body) else JSONObject()
                val streamUrl = j.optString("url", "")
                if (code !in 200..299 || streamUrl.isBlank()) {
                    synchronized(lock) {
                        isBuffering = false
                        lastError = j.optString("error", "Не удалось получить поток ($code)")
                    }
                    emitSnapshot(forceDaemon = true)
                    return@execute
                }
                val fmt = j.optString("formatLabel", track.badge)
                if (!requestFocus()) {
                    synchronized(lock) {
                        isBuffering = false
                        lastError = "Не удалось получить аудиофокус"
                    }
                    emitSnapshot(forceDaemon = true)
                    return@execute
                }
                val mp = MediaPlayer()
                mp.setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build()
                )
                mp.setDataSource(streamUrl)
                mp.setOnPreparedListener { player ->
                    if (released || gen != playGen.get()) {
                        try { player.release() } catch (_: Throwable) {}
                        return@setOnPreparedListener
                    }
                    synchronized(lock) {
                        formatLabel = fmt
                        applyVolumeLocked()
                        player.start()
                        isBuffering = false
                        isPaused = false
                        isPlaying = true
                        ensureMediaSessionLocked()
                    }
                    mainHandler.removeCallbacks(ticker)
                    mainHandler.postDelayed(ticker, 1000L)
                    emitSnapshot(forceDaemon = true)
                }
                mp.setOnCompletionListener {
                    if (gen != playGen.get()) return@setOnCompletionListener
                    // Never release the completing MediaPlayer synchronously on its own callback thread.
                    mainHandler.post {
                        if (released || gen != playGen.get()) return@post
                        val (rep, cur, hasNext) = synchronized(lock) {
                            Triple(repeatMode, currentTrack, currentIndex + 1 < queue.size)
                        }
                        when {
                            rep == "track" && cur != null -> startTrack(cur)
                            hasNext || rep == "all" -> skip(1)
                            else -> {
                                synchronized(lock) {
                                    isPlaying = false
                                    isPaused = false
                                    isBuffering = false
                                    releasePlayerLocked()
                                    abandonFocusLocked()
                                }
                                emitSnapshot(forceDaemon = true)
                            }
                        }
                    }
                }
                mp.setOnErrorListener { _, what, extra ->
                    if (gen == playGen.get()) {
                        Log.w(TAG, "$prov MediaPlayer error what=$what extra=$extra")
                        synchronized(lock) {
                            isPlaying = false
                            isBuffering = false
                            isPaused = false
                            lastError = "Ошибка воспроизведения потока ($what)"
                        }
                        emitSnapshot(forceDaemon = true)
                    }
                    true
                }
                synchronized(lock) {
                    if (gen != playGen.get()) {
                        try { mp.release() } catch (_: Throwable) {}
                        return@execute
                    }
                    mediaPlayer = mp
                }
                mp.prepareAsync()
            } catch (t: Throwable) {
                if (gen == playGen.get()) {
                    synchronized(lock) {
                        isBuffering = false
                        lastError = t.message ?: "Ошибка подключения к потоку"
                    }
                    emitSnapshot(forceDaemon = true)
                }
            }
        }
    }

    private fun loadArtworkAsync(track: StreamTrack) {
        if (track.coverUrl.isBlank()) return
        worker.execute {
            try {
                val conn = (URL(track.coverUrl).openConnection() as HttpURLConnection).apply {
                    connectTimeout = 5000
                    readTimeout = 5000
                }
                if (conn.responseCode == 200) {
                    val bmp = BitmapFactory.decodeStream(conn.inputStream)
                    if (bmp != null) {
                        synchronized(lock) {
                            if (currentTrack?.id == track.id) {
                                currentArtwork = bmp
                                artworkTrackId = track.id
                            }
                        }
                        emitSnapshot(forceDaemon = false)
                    }
                }
                conn.disconnect()
            } catch (_: Throwable) {}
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
        val req = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build()
            )
            .setOnAudioFocusChangeListener(focusListener, mainHandler)
            .build()
        focusRequest = req
        return audioManager?.requestAudioFocus(req) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED
    }

    private fun abandonFocusLocked() {
        focusRequest?.let { try { audioManager?.abandonAudioFocusRequest(it) } catch (_: Throwable) {} }
        focusRequest = null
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
        worker.execute {
            try {
                val conn = (URL("$DAEMON_BASE/api/music/state").openConnection() as HttpURLConnection).apply {
                    requestMethod = "POST"
                    doOutput = true
                    connectTimeout = 800
                    readTimeout = 800
                    setRequestProperty("Content-Type", "application/json")
                }
                conn.outputStream.use { it.write(payload.toByteArray(Charsets.UTF_8)) }
                conn.responseCode
                conn.disconnect()
            } catch (_: Throwable) {}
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
