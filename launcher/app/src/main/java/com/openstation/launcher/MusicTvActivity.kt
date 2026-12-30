package com.openstation.launcher

import android.app.Activity
import android.content.Intent
import android.graphics.*
import android.os.*
import android.text.TextPaint
import android.text.TextUtils
import android.view.*
import android.widget.Toast
import java.util.concurrent.Executors
import kotlin.math.*

/** A paused panel can reuse its display list until a visible input changes. */
internal class MusicPanelRefresh {
    private var frame: YmPlayerSnapshot? = null
    private var focus = -1
    private var quiet = false
    private var minute = 0L

    fun drawn(state: YmPlayerSnapshot, focus: Int, quiet: Boolean, nowMs: Long, moving: Boolean) {
        frame = state.takeUnless { moving || it.playing }
        this.focus = focus
        this.quiet = quiet
        minute = nowMs / 60_000
    }

    fun needsDraw(state: YmPlayerSnapshot?, focus: Int, quiet: Boolean, nowMs: Long): Boolean {
        // A service restart clears the display list even if the same track returns.
        if (state == null) frame = null
        return frame == null || this.focus != focus || this.quiet != quiet ||
            (!quiet && minute != nowMs / 60_000) || frame != state
    }
}

/** Time advances only during playback. A positive delay is the remaining dwell
 * at one end of the line, zero requests a frame and -1 means no animation. */
internal class MusicTitleMarquee {
    private var elapsed = 0L
    private var lastTime = 0L
    private var running = false
    var offset = 0f
        private set

    fun sample(now: Long, overflow: Float, playing: Boolean, changed: Boolean): Long {
        val active = playing && overflow > 0f
        if (changed || overflow <= 0f) elapsed = 0L
        else if (active && running) elapsed += (now - lastTime).coerceAtLeast(0L)
        lastTime = now
        running = active
        if (overflow <= 0f) {
            offset = 0f
            return -1L
        }
        val dwell = 2600L
        val travel = (overflow / 42f * 1000f).toLong().coerceAtLeast(1500L)
        val leg = dwell + travel
        val phase = elapsed % leg
        val u = (phase - dwell).coerceAtLeast(0L).toFloat() / travel
        val eased = u * u * (3f - 2f * u)
        offset = overflow * if ((elapsed / leg) % 2L == 0L) eased else 1f - eased
        return if (active) (dwell - phase).coerceAtLeast(0L) else -1L
    }
}

internal fun YmPlayerSnapshot.playbackFailure(): String? {
    if (playing || buffering || paused || lastError.isBlank()) return null
    return when {
        lastError.contains("resolve host", ignoreCase = true) ||
            lastError.contains("UnknownHost", ignoreCase = true) ||
            lastError.contains("getaddrinfo", ignoreCase = true) -> "Проверьте подключение к сети"
        lastError.contains("timed out", ignoreCase = true) ||
            lastError.contains("timeout", ignoreCase = true) -> "Сервис не ответил. Попробуйте ещё раз"
        else -> lastError
    }
}

/** Main-thread state. The existing player tick drives retries only while visible. */
internal class MusicCoverRequest {
    var uri = ""
        private set
    private var generation = 0L
    private var due = Long.MAX_VALUE
    private var failures = 0

    fun select(next: String) {
        if (next == uri) return
        uri = next
        generation++
        failures = 0
        due = if (next.isBlank()) Long.MAX_VALUE else 0L
    }

    fun begin(now: Long): Long? {
        if (now < due) return null
        due = Long.MAX_VALUE
        return ++generation
    }

    fun complete(ticket: Long, success: Boolean, now: Long): Boolean {
        if (ticket != generation) return false
        generation++
        if (!success) {
            val delay = when (failures++) {
                0 -> 2_000L
                1 -> 8_000L
                2 -> 30_000L
                3 -> 120_000L
                else -> 300_000L
            }
            due = now + delay
        }
        return true
    }
}

/** A read-only observer until the listener explicitly chooses a transport action. */
class MusicTvActivity : Activity() {
    private val player get() = StationAudioService.instance?.musicPlayer
    internal var serviceId = "yandex"
        private set
    private var lastOwner: String? = null
    private var awaitingLaunch = false
    private var choosing = false
    private var selectionId = 0

    private fun displayedSnapshot(ym: YandexMusicPlayer, local: YmPlayerSnapshot?, remote: RemotePlayback.Snapshot) =
        TvMusicServices.displayed(serviceId, local, remote.spotify, remote.external) { ym.getSnapshot() }

