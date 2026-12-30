package com.openstation.launcher

import android.graphics.Canvas
import android.graphics.Paint
import kotlin.math.*

/** A local drawing board shared by the TV artist and the matrix preview. */
internal class PixelStudio {
    private val pen = Paint(Paint.ANTI_ALIAS_FLAG).apply { strokeCap = Paint.Cap.ROUND }
    private val white = 0xfff0f8ff.toInt()
    private val sky = 0xff89dcff.toInt()
    private val amber = 0xffffc475.toInt()
    private val mint = 0xff83e7b5.toInt()

    private val grid = FloatArray(27 * 15 * 2) { i ->
        val point = i / 2
        if (i % 2 == 0) (point % 27 - 13) * 18f else (point / 27 - 7) * 18f
    }
    private val palette = intArrayOf(0x292f5477, sky, 0xff6a86ff.toInt(), mint, 0xffff726d.toInt(), amber, white)
    private val batches = Array(palette.size) { FloatArray(0) }
    private val counts = IntArray(palette.size)
    private var lastRows: List<String>? = null
    private var revealed = 0
    private var lastX = 0f
    private var lastY = 0f

    // A validated 64x64 image used to emit 4096 independent commands every frame.
    // Append only newly revealed points, then submit at most one batch per colour.
    private fun drawRows(c: Canvas, rows: List<String>, matrix: Boolean, t: Float) {
        val cols = rows.first().length
        val pitch = min(424f / cols, 238f / rows.size)
        val total = cols * rows.size
        val limit = min(total, (t * total).toInt() + 1)
        if (rows !== lastRows || limit < revealed) {
            lastRows = rows
            revealed = 0
            counts.fill(0)
        }
        while (revealed < limit) {
            val j = revealed / cols
            val i = revealed % cols
            val n = if (j % 2 == 0) i else cols - 1 - i
            lastX = (n - cols * .5f + .5f) * pitch
            lastY = (j - rows.size * .5f + .5f) * pitch
            val index = when (rows[j][n]) {
                'c' -> 1
                'b' -> 2
                'g' -> 3
                'r' -> 4
                'y' -> 5
                'w' -> 6
                else -> 0
            }
            val offset = counts[index]
            if (offset >= batches[index].size) {
                batches[index] = batches[index].copyOf(max(64, offset * 2))
            }
            batches[index][offset] = lastX
            batches[index][offset + 1] = lastY
            counts[index] += 2
            revealed++
        }
        pen.strokeCap = if (matrix) Paint.Cap.ROUND else Paint.Cap.SQUARE
        pen.strokeWidth = pitch * .86f
        for (i in palette.indices) {
            if (counts[i] == 0) continue
            pen.color = palette[i]
            c.drawPoints(batches[i], 0, counts[i], pen)
        }
        pen.strokeCap = Paint.Cap.ROUND
    }

    // Connected strokes in drawing order. The instrument follows the tip of the current stroke.
    private val drone = buildList<IntArray> {
        fun stroke(ink: Int, vararg points: Int) {
            for (i in 2 until points.size step 2)
                add(intArrayOf(ink,points[i-2],points[i-1],points[i],points[i+1]))
        }
        stroke(sky, -62,4, -35,-18, 35,-18, 62,4, 36,29, -36,29, -62,4)
        stroke(white,-59,4,-28,13,28,13,59,4)
        for (dir in intArrayOf(-1,1)) {
            stroke(white,34*dir,-18,87*dir,-52,99*dir,-47,53*dir,-5)
            stroke(sky,81*dir,-57,81*dir,-68,105*dir,-68,105*dir,-57,93*dir,-52,81*dir,-57)
            stroke(amber,93*dir,-69,93*dir,-76)
            stroke(white,46*dir,-79,93*dir,-76,140*dir,-79)
            stroke(sky,56*dir,11,126*dir,2,126*dir,20,45*dir,23)
            stroke(white,116*dir,1,116*dir,-13,141*dir,-13,141*dir,3,129*dir,8,121*dir,6)
            stroke(amber,129*dir,-13,129*dir,-22)
            stroke(white,72*dir,-26,129*dir,-22,186*dir,-26)
            stroke(white,39*dir,29,56*dir,68,76*dir,68)
            stroke(if (dir==1) mint else amber,120*dir,-6,126*dir,-6)
        }
        stroke(white,0,30,0,39,-20,39,-20,64,20,64,20,39,0,39)
        stroke(sky,0,43,7,46,9,52,5,59,-5,59,-9,52,-7,46,0,43)
        stroke(amber,-5,-3,5,-3)
    }

    fun draw(c: Canvas, cast: PixelCast?, action: StationStep, elapsed: Long, still: Boolean, leave: Float) {
        val matrix = action.tool.startsWith("draw_led")
        val t = if(still) 1f else ((elapsed-750L)/3400f).coerceIn(0f,1f)
        val show = if(still) 1f else ease((elapsed-250L)/390f)*(1f-leave)
        if (show == 0f) return
        c.save()
        c.translate(551f,265f + 169f*(1-show))
        c.scale(show,show)
        pen.color = 0xcf101b30.toInt()
        c.drawRoundRect(-255f,-150f,255f,150f,17f,17f,pen)
        pen.color = 0x485786ad
        pen.strokeWidth = 2.2f
        c.drawPoints(grid, pen)
        var tipX = 0f
        var tipY = 0f
        if (action.drone && !matrix) {
            val p = t*drone.size
            pen.strokeWidth = 3.8f
            for (i in drone.indices) {
                if (i>p) break
                val segment = drone[i]
                val u = (p-i).coerceAtMost(1f)
                val x0 = segment[1].toFloat()
                val y0 = segment[2].toFloat()
                tipX = x0+u*(segment[3]-x0)
                tipY = y0+u*(segment[4]-y0)
                pen.color = segment[0]
                c.drawLine(x0,y0,tipX,tipY,pen)
            }
        } else if (action.rows.firstOrNull()?.isNotEmpty()==true) {
            drawRows(c, action.rows, matrix, t)
            tipX = lastX
            tipY = lastY
        }
        val end = if (still) 1f else ease((elapsed-4150L)/510f)
        val bx = tipX + (240-tipX)*end
        val by = tipY + (88-tipY)*end
        if (t<1f && elapsed>=750L) {
            pen.color = amber
            c.drawCircle(bx,by,4f,pen)
        }
        val entry = if (still) 1f else ease((elapsed-270L)/480f)
        if (entry < 1f) c.clipRect(-260f,-180f,310f,169f)
        cast?.draw(c,(bx+31)*entry,217f+(by+49-217f)*entry,86f,false,PixelCast.Role.ARTIST,
            when {
                entry < 1f -> PixelCast.Pose.JUMP
                t < 1f -> PixelCast.Pose.DRAW
                else -> PixelCast.Pose.WAVE
            }, if (still) 0L else elapsed,0f)
        c.restore()
    }
}
