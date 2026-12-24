package com.openstation.mobile

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.drawable.Icon
import android.media.MediaMetadata
import android.media.session.MediaSession
import android.media.session.PlaybackState
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.SystemClock
import android.util.Base64
import android.util.Log
import okhttp3.Call
import okhttp3.Callback
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import org.json.JSONObject
import java.io.IOException
import java.util.concurrent.TimeUnit

/**
 * Keeps the station player visible in the Android notification shade and
 * publishes the shared state snapshot used by the quick panel and widget.
 *
 * Transport goes through StationTransportManager so commands and telemetry
 * work over LAN Wi-Fi, Bluetooth, or the automatic LAN/BT failover.
 */
class PlaybackService : Service(), StationTransportManager.Listener {

    private lateinit var session: MediaSession
    private lateinit var notifications: NotificationManager
    private lateinit var transport: StationTransportManager
    private lateinit var handler: Handler
    private val imageClient = OkHttpClient.Builder()
        .connectTimeout(5, TimeUnit.SECONDS)
        .readTimeout(8, TimeUnit.SECONDS)
        .build()

    private var music = StationMusic()
    private var assistant = StationAssistant()
    private var meta = StationMeta()
    private var connected = false
    private var foregroundStarted = false
    private var stopScheduled = false
    private var lastStateAt = SystemClock.elapsedRealtime()
    private var coverUrl: String = ""
    private var cover: Bitmap? = null
    private var lastMetadataKey = ""
    private var lastNotificationKey = ""
    private var lastWidgetKey = ""
    private var hint: String? = null
    @Volatile private var destroyed = false

    private val idleRunnable = Runnable {
        if (!music.isActive && !assistant.isBusy) hidePlayer()
    }
    private val stopRunnable = Runnable {
        if (!music.isActive && !assistant.isBusy && !foregroundStarted) {
            stopSelf()
        }
    }