    private fun selectScreen(id: String,
                             local: YmPlayerSnapshot? = StationAudioService.instance?.activeMusicSnapshot(),
                             remote: RemotePlayback.Snapshot = StationAudioService.remotePlayback.current,
                             owner: String? = TvMusicServices.playing(local, remote.selected)) {
        serviceId = id
        lastOwner = owner
        playerFocusBeforeListening = null
        focus = 2
        okPending = false
        main.removeCallbacks(longOk)
        quiet = saver
        idleSince = SystemClock.elapsedRealtime()
        snapshot = player?.let { displayedSnapshot(it, local, remote) }
        updateCoverKey(snapshot?.currentTrack?.coverUri.orEmpty())
    }

    private fun updateCoverKey(uri: String) {
        if (uri != cover.uri) {
            cover.select(uri)
            oldCover = if (uri.isBlank()) null else artwork
            oldAccent = accent
            artwork = null
            fadeStart = 0L
            accent = UiTokens.SURFACE
        }
    }

    internal fun pinProvider(id: String) {
        if (choosing) return
        val version = ++selectionId
        choosing = true
        io.execute {
            val result = runCatching { providerRequest(id) }
            main.post {
                if (isFinishing || isDestroyed || version != selectionId) return@post
                choosing = false
                if (result.isFailure) {
                    message("Не удалось закрепить плеер. Проверьте связь со станцией.")
                    return@post
                }
                selectScreen(id)
                intent.putExtra("provider", id).removeExtra("choose_provider")
                openBrowser(1)
                message("Основной плеер — " + TvMusicServices.title(id))
            }
        }
    }

    internal fun sendToService(action: String, query: String = "") {
        val id = serviceId
        if (id.startsWith("plugin:")) {
            browser?.pluginCommand(action, query)
            return
        }
        val state = snapshot
        val hasTrack = state != null && (state.currentTrack != null || state.playing || state.paused || state.buffering)
        val command = TvMusicServices.transport(action, hasTrack)
        val data = TvMusicServices.command(id, command, query)
        runServiceCommand(id, "control", data)
    }

    internal fun runServiceCommand(id: String, endpoint: String, payload: org.json.JSONObject) {
        io.execute {
            val response = runCatching { TvMusicGateway.request(endpoint, payload) }
            main.post {
                if (!active || isDestroyed || isFinishing || id != serviceId) return@post
                if (id.startsWith("plugin:")) browser?.refreshPlugin()
                val failure = response.exceptionOrNull()
                if (failure != null) {
                    message((failure as? TvMusicGateway.Failure)?.detail ?: "Станция не подтвердила команду")
                }
            }
        }
    }
    private val main = Handler(Looper.getMainLooper())
    private val io = Executors.newFixedThreadPool(2)
    private val settings by lazy { getSharedPreferences("music_tv", MODE_PRIVATE) }
    private val monitor by lazy { HdmiRenderMonitor(this, main) { if (!it) finish() } }
    private lateinit var screen: Panel
    internal var snapshot: YmPlayerSnapshot? = null
        private set
    private var artwork: Bitmap? = null
    private val cover = MusicCoverRequest()
    private val previewRequests = Array(3) { MusicCoverRequest() }
    private val previews=arrayOfNulls<Bitmap>(3)
    private var accent = UiTokens.SURFACE
    private var idleSince = 0L
    private var quiet = false
    private var focus = 2
    private var active = false
    private val actions = listOf("Нравится","Назад","Пауза","Далее","Перемешать","Перемотка",
        "К альбому","Очередь","Поиск","Коллекция","Моя волна","Автооткрытие","Обложка")
    private lateinit var root: android.widget.FrameLayout
    private var browser: TvMusicBrowser? = null
    internal val controlsOnLeft get() = browser?.isPlayerPage == true
    private var playerFocusBeforeListening: View? = null
    private var focusStart = 0L
    private var oldCover: Bitmap? = null
    private var oldAccent = accent
    private var fadeStart = 0L
    private var sampled = 0L
    private var saver = false
    private val motion get() = settings.getInt("motion",0)
    private fun transition() {
        if (motion==2) return
        screen.alpha=.45f
        screen.translationY=12f
        screen.animate().alpha(1f).translationY(0f).setDuration(if(motion==0)260L else 110L).start()
    }
    private fun closeBrowser(target:Int) {
        if(target in listOf(6,8)){ openBrowser(target);return }
        if(snapshot?.currentTrack==null && player?.getSnapshot()?.currentTrack==null && target==12)return
        val dismissMenu=browser?.fromPlayer==true
        // A timeout hides the current player temporarily. Keep its controls,
        // focus and pending shelf load intact instead of opening the old panel.
        playerFocusBeforeListening = if (target == 12 && !dismissMenu) browser?.findFocus() else null
        if (playerFocusBeforeListening == null) browser?.suspendPage()
        browser?.visibility=View.GONE
        screen.visibility=View.VISIBLE
        idleSince=SystemClock.elapsedRealtime()
        if(dismissMenu)return
        focus=2
        quiet=target==12
        transition()
    }
    private fun browserFor(p: YandexMusicPlayer) =
        browser ?: TvMusicBrowser(this, p, ::closeBrowser).also {
            browser = it
            it.visibility = View.GONE
            root.addView(it)
        }

