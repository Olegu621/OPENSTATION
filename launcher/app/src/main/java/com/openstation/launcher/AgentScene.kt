package com.openstation.launcher

import android.graphics.*
import com.openstation.launcher.PixelCast.Pose
import com.openstation.launcher.PixelCast.Role
import kotlin.math.*

internal class AgentScene {
    private val light = Paint(Paint.ANTI_ALIAS_FLAG)
    private val mono = Paint(Paint.ANTI_ALIAS_FLAG).apply { typeface = Typeface.MONOSPACE; textSize = 14f }
    private val heading = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.create("sans-serif-medium",Typeface.NORMAL)
        textSize = 16f
    }
    private val border = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 3f
    }
    private val gradient = SweepGradient(480f,270f,intArrayOf(
        0xff89ddff.toInt(),0xffa4aaff.toInt(),0xfff6b780.toInt(),0xff9aaaff.toInt(),0xff89ddff.toInt()
    ),null)
    private val matrix = Matrix()
    private val studio by lazy { PixelStudio() }
    private val azure = 0xff8adfff.toInt()
    private val peach = 0xffffc894.toInt()
    private val white = 0xfff5f8ff.toInt()
    private val dark = 0xf4121c30.toInt()
    private var lastId = Long.MIN_VALUE
    private var fromX = 0f
    private var fromY = 0f
    private var ax = 0f
    private var ay = 0f
    private var arrive = 0L
    private var born = 0L
    private var portalX = 551f
    private var terminalAt = 0L
    private var terminalSlot = -1
    private var headingText = ""
    private var command = ""
    private var lastCommand = ""
    private var headingSize = 16f
    private var caption = ""
    private var captionName = ""
    private var captionDemo = false
    private var captionWidth = 0f
    private var cursorIndex = -1
    private var cursorX = 0f
    var summon = ""
        private set

    fun title(role: Role) = when(role) {
        Role.SEARCH -> "Поиск"
        Role.MEDIA -> "Медиа"
        Role.HOME -> "Умный дом"
        Role.ARTIST -> "Художник"
        else -> "Система"
    }

    private fun portal(c:Canvas,x:Float,y:Float,phase:Float,ms:Long) {
        if (phase<=0f) return
        c.save()
        c.translate(x,y)
        c.scale(phase,phase*.38f)
        light.color = 0xff070b17.toInt()
        c.drawCircle(0f,0f,64f,light)
        border.shader = null
        border.color = azure
        border.strokeWidth = 5f
        c.drawCircle(0f,0f,63f,border)
        c.rotate(ms*.31f)
        border.color = peach
        c.drawArc(-72f,-72f,72f,72f,30f,116f,false,border)
        c.drawArc(-72f,-72f,72f,72f,210f,104f,false,border)
        for(i in 0..7) {
            light.color = if(i%2==0) azure else peach
            c.drawRect(79f,-3f,84f,4f,light)
            c.rotate(45f)
        }
        c.restore()
    }

    // A small pixel comet links Alice's raised hand to the new helper's entry point.
    // The effect uses the same clock as the portal and never delays a real command.
    private fun summonTrail(c: Canvas, t: Long, x: Float, y: Float, destX: Float, destY: Float) {
        if (t !in 0L..650L) return
        val distance = destX - x
        val arc = min(74f, abs(distance) * .22f)
        for (i in 6 downTo 0) {
            val u = (t - i * 27L) / 480f
            if (u !in 0f..1f) continue
            val px = (x + distance * u).roundToInt().toFloat()
            val py = (y + (destY - y) * u - 4f * arc * u * (1f - u)).roundToInt().toFloat()
            val s = 3.5f - .4f * i
            light.color = if (i % 2 == 0) peach else azure
            light.alpha = ((255 - i * 29) * (1f - ease((u - .78f) / .22f))).toInt()
            c.drawRect(px-s,py-s,px+s,py+s,light)
            if (i == 0) {
                c.drawRect(px-7,py-1,px+7,py+1,light)
                c.drawRect(px-1,py-7,px+1,py+7,light)
            }
        }
    }

    fun draw(c:Canvas, cast:PixelCast, step:StationStep, previous:StationStep?, began:Long,
             now:Long, still:Boolean, dockX:Float, name:String, tutorial:Boolean, external:Boolean,
             aliceX: Float, feet: Float, aliceHeight: Float) {
        val life = if (still) 5000L else (now-began).coerceAtLeast(0L)
        val age = if (still) 5000L else (now-step.start).coerceAtLeast(0L)
        val remaining = step.expires() - now
        val leave = if (still || remaining >= 470L ||
            (!tutorial && StationActions.live.hasContinuation(step,now))) 0f else ease(1f-remaining/470f)
        val enter = if(still) 1f else ease(life/315f)
        val newScene = lastId == Long.MIN_VALUE || began != born
        if (newScene) portalX = if (dockX < 480f) 551f else 404f
        val portalY = if (tutorial) 436f else 505f
        val touch = step.x!=null && step.y!=null
        val cx = (step.x?.takeIf { it.isFinite() } ?: .61f).coerceIn(0f,1f)*960
        val cy = (step.y?.takeIf { it.isFinite() } ?: .69f).coerceIn(0f,1f)*540
        val right = cx>116
        val destX = if (touch) (cx + if(right) -35f else 35f).coerceIn(42f,916f) else portalX
        val destY = if (touch) (cy+33).coerceIn(85f,528f) else portalY
        if(step.id != lastId || began != born) {
            fromX = if (newScene) portalX else ax
            fromY = if (newScene) portalY else ay
            born = began
            arrive = if (!touch && !newScene) now+315L else max(began+735,step.start+if(touch) 320 else 110)
            lastId = step.id
            summon = "Зову помощника «${title(step.role)}»"
            headingText = title(step.role) + "   ·   " + step.label
            headingSize = (16f * min(1f, 331f / heading.measureText(headingText))).coerceAtLeast(14f)
            if (headingSize == 14f) {
                heading.textSize = headingSize
                if (heading.measureText(headingText) > 331f) {
                    headingText = headingText.take(heading.breakText(headingText,true,313f,null)).trimEnd() + "…"
                }
                heading.textSize = 16f
            }
            cursorIndex = -1
            command = "> " + step.tool
            lastCommand = previous?.let { "> " + it.tool } ?: ""
        }
        val moving = if (still) 1f else ease((now-arrive+315L)/315f)
        ax = fromX+(destX-fromX)*moving
        ay = fromY+(destY-fromY)*moving
        val fade = enter*(1-leave)
        matrix.setRotate((life%9000L)/25f,480f,270f)
        gradient.setLocalMatrix(matrix)
        border.shader = gradient
        border.alpha = (fade*245).toInt()
        border.strokeWidth = 3.2f
        c.drawRoundRect(3f,3f,957f,537f,16f,16f,border)
        border.shader = null
        border.alpha = 255
        if (caption.isEmpty() || captionName != name || captionDemo != tutorial) {
            captionName = name
            captionDemo = tutorial
            caption = if (tutorial) "Демонстрация" else "$name управляет станцией"
            captionWidth = heading.measureText(caption) + 45f
        }
        val headW = captionWidth
        val settings = step.tool == "press station.settings"
        // Fit the badge between the settings title and the phone controls.
        val badgeScale = when {
            settings -> min(1f, 260f / headW)
            external -> .77f
            else -> 1f
        }
        val headX = when {
            settings -> 413f-headW*badgeScale*.5f
            touch && cy<76f && cx<380f -> 941f-headW*badgeScale
            else -> 19f
        }
        c.save()
        val headY = when {
            settings -> 31f
            external -> 7f
            else -> 16f
        }
        c.translate(headX,headY-72f*(1-fade))
        if (badgeScale < 1f) c.scale(badgeScale,badgeScale)
        light.color = dark
        c.drawRoundRect(0f,0f,headW,35f,13f,13f,light)
        light.color = azure
        c.drawCircle(17f,17f,4f,light)
        heading.color = white
        c.drawText(caption,30f,23f,heading)
        c.restore()
        val rise = if (still) 1f else ease((life-215)/490f)
        val opening = ease(life/300f)*(1-ease((life-680)/420f))
        val failed = step.failed
        if (!still && !failed && life in 240L..890L) {
            val sourceX = aliceX + (if (aliceX < 480f) 1f else -1f) * aliceHeight * .245f
            summonTrail(c, life-240L, sourceX, feet-aliceHeight*.52f,
                if (step.art) 551f else portalX, if (step.art) 434f else portalY)
        }
        if (step.art && !failed) {
            portal(c,551f,434f,if (still) 0f else ease(age/245f)*(1-ease((age-425)/325f)),age)
            studio.draw(c,cast,step,age,still,leave)
        } else {
            // Terminal is on the other side of a tap. It only shows the safe operation name.
            val left = if (touch) cx > 480f else dockX > 480f
            val consoleX = if (left) 41f else 555f
            c.save()
            // Tap commands can share Alice's side. Keep the whole terminal above
            // the four-line speech area, including its initial downward offset.
            val consoleY = if (touch) 110f else if (tutorial) 244f else 310f
            val slot = (if (left) 2 else 0) + (if (touch) 1 else 0)
            if (newScene || slot != terminalSlot) {
                terminalAt = if (newScene) began else now
                terminalSlot = slot
            }
            val terminal = rise * (1f-leave) * if (still) 1f else ease((now-terminalAt)/165f)
            c.translate(consoleX, consoleY+50f*(1-terminal))
            if (terminal>0f) {
                c.scale(terminal,terminal,180f,75f)
                light.color = dark
                c.drawRoundRect(0f,0f,365f,92f,12f,12f,light)
                light.color = if (failed) 0xffff958f.toInt() else azure
                c.drawRect(0f,14f,3f,79f,light)
                heading.textSize = headingSize
                c.drawText(headingText,16f,25f,heading)
                heading.textSize = 16f
                val status = when {
                    failed -> "Не получилось"
                    step.end in 1L..now -> if (tutorial) "Пример завершён" else "Команда завершена"
                    lastCommand.isNotEmpty() -> lastCommand
                    else -> "Выполняю…"
                }
                mono.color = if (failed) light.color else 0xffadc3d9.toInt()
                mono.textSize = min(14f, 530f / status.length)
                c.drawText(status,16f,74f,mono)
                mono.color = azure
                val typing = min(age, (life-500L).coerceAtLeast(0L))
                val count = if(still || (step.end > 0 && now >= step.end)) command.length else min(command.length,1+(typing/32).toInt())
                mono.textSize = min(14f, 535f / command.length)
                c.drawText(command,0,count,16f,51f,mono)
                if (!still && (step.end==0L || now<step.end) && life%880<490) {
                    if (cursorIndex != count) {
                        cursorIndex = count
                        cursorX = 17 + mono.measureText(command,0,count)
                    }
                    c.drawRect(cursorX,39f,cursorX+7,53f,light)
                }
                mono.textSize = 14f
            }
            c.restore()
            portal(c,portalX,portalY,opening,life)
            val finished = step.end > 0L && now >= step.end
            // A fast remote action can finish while the helper is still entering.
            // Keep a short contact frame without holding up the actual command.
            val contact = max(arrive, step.end)
            if (touch && (!finished || (!settings && now-contact < 125L))) {
                border.strokeWidth = 2.5f
                border.color = peach
                border.alpha = (fade*255).toInt()
                c.drawCircle(cx,cy,12f+4f*sin(age*.013f),border)
                if (age < 850) {
                    border.alpha = (200*fade*(1-age/850f)).toInt()
                    c.drawCircle(cx,cy,12f+age*.04f,border)
                }
                border.alpha = 255
            }
            // Clear the field or button as soon as the press has landed. Its label
            // and the new contents must be readable while the controller verifies them.
            val retreat = if (touch && finished) {
                if (still) 1f else ease((now-contact-(if(settings) 0 else 125))/300f)
            } else 0f
            ax += ((if (settings) 499f else portalX)-ax)*retreat
            ay += ((if (settings) 480f else portalY)-ay)*retreat
            val action = when {
                retreat > 0 && retreat < 1 -> Pose.RUN
                failed -> Pose.ERROR
                moving<1f && touch -> Pose.RUN
                touch && finished && now-contact >= 220L -> Pose.WAVE
                step.tool.startsWith("type_text") -> Pose.TYPE
                touch -> Pose.PRESS
                step.end>0L && now-step.end > 820 -> Pose.WAVE
                step.tool.startsWith("look_at") -> Pose.LOOK
                else -> Pose.TYPE
            }
            val facing = when {
                retreat > 0 && retreat < 1 -> (if (settings) 499f else portalX) > destX
                moving < 1f && abs(destX-fromX) > 4f -> destX > fromX
                touch -> right
                else -> !left
            }
            c.save()
            c.clipRect(0f,0f,960f,if(rise<1f) portalY else 540f)
            val exitX = if (ax < 480f) -58f else 1018f
            // A new step arriving mid-exit should resume where the agent was last visible.
            ax += (exitX-ax)*leave
            cast.draw(c,ax,ay+96*(1-rise),83f,
                if(leave>0f) exitX>ax else facing,step.role,if(leave>0f) Pose.RUN else action,
                if(still) 480L else if(action==Pose.PRESS) max(0L,now-arrive)+380L else age,0f)
            c.restore()
        }
    }
}
