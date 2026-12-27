package com.openstation.launcher

import android.graphics.*
import android.text.Layout
import android.text.StaticLayout
import android.text.TextPaint
import kotlin.math.*

/** Laid out once per transcript revision. The line breaks don't jump as letters arrive. */
internal class PixelCaption(private val compact: Boolean = false) {
    private val text = TextPaint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.create("sans-serif-medium",Typeface.NORMAL)
        textSize = if (compact) 18f else 19.5f
        color = 0xff111831.toInt()
    }
    private val fill = Paint()
    private val outer = Path()
    private val inner = Path()
    private var boxW = -1f
    private var boxH = -1f
    private var boxTail = -1f
    private var measuredLine = -1
    private var measuredWidth = 0f
    private var measuredCount = -1
    private var measuredExtent = 0f
    private var source = ""
    private var message = ""
    private var fallWidths = FloatArray(0)
    private var layout: StaticLayout? = null
    val visible get() = layout != null
    private var start = 0L
    private var revealed = 0
    private var lastTick = 0L
    private var eraseAt = 0L
    private var seal = 0
    fun clear() {
        layout = null
        source = ""
        message = ""
        eraseAt = 0L
        revealed = 0
    }

    private fun shape(path: Path, w: Float, h: Float, tail: Float, grow: Float) {
        val l = -grow
        val r = w+grow
        val t = -grow
        val b = h+grow
        path.rewind()
        path.moveTo(l+8,t); path.lineTo(r-8,t); path.rLineTo(0f,4f); path.rLineTo(4f,0f)
        path.rLineTo(0f,4f); path.lineTo(r,t+8); path.lineTo(r,b-8); path.rLineTo(-4f,0f)
        path.rLineTo(0f,4f); path.rLineTo(-4f,0f); path.rLineTo(0f,4f)
        path.lineTo(tail+9+grow,b); path.rLineTo(0f,5f); path.rLineTo(-5f,0f)
        path.rLineTo(0f,5f); path.rLineTo(-5f,0f); path.rLineTo(0f,5f)
        path.lineTo(tail-6-grow,b+15); path.lineTo(tail-6-grow,b)
        path.lineTo(l+8,b); path.rLineTo(0f,-4f); path.rLineTo(-4f,0f); path.rLineTo(0f,-4f)
        path.lineTo(l,b-8); path.lineTo(l,t+8); path.rLineTo(4f,0f); path.rLineTo(0f,-4f)
        path.rLineTo(4f,0f); path.close()
    }

    fun draw(c: Canvas, msg: String, now: Long, x: Float, y: Float, still: Boolean,
             edge: Float = 934f, status: Boolean = false) {
        if (msg.isNotBlank()) {
            eraseAt = 0L
            val maxWidth = min(if (compact) 348 else 420,(edge-82).toInt().coerceAtLeast(155))
            val next = if (msg === source) message else msg.takeLast(2500)
            source = msg
            if (next != message || maxWidth != seal) {
                val append = message.isNotEmpty() && next.startsWith(message)
                if (!append) {
                    start = now
                    lastTick = now
                    revealed = 1
                }
                measuredLine = -1
                measuredCount = -1
                seal = maxWidth
                message = next
                layout = StaticLayout.Builder.obtain(message,0,message.length,text,maxWidth)
                    .setIncludePad(false).setLineSpacing(3f,1f)
                    .setBreakStrategy(Layout.BREAK_STRATEGY_SIMPLE).build()
            }
        } else if (eraseAt==0L && layout != null) {
            eraseAt = now
            if (!still) {
                if (fallWidths.size < message.length) fallWidths = FloatArray(message.length)
                text.getTextWidths(message, fallWidths)
            }
        }
        val body = layout ?: return
        val fall = if (eraseAt==0L) 0f else (now-eraseAt)/580f
        if (fall>=1f || (still && eraseAt!=0L)) {
            clear()
            return
        }
        val dt = (now-lastTick).coerceIn(0L,120L)
        val count = if (still || status) {
            revealed = message.length
            message.length
        } else {
            val speed = max(.04f, (message.length-revealed)/2000f)
            if (dt * speed >= 1) {
                revealed = min(message.length,revealed+(dt * speed).toInt())
                lastTick = now
            }
            min(revealed,message.length)
        }
        val lastLine = body.getLineForOffset((count-1).coerceAtLeast(0))
        val firstLine = (lastLine - if (compact) 1 else 3).coerceAtLeast(0)
        val base = body.getLineTop(firstLine)
        val h = body.getLineBottom(lastLine)-base + if (compact) 20f else 32f
        if (measuredLine != lastLine) {
            measuredLine = lastLine
            measuredWidth = 115f
            for (i in firstLine..lastLine) measuredWidth = max(measuredWidth, body.getLineWidth(i) + 41f)
        }
        val w = measuredWidth
        val left = (x-w*.44f).coerceIn(22f,max(22f,edge-w))
        val tail = (x-left).coerceIn(18f,w-18)
        val scale = if (still) 1f else .88f+.12f*ease((now-start)/190f)
        val gap = if (compact) 19f else 24f
        val top = max(10f,y-h-gap-(if(still) 0f else 2f*sin((now-start)*.004f)))
        c.save()
        c.translate(left,top)
        c.scale(scale,scale,tail,h)
        val alpha = (255*(1-ease(fall*1.35f))).toInt()
        if (boxW != w || boxH != h || boxTail != tail) {
            shape(outer,w,h,tail,3f)
            shape(inner,w,h,tail,0f)
            boxW = w
            boxH = h
            boxTail = tail
        }
        fill.color = Color.argb(alpha,19,24,49)
        c.drawPath(outer,fill)
        fill.color = Color.argb(alpha,255,251,244)
        c.drawPath(inner,fill)
        c.translate(20f,(if (compact) 9f else 15f)-base)
        text.alpha = 255
        if (fall == 0f) {
            // Clip the native layout instead of slicing surrogate pairs or combining marks.
            val bottom = body.getLineBottom(lastLine)
            val limit = body.getLineTop(lastLine)
            if (count >= body.getLineVisibleEnd(lastLine)) {
                c.clipRect(-2,base-3,body.width+3,bottom+1)
                body.draw(c)
            } else {
                if (firstLine < lastLine) {
                    c.save()
                    c.clipRect(-2,base-3,body.width+3,limit)
                    body.draw(c)
                    c.restore()
                }
                if (measuredCount != count) {
                    measuredCount = count
                    measuredExtent = body.getPrimaryHorizontal(count)
                }
                c.clipRect(-2f,limit.toFloat(),measuredExtent+1f,bottom+1f)
                body.draw(c)
            }
        } else {
            for (line in firstLine..lastLine) {
                var j = body.getLineStart(line)
                val end = min(body.getLineVisibleEnd(line), count)
                var dx = 0f
                while (j<end) {
                    val n = j + Character.charCount(Character.codePointAt(message,j))
                    val u = ((fall - ((j*31)%17)*.018f)*1.45f).coerceIn(0f,1f)
                    text.alpha = (255*(1-u*u)).toInt()
                    c.drawText(message,j,n,dx+(j%5-2)*u*6,body.getLineBaseline(line)+100f*u*u,text)
                    dx += fallWidths[j]
                    j = n
                }
            }
        }
        c.restore()
    }
}
