package com.openstation.mobile

import android.app.Activity
import android.content.Intent
import android.graphics.Bitmap
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.View
import android.widget.Button
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.SeekBar
import android.widget.TextView
import android.widget.Toast
import kotlin.math.roundToInt

/**
 * Trial variant C (on top of B): a native quick-control screen backed by the
 * same PlaybackService WebSocket used by the media notification. It does not
 * duplicate the full station UI, only the controls that are slow to reach in
 * the WebView (now playing, provider-aware transport, volume, microphone,
 * Alice, My Wave and shortcuts into the panel).
 */
class QuickPanelActivity : Activity(), StationStateBus.Listener {

    private lateinit var store: StationStore
    private var baseUrl: String = ""
    private var snapshot = StationSnapshot()
    private var cover: Bitmap? = null
    private var volumeDragging = false
    private var seekDragging = false

    private lateinit var statusText: TextView
    private lateinit var coverImage: ImageView
    private lateinit var sourceText: TextView
    private lateinit var titleText: TextView
    private lateinit var artistText: TextView
    private lateinit var assistantStateText: TextView
    private lateinit var positionText: TextView
    private lateinit var seekBar: SeekBar
    private lateinit var durationText: TextView
    private lateinit var likeButton: ImageButton
    private lateinit var prevButton: ImageButton
    private lateinit var playPauseButton: ImageButton
    private lateinit var nextButton: ImageButton
    private lateinit var assistantButton: ImageButton
    private lateinit var waveButton: Button
    private lateinit var volumeValue: TextView
    private lateinit var volDownButton: Button
    private lateinit var volumeSeek: SeekBar
    private lateinit var volUpButton: Button
    private lateinit var micButton: Button
    private lateinit var openRemoteButton: Button
    private lateinit var findSettingsButton: Button
    private lateinit var openStationButton: Button
    private lateinit var changeStationButton: Button

    private val handler = Handler(Looper.getMainLooper())
    private val ticker = object : Runnable {
        override fun run() {
            updateProgress()
            handler.postDelayed(this, 500)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_quick_panel)
        store = StationStore(this)
        val current = store.current()
        baseUrl = intent.getStringExtra(IntentKeys.EXTRA_BASE_URL)?.takeIf { it.isNotBlank() }
            ?: current?.baseUrl.orEmpty()
        if (current == null && baseUrl.isBlank()) {
            startActivity(Intent(this, SetupActivity::class.java))
            finish()
            return
        }
        bindViews()
        setupListeners()
        PlaybackService.start(this, baseUrl)
    }

    override fun onStart() {
        super.onStart()
        val current = store.current()
        if (current == null && baseUrl.isBlank()) return
        if (current != null && current.baseUrl.isNotBlank()) {
            baseUrl = current.baseUrl
        }
        PlaybackService.start(this, baseUrl)
        StationStateBus.addListener(this)
        handler.post(ticker)
    }

    override fun onStop() {
        super.onStop()
        StationStateBus.removeListener(this)
        handler.removeCallbacks(ticker)
    }

    private fun bindViews() {
        statusText = findViewById(R.id.quickStatus)
        coverImage = findViewById(R.id.coverImage)
        sourceText = findViewById(R.id.sourceText)
        titleText = findViewById(R.id.titleText)
        artistText = findViewById(R.id.artistText)
        assistantStateText = findViewById(R.id.assistantStateText)
        positionText = findViewById(R.id.positionText)
        seekBar = findViewById(R.id.seekBar)
        durationText = findViewById(R.id.durationText)
        likeButton = findViewById(R.id.likeButton)
        prevButton = findViewById(R.id.prevButton)
        playPauseButton = findViewById(R.id.playPauseButton)
        nextButton = findViewById(R.id.nextButton)
        assistantButton = findViewById(R.id.assistantButton)
        waveButton = findViewById(R.id.waveButton)
        volumeValue = findViewById(R.id.volumeValue)
        volDownButton = findViewById(R.id.volDownButton)
        volumeSeek = findViewById(R.id.volumeSeek)
        volUpButton = findViewById(R.id.volUpButton)
        micButton = findViewById(R.id.micButton)
        openRemoteButton = findViewById(R.id.openRemoteButton)
        findSettingsButton = findViewById(R.id.findSettingsButton)
        openStationButton = findViewById(R.id.openStationButton)
        changeStationButton = findViewById(R.id.changeStationButton)
        coverImage.clipToOutline = true
    }