    internal fun openBrowser(id:Int,artist:YmArtist?=null) {
        val p=player ?: return
        playerFocusBeforeListening = null
        val b = browserFor(p)
        screen.visibility=if(id==0)View.VISIBLE else View.GONE
        b.visibility=View.VISIBLE
        b.open(id,artist)
    }
    // One intermediate progress frame per sample. Scheduling another timer from
    // every draw used to multiply callbacks after each focus or cover change.
    private val progressFrame = Runnable {
        if (active && screen.visibility == View.VISIBLE && snapshot?.playing == true) screen.invalidate()
    }
    private val tick = object : Runnable {
        override fun run() {
            if (!active) return
            val p = player
            val local = StationAudioService.instance?.activeMusicSnapshot()
            val remote = StationAudioService.remotePlayback.current
            val owner = TvMusicServices.playing(local, remote.selected)
            var selected = false
            if (awaitingLaunch && p != null) {
                routeLaunch(intent, local, remote, owner)
                selected = true
            }
            // Follow an actual new playback session, never an old paused queue.
            if (owner != null && owner != lastOwner && owner != serviceId && !saver &&
                browser?.isPlayerPage == true && !choosing && hasWindowFocus()) {
                selectScreen(owner, local, remote, owner)
                openBrowser(1)
                selected = true
            }
            lastOwner = owner
            val s = if (selected) snapshot else p?.let { displayedSnapshot(it, local, remote) }
            if (serviceId == "yandex" && browser?.visibility!=View.VISIBLE && snapshot?.currentTrack != null && s?.currentTrack == null && s?.buffering != true && !quiet) {
                finish()
                return
            }
            snapshot = s
            sampled = SystemClock.elapsedRealtime()
            if (p != null && s != null) {
                // Give the current track priority over the three queue thumbnails.
                val uri = s.currentTrack?.coverUri.orEmpty()
                updateCoverKey(uri)
                val ticket = cover.begin(sampled)
                if (ticket != null) io.execute {
                    val image = runCatching { p.api.loadCoverBitmap(uri, 600) }.getOrNull()
                        ?.takeUnless { it.isRecycled }
                    val tint = if (image == null) UiTokens.SURFACE else runCatching {
                        val color = Bitmap.createScaledBitmap(image, 1, 1, true).getPixel(0,0)
                        Color.rgb(Color.red(color)/2+16, Color.green(color)/2+10, Color.blue(color)/2+24)
                    }.getOrDefault(UiTokens.SURFACE)
                    main.post {
                        if (isDestroyed || isFinishing) return@post
                        val now = SystemClock.elapsedRealtime()
                        val usable = image != null && !image.isRecycled
                        if (!cover.complete(ticket, usable, now)) return@post
                        if (usable) {
                            artwork = image
                            fadeStart = now
                            accent = tint
                            if (active && browser?.visibility == View.VISIBLE)
                                snapshot?.let { browser?.renderPlayback(it, artwork) }
                        } else {
                            oldCover = null
                        }
                        screen.invalidate()
                    }
                }
                if (screen.visibility == View.VISIBLE && settings.getBoolean("preview", true)) {
                    for (i in previews.indices) {
                        val request = previewRequests[i]
                        val url = s.queuePreview.getOrNull(i + 1)?.coverUri.orEmpty()
                        if (request.uri != url) {
                            previews[i] = null
                            request.select(url)
                        }
                        val previewTicket = request.begin(sampled) ?: continue
                        io.execute {
                            val pic = runCatching { p.api.loadCoverBitmap(url, 100) }.getOrNull()
                            main.post {
                                if (isDestroyed || isFinishing) return@post
                                val ok = pic != null && !pic.isRecycled
                                if (request.complete(previewTicket, ok, SystemClock.elapsedRealtime()) && ok) {
                                    previews[i] = pic
                                    screen.invalidate()
                                }
                            }
                        }
                    }
                }
                if (browser?.visibility == View.VISIBLE) browser?.renderPlayback(s, artwork)
                val delay=settings.getInt("idle",15)
                val browsing=browser?.visibility==View.VISIBLE
                val busy=!hasWindowFocus() || (browsing && browser?.canStartListening!=true)
                if (busy || !s.playing) idleSince=sampled
                if (serviceId == "yandex" && !quiet && s.currentTrack!=null && TvNavigation.listening(s.playing,busy,delay,sampled-idleSince)) {
                    if (browsing) closeBrowser(12)
                    else {
                        quiet=true
                        transition()
                    }
                }
                // Buffering, automatic track changes and pause preserve listening mode.
                if (focus in 13..15 && s.queuePreview.size <= focus - 12) focus = 2
            }
            if (screen.visibility == View.VISIBLE) {
                if (screen.refresh.needsDraw(s, focus, quiet, System.currentTimeMillis())) screen.invalidate()
                if (s?.playing == true && motion == 0) main.postDelayed(progressFrame, 250L)
            }
            main.postDelayed(this, 500)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
            View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_LAYOUT_STABLE or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
        StationWaveCover.preload(applicationContext)
        screen = Panel()
        window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
        root=android.widget.FrameLayout(this)
        root.addView(screen)
        setContentView(root)
        StationAudioService.ensureStarted(this)
        // The first synchronous resume tick routes and binds before traversal.
        awaitingLaunch = true
    }

    private fun routeLaunch(request: Intent,
                            local: YmPlayerSnapshot? = StationAudioService.instance?.activeMusicSnapshot(),
                            remote: RemotePlayback.Snapshot = StationAudioService.remotePlayback.current,
                            owner: String? = TvMusicServices.playing(local, remote.selected)) {
        awaitingLaunch = player == null
        if (awaitingLaunch) return
        selectionId++
        choosing = false
        saver = request.getBooleanExtra("saver", false)
        val account = request.getBooleanExtra("tv_account", false)
        val id = if (account) "yandex" else TvMusicServices.target(request.getStringExtra("provider"),
            owner, StationAudioService.preferredMusicProvider)
        selectScreen(id, local, remote, owner)
        if (account) {
            openBrowser(TvMusicBrowser.ACCOUNT)
            if (request.getBooleanExtra("open_login", false)) browser?.startAccountQr()
        } else if (saver) {
            browser?.suspendPage()
            browser?.visibility = View.GONE
            screen.visibility = View.VISIBLE
        } else if (request.getBooleanExtra("choose_provider", false)) {
            openBrowser(16)
        } else if (serviceId == "yandex" && snapshot?.playing == true && player?.api?.hasToken() == false) {
            // Local playback does not require the user to sign in to a music service.
            browser?.suspendPage()
            browser?.visibility = View.GONE
            screen.visibility = View.VISIBLE
        } else {
            openBrowser(1)
        }
    }

    override fun onNewIntent(request: Intent?) {
        super.onNewIntent(request)
        if (request != null) {
            setIntent(request)
            routeLaunch(request)
        }
    }

    @Suppress("DEPRECATION")
    override fun finish() {
        val slide = intent?.getBooleanExtra("home_slide", false) == true && motion == 0
        super.finish()
        if (slide) overridePendingTransition(R.anim.home_in, R.anim.music_out)
    }

    override fun onResume() {
        super.onResume()
        active = true
        idleSince = SystemClock.elapsedRealtime()
        monitor.start()
        tick.run()
    }

    override fun onPause() {
        active = false
        browser?.pauseLogin()
        okPending=false
        main.removeCallbacks(longOk)
        main.removeCallbacks(tick)
        main.removeCallbacks(progressFrame)
        screen.cancelTitleWake()
        monitor.stop()
        super.onPause()
    }

    override fun onDestroy() {
        browser?.dispose()
        io.shutdownNow()
        main.removeCallbacksAndMessages(null)
        super.onDestroy()
    }

    private fun message(text: String) = Toast.makeText(this,text,Toast.LENGTH_SHORT).show()
    private fun choose() {
        val p = player ?: return
        val s = snapshot ?: return
        if(s.currentTrack==null){openBrowser(8);return}
        when (focus) {
            0 -> p.toggleLikeCurrent()
            1 -> p.prev()
            2,5 -> p.togglePlayPause()
            3 -> p.next()
            4 -> if (s.sourceType == "my_wave") p.dislikeCurrent() else p.toggleShuffle()
            6,7 -> openBrowser(focus)
            in 8..11 -> openBrowser(focus)
            12,22 -> quiet = true
            21 -> browserFor(p).actions(s.currentTrack)
            else -> s.queuePreview.getOrNull(focus-12)?.let {
                p.playQueueIndex(s.currentIndex+focus-12,it.stableId)
                focus = 2
            }
        }
    }

    private fun move(dx: Int, dy: Int, repeatCount: Int = 0) {
        if(snapshot?.currentTrack==null){openBrowser(0);return}
        val count = if(!settings.getBoolean("preview",true)) 0 else ((snapshot?.queuePreview?.size ?: 0)-1).coerceIn(0,3)
        if(dx > 0 && TvNavigation.leavePlayer(focus,count,repeatCount)){finish();return}
        if(focus==7 && dx>0){focus=21;return}
        if(focus in 21..22){
            focus=when {
                dy<0 -> 3
                dy>0 && count>0 -> 12+count
                dx<0 && focus==21 -> 7
                else -> (focus+dx).coerceIn(21,22)
            }
            return
        }
        if (focus == 5 && dx != 0) player?.seekBy(dx*10000L)
        val next=TvNavigation.move(focus,dx,dy,count)
        if(next in 8..12)openBrowser(0) else focus=next
    }

    private var okPending=false
    private var likeTarget: String? = null
    private fun canLike(t: YmTrack) = serviceId == "yandex" && t.localPath == null && t.id.isNotBlank()
    private val longOk=Runnable {
        if(okPending && active){
            okPending=false
            val s=snapshot ?: return@Runnable
            if (quiet) {
                val track = s.currentTrack ?: return@Runnable
                if (track.stableId == likeTarget && canLike(track)) player?.toggleLikeCurrent()
                return@Runnable
            }
            val t=if(focus in 13..15)s.queuePreview.getOrNull(focus-12) else s.currentTrack
            if(t!=null){
                val p=player ?: return@Runnable
                browserFor(p).actions(t)
            }
        }
    }

    override fun onUserInteraction() {
        super.onUserInteraction()
        idleSince=SystemClock.elapsedRealtime()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if(event.action==KeyEvent.ACTION_DOWN) idleSince=SystemClock.elapsedRealtime()
        val key = TvNavigation.listeningTransport(quiet, event.keyCode)
        if (serviceId != "yandex" && key in mediaKeys) {
            if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                val command = when (key) {
                    85 -> "play_pause"
                    87 -> "next"
                    88 -> "prev"
                    126 -> "play"
                    127 -> "pause"
                    else -> "stop"
                }
                sendToService(command)
            }
            return true
        }
        if(browser?.visibility==View.VISIBLE && key !in mediaKeys){
            if(browser?.key(event)==true)return true
            if(key==4 || key==111){
                if(event.action==KeyEvent.ACTION_DOWN && event.repeatCount==0) browser?.back()
                return true
            }
            return super.dispatchKeyEvent(event)
        }
        if (key !in keys) return super.dispatchKeyEvent(event)
        if(saver && !TvNavigation.keepListening(true,key)){
            if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) finish()
            return true
        }
        if(key==23 || key==66 || key==160){
            if(event.action==KeyEvent.ACTION_UP){
                main.removeCallbacks(longOk)
                if(okPending && !event.isCanceled){
                    if (!quiet) choose()
                    else if (serviceId == "yandex") player?.togglePlayPause()
                    else sendToService("play_pause")
                    screen.invalidate()
                }
                okPending=false
            } else if(event.action==KeyEvent.ACTION_DOWN && event.repeatCount==0){
                idleSince=SystemClock.elapsedRealtime()
                okPending=true
                likeTarget = if (quiet) snapshot?.currentTrack?.takeIf(::canLike)?.stableId else null
                if(!quiet || likeTarget != null)main.postDelayed(longOk,550L)
            }
            return true
        }
        if (event.action != KeyEvent.ACTION_DOWN) return true
        idleSince = SystemClock.elapsedRealtime()
        focusStart=idleSince
        val asleep = quiet
        if (asleep && !TvNavigation.keepListening(quiet, key)) {
            quiet = false
            val previous = playerFocusBeforeListening
            playerFocusBeforeListening = null
            if (previous != null) {
                screen.visibility = View.GONE
                browser?.visibility = View.VISIBLE
                snapshot?.let { browser?.renderPlayback(it, artwork) }
                if (!previous.isShown || !previous.requestFocus()) openBrowser(1)
                return true
            }
            // Local files without a Yandex account use the standalone panel.
            transition()
        }
        val direction = key in 19..22
        if (event.repeatCount > 0 && !direction) return true
        if (asleep && direction) {
            focus = 2
        } else when (key) {
            19 -> move(0,-1)
            20 -> move(0,1)
            21 -> move(-1,0)
            22 -> move(1,0,event.repeatCount)
            4,111 -> if(asleep)quiet=false else openBrowser(1)
            23,66,160 -> if (asleep) player?.togglePlayPause() else choose()
            85,62 -> player?.togglePlayPause()
            87 -> player?.next()
            88 -> player?.prev()
            126 -> player?.play()
            KeyEvent.KEYCODE_MEDIA_PAUSE -> player?.pause()
            KeyEvent.KEYCODE_MEDIA_STOP -> player?.stop()
        }

