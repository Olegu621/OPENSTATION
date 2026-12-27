package com.openstation.launcher

import android.content.Context
import android.graphics.*
import android.view.View
import kotlin.math.min

/** Static isometric illustration in the space reserved for the room preview. */
internal class StationHouseArt(context: Context) : View(context) {
    private val p = Paint(Paint.ANTI_ALIAS_FLAG or Paint.DITHER_FLAG)
    private val path = Path()

    override fun onDraw(canvas: Canvas) {
        val saved = canvas.save()
        val unit = min(width / 480f, height / 320f)
        if (unit <= 0f) { canvas.restoreToCount(saved); return }
        canvas.translate((width - 480f*unit)*.5f,(height - 320f*unit)*.5f)
        canvas.scale(unit,unit)
        fun fill(color: Int, vararg points: Int) {
            path.reset()
            path.moveTo(points[0].toFloat(),points[1].toFloat())
            for (i in 2 until points.size step 2) path.lineTo(points[i].toFloat(),points[i+1].toFloat())
            path.close()
            p.color = color
            canvas.drawPath(path,p)
            p.shader = null
        }
        fun shade(x: Int, y: Int, x2: Int, y2: Int, a: Int, b: Int, vararg points: Int) {
            p.shader = LinearGradient(x.toFloat(), y.toFloat(), x2.toFloat(), y2.toFloat(),
                a or Color.BLACK, b or Color.BLACK, Shader.TileMode.CLAMP)
            fill(Color.WHITE, *points)
        }
        fun tree(x: Int,y: Int,h: Int) {
            fill(0xff183c46.toInt(), x-h/5,y,x,y-h,x+h/5,y,x,y+h/24)
            fill(0xff296064.toInt(), x-h/5,y,x,y-h,x,y+h/24)
        }
        p.color = 0x44050f21
        canvas.drawOval(42f,198f,448f,307f,p)
        fill(0xff182b41.toInt(),14,235,445,209,445,219,251,308,14,247)
        shade(105,180,254,296,0x405e76,0x26374d, 14,235,209,157,445,209,251,297)
        tree(60,225,95)
        tree(84,206,117)
        tree(390,190,126)
        tree(409,209,84)
        fill(0x700d2035,80,224,313,189,402,221,222,295)
        shade(110,110,220,282,0x6a839c,0x33465d, 101,104,245,140,245,277,101,237)
        shade(208,162,362,239,0xbdc7cd,0x71879a, 245,138,311,57,372,124,372,222,245,277)
        fill(0xff23354c.toInt(),101,231,245,270,372,216,372,229,245,285,101,244)
        fill(0xff4c6276.toInt(),245,270,372,216,372,229,245,285)
        for (i in 0..2) {
            val x = 119+i*36
            val y = 145+i*9
            fill(0xff1a2e47.toInt(),x,y,x+30,y+8,x+30,y+83,x,y+76)
            shade(x,y,x+24,y+80,0xffdb91,0xf5a567,x+4,y+6,x+26,y+12,x+26,y+77,x+4,y+71)
            fill(0x55fff1cd,x+4,y+6,x+26,y+12,x+4,y+47)
        }
        fill(0xff213651.toInt(),265,164,351,129,351,213,265,251)
        for(i in 0..2) {
            val x = 271+i*26
            val y = 167-i*11
            shade(x,y,x+20,y+65,0xffe6a1,0xf7a55e,x,y,x+22,y-9,x+22,y+61,x,y+71)
        }
        fill(0xff415b72.toInt(),258,253,349,212,362,216,271,258)
        fill(0xff19283e.toInt(),80,119,155,12,311,46,390,125,381,132,311,65,231,164,80,129)
        shade(138,15,243,154,0x617da2,0x1e3554, 80,119,155,12,311,46,231,154)
        for(i in 1..13) {
            val x = 80+i*11
            val y = 119+(i*2.52).toInt()
            fill(0x1bacc3d4,x,y,x+75,y-107,x+76,y-107,x+1,y)
        }
        fill(0xff405d7b.toInt(),310,46,391,122,386,125,307,50)
        fill(0xff7188a6.toInt(),155,12,311,46,308,50,153,16)
        fill(0xff90a4b9.toInt(),188,16,213,22,213,79,188,73)
        fill(0xff4e6785.toInt(),213,22,225,17,225,74,213,79)
        fill(0xffbfd1df.toInt(),188,16,201,11,225,17,213,22)
        p.shader = RadialGradient(302f,221f,95f,0x49ffb04e,0x00ffab50,Shader.TileMode.CLAMP)
        p.color = Color.WHITE
        canvas.drawCircle(302f,221f,95f,p)
        p.shader = null
        canvas.restoreToCount(saved)
    }
}