    private fun setupListeners() {
        likeButton.setOnClickListener {
            if (snapshot.music.sourceType != "external") {
                PlaybackService.dispatch(this, PlaybackService.ACTION_LIKE)
            }
        }
        prevButton.setOnClickListener {
            PlaybackService.dispatch(this, PlaybackService.ACTION_PREV)
        }
        playPauseButton.setOnClickListener {
            PlaybackService.dispatch(this, PlaybackService.ACTION_PLAY_PAUSE)
        }
        nextButton.setOnClickListener {
            PlaybackService.dispatch(this, PlaybackService.ACTION_NEXT)
        }
        assistantButton.setOnClickListener {
            PlaybackService.dispatch(this, PlaybackService.ACTION_ALICE)
        }
        waveButton.setOnClickListener {
            PlaybackService.dispatch(this, PlaybackService.ACTION_MY_WAVE)
        }
        micButton.setOnClickListener {
            PlaybackService.dispatch(this, PlaybackService.ACTION_TOGGLE_MIC)
        }

        seekBar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onStartTrackingTouch(seekBar: SeekBar?) {
                seekDragging = true
            }

            override fun onProgressChanged(seekBar: SeekBar?, progress: Int, fromUser: Boolean) {
                if (!fromUser) return
                val dur = snapshot.music.durationMs
                if (dur > 0) {
                    positionText.text = formatMediaTime((progress / 1000.0 * dur).toLong())
                }
            }

            override fun onStopTrackingTouch(seekBar: SeekBar?) {
                seekDragging = false
                val dur = snapshot.music.durationMs
                if (dur > 0 && seekBar != null) {
                    val target = (seekBar.progress / 1000.0 * dur).toLong()
                    PlaybackService.seek(this@QuickPanelActivity, target)
                }
            }
        })

        volumeSeek.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onStartTrackingTouch(seekBar: SeekBar?) {
                volumeDragging = true
            }

            override fun onProgressChanged(seekBar: SeekBar?, progress: Int, fromUser: Boolean) {
                if (fromUser) volumeValue.text = getString(R.string.quick_volume_percent, progress)
            }

            override fun onStopTrackingTouch(seekBar: SeekBar?) {
                volumeDragging = false
                if (seekBar != null) PlaybackService.setVolume(this@QuickPanelActivity, seekBar.progress)
            }
        })
        volDownButton.setOnClickListener { nudgeVolume(-5) }
        volUpButton.setOnClickListener { nudgeVolume(5) }

        openRemoteButton.setOnClickListener {
            launchMain(
                Intent(this, MainActivity::class.java)
                    .putExtra(IntentKeys.EXTRA_OPEN_TAB, "remote")
            )
        }
        findSettingsButton.setOnClickListener {
            launchMain(
                Intent(this, MainActivity::class.java)
                    .putExtra(IntentKeys.EXTRA_OPEN_SEARCH, true)
            )
        }
        openStationButton.setOnClickListener {
            launchMain(Intent(this, MainActivity::class.java))
        }
        changeStationButton.setOnClickListener {
            startActivity(
                Intent(this, SetupActivity::class.java)
                    .putExtra(IntentKeys.EXTRA_FROM_MAIN, false)
            )
        }
    }

    private fun launchMain(intent: Intent) {
        intent.addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP)
        startActivity(intent)
    }

    private fun nudgeVolume(delta: Int) {
        val current = snapshot.meta.volumePercent ?: return
        val target = (current + delta).coerceIn(0, 100)
        applyVolumeOptimistic(target)
        PlaybackService.setVolume(this, target)
    }

    private fun applyVolumeOptimistic(value: Int) {
        volumeSeek.progress = value
        volumeValue.text = getString(R.string.quick_volume_percent, value)
        snapshot = snapshot.copy(meta = snapshot.meta.copy(volumePercent = value))
    }

    override fun onStationState(snapshot: StationSnapshot, cover: Bitmap?) {
        this.snapshot = snapshot
        this.cover = cover
        render()
    }

    private fun render() {
        val snap = snapshot
        val m = snap.music
        val a = snap.assistant
        val connected = snap.connected

        statusText.text = if (connected) {
            getString(R.string.quick_status_connected, snap.meta.firmwareVersion.ifBlank { "—" })
        } else {
            getString(R.string.quick_status_offline)
        }

        val art = cover
        if (art != null) {
            coverImage.setPadding(0, 0, 0, 0)
            coverImage.setImageBitmap(art)
        } else {
            val pad = dp(24)
            coverImage.setPadding(pad, pad, pad, pad)
            coverImage.setImageResource(R.drawable.ic_station)
        }

        val providerLabel = when (m.preferredProvider) {
            "radio" -> getString(R.string.quick_provider_radio)
            "soundcloud" -> "SoundCloud"
            "spotify" -> "Spotify"
            else -> getString(R.string.notif_music_fallback)
        }
        sourceText.text = when {
            m.sourceLabel.isNotBlank() -> m.sourceLabel
            m.isActive -> providerLabel
            else -> getString(R.string.quick_idle_source)
        }

        titleText.text = when {
            m.isActive && m.displayTitle.isNotBlank() -> m.displayTitle
            m.title.isNotBlank() -> m.title
            else -> getString(R.string.quick_nothing_playing)
        }
        artistText.text = m.displayArtist.ifBlank {
            if (m.isActive) getString(R.string.empty_value) else getString(R.string.quick_open_hint)
        }

        val aliceLabel = when (a.state) {
            "listening" -> getString(R.string.notif_alice_listening)
            "thinking" -> getString(R.string.notif_alice_thinking)
            "speaking" -> getString(R.string.notif_alice_speaking)
            "connecting" -> getString(R.string.notif_alice_connecting)
            else -> null
        }
        if (a.isBusy && aliceLabel != null) {
            assistantStateText.text = aliceLabel
            assistantStateText.visibility = View.VISIBLE
        } else if (a.isBusy) {
            assistantStateText.text = getString(R.string.quick_alice_active)
            assistantStateText.visibility = View.VISIBLE
        } else {
            assistantStateText.visibility = View.GONE
        }

        val isExternal = m.sourceType == "external"
        likeButton.setImageResource(if (m.liked) R.drawable.ic_like_filled else R.drawable.ic_like)
        likeButton.setColorFilter(getColor(if (m.liked) R.color.danger else R.color.text))
        setEnabled(likeButton, connected && !isExternal)
        likeButton.contentDescription = getString(
            if (m.liked) R.string.action_unlike else R.string.action_like
        )

        playPauseButton.setImageResource(if (m.playing) R.drawable.ic_pause else R.drawable.ic_play)
        playPauseButton.contentDescription = getString(
            if (m.playing) R.string.action_pause else R.string.action_play
        )
        setEnabled(playPauseButton, connected)
        setEnabled(prevButton, connected)
        setEnabled(nextButton, connected)
        setEnabled(waveButton, connected)
        setEnabled(assistantButton, connected || a.isBusy)
        assistantButton.setImageResource(if (a.isBusy) R.drawable.ic_stop else R.drawable.ic_mic)
        assistantButton.contentDescription = getString(
            if (a.isBusy) R.string.action_stop_alice else R.string.action_alice
        )

        if (m.sourceType == "radio") {
            seekBar.isEnabled = false
            positionText.text = getString(
                if (m.playing || m.buffering) R.string.quick_on_air else R.string.empty_value
            )
            durationText.text = getString(R.string.empty_value)
            seekBar.progress = if (m.playing) 1000 else 0
        }

        renderVolume(snap)
        renderMic(snap)
        updateProgress()
    }

    private fun renderVolume(snap: StationSnapshot) {
        val pct = snap.meta.volumePercent
        val enabled = snap.connected && pct != null
        setEnabled(volDownButton, enabled && (pct ?: 0) > 0)
        setEnabled(volUpButton, enabled && (pct ?: 0) < 100)
        setEnabled(volumeSeek, enabled)
        if (pct != null && !volumeDragging) {
            volumeSeek.progress = pct.coerceIn(0, 100)
            volumeValue.text = getString(R.string.quick_volume_percent, pct.coerceIn(0, 100))
        } else if (pct == null) {
            volumeValue.text = getString(R.string.empty_value)
        }
    }

    private fun renderMic(snap: StationSnapshot) {
        val hwMuted = snap.meta.micHardwareMuted
        val muted = snap.micEffectivelyMuted
        setEnabled(micButton, snap.connected && !hwMuted)
        micButton.text = when {
            hwMuted -> getString(R.string.quick_mic_hw_muted)
            muted -> getString(R.string.quick_mic_unmute)
            else -> getString(R.string.quick_mic_mute)
        }
    }

    private fun updateProgress() {
        if (seekDragging) return
        val snap = snapshot
        val m = snap.music
        if (m.sourceType == "radio") {
            seekBar.isEnabled = false
            seekBar.progress = if (m.playing) 1000 else 0
            positionText.text = getString(
                if (m.playing || m.buffering) R.string.quick_on_air else R.string.empty_value
            )
            durationText.text = getString(R.string.empty_value)
            return
        }
        val dur = m.durationMs
        val elapsed = if (snap.updatedAtElapsedMs > 0L) {
            (SystemClock.elapsedRealtime() - snap.updatedAtElapsedMs).coerceAtLeast(0L)
        } else {
            0L
        }
        val pos = if (m.playing && !m.buffering) m.positionMs + elapsed else m.positionMs
        val clamped = if (dur > 0L) pos.coerceIn(0L, dur) else pos.coerceAtLeast(0L)
        val canSeek = dur > 0L && m.sourceType != "external"
        seekBar.isEnabled = canSeek && snap.connected
        if (canSeek) {
            seekBar.progress = ((clamped.toDouble() / dur.toDouble()) * 1000.0)
                .roundToInt()
                .coerceIn(0, 1000)
        } else if (!seekDragging) {
            seekBar.progress = 0
        }
        positionText.text = formatMediaTime(clamped)
        durationText.text = if (dur > 0L) formatMediaTime(dur) else getString(R.string.empty_value)
    }

    private fun setEnabled(view: View, enabled: Boolean) {
        view.isEnabled = enabled
        view.alpha = if (enabled) 1f else 0.42f
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

    @Suppress("unused")
    private fun toast(message: String) {
        Toast.makeText(this, message, Toast.LENGTH_SHORT).show()
    }
}