        screen.invalidate()
        return true
    }
    private val mediaKeys = setOf(85,87,88,126,127,86)
    private val keys = mediaKeys + setOf(19,20,21,22,4,111,23,66,160,62)

    private inner class Panel : View(this@MusicTvActivity) {
        val refresh = MusicPanelRefresh()
        private val ink = TextPaint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
        private val controlAccent = TvStage.GOLD
        private val soft = TvStage.MUTED
        private val icons = mutableMapOf<Int,android.graphics.drawable.Drawable>()
        private val controls = intArrayOf(0,R.drawable.ic_prev,0,R.drawable.ic_next,0)
        private val boxRect = RectF()
        private val coverRect = RectF()
        private val coverClip = Path()
        private val previewRect = Rect()
        private val accentEvaluator = android.animation.ArgbEvaluator()
        private var backdrop: RadialGradient? = null
        private var backdropColor = 0
        private val marquee = MusicTitleMarquee()
        private var titleTrack: String? = null
        private var titleText = ""
        private var titleSize = 54f
        private var titleOverflow = 0f
        private var wakeAt = 0L
        private val titleWake = Runnable {
            wakeAt = 0L
            if (active && isShown && snapshot?.playing == true) invalidate()
        }

        fun cancelTitleWake() {
            if (wakeAt == 0L) return
            main.removeCallbacks(titleWake)
            wakeAt = 0L
        }

        override fun onVisibilityChanged(changedView: View, visibility: Int) {
            super.onVisibilityChanged(changedView, visibility)
            if (visibility != VISIBLE) cancelTitleWake()
        }

        override fun onSizeChanged(w:Int,h:Int,oldw:Int,oldh:Int) {
            super.onSizeChanged(w,h,oldw,oldh)
            backdrop=null
        }

        private fun gradient(color:Int): RadialGradient {
            val cached=backdrop
            if(cached!=null && backdropColor==color)return cached
            backdropColor=color
            return RadialGradient(400f,280f,1000f,color,UiTokens.BACKGROUND,Shader.TileMode.CLAMP).also { backdrop=it }
        }

        private fun Canvas.label(value: String,x:Int,y:Int,size:Int,width:Int,color:Int=Color.WHITE,bold:Boolean=false,center:Boolean=false) {
            ink.textSize=size.toFloat()
            ink.color=color
            ink.typeface=if(bold) Typeface.DEFAULT_BOLD else Typeface.DEFAULT
            ink.textAlign=if(center) Paint.Align.CENTER else Paint.Align.LEFT
            drawText(TextUtils.ellipsize(value,ink,width.toFloat(),TextUtils.TruncateAt.END).toString(),x.toFloat(),y.toFloat(),ink)
        }
        private fun Canvas.box(x:Int,y:Int,w:Int,h:Int,selected:Boolean=false,bg:Int=0x18ffffff,r:Int=18) {
            ink.color=bg
            val rect=boxRect
            rect.set(x.toFloat(),y.toFloat(),(x+w).toFloat(),(y+h).toFloat())
            drawRoundRect(rect,r.toFloat(),r.toFloat(),ink)
            if(selected){
                ink.color=Color.WHITE
                ink.style=Paint.Style.STROKE
                ink.strokeWidth=4f
                val expansion=if(motion==2)5f else 5f+6f*(1f-((SystemClock.elapsedRealtime()-focusStart)/160f).coerceIn(0f,1f))
                rect.inset(-expansion,-expansion)
                drawRoundRect(rect,r+5f,r+5f,ink)
                ink.style=Paint.Style.FILL
            }
        }
        private fun Canvas.coverAt(x:Int,y:Int,size:Int) {
            val dst=coverRect
            if(dst.left!=x.toFloat() || dst.top!=y.toFloat() || dst.width()!=size.toFloat()){
                dst.set(x.toFloat(),y.toFloat(),(x+size).toFloat(),(y+size).toFloat())
                coverClip.rewind()
                coverClip.addRoundRect(dst,25f,25f,Path.Direction.CW)
            }
            save()
            clipPath(coverClip)
            // Once the placeholder is visible the next fade must start from it,
            // even if the previous track still has a cached bitmap.
            if (artwork == null) {
                oldCover = null
                oldAccent = accent
            }
            val bmp = artwork ?: StationWaveCover.placeholder
            if(bmp!=null && !bmp.isRecycled) {
                ink.color=Color.WHITE
                val old=oldCover
                val part=if(motion==0)((SystemClock.elapsedRealtime()-fadeStart)/450f).coerceIn(0f,1f) else 1f
                val previous = old ?: StationWaveCover.placeholder
                if (previous != null && !previous.isRecycled && part < 1f) drawBitmap(previous, null, dst, ink)
                ink.alpha=(255*part).toInt()
                drawBitmap(bmp,null,dst,ink)
                ink.alpha=255
                if (part >= 1f && artwork != null) oldCover = null
            } else {
                drawColor(accent)
                label("♫",x+size/2,y+size/2+34,108,size,controlAccent,true,true)
            }
            restore()
        }
        private fun time(ms:Long)="${ms/60000}:"+((ms/1000)%60).toString().padStart(2,'0')
        override fun onDraw(c:Canvas): Unit = with(c) {
            val s=snapshot ?: return
            val t=s.currentTrack
            val now=SystemClock.elapsedRealtime()
            val fade=if(motion==0 && fadeStart>0)((now-fadeStart)/650f).coerceIn(0f,1f) else 1f
            val titleNow = if (s.codecLabel == "F_ckCensor" && t?.restored == false)
                "★ " + t.displayTitle else t?.displayTitle.orEmpty()
            val titleChanged = titleTrack != t?.id || titleText != titleNow
            if (titleChanged) {
                titleTrack = t?.id
                titleText = titleNow
                ink.textSize = 54f
                ink.typeface = Typeface.DEFAULT_BOLD
                var widthPx = ink.measureText(titleNow)
                if (widthPx > 638f) {
                    ink.textSize = 42f
                    widthPx = ink.measureText(titleNow)
                }
                titleSize = ink.textSize
                titleOverflow = (widthPx - 638f).coerceAtLeast(0f)
            }
            val overflow = titleOverflow
            val base=when {
                !settings.getBoolean("color",true) -> UiTokens.SURFACE
                fade>=1f || oldAccent==accent -> accent
                else -> accentEvaluator.evaluate(fade,oldAccent,accent) as Int
            }
            val pulse=if(motion==2)1f else ((now-focusStart)/160f).coerceIn(0f,1f)
            val scrolling = motion == 0 && overflow > 0f
            val drifting = t != null && quiet && motion == 0 && settings.getBoolean("oled",false)
            val animating = fade < 1f || pulse < 1f
            val delay = marquee.sample(now, if (scrolling) overflow else 0f, s.playing, titleChanged)
            // Progress ticks during the dwell must not enqueue more title callbacks.
            val deadline = if (active && delay > 0L) now + delay else 0L
            if (deadline != wakeAt) {
                cancelTitleWake()
                if (deadline != 0L) {
                    wakeAt = deadline
                    main.postDelayed(titleWake, delay)
                }
            }
            if (active && (animating || delay == 0L)) postInvalidateOnAnimation()
            val wallTime = System.currentTimeMillis()
            val loadingPlaceholder = t != null && artwork == null && StationWaveCover.pending
            refresh.drawn(s, focus, quiet, wallTime, animating || drifting || loadingPlaceholder)
            val scale=min(width/1440f,height/810f)
            save()
            translate((width-1440*scale)/2,(height-810*scale)/2)
            scale(scale,scale)
            ink.shader=gradient(base)
            ink.alpha=255
            drawRect(0f,0f,1440f,810f,ink)
            ink.shader=null
            if(!quiet){
                label("Музыка",78,80,36,550,TvStage.WHITE,true)
                label(android.text.format.DateFormat.format("HH:mm",wallTime).toString(),1260,73,30,125)
            }
            val failure = s.playbackFailure()
            if(t==null) {
                label(if (failure != null) "Ошибка воспроизведения" else if(s.buffering)"Загрузка…" else "Выберите музыку",500,334,55,860,Color.WHITE,true)
                label(failure ?: s.lastError.ifBlank{"ОК   Поиск      •      ←   Меню"},500,404,28,860,soft)
            } else {
                // Keep cover/title/seekbar anchored in place so listening mode never jumps abruptly.
                val drift=if(drifting)3f*sin(now/45000.0).toFloat() else 0f
                if(drift!=0f)translate(drift,0f)
                coverAt(108,105,492)
                label(when {
                    s.buffering -> "ЗАГРУЗКА"
                    failure != null -> "ОШИБКА ВОСПРОИЗВЕДЕНИЯ"
                    !s.playing -> MusicHomeDisplayPolicy.playbackLabel(s)
                    s.sourceType == SearchTrackWave.SOURCE && s.repeatMode == "off" -> SearchTrackWave.NEXT
                    s.sourceType == "my_wave" && s.sourceLabel.startsWith("Моя волна по треку · ") -> s.sourceLabel
                    s.sourceType == "my_wave" -> "МОЯ ВОЛНА"
                    else -> "СЕЙЧАС ИГРАЕТ"
                },700,170,22,620,controlAccent,true)
                val title=titleNow
                ink.typeface=Typeface.DEFAULT_BOLD
                ink.color=Color.WHITE
                ink.textAlign=Paint.Align.LEFT
                ink.textSize=titleSize
                save()
                clipRect(700,183,1340,274)
                if(scrolling){
                    ink.alpha=255
                    drawText(title,700f-marquee.offset,252f,ink)
                }else{
                    val shown=if(overflow>0f)TextUtils.ellipsize(title,TextPaint(ink),638f,TextUtils.TruncateAt.END).toString() else title
                    ink.alpha=255
                    drawText(shown,700f,252f,ink)
                }
                restore()
                label(t.artists,700,301,34,630,soft)
                label(failure ?: t.album,700,340,23,620,soft)
                val y=368
                box(702,y,620,7,!quiet && focus==5,0x44ffffff,4)
                val progress=(620f*(s.positionMs+if(s.playing && !s.buffering)(now-sampled).coerceIn(0L,500L) else 0L)/s.durationMs.coerceAtLeast(1)).toInt().coerceIn(0,620)
                box(702,y,progress,7,false,controlAccent,4)
                drawCircle(702f+progress,y+3f,8f,ink)
                label(time(s.positionMs),702,y+39,21,145,soft)
                label(time(s.durationMs),1255,y+39,21,100,soft)
                if(!quiet){
                    val wave=s.sourceType=="my_wave"
                    controls[0]=if(t.liked)R.drawable.ic_heart_filled else R.drawable.ic_heart_outline
                    controls[2]=if(s.playing)R.drawable.ic_pause else R.drawable.ic_play
                    controls[4]=if(wave)R.drawable.ic_dislike else R.drawable.ic_shuffle
                    controls.forEachIndexed { i,id ->
                        val x=751+130*i
                        val r=if(i==2)40 else 32
                        box(x-r,455-r,r*2,r*2,focus==i,if(i==2)UiTokens.BRAND else Color.TRANSPARENT,r)
                        icons.getOrPut(id){getDrawable(id)!!.mutate()}.apply {
                            setTint(if(i==2)Color.BLACK else if(i==0 && t.liked || i==4 && s.shuffle && !wave)controlAccent else Color.WHITE)
                            setBounds(x-19,436,x+19,474)
                            draw(c)
                        }
                    }
                    for(i in 6..7){
                        val x=700+(i-6)*196
                        box(x,524,182,57,focus==i,0x20ffffff,29)
                        label(actions[i],x+91,561,23,176,Color.WHITE,true,true)
                    }
                    for(i in 21..22){
                        val x=1096+(i-21)*78
                        box(x,524,58,58,focus==i,0x20ffffff,29)
                        if(i==21)label("•••",x+29,560,22,57,Color.WHITE,true,true)
                        else {
                            val id=R.drawable.ic_hw_display
                            icons.getOrPut(id){getDrawable(id)!!.mutate()}.apply{
                                setTint(Color.WHITE);setBounds(x+15,539,x+43,567);draw(c)
                            }
                        }
                    }
                } else {
                    label("←   Назад      ОК   " + (if (s.playing) "Пауза" else "Играть") +
                        "      →   Дальше",702,491,26,620,Color.WHITE,true)
                    if (canLike(t)) {
                        label(if (t.liked) "♥   В избранном   ·   Удерживайте ОК, чтобы убрать"
                            else "♡   Удерживайте ОК, чтобы добавить в избранное",
                            702,542,22,620,if (t.liked) controlAccent else soft)
                    }
                }
                if(settings.getBoolean("preview",true)){
                    if(s.queuePreview.size>1)label("Дальше в очереди",108,652,27,580,Color.WHITE,true)
                    for(i in previews.indices){
                        val row=s.queuePreview.getOrNull(i+1) ?: break
                        val x=108+i*412
                        val selected = !quiet && focus == 13 + i
                        box(x,667,393,83,selected,bg=if(selected)0x20ffffff else Color.TRANSPARENT)
                        val art=previews[i]?.takeIf { previewRequests[i].uri == row.coverUri }
                        if(art!=null && !art.isRecycled){
                            ink.color=Color.WHITE
                            previewRect.set(x+10,676,x+75,741)
                            drawBitmap(art,null,previewRect,ink)
                        }
                        val offset=if(art==null)15 else 87
                        label(row.displayTitle,x+offset,703,22,386-offset,Color.WHITE,true)
                        label(row.artists,x+offset,732,20,386-offset,soft)
                    }
                }
            }
            restore()
        }
    }
}