    override fun onCreate() {
        super.onCreate()
        handler = Handler(Looper.getMainLooper())
        notifications = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        createChannel()

        session = MediaSession(this, "OpenStationMobile")
        session.setFlags(
            MediaSession.FLAG_HANDLES_MEDIA_BUTTONS or
                MediaSession.FLAG_HANDLES_TRANSPORT_CONTROLS
        )
        session.setCallback(object : MediaSession.Callback() {
            override fun onPlay() = ensurePlaying()
            override fun onPause() {
                if (music.playing) performMusicAction("PLAY_PAUSE")
            }
            override fun onSkipToNext() = performMusicAction("NEXT")
            override fun onSkipToPrevious() = performMusicAction("PREV")
            override fun onStop() {
                if (music.playing) performMusicAction("PLAY_PAUSE")
            }
            override fun onCustomAction(action: String, extras: Bundle?) {
                when (action) {
                    ACTION_LIKE -> performMusicAction("LIKE")
                }
            }
        })
        session.isActive = false
        transport = StationTransportManager.get(this)
        transport.addListener(this)
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val store = StationStore(this)
        val stored = store.current()
        val explicitUrl = intent?.getStringExtra(EXTRA_BASE_URL).orEmpty().trim().trimEnd('/')
        val requestedUrl = explicitUrl.ifBlank { stored?.baseUrl.orEmpty().trim().trimEnd('/') }
        val snap = transport.snapshot()
        if (!snap.isConnected && snap.mode != StationTransportManager.TransportMode.SEARCHING) {
            if (requestedUrl.isNotBlank() || stored != null) {
                transport.startAutoConnect(
                    explicitBaseUrl = requestedUrl.ifBlank { null },
                    explicitBtAddress = stored?.btAddress?.takeIf { it.isNotBlank() },
                )
            }
        }

        // The activity calls start() on resume: keep the bridge alive while the
        // app is open even if playback is currently idle.
        stopScheduled = false
        handler.removeCallbacks(stopRunnable)

        when (intent?.action) {
            ACTION_PLAY_PAUSE -> ensurePlaying()
            ACTION_PREV -> performMusicAction("PREV")
            ACTION_NEXT -> performMusicAction("NEXT")
            ACTION_LIKE -> performMusicAction("LIKE")
            ACTION_ALICE -> toggleAssistant()
            ACTION_MY_WAVE -> playMyWave()
            ACTION_TOGGLE_MIC -> toggleMicrophone()
            ACTION_VOLUME_SET -> {
                val percent = intent.getIntExtra(EXTRA_VOLUME_PERCENT, -1)
                if (percent in 0..100) setVolume(percent)
            }
            ACTION_SEEK_TO -> {
                val ms = intent.getLongExtra(EXTRA_SEEK_POSITION_MS, -1L)
                if (ms >= 0L) seekTo(ms)
            }
        }
        return START_STICKY
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onDestroy() {
        destroyed = true
        if (this::transport.isInitialized) transport.removeListener(this)
        handler.removeCallbacksAndMessages(null)
        session.isActive = false
        session.release()
        super.onDestroy()
    }

    // --- StationTransportManager.Listener ---------------------------------

    override fun onTransportStateChanged(snapshot: StationTransportManager.ConnectionSnapshot) {
        if (destroyed) return
        val wasConnected = connected
        connected = snapshot.isConnected
        var metaChanged = false
        if (snapshot.firmware.isNotBlank() && snapshot.firmware != meta.firmwareVersion) {
            meta = meta.copy(firmwareVersion = snapshot.firmware)
            metaChanged = true
        }
        if (snapshot.stationName.isNotBlank() && snapshot.stationName != meta.stationName) {
            meta = meta.copy(stationName = snapshot.stationName)
            metaChanged = true
        }
        if (wasConnected != connected || metaChanged) {
            publishBus()
            if (foregroundStarted) rebuildNotification()
        }
    }

    override fun onTelemetryMessage(rawWsJson: String) {
        if (destroyed) return
        handler.post { handleTransportMessage(rawWsJson) }
    }

    private fun handleTransportMessage(rawWsJson: String) {
        if (destroyed) return
        try {
            val msg = JSONObject(rawWsJson)
            when (msg.optString("type")) {
                "telemetry" -> {
                    val data = msg.optJSONObject("data") ?: return
                    val newMeta = parseStationMeta(data, meta)
                    if (newMeta != meta) {
                        meta = newMeta
                        publishBus()
                    }
                    val parsedMusic = StationMusic.fromJson(data.optJSONObject("music")) ?: return
                    val parsedAssistant = StationAssistant.fromJson(data.optJSONObject("assistant"))
                    applyStationState(parsedMusic, parsedAssistant)
                }
                "assistant_event" -> {
                    val state = msg.optString("state", "idle")
                    val active = state != "idle" && state != "error"
                    applyAssistantEvent(state, msg.optString("text", "").ifBlank { null }, active)
                }
            }
        } catch (e: Exception) {
            Log.w(TAG, "Cannot parse transport message", e)
        }
    }

    private fun applyStationState(newMusic: StationMusic, newAssistant: StationAssistant?) {
        val activeBefore = music.isActive
        music = newMusic
        lastStateAt = SystemClock.elapsedRealtime()
        if (newAssistant != null) assistant = newAssistant
        if (music.coverUrl != coverUrl) loadCover(music.coverUrl)
        publishBus()

        if (music.isActive) {
            stopScheduled = false
            handler.removeCallbacks(idleRunnable)
            handler.removeCallbacks(stopRunnable)
            if (!foregroundStarted) {
                publish()
                startForegroundSafely()
            } else {
                publish()
            }
        } else if (activeBefore) {
            publish()
            handler.removeCallbacks(idleRunnable)
            handler.postDelayed(idleRunnable, 3_000)
        }
    }

    private fun applyAssistantEvent(state: String, text: String?, active: Boolean) {
        assistant = StationAssistant(state, active)
        if (state == "error" && !text.isNullOrBlank()) {
            hint = text
            handler.postDelayed({
                hint = null
                if (foregroundStarted) rebuildNotification()
            }, 4_000)
        }
        publishBus()
        if (foregroundStarted) rebuildNotification()
    }

    private fun onCommandResult(command: String, ok: Boolean) {
        if (destroyed || ok) return
        hint = if (command == "assistant") {
            getString(R.string.notif_assistant_unavailable)
        } else {
            getString(R.string.notif_no_connection)
        }
        if (foregroundStarted) rebuildNotification()
        handler.postDelayed({
            hint = null
            if (foregroundStarted) rebuildNotification()
        }, 4_000)
    }

    // --- Actions ---------------------------------------------------------

    private fun executeTransport(
        method: String,
        path: String,
        body: String,
        command: String? = null,
        onDone: ((Boolean) -> Unit)? = null,
    ) {
        transport.executeApiAsync(method, path, "application/json", body) { res ->
            val ok = res.status in 200..299
            handler.post {
                if (destroyed) return@post
                if (command != null) onCommandResult(command, ok)
                onDone?.invoke(ok)
            }
        }
    }

    private fun performMusicAction(action: String) {
        when (val plan = MusicActionRouter.plan(action, music)) {
            is MusicActionPlan.Post -> executeTransport(
                "POST",
                plan.path,
                plan.body.toString(),
                plan.command,
            )
            is MusicActionPlan.ToggleRadioFavorite ->
                toggleRadioFavoriteViaTransport(plan.trackId)
            null -> Unit
        }
    }

    private fun toggleRadioFavoriteViaTransport(trackId: String) {
        transport.executeApiAsync("GET", "/api/radio/state") { res ->
            if (res.status !in 200..299) {
                handler.post { onCommandResult("music", false) }
                return@executeApiAsync
            }
            try {
                val root = JSONObject(res.body)
                val activeId = if (trackId.startsWith("radio:")) {
                    trackId.substring("radio:".length)
                } else {
                    root.optString("lastStationId", "")
                }
                if (activeId.isBlank()) {
                    handler.post { onCommandResult("music", false) }
                    return@executeApiAsync
                }
                var favorite = false
                val stations = root.optJSONArray("stations")
                if (stations != null) {
                    for (i in 0 until stations.length()) {
                        val st = stations.optJSONObject(i) ?: continue
                        if (st.optString("id") == activeId) {
                            favorite = st.optBoolean("favorite", false)
                            break
                        }
                    }
                }
                val body = JSONObject()
                    .put("action", "favorite")
                    .put("id", activeId)
                    .put("favorite", !favorite)
                executeTransport("POST", "/api/radio/stations", body.toString(), "music")
            } catch (_: Throwable) {
                handler.post { onCommandResult("music", false) }
            }
        }
    }

    private fun playMyWave() {
        val body = JSONObject()
            .put("cmd", "play_my_wave")
            .put("mood", "any")
            .put("openUi", false)
        executeTransport("POST", "/api/music/command", body.toString(), "music")
    }

    private fun setVolume(percent: Int) {
        val body = JSONObject().put("percent", percent.coerceIn(0, 100))
        executeTransport("POST", "/api/audio/volume", body.toString(), "volume")
    }

    private fun seekTo(positionMs: Long) {
        val body = JSONObject()
            .put("cmd", "music_action")
            .put("action", "SEEK_TO")
            .put("positionMs", positionMs.coerceAtLeast(0L))
        executeTransport("POST", "/api/music/command", body.toString(), "music")
    }

    private fun toggleMicrophone() {
        val body = JSONObject().put(
            "audio",
            JSONObject().put("micMuted", !meta.micMuted),
        )
        executeTransport("POST", "/api/config", body.toString(), "mic")
    }

    private fun ensurePlaying() {
        when {
            music.playing -> Unit
            music.paused -> performMusicAction("PLAY_PAUSE")
            else -> playMyWave()
        }
    }

    private fun toggleAssistant() {
        val busy = assistant.isBusy
        val path = if (busy) "/api/assistant/stop" else "/api/assistant/trigger"
        val body = if (busy) "{}" else JSONObject().put("reason", "mobile").toString()
        executeTransport("POST", path, body, "assistant")
    }

    // --- State bus / widget ----------------------------------------------

    private fun publishBus() {
        val snapshot = StationSnapshot(
            music = music,
            assistant = assistant,
            meta = meta,
            connected = connected,
            baseUrl = transport.snapshot().lanBaseUrl,
            updatedAtElapsedMs = lastStateAt,
        )
        StationStateBus.updateSnapshot(snapshot)
        updateWidgetIfNeeded(snapshot)
    }

    private fun updateWidgetIfNeeded(snapshot: StationSnapshot) {
        val m = snapshot.music
        val key = "${m.trackId}|${m.title}|${m.artist}|${m.album}|${m.sourceLabel}|" +
            "${m.sourceType}|${m.playing}|${m.paused}|${m.buffering}|${m.liked}|" +
            "${snapshot.assistant.isBusy}|${snapshot.assistant.state}|${snapshot.connected}|" +
            "${System.identityHashCode(StationStateBus.cover)}"
        if (key == lastWidgetKey) return
        lastWidgetKey = key
        StationWidgetProvider.updateAll(this)
    }

    // --- Publishing state ------------------------------------------------

    private fun publish() {
        if (!music.isActive) return
        session.isActive = true
        val metadataKey = "${music.trackId}|${music.title}|${music.artist}|" +
            "${music.album}|${music.sourceLabel}|${music.sourceType}|" +
            "${music.durationMs}|${cover != null}"
        if (metadataKey != lastMetadataKey) {
            session.setMetadata(buildMetadata())
            lastMetadataKey = metadataKey
        }
        session.setPlaybackState(buildPlaybackState())
        if (foregroundStarted) {
            rebuildNotification()
        }
    }

    private fun buildMetadata(): MediaMetadata {
        val builder = MediaMetadata.Builder()
            .putString(MediaMetadata.METADATA_KEY_TITLE, music.displayTitle)
            .putString(MediaMetadata.METADATA_KEY_ARTIST, music.displayArtist)
            .putString(
                MediaMetadata.METADATA_KEY_ALBUM,
                music.album.ifBlank { music.sourceLabel },
            )
            .putLong(MediaMetadata.METADATA_KEY_DURATION, music.durationMs)
            .putString(MediaMetadata.METADATA_KEY_MEDIA_ID, music.trackId)
        cover?.let { builder.putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, it) }
        return builder.build()
    }

