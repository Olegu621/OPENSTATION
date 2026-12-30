package com.openstation.launcher

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.*
import android.os.Build
import android.os.SystemClock
import android.view.Display
import android.view.KeyEvent
import android.view.View
import com.openstation.launcher.PixelCast.Pose
import com.openstation.launcher.PixelCast.Role
import kotlin.math.*

/** The moving sprite has a small damage region. Captions and agents use the full stage. */
internal class CompanionStage(context: Context, private val external: Boolean = false,
                              private val tutorial: Boolean = false) : android.widget.FrameLayout(context) {
    /** Set only on the interactive system example. No other demo can run a station command. */
    var openStationSettings: (() -> Unit)? = null
    private val cast = PixelCast()
    private val travel = CompanionPath()
    private val agents = AgentScene()
    private val bubble = PixelCaption(compact = external)
    private val overlayDock = OverlayDock()
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val searchStroke = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
        strokeWidth = 2.4f
    }
    private val hint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        textAlign = Paint.Align.CENTER
        textSize = 17f
        color = 0xffc7d7e9.toInt()
    }
    private var enabledForHost = !external
    private var holdPatrol = false
    private var idleVisible = !external
    private var helpers = true
    private var ledge: View? = null
    var shortcuts: HomeAppDock? = null
    private val bounds = Rect()
    private var page = 0
    private var pose = Pose.IDLE
    private var since = 0L
    private var entered = 0L
    private var leaving = 0L
    private var exitingFrom = 1f
    private var scheduled = false
    private val wake = Runnable {
        scheduled = false
        if (enabledForHost && windowVisibility == VISIBLE && isShown) {
            if (patrol?.visibility == VISIBLE) drawStage(null) else invalidate()
        }
    }
    private var line = ""
    private var name = ""
    private var state = "idle"
    private var changed = 0L
    private var replyAt = 0L
    private var lastStep: StationStep? = null
    private var voiceAt = 0L
    private var voiceLevel = 0f
    private var reduced = false
    private var demoIndex = 0
    private var demoStart = 0L
    private var demoStep: StationStep? = null
    private val captions = arrayOf("Слушаю","Думаю","Отвечаю","Система","Поиск","Медиа","Умный дом","Художник")
    private val listener = LiveOrbState.StateListener { if (!tutorial && enabledForHost) refresh() }
    private var demoHeading = ""
    private var demoFooter = ""

    // Translating the small child lets HWUI preserve the rest of the TV frame.
    // Only re-record its display list when the pixel pose actually changes.
    private inner class PatrolSprite(ctx: Context) : View(ctx) {
        private var lastPose = Pose.IDLE
        private var right = true
        private var spriteHeight = 0f
        private var frame = -1L
        private var blink = false
        private var elapsed = 0L
        private var shadow = 0f

        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
            val scale = min(MeasureSpec.getSize(widthMeasureSpec) / 960f, MeasureSpec.getSize(heightMeasureSpec) / 540f)
            val side = ceil(124 * scale).toInt()
            setMeasuredDimension(side, side)
        }

        fun move(x: Float, y: Float, scale: Float, h: Float, facing: Boolean, t: Long) {
            translationX = (x - measuredWidth * .5f).roundToInt().toFloat()
            translationY = (y + 8 * scale - measuredHeight).roundToInt().toFloat()
            visibility = VISIBLE
            val step = t / pose.frameMs
            val blinking = pose.blinking(t)
            if (lastPose == pose && right == facing && spriteHeight == h && shadow == 4f * scale &&
                frame == step && blink == blinking) return
            right = facing
            spriteHeight = h
            frame = step
            blink = blinking
            elapsed = t
            lastPose = pose
            shadow = 4f * scale
            invalidate()
        }

        override fun onDraw(canvas: Canvas) {
            val x = width * .5f
            val y = height - 2 * shadow
            fill.color = 0x6606111d
            canvas.drawOval(x - spriteHeight * .32f, y - shadow, x + spriteHeight * .32f, y + shadow, fill)
            cast.draw(canvas, x, y, spriteHeight, right, Role.ALICE, lastPose, elapsed, 0f)
        }
    }

    private val patrol = if (external || tutorial) null else PatrolSprite(context).apply {
        visibility = INVISIBLE
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    init {
        setWillNotDraw(false)
        patrol?.let { addView(it, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT)) }
        isFocusable = tutorial
        isClickable = false
        if (!tutorial) importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
        else contentDescription = "Алиса и помощники. Листайте стрелками"
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        reduced = Build.VERSION.SDK_INT >= 26 && !ValueAnimator.areAnimatorsEnabled()
        if (tutorial) startDemo(0)
        else {
            LiveOrbState.addListener(listener)
            refresh()
        }
        entered = SystemClock.elapsedRealtime()
    }
    private fun cancelWake() {
        if (scheduled) {
            removeCallbacks(wake)
            scheduled = false
        }
    }

    private fun wakeIn(delayMs: Long) {
        if (delayMs <= 0L || delayMs == Long.MAX_VALUE) return
        scheduled = postDelayed(wake, delayMs)
    }

    override fun onDetachedFromWindow() {
        cancelWake()
        LiveOrbState.removeListener(listener)
        super.onDetachedFromWindow()
    }
    override fun onWindowVisibilityChanged(visibility: Int) {
        super.onWindowVisibilityChanged(visibility)
        if (visibility == VISIBLE) invalidate() else {
            holdPatrol = false
            cancelWake()
        }
    }
    override fun onVisibilityChanged(changedView: View, visibility: Int) {
        super.onVisibilityChanged(changedView, visibility)
        if (visibility != VISIBLE) cancelWake()
        else if (enabledForHost) invalidate()
    }
    fun activate(active: Boolean, keepLastFrame: Boolean = false) {
        if (enabledForHost == active) return
        enabledForHost = active
        // Android pauses the launcher before it slides the outgoing window.
        // Keep only an idle sprite on that window, never a reply or agent UI.
        holdPatrol = !active && keepLastFrame && idleVisible && patrol?.visibility == VISIBLE
        if (active) {
            leaving = 0
            entered = SystemClock.elapsedRealtime()
            if (!tutorial) refresh()
        } else {
            cancelWake()
            if (holdPatrol) return
        }
        invalidate()
    }
    fun transition(index: Int, anchor: View?) {
        page = index
        ledge = anchor
        travel.pageChanged(index,SystemClock.elapsedRealtime())
        invalidate()
    }
    fun fadePatrol(alpha: Float) { patrol?.alpha = alpha }

    fun allowPatrol(enabled: Boolean) {
        if (idleVisible == enabled) return
        idleVisible = enabled
        invalidate()
    }
    fun showHelpers(enabled: Boolean) {
        if (tutorial || helpers == enabled) return
        helpers = enabled
        // A summon may otherwise stay on screen during the falling-letter effect.
        bubble.clear()
        invalidate()
    }
    private fun reveal(now: Long): Float = when {
        reduced -> if (leaving != 0L) 0f else 1f
        leaving != 0L -> ease(exitingFrom - (now - leaving)/520f)
        else -> ease((now - entered)/440f)
    }
    fun exit() {
        if (leaving==0L) {
            leaving = SystemClock.elapsedRealtime()
            exitingFrom = ((leaving-entered)/440f).coerceIn(0f,1f)
        }
        invalidate()
    }
    fun resumeTurn() {
        if (leaving != 0L) {
            val now = SystemClock.elapsedRealtime()
            val progress = (exitingFrom - (now - leaving)/520f).coerceIn(0f,1f)
            entered = now - (440*progress).toLong()
        }
        leaving = 0L
        activate(true)
        invalidate()
    }
    fun refresh() {
        val now = SystemClock.elapsedRealtime()
        val newState = LiveOrbState.assistantState
        val step = StationActions.live.visible(now)
        val newName = LiveOrbState.effectiveName().take(24)
        val newReply = LiveOrbState.lastReplyAtMs
        val nextLine = when (newState) {
            "connecting" -> "Подключаюсь…"
            "listening" -> CaptionGlyphs.tail(LiveOrbState.liveUserText.trim(), 220).ifBlank { "Слушаю…" }
            "thinking" -> "Думаю…"
            "speaking" -> LiveOrbState.liveModelText.ifBlank { LiveOrbState.bestDisplayText() }.ifBlank { "Отвечаю…" }
            "error" -> LiveOrbState.bestDisplayText().ifBlank { "Не получилось. Попробуем ещё раз?" }
            else -> LiveOrbState.bestDisplayText()
        }
        // LiveOrbState also publishes unrelated weather, style and network updates.
        // Leave the small patrol sprite's display list alone for identical snapshots.
        if (state == newState && line == nextLine && name == newName && step === lastStep && replyAt == newReply) return
        lastStep = step
        replyAt = newReply
        name = newName
        line = nextLine
        if (newState!=state) {
            changed = now
            state = newState
            voiceLevel = 0f
            voiceAt = 0L
        }
        invalidate()
    }

    private fun voice(now: Long, rms: Float): Float {
        val target = if (rms.isFinite()) rms.coerceIn(0f,1f) else 0f
        val dt = (now - voiceAt).coerceIn(0L, 200L)
        voiceAt = now
        // Fast attack, slower release keeps the mouth and listening bars from flickering.
        val tau = if (target > voiceLevel) 38f else 105f
        voiceLevel += (target - voiceLevel) * (1f - exp(-dt / tau))
        return voiceLevel
    }

    private fun startDemo(index: Int) {
        demoIndex = (index+captions.size)%captions.size
        val now = SystemClock.elapsedRealtime()
        demoStart = now
        bubble.clear()
        changed = now
        name = LiveOrbState.effectiveName().take(24)
        state = when (demoIndex) { 0 -> "listening"; 1 -> "thinking"; 2 -> "speaking"; else -> "idle" }
        line = when (demoIndex) {
            0 -> "Слушаю…"
            1 -> "Думаю…"
            2 -> "Привет! Я — $name. Могу включить музыку, найти видео или нарисовать дрон."
            else -> ""
        }
        fun example(role: Role, tool: String, label: String, tap: Boolean = false) =
            StationStep(demoIndex.toLong(),tool,label,role,now,if(tap) .436f else null,
                if(tap) .494f else null,drone = role==Role.ARTIST,end=now+3800L)
        demoStep = when(demoIndex) {
            3 -> example(Role.SYSTEM,"launch_app","Открыть настройки")
            4 -> example(Role.SEARCH,"remote_control OK","Выбрать поиск",true)
            5 -> example(Role.MEDIA,"music_control","Включить подборку")
            6 -> example(Role.HOME,"ha_call_service","Включить свет")
            7 -> example(Role.ARTIST,"draw_tv","Рисунок на ТВ")
            else -> null
        }
        demoHeading = "ПРИМЕР   ·   ${demoIndex + 1} / ${captions.size}"
        val action = if (demoIndex == 3 && openStationSettings != null) "Открыть настройки" else "Повторить"
        demoFooter = "‹   ›   Листать        ОК   $action        Назад   Закрыть"
        contentDescription = "Пример. " + captions[demoIndex] +
            if (demoIndex == 3 && openStationSettings != null) ". ОК открывает настройки станции" else ""
        invalidate()
    }

    override fun onKeyDown(code: Int, event: KeyEvent): Boolean {
        if (tutorial) {
            val move = when (code) {
                KeyEvent.KEYCODE_DPAD_RIGHT -> 1
                KeyEvent.KEYCODE_DPAD_LEFT -> -1
                KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER -> 0
                else -> return super.onKeyDown(code,event)
            }
            if (event.repeatCount==0) {
                val open = openStationSettings
                if (move == 0 && demoIndex == 3 && open != null) open()
                else startDemo(demoIndex+move)
            }
            return true
        }
        return super.onKeyDown(code,event)
    }

    private fun demoBackdrop(c: Canvas, now: Long) {
        c.drawColor(0xff101726.toInt())
        hint.textSize = 14f
        hint.color = 0xff86d8ff.toInt()
        c.drawText(demoHeading,480f,54f,hint)
        hint.textSize = 27f
        hint.color = Color.WHITE
        c.drawText(captions[demoIndex],480f,93f,hint)
        hint.textSize = 15f
        hint.color = 0xffbecbdc.toInt()
        c.drawText(demoFooter,480f,492f,hint)
        if (demoIndex == 4) {
            // The ring, fingertip and search icon all reference the same target.
            val contact = now - demoStart - 735L
            val selected = reduced || contact >= 0L
            val pulse = if (reduced) 0f else ease(contact / 78f) * (1f - ease((contact - 78L) / 152f))
            val scale = 1f - pulse * .045f
            c.save()
            c.scale(scale, scale, 419f, 267f)
            fill.color = if (selected) 0xfff1f7ff.toInt() else 0xff2e4157.toInt()
            c.drawRoundRect(394f, 238f, 548f, 294f, 12f, 12f, fill)
            hint.textSize = 19f
            hint.color = if (selected) 0xff122441.toInt() else 0xffedf5ff.toInt()
            searchStroke.color = if (selected) 0xff116a73.toInt() else 0xffa0dfff.toInt()
            c.drawCircle(417f, 264f, 7f, searchStroke)
            c.drawLine(422f, 269f, 428f, 275f, searchStroke)
            c.drawText("Поиск", 482f, 273f, hint)
            c.restore()
        }
    }

    override fun onDraw(canvas: Canvas) = drawStage(canvas)

    private fun drawStage(canvas: Canvas?) {
        cancelWake()
        if (holdPatrol && !enabledForHost) return
        if (!enabledForHost || width<=0 || height<=0 || windowVisibility!=VISIBLE || !isShown ||
            display?.state==Display.STATE_OFF) {
            patrol?.visibility = INVISIBLE
            return
        }
        val now = SystemClock.elapsedRealtime()
        val step = if (tutorial) demoStep?.takeIf { reduced || now < it.expires() } else StationActions.live.visible(now)
        val began = if (tutorial) demoStart else StationActions.live.began
        val replyUntil = LiveOrbState.lastReplyAtMs + if (external) AssistantDisplayPolicy.OVERLAY_REPLY_MS else 6600L
        val expired = state=="idle" && now >= replyUntil
        val errorExpired = state=="error" && now-changed>5600
        val speech = if ((!tutorial && expired) || errorExpired ||
            tutorial && !reduced && demoIndex==2 && now-demoStart>5100) "" else line
        val active = step != null || speech.isNotEmpty()
        val scale = min(width/960f,height/540f)
        val spriteOnly = patrol != null && !active && !bubble.visible && state != "speaking"
        if (!spriteOnly || !idleVisible) patrol?.visibility = INVISIBLE
        if (!tutorial && !external && !idleVisible && !active && !bubble.visible) return
        if (canvas == null && !spriteOnly) { invalidate(); return }
        val anchor = ledge
        val visible = !active && !reduced && anchor != null && travel.remainingMs(now) == 0L &&
            anchor.isShown && anchor.getGlobalVisibleRect(bounds)
        val px = when {
            !visible -> .43f
            page == 0 -> if (travel.x < .5f) bounds.left.toFloat()/width+.01f else bounds.right.toFloat()/width-.01f
            else -> (bounds.left+bounds.width()*.22f)/width
        }
        val py = if (visible) bounds.top.toFloat()/height else .82f
        val settings = !external && !tutorial && step?.tool == "press station.settings"
        // The normal hint is replaced by a low shelf when apps are pinned.
        travel.tick(now,active,px,py,reduced,step?.art == true,settings,
            groundPatrol = page == 0 && anchor?.visibility == GONE)
        val reveal = if (external) reveal(now) else 1f
        if (external && leaving == 0L) {
            overlayDock.update(StationAudioService.instance?.musicControlsOnLeft == true, now, reduced)
        }
        val changingEdge = external && overlayDock.visible < 1f
        val solo = tutorial && demoStep==null
        val x = when {
            external -> overlayDock.x(reveal)
            solo -> 445f
            tutorial -> 150f
            else -> travel.x*960
        }
        val shelf = shortcuts?.takeIf { page == 0 && it.visibility == VISIBLE && scale > 0f }
        val feet = when {
            external -> 522f
            solo -> 411f
            tutorial -> 436f
            shelf != null -> HomeDockPolicy.feet(x, travel.y * 540, shelf.shelfWidth / (2 * scale),
                shelf.shelfInset / scale, if (shelf.hasFocus()) shelf.labelInset / scale else 0f)
            else -> travel.y*540
        }
        val heroHeight = when {
            solo -> 141f
            external -> 68f
            tutorial -> 94f
            else -> travel.height(now, reduced)
        }
        val level = when {
            reduced -> 0f
            tutorial -> .32f+.3f*sin(((now-demoStart)%1800L)*.014f)
            state=="speaking" -> voice(now, LiveOrbState.ttsRms)
            state=="listening" -> voice(now, LiveOrbState.micRms)
            else -> 0f
        }
        val next = when {
            external && (reveal < 1f || changingEdge) -> Pose.RUN
            !external && !tutorial && active && (travel.pose==Pose.RUN || travel.pose==Pose.JUMP) -> travel.pose
            helpers && step!=null && !step.failed && !reduced && now-began<1030L -> Pose.SUMMON
            !tutorial && state=="speaking" -> Pose.SPEAK
            step!=null -> when {
                step.failed -> Pose.ERROR
                helpers || step.art -> Pose.WATCH
                step.end == 0L -> Pose.THINK
                else -> Pose.IDLE
            }
            speech.isEmpty() -> if (tutorial) Pose.IDLE else travel.pose
            state=="listening" || state=="connecting" -> Pose.LISTEN
            state=="thinking" -> Pose.THINK
            state=="error" -> Pose.ERROR
            state=="speaking" -> Pose.SPEAK
            else -> Pose.IDLE
        }
        if (pose!=next) { pose=next; since=now }
        val right = when {
            external && reveal < 1f -> (leaving == 0L) != overlayDock.right
            pose == Pose.WATCH && step?.x != null -> step.x*960f > x
            external -> !overlayDock.right
            tutorial -> true
            pose==Pose.RUN || pose==Pose.JUMP -> travel.facingRight
            active -> x<480f
            else -> travel.facingRight
        }
        val t = if (reduced) 0L else now-since
        if (spriteOnly) {
            patrol?.move((width - 960 * scale) * .5f + x * scale,
                (height - 540 * scale) * .5f + feet * scale, scale, heroHeight * scale, right, t)
            if (!reduced) {
                if (pose == Pose.WALK || pose == Pose.RUN || pose == Pose.JUMP || pose == Pose.CLIMB) {
                    scheduled = true
                    postOnAnimation(wake)
                } else wakeIn(min(pose.nextFrameIn(t), travel.remainingMs(now)))
            }
            return
        }
        if (canvas == null) return
        canvas.save()
        canvas.translate((width-960*scale)*.5f,(height-540*scale)*.5f)
        canvas.scale(scale,scale)
        if (tutorial) demoBackdrop(canvas, now)
        fill.color = 0x6606111d
        canvas.drawOval(x-heroHeight*.32f,feet-4,x+heroHeight*.32f,feet+4,fill)
        cast.draw(canvas,x,feet,heroHeight,right,Role.ALICE,pose,t,level)
        if (pose==Pose.THINK || pose==Pose.LISTEN) {
            fill.color = 0xffffda8a.toInt()
            val a = x + (if(right) 1 else -1)*heroHeight*.44f
            for(i in 0..2) {
                val h = if(pose==Pose.THINK) 4f else 5+abs(sin(t*.011f+i))*min(18f,6f+level*28f)
                val u = a + (if(right) 1 else -1)*i*7
                val v = feet-heroHeight*.73f + if(pose==Pose.THINK) 3*sin(t*.005f+i) else 0f
                canvas.drawRect(u,v-h/2,u+4,v+h/2,fill)
            }
        }
        if (step!=null && (helpers || step.art)) {
            val dock = if (tutorial || external) 150f else travel.dockX * 960f
            agents.draw(canvas,cast,step,if(tutorial) null else StationActions.live.previous,began,now,reduced,
                dock,name,tutorial,external,x,feet,heroHeight,helpers)
        }
        val msg = when {
            leaving>0L || reveal<.85f || feet-heroHeight<210f -> ""
            step != null && !external && !tutorial && (pose == Pose.RUN || pose == Pose.JUMP) -> ""
            !tutorial && state=="speaking" -> speech
            step==null -> speech
            step.failed -> "Не получилось выполнить команду"
            !helpers -> speech
            now-began < 1900 && !step.art && (step.end == 0L || now < step.end || step.end-began < 600L) -> agents.summon
            step.art && now-began < 1750 -> "Зову художника"
            step.art -> if (step.tool.startsWith("draw_led")) "Рисунок на матрице" else "Рисунок на телевизоре"
            else -> ""
        }
        val edge = when {
            step == null || x>=480 -> 934f
            helpers && external && msg == agents.summon -> 246f
            step.art -> 284f
            !helpers -> 934f
            step.x!=null -> 351f
            else -> 510f
        }
        // Keep the text timeline intact while the sprite exits and re-enters.
        if (changingEdge) {
            canvas.save()
            canvas.scale(overlayDock.visible, overlayDock.visible, x, feet - heroHeight)
        }
        if (settings && step?.end != 0L && msg.isEmpty()) bubble.clear()
        else bubble.draw(canvas,msg,now,x,feet-heroHeight,reduced,edge,pose==Pose.LISTEN || pose==Pose.THINK)
        if (changingEdge) canvas.restore()
        canvas.restore()
        if (reduced) {
            if (!tutorial && active) {
                val speechUntil = when {
                    speech.isEmpty() -> Long.MAX_VALUE
                    state == "idle" -> replyUntil
                    state == "error" -> changed + 5601L
                    else -> Long.MAX_VALUE
                }
                val summonUntil = when {
                    step == null -> Long.MAX_VALUE
                    step.art && now < began + 1750L -> began + 1750L
                    !step.art && now < began + 1900L -> began + 1900L
                    else -> Long.MAX_VALUE
                }
                val until = minOf(speechUntil, step?.expires() ?: Long.MAX_VALUE, summonUntil)
                if (until != Long.MAX_VALUE) wakeIn(until - now)
            }
            return
        }
        // Movement, voice and the falling caption follow the display clock. While
        // standing still, wait for the next pixel-art change or path transition.
        val moving = !external && !tutorial &&
            (pose == Pose.WALK || pose == Pose.RUN || pose == Pose.JUMP || pose == Pose.CLIMB)
        val sliding = external && (if (leaving == 0L) reveal < 1f else reveal > 0f)
        if (moving || active || bubble.visible || sliding || (changingEdge && leaving == 0L)) {
            postInvalidateOnAnimation()
        } else if (!external || leaving == 0L) {
            val sprite = pose.nextFrameIn(t)
            wakeIn(if (tutorial || external) sprite else min(sprite, travel.remainingMs(now)))
        }
    }
}
