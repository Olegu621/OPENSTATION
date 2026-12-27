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

/** A read-only observer until the listener explicitly chooses a transport action. */
class MusicTvActivity : Activity() {
    private val player get() = StationAudioService.instance?.musicPlayer
    internal var serviceId = "yandex"
        private set
    private var lastOwner: String? = null
    private var awaitingLaunch = false
    private var choosing = false
    private var selectionId = 0

    private fun activeOwner() = TvMusicServices.playing(
        StationAudioService.instance?.activeMusicSnapshot(), StationAudioService.lastDaemonMediaSnap
    )

    private fun displayedSnapshot(ym: YandexMusicPlayer): YmPlayerSnapshot {
        if (serviceId == "yandex") return ym.getSnapshot()
        val state = when {
            serviceId == "spotify" -> StationAudioService.lastSpotifySnap
            serviceId.startsWith("plugin:") -> StationAudioService.lastExternalSnap
            else -> StationAudioService.instance?.activeMusicSnapshot()
        }
        return state?.takeIf { TvMusicServices.supported(it.sourceType) == serviceId }
            ?: YmPlayerSnapshot(sourceType = serviceId, sourceLabel = TvMusicServices.title(serviceId))
    }

    private fun selectScreen(id: String, owner: String? = activeOwner()) {
        serviceId = id
        lastOwner = owner
        playerFocusBeforeListening = null
        focus = 2
        okPending = false
        main.removeCallbacks(longOk)
        quiet = saver
        idleSince = SystemClock.elapsedRealtime()
        snapshot = player?.let(::displayedSnapshot)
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
    private var cover = ""
    private var previewUris=emptyList<String>()
    private val previews=arrayOfNulls<Bitmap>(3)
    private var titleSince=0L
    private var titleId=""
    private var accent = UiTokens.SURFACE
    private var idleSince = 0L
    private var quiet = false
    private var focus = 2
    private var active = false
    private val actions = listOf("Нравится","Назад","Пауза","Далее","Перемешать","Перемотка",
        "К альбому","Очередь","Поиск","Коллекция","Моя волна","Автооткрытие","Обложка")
    private lateinit var root: android.widget.FrameLayout
    private var browser: TvMusicBrowser? = null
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
    internal fun openBrowser(id:Int,artist:YmArtist?=null) {
        val p=player ?: return
        playerFocusBeforeListening = null
        val b=browser ?: TvMusicBrowser(this,p,::closeBrowser).also { browser=it;root.addView(it) }
        screen.visibility=if(id==0)View.VISIBLE else View.GONE
        b.visibility=View.VISIBLE
        b.open(id,artist)
    }
    private val tick = object : Runnable {
        override fun run() {
            if (!active) return
            val p = player
            if (awaitingLaunch && p != null) routeLaunch(intent)
            val owner = activeOwner()
            // Follow an actual new playback session, never an old paused queue.
            if (owner != null && owner != lastOwner && owner != serviceId && !saver &&
                browser?.isPlayerPage == true && !choosing && hasWindowFocus()) {
                selectScreen(owner, owner)
                openBrowser(1)
            }
            lastOwner = owner
            val s = p?.let(::displayedSnapshot)
            if (serviceId == "yandex" && browser?.visibility!=View.VISIBLE && snapshot?.currentTrack != null && s?.currentTrack == null && s?.buffering != true && !quiet) {
                finish()
                return
            }
            snapshot = s
            sampled = SystemClock.elapsedRealtime()
            if (p != null && s != null) {
                if(browser==null && s.currentTrack!=null && s.playing)browser=TvMusicBrowser(this@MusicTvActivity,p,::closeBrowser).also{it.visibility=View.GONE;root.addView(it)}
                val next=s.queuePreview.drop(1).take(3).map{it.coverUri}
                if(previewUris!=next && settings.getBoolean("preview",true)) {
                    previewUris=next
                    previews.fill(null)
                    next.forEachIndexed{i,url->
                        if(url.isNotBlank())io.execute {
                            val pic=runCatching{p.api.loadCoverBitmap(url,100)}.getOrNull()
                            main.post {if(!isDestroyed && previewUris==next){previews[i]=pic;screen.invalidate()}}
                        }
                    }
                }
                val uri = s.currentTrack?.coverUri.orEmpty()
                if (uri != cover) {
                    cover = uri
                    oldCover = artwork
                    oldAccent = accent
                    artwork = null
                    fadeStart = 0L
                    accent = UiTokens.SURFACE
                    if (uri.isNotEmpty()) io.execute {
                        val image = runCatching { p.api.loadCoverBitmap(uri, 600) }.getOrNull()
                        if (image != null) main.post {
                            if (!isDestroyed && uri == cover && !image.isRecycled) {
                                artwork = image
                                fadeStart = SystemClock.elapsedRealtime()
                                val sample = Bitmap.createScaledBitmap(image, 1, 1, true)
                                val color = sample.getPixel(0,0)
                                accent = Color.rgb(Color.red(color)/2+16, Color.green(color)/2+10, Color.blue(color)/2+24)
                                screen.invalidate()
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
            if (screen.visibility == View.VISIBLE) screen.invalidate()
            main.postDelayed(this, 500)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
            View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_LAYOUT_STABLE or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
        screen = Panel()
        window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
        root=android.widget.FrameLayout(this)
        root.addView(screen)
        setContentView(root)
        StationAudioService.ensureStarted(this)
        routeLaunch(intent)
    }

    private fun routeLaunch(request: Intent) {
        awaitingLaunch = player == null
        if (awaitingLaunch) return
        selectionId++
        choosing = false
        saver = request.getBooleanExtra("saver", false)
        val account = request.getBooleanExtra("tv_account", false)
        val owner = activeOwner()
        val id = if (account) "yandex" else TvMusicServices.target(request.getStringExtra("provider"),
            owner, StationAudioService.preferredMusicProvider)
        selectScreen(id, owner)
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
            21 -> s.currentTrack?.let{browser?.actions(it)}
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
    private val longOk=Runnable {
        if(okPending && active){
            okPending=false
            val s=snapshot ?: return@Runnable
            val t=if(focus in 13..15)s.queuePreview.getOrNull(focus-12) else s.currentTrack
            if(t!=null){
                val p=player ?: return@Runnable
                val b=browser ?: TvMusicBrowser(this,p,::closeBrowser).also {browser=it;it.visibility=View.GONE;root.addView(it)}
                b.actions(t)
            }
        }
    }

    override fun onUserInteraction() {
        super.onUserInteraction()
        idleSince=SystemClock.elapsedRealtime()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if(event.action==KeyEvent.ACTION_DOWN) idleSince=SystemClock.elapsedRealtime()
        val key = event.keyCode
        if (serviceId != "yandex" && !saver && key in setOf(85,87,88,126,127,86)) {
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
        if(browser?.visibility==View.VISIBLE && key !in setOf(85,87,88,126,127,86)){
            if(browser?.key(event)==true)return true
            if(key==4 || key==111){
                if(event.action==KeyEvent.ACTION_DOWN && event.repeatCount==0) browser?.back()
                return true
            }
            return super.dispatchKeyEvent(event)
        }
        if (key !in keys) return super.dispatchKeyEvent(event)
        if(saver){if(event.action==KeyEvent.ACTION_DOWN)finish();return true}
        if(key==23 || key==66 || key==160){
            if(event.action==KeyEvent.ACTION_UP){
                main.removeCallbacks(longOk)
                if(okPending && !event.isCanceled){
                    if(quiet)player?.togglePlayPause() else choose()
                    screen.invalidate()
                }
                okPending=false
            } else if(event.action==KeyEvent.ACTION_DOWN && event.repeatCount==0){
                idleSince=SystemClock.elapsedRealtime()
                okPending=true
                if(!quiet)main.postDelayed(longOk,550L)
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
            127,86 -> player?.pause()
        }

        screen.invalidate()
        return true
    }
    private val keys = setOf(19,20,21,22,4,111,23,66,160,85,62,87,88,126,127,86)

    private inner class Panel : View(this@MusicTvActivity) {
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
            val bmp=artwork ?: oldCover
            if(bmp!=null && !bmp.isRecycled) {
                ink.color=Color.WHITE
                val old=oldCover
                val part=if(motion==0)((SystemClock.elapsedRealtime()-fadeStart)/450f).coerceIn(0f,1f) else 1f
                if(old!=null && !old.isRecycled && part<1f) drawBitmap(old,null,dst,ink)
                ink.alpha=(255*part).toInt()
                drawBitmap(bmp,null,dst,ink)
                ink.alpha=255
                if(part>=1f)oldCover=null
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
            val titleNow=(if(s.codecLabel=="F_ckCensor" && t?.restored==false)"★ " else "")+(t?.displayTitle.orEmpty())
            val titleKey=(t?.id.orEmpty())+"|"+titleNow
            if(titleKey!=titleId){titleId=titleKey;titleSince=now}
            ink.textSize=54f;ink.typeface=Typeface.DEFAULT_BOLD
            val titleOverflow=t!=null && ink.measureText(titleNow)>638f
            val base=when {
                !settings.getBoolean("color",true) -> UiTokens.SURFACE
                fade>=1f || oldAccent==accent -> accent
                else -> accentEvaluator.evaluate(fade,oldAccent,accent) as Int
            }
            val pulse=if(motion==2)1f else ((now-focusStart)/160f).coerceIn(0f,1f)
            if(active && (fade<1f || pulse<1f || (s.playing && motion==0 && titleOverflow)))postInvalidateOnAnimation()
            else if(active && s.playing && motion==0)postInvalidateDelayed(250)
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
                label(android.text.format.DateFormat.format("HH:mm",System.currentTimeMillis()).toString(),1260,73,30,125)
            }
            if(t==null) {
                label(if(s.buffering)"Загрузка…" else "Выберите музыку",500,334,55,860,Color.WHITE,true)
                label(s.lastError.ifBlank{"ОК   Поиск      •      ←   Меню"},500,404,28,860,soft)
            } else {
                // Keep cover/title/seekbar anchored in place so listening mode never jumps abruptly.
                val drift=if(quiet && motion==0 && settings.getBoolean("oled",false))3f*sin(SystemClock.elapsedRealtime()/45000.0).toFloat() else 0f
                if(drift!=0f)translate(drift,0f)
                coverAt(108,105,492)
                label(when {
                    s.buffering -> "ЗАГРУЗКА"
                    !s.playing -> "НА ПАУЗЕ"
                    s.sourceType == SearchTrackWave.SOURCE && s.repeatMode == "off" -> SearchTrackWave.NEXT
                    s.sourceType == "my_wave" && s.sourceLabel.startsWith("Моя волна по треку · ") -> s.sourceLabel
                    s.sourceType == "my_wave" -> "МОЯ ВОЛНА"
                    else -> "СЕЙЧАС ИГРАЕТ"
                },700,170,22,620,controlAccent,true)
                val title=titleNow
                ink.typeface=Typeface.DEFAULT_BOLD
                ink.color=Color.WHITE
                ink.textAlign=Paint.Align.LEFT
                ink.textSize=54f
                if(ink.measureText(title)>638f)ink.textSize=42f
                val overflow=(ink.measureText(title)-638f).coerceAtLeast(0f)
                save()
                clipRect(700,183,1340,274)
                if(motion==0 && overflow>0f){
                    // Smooth constant-velocity marquee (42 px/s) with calm dwell at both ends.
                    val speed=42f
                    val travelMs=((overflow/speed)*1000f).toLong().coerceAtLeast(1500L)
                    val dwellMs=2600L
                    val cycleMs=dwellMs+travelMs+dwellMs+travelMs
                    val tCycle=((now-titleSince).coerceAtLeast(0L))%cycleMs
                    val frac=when{
                        tCycle<dwellMs -> 0f
                        tCycle<dwellMs+travelMs -> {
                            val u=(tCycle-dwellMs).toFloat()/travelMs
                            u*u*(3f-2f*u)
                        }
                        tCycle<dwellMs+travelMs+dwellMs -> 1f
                        else -> {
                            val u=(tCycle-dwellMs-travelMs-dwellMs).toFloat()/travelMs
                            1f-(u*u*(3f-2f*u))
                        }
                    }
                    ink.alpha=255
                    drawText(title,700f-overflow*frac,252f,ink)
                }else{
                    val shown=if(overflow>0f)TextUtils.ellipsize(title,TextPaint(ink),638f,TextUtils.TruncateAt.END).toString() else title
                    ink.alpha=255
                    drawText(shown,700f,252f,ink)
                }
                restore()
                label(t.artists,700,301,34,630,soft)
                label(t.album,700,340,23,620,soft)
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
                    if(settings.getBoolean("preview",true)){
                    if(s.queuePreview.size>1)label("Дальше в очереди",108,652,27,580,Color.WHITE,true)
                    for(i in previews.indices){
                        val row=s.queuePreview.getOrNull(i+1) ?: break
                        val x=108+i*412
                        box(x,667,393,83,focus==13+i,bg=if(focus==13+i)0x20ffffff else Color.TRANSPARENT)
                        val art=previews[i]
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
            }
            restore()
        }
    }
}