    private fun buildPlaybackState(): PlaybackState {
        val state = when {
            music.buffering -> PlaybackState.STATE_BUFFERING
            music.playing -> PlaybackState.STATE_PLAYING
            music.paused -> PlaybackState.STATE_PAUSED
            else -> PlaybackState.STATE_NONE
        }
        var position = music.positionMs
        if (music.playing) {
            position += SystemClock.elapsedRealtime() - lastStateAt
        }
        if (music.durationMs > 0) position = position.coerceIn(0L, music.durationMs)
        val actions = PlaybackState.ACTION_PLAY or
            PlaybackState.ACTION_PAUSE or
            PlaybackState.ACTION_PLAY_PAUSE or
            PlaybackState.ACTION_SKIP_TO_NEXT or
            PlaybackState.ACTION_SKIP_TO_PREVIOUS or
            PlaybackState.ACTION_STOP
        val likeIcon = if (music.liked) R.drawable.ic_like_filled else R.drawable.ic_like
        val likeLabel = getString(if (music.liked) R.string.action_unlike else R.string.action_like)
        return PlaybackState.Builder()
            .setActions(actions)
            .addCustomAction(PlaybackState.CustomAction.Builder(ACTION_LIKE, likeLabel, likeIcon).build())
            .setState(state, position, if (music.playing) 1f else 0f)
            .build()
    }

    private fun startForegroundSafely() {
        if (foregroundStarted) return
        val notification = buildNotification()
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                startForeground(
                    NOTIFICATION_ID,
                    notification,
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK,
                )
            } else {
                startForeground(NOTIFICATION_ID, notification)
            }
            foregroundStarted = true
        } catch (e: Exception) {
            Log.w(TAG, "startForeground refused", e)
            notifications.notify(NOTIFICATION_ID, notification)
            foregroundStarted = true
        }
    }

    private fun rebuildNotification() {
        if (!foregroundStarted) return
        val key = "${music.trackId}|${music.title}|${music.artist}|" +
            "${music.sourceLabel}|${music.sourceType}|${music.playing}|${music.paused}|" +
            "${music.buffering}|${music.liked}|${music.shuffle}|${assistant.isBusy}|" +
            "$connected|${hint.orEmpty()}|${cover != null}"
        if (key == lastNotificationKey) return
        lastNotificationKey = key
        notifications.notify(NOTIFICATION_ID, buildNotification())
    }

    private fun hidePlayer() {
        if (music.isActive || assistant.isBusy) return
        session.isActive = false
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
            stopForeground(STOP_FOREGROUND_REMOVE)
        } else {
            @Suppress("DEPRECATION")
            stopForeground(true)
        }
        foregroundStarted = false
        lastNotificationKey = ""
        notifications.cancel(NOTIFICATION_ID)
        if (!stopScheduled) {
            stopScheduled = true
            handler.postDelayed(stopRunnable, STOP_DELAY_MS)
        }
    }

    private fun buildNotification(): Notification {
        val contentIntent = PendingIntent.getActivity(
            this,
            REQUEST_CONTENT,
            Intent(this, MainActivity::class.java).apply {
                flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
            },
            pendingFlags(),
        )
        session.setSessionActivity(contentIntent)

        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }
        builder
            .setSmallIcon(R.drawable.ic_stat_station)
            .setContentTitle(music.displayTitle)
            .setContentText(contentText())
            .setSubText(subText())
            .setContentIntent(contentIntent)
            .setVisibility(Notification.VISIBILITY_PUBLIC)
            .setCategory(Notification.CATEGORY_TRANSPORT)
            .setOnlyAlertOnce(true)
            .setShowWhen(false)
            .setOngoing(music.playing)
            .setStyle(
                Notification.MediaStyle()
                    .setMediaSession(session.sessionToken)
                    // Compact view: prev / play-pause / next; like and Alice
                    // remain in the expanded notification.
                    .setShowActionsInCompactView(1, 2, 3)
            )

        cover?.let { builder.setLargeIcon(it) }

        builder.addAction(action(
            if (music.liked) R.drawable.ic_like_filled else R.drawable.ic_like,
            getString(if (music.liked) R.string.action_unlike else R.string.action_like),
            ACTION_LIKE,
            REQUEST_LIKE,
        ))
        builder.addAction(action(
            R.drawable.ic_prev,
            getString(R.string.action_previous),
            ACTION_PREV,
            REQUEST_PREV,
        ))
        builder.addAction(action(
            if (music.playing) R.drawable.ic_pause else R.drawable.ic_play,
            getString(if (music.playing) R.string.action_pause else R.string.action_play),
            ACTION_PLAY_PAUSE,
            REQUEST_PLAY,
        ))
        builder.addAction(action(
            R.drawable.ic_next,
            getString(R.string.action_next),
            ACTION_NEXT,
            REQUEST_NEXT,
        ))
        builder.addAction(action(
            if (assistant.isBusy) R.drawable.ic_stop else R.drawable.ic_mic,
            getString(if (assistant.isBusy) R.string.action_stop_alice else R.string.action_alice),
            ACTION_ALICE,
            REQUEST_ALICE,
        ))
        return builder.build()
    }

    private fun contentText(): String = when {
        hint != null -> hint!!
        !connected -> getString(R.string.notif_no_connection)
        else -> music.displayArtist.ifBlank {
            music.album.ifBlank { getString(R.string.notif_music_fallback) }
        }
    }

    private fun subText(): String? = when (assistant.state) {
        "listening" -> getString(R.string.notif_alice_listening)
        "thinking" -> getString(R.string.notif_alice_thinking)
        "speaking" -> getString(R.string.notif_alice_speaking)
        "connecting" -> getString(R.string.notif_alice_connecting)
        else -> music.sourceLabel.ifBlank { null }
    }

    private fun action(icon: Int, title: String, action: String, request: Int): Notification.Action {
        val intent = Intent(this, PlaybackService::class.java).setAction(action)
        val pending = PendingIntent.getService(this, request, intent, pendingFlags())
        return Notification.Action.Builder(
            Icon.createWithResource(this, icon),
            title,
            pending,
        ).build()
    }

    private fun pendingFlags(): Int =
        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE

    private fun createChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val channel = NotificationChannel(
            CHANNEL_ID,
            getString(R.string.notif_channel_music),
            NotificationManager.IMPORTANCE_LOW,
        ).apply {
            description = getString(R.string.notif_channel_music_desc)
            setShowBadge(false)
            setSound(null, null)
            enableVibration(false)
            lockscreenVisibility = Notification.VISIBILITY_PUBLIC
        }
        notifications.createNotificationChannel(channel)
    }

    private fun loadCover(url: String) {
        coverUrl = url
        cover = null
        lastMetadataKey = ""
        StationStateBus.updateCover(null)
        if (url.isBlank()) {
            if (foregroundStarted) rebuildNotification()
            publishBus()
            return
        }
        // Relative cover URLs: use LAN directly when known, otherwise route
        // through transport (works over Bluetooth as well).
        if (url.startsWith("/")) {
            val lan = transport.snapshot().lanBaseUrl.trimEnd('/')
            if (lan.isNotEmpty()) {
                loadCoverHttp(lan + url, url)
            } else {
                transport.executeApiAsync("GET", url) { res ->
                    if (res.status !in 200..299) return@executeApiAsync
                    val bytes = if (res.isBase64) {
                        Base64.decode(res.body, Base64.DEFAULT)
                    } else {
                        res.body.toByteArray(Charsets.UTF_8)
                    }
                    val bitmap = decodeCover(bytes) ?: return@executeApiAsync
                    handler.post {
                        if (coverUrl == url) {
                            cover = bitmap
                            lastMetadataKey = ""
                            StationStateBus.updateCover(bitmap)
                            publishBus()
                            if (music.isActive) publish()
                        }
                    }
                }
            }
            return
        }
        val resolved = if (url.startsWith("//")) "https:$url" else url
        if (!resolved.startsWith("http://") && !resolved.startsWith("https://")) return
        loadCoverHttp(resolved, url)
    }

    private fun loadCoverHttp(resolved: String, originalUrl: String) {
        val request = try {
            Request.Builder().url(resolved).build()
        } catch (_: Exception) {
            return
        }
        imageClient.newCall(request).enqueue(object : Callback {
            override fun onFailure(call: Call, e: IOException) {
                Log.d(TAG, "Cover failed: ${e.message}")
            }

            override fun onResponse(call: Call, response: Response) {
                response.use {
                    if (!it.isSuccessful) return
                    val bytes = it.body?.bytes() ?: return
                    val bitmap = decodeCover(bytes) ?: return
                    handler.post {
                        if (coverUrl == originalUrl) {
                            cover = bitmap
                            lastMetadataKey = ""
                            StationStateBus.updateCover(bitmap)
                            publishBus()
                            if (music.isActive) publish()
                        }
                    }
                }
            }
        })
    }

    private fun decodeCover(bytes: ByteArray): Bitmap? {
        return try {
            val options = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options)
            var sample = 1
            while (options.outWidth / sample > MAX_COVER_PX ||
                options.outHeight / sample > MAX_COVER_PX
            ) {
                sample *= 2
            }
            val decodeOptions = BitmapFactory.Options().apply { inSampleSize = sample }
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, decodeOptions)
        } catch (e: OutOfMemoryError) {
            Log.w(TAG, "Cover too large", e)
            null
        } catch (e: Exception) {
            Log.w(TAG, "Cover decode failed", e)
            null
        }
    }

    companion object {
        private const val TAG = "PlaybackService"
        private const val CHANNEL_ID = "openstation_music"
        private const val NOTIFICATION_ID = 0x51A7
        private const val STOP_DELAY_MS = 5 * 60 * 1000L
        private const val MAX_COVER_PX = 320

        private const val EXTRA_BASE_URL = "base_url"

        const val ACTION_PLAY_PAUSE = "com.openstation.mobile.PLAY_PAUSE"
        const val ACTION_PREV = "com.openstation.mobile.PREV"
        const val ACTION_NEXT = "com.openstation.mobile.NEXT"
        const val ACTION_LIKE = "com.openstation.mobile.LIKE"
        const val ACTION_ALICE = "com.openstation.mobile.ALICE"
        const val ACTION_MY_WAVE = "com.openstation.mobile.MY_WAVE"
        const val ACTION_TOGGLE_MIC = "com.openstation.mobile.TOGGLE_MIC"
        const val ACTION_VOLUME_SET = "com.openstation.mobile.VOLUME_SET"
        const val ACTION_SEEK_TO = "com.openstation.mobile.SEEK_TO"
        const val EXTRA_VOLUME_PERCENT = "percent"
        const val EXTRA_SEEK_POSITION_MS = "position_ms"

        const val REQUEST_CONTENT = 100
        const val REQUEST_LIKE = 101
        const val REQUEST_PREV = 102
        const val REQUEST_PLAY = 103
        const val REQUEST_NEXT = 104
        const val REQUEST_ALICE = 105
        const val REQUEST_WAVE = 106
        const val REQUEST_MIC = 107

        fun commandIntent(context: Context, action: String): Intent =
            Intent(context, PlaybackService::class.java).setAction(action)

        fun volumeIntent(context: Context, percent: Int): Intent =
            Intent(context, PlaybackService::class.java)
                .setAction(ACTION_VOLUME_SET)
                .putExtra(EXTRA_VOLUME_PERCENT, percent.coerceIn(0, 100))

        fun seek(context: Context, positionMs: Long) {
            try {
                context.startService(
                    Intent(context, PlaybackService::class.java)
                        .setAction(ACTION_SEEK_TO)
                        .putExtra(EXTRA_SEEK_POSITION_MS, positionMs.coerceAtLeast(0L))
                )
            } catch (e: Exception) {
                Log.w(TAG, "Cannot seek", e)
            }
        }

        fun dispatch(context: Context, action: String) {
            try {
                context.startService(commandIntent(context, action))
            } catch (e: Exception) {
                Log.w(TAG, "Cannot dispatch action $action", e)
            }
        }

        fun setVolume(context: Context, percent: Int) {
            try {
                context.startService(volumeIntent(context, percent))
            } catch (e: Exception) {
                Log.w(TAG, "Cannot set volume", e)
            }
        }

        fun start(context: Context, baseUrl: String) {
            try {
                context.startService(
                    Intent(context, PlaybackService::class.java)
                        .putExtra(EXTRA_BASE_URL, baseUrl)
                )
            } catch (e: Exception) {
                Log.w(TAG, "Cannot start playback service", e)
            }
        }
    }
}
