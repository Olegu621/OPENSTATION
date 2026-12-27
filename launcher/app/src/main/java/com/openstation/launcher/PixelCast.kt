package com.openstation.launcher

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.util.LruCache
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.roundToInt

/** Small, layered pixel puppets. All poses use the same floor line, including mirrored frames. */
internal class PixelCast {
    enum class Pose(val frameMs: Long = 270L) {
        IDLE, WALK(94), RUN(68), CLIMB(94), PERCH, LOOK, JUMP(94), LISTEN(155), THINK, SPEAK(112),
        SUMMON(112), WATCH, TYPE(68), PRESS(112), DRAW(94), WAVE(112), ERROR(155);

        fun blinking(t: Long) = t % 4010L in 2640..2740 || t % 6730L in 5360..5430

        /** At rest a new display list is needed only for a new sprite or an eyelid change. */
        fun nextFrameIn(t: Long): Long {
            val a = t % 4010L
            val b = t % 6730L
            val blinkA = when { a < 2640 -> 2640 - a; a <= 2740 -> 2741 - a; else -> Long.MAX_VALUE }
            val blinkB = when { b < 5360 -> 5360 - b; b <= 5430 -> 5431 - b; else -> Long.MAX_VALUE }
            return minOf(frameMs - t % frameMs, blinkA, blinkB)
        }
    }
    enum class Role { ALICE, SYSTEM, SEARCH, MEDIA, ARTIST, HOME }

    private val lastKeys = IntArray(Role.values().size) { -1 }
    private val lastImages = arrayOfNulls<Bitmap>(lastKeys.size)
    private val paint = Paint().apply { isFilterBitmap = false; isAntiAlias = false }
    private val pixels = IntArray(W * H)

    fun draw(c: Canvas, x: Float, y: Float, height: Float, facingRight: Boolean, role: Role,
             pose: Pose, timeMs: Long, level: Float) {
        if (height <= 0f || !height.isFinite()) return
        val t = timeMs.coerceAtLeast(0)
        val step = (t / pose.frameMs % 8).toInt()
        val blink = pose.blinking(t)
        val voice = if (pose == Pose.SPEAK || pose == Pose.LISTEN) (level * 5).toInt().coerceIn(0, 3) else 0
        val key = (((role.ordinal * 32 + pose.ordinal) * 8 + step) * 4 + voice) * 2 + if (blink) 1 else 0
        val index = role.ordinal
        val image = if (lastKeys[index] == key) lastImages[index]!! else {
            val bitmap = cache.get(key) ?: render(role, pose, step, blink, voice).also { cache.put(key, it) }
            lastKeys[index] = key
            lastImages[index] = bitmap
            bitmap
        }
        val scale = height / FLOOR
        val save = c.save()
        c.translate(x, y)
        c.scale(if (facingRight) scale else -scale, scale)
        c.drawBitmap(image, -W / 2f, -(FLOOR + TOP).toFloat(), paint)
        c.restoreToCount(save)
    }

    private fun render(role: Role, pose: Pose, step: Int, blink: Boolean, voice: Int): Bitmap {
        pixels.fill(0)
        val human = role == Role.ALICE
        val moving = pose == Pose.RUN || pose == Pose.WALK
        val color = colors[role.ordinal]
        val light = lights[role.ordinal]
        val lean = when (pose) {
            Pose.RUN -> 4
            Pose.WALK -> 2
            Pose.WATCH, Pose.LOOK, Pose.LISTEN, Pose.DRAW -> if (step < 4) 1 else 2
            Pose.PRESS -> if (step in 2..5) 3 else 0
            Pose.ERROR, Pose.SUMMON -> -1
            else -> 0
        }
        val bob = when (pose) {
            Pose.WALK, Pose.RUN -> if (step % 4 in 1..2) -1 else 0
            Pose.CLIMB -> if (step % 4 == 2) -1 else 0
            Pose.JUMP -> leap[step]
            Pose.PERCH -> 4
            Pose.TYPE -> step % 2
            Pose.PRESS -> if (step == 4) 1 else 0
            Pose.ERROR -> if (step in 2..6) 2 else 1
            Pose.LISTEN -> if (voice > 1) -1 else 0
            Pose.SPEAK -> if (voice > 1 || step in 1..2) -1 else 0
            else -> if (step in 2..4) -1 else 0
        }
        val wind = when (pose) {
            Pose.RUN -> -7
            Pose.WALK -> -2
            Pose.JUMP -> -3
            else -> 0
        }
        if (human) {
            tail(lean, bob, -1, step, wind)
            tail(lean, bob, 1, (step + 1) % 8, wind)
        } else {
            box(-9, 25 + bob, 3, 10, INK)
            box(-8, 26 + bob, 2, 7, color)
        }

        if (moving) arm(1, pose, step, bob, human, color, light)
        leg(-1, pose, (step + 4) % 8, bob, human, color)
        leg(1, pose, step, bob, human, color)
        if (human) {
            stamp(if (moving) -7 else -8, 23 + bob, jacket)
            // Loose end of the silk ribbon.
            val sash = swish[step] + if (pose == Pose.RUN) -2 else 0
            line(-1, 27 + bob, -2 + sash, 30 + bob, 1, TEAL)
        } else {
            box(-7, 23 + bob, 15, 14, INK)
            box(-6, 24 + bob, 13, 9, color)
            box(-4, 25 + bob, 9, 7, NIGHT)
            when (role) {
                Role.MEDIA -> for (i in -1..1) {
                    val h = 3 + swish[(step + 2 * i + 8) % 8]
                    box(i * 2, 31 + bob - h, 1, h, light)
                }
                Role.SYSTEM -> {
                    dot(-2, 27 + bob, light)
                    dot(-1, 28 + bob, WHITE)
                    dot(-2, 29 + bob, light)
                    if (step < 5) box(0, 29 + bob, 3, 1, light)
                }
                Role.ARTIST -> {
                    box(-2, 27 + bob, 2, 2, GOLD)
                    box(1, 27 + bob, 2, 2, TEAL)
                    box(0, 29 + bob, 2, 2, color)
                }
                Role.HOME -> {
                    for (i in -1..1 step 2) for (j in 0..1) box(i * 2 - 1, 26 + bob + j * 3, 2, 2, light)
                }
                else -> box(-2, 27 + bob, 5, 2, light)
            }
            box(-5, 34 + bob, 11, 2, STEEL)
            box(-1, 34 + bob, 3, 2, light)
        }
        val headY = bob + if (pose == Pose.THINK || pose == Pose.ERROR) 1 else 0
        if (human) face(lean, headY, pose, step, blink, voice)
        else helmet(role, lean, headY, pose, step, blink, color, light)
        arm(-1, pose, step, bob, human, color, light)
        if (!moving) arm(1, pose, step, bob, human, color, light)
        expression(lean, headY, pose, step, voice, light)
        // A cool one-pixel rim keeps the black contour readable on a night wallpaper.
        // Look only at opaque neighbours, so the highlight never grows a second row.
        for (i in W until pixels.size - W) {
            if (pixels[i] == 0) {
                if (pixels[i + W] ushr 24 == 255) pixels[i] = 0x797DBBFF
                else if (pixels[i + 1] ushr 24 == 255 || pixels[i - 1] ushr 24 == 255) pixels[i] = 0x455EA8FF
            }
        }
        return Bitmap.createBitmap(pixels, W, H, Bitmap.Config.ARGB_8888)
    }

    private fun tail(x: Int, y: Int, dir: Int, step: Int, wind: Int) {
        // Delayed motion from the elastic at the temple to the very tip.
        for (i in 0..21) {
            val a = x + dir * curve[i] + (wind * i + swish[(step + 8 - i / 6) % 8] * i) / 17
            val b = y + 15 + i - (abs(wind) * i / 24)
            val r = width[i]
            box(a - r, b, 2 * r + 1, 1, INK)
            if (r > 0) box(a - r + 1, b, r * 2 - 1, 1, if (i < 9) NIGHT else HAIR)
            if (r >= 2 && i in 6..18) dot(a + dir * (r - 1), b, if (i in 10..12) GLINT else SKY)
            if (r > 2 && i in 8..10) dot(a + dir, b, SKY)
        }
        val tie = x + dir * 12
        box(tie - 2, y + 14, 5, 5, INK)
        box(tie - 1, y + 15, 3, 3, CORAL)
        box(tie - 1, y + 15, 2, 1, PEACH)
    }

    private fun face(x: Int, y: Int, pose: Pose, step: Int, blink: Boolean, voice: Int) {
        stamp(x - 12, y + 2, head)
        val tuft = x + swish[step]
        line(x, y + 3, tuft - 2, y, 2, INK)
        box(tuft - 5, y, 4, 1, INK)
        dot(tuft - 6, y + 1, INK)
        box(tuft - 4, y + 1, 3, 1, GLINT)
        star(x - 8, y + 10, 2, if (step == 2) WHITE else GOLD)
        dot(x - 5, y + 9, WHITE)
        val look = when (pose) {
            Pose.THINK -> -1
            Pose.WATCH, Pose.RUN, Pose.WALK, Pose.CLIMB, Pose.TYPE, Pose.DRAW, Pose.PRESS -> 1
            Pose.LOOK, Pose.PERCH -> swish[step]
            Pose.LISTEN -> if (step < 2) 1 else 0
            else -> 0
        }
        val lower = when (pose) {
            Pose.THINK, Pose.CLIMB -> -1
            Pose.TYPE, Pose.PRESS, Pose.DRAW, Pose.ERROR -> 1
            else -> 0
        }
        val smile = (pose == Pose.WAVE && step in 2..5) || (pose == Pose.SPEAK && step == 6)
        for (sign in -1..1 step 2) {
            val cx = x + sign * 5 + if (pose == Pose.RUN || pose == Pose.WALK) 1 else 0
            val cy = y + 15
            if (smile || blink || pose == Pose.ERROR && step in 3..4) {
                box(cx - 2, cy + 2, 5, 1, INK)
                if (smile) {
                    box(cx - 1, cy + 1, 3, 1, INK)
                    dot(cx + sign * 3, cy + 3, INK)
                } else dot(cx + sign * 3, cy + 1, INK)
            } else {
                box(cx - 2, cy, 5, 5, WHITE)
                val iris = cx + look
                box(iris - 1, cy, 3, 5, INK)
                box(iris - 1, cy + 3 + lower, 3, 1, 0x375B9A)
                box(iris - 1, cy + 4, 3, 1, 0x64E6E5)
                box(cx - 2, cy - 1, 5, 1, INK)
                dot(cx + sign * 2, cy, INK)
                dot(cx + sign * 3, cy - 1, INK)
                box(iris - 1, cy + 1, 2, if (pose == Pose.LISTEN) 2 else 1, WHITE)
                dot(iris - 1, cy + 4, TEAL)
                dot(iris + 1, cy + 3, WHITE)
                if (pose == Pose.ERROR) line(cx - sign, cy - 4, cx + sign, cy - 3, 1, NIGHT)
            }
            box(cx + sign * 2 - 1, cy + 5, 3, 1, 0xFF918B)
        }
        val mouth = x + look
        val row = y + 21
        when (pose) {
            Pose.SPEAK, Pose.SUMMON -> {
                val opening = if (voice > 0) voice else chatter[step]
                box(mouth - 1, row, 3, 1 + opening / 2, 0x9E3652)
                if (opening > 1) box(mouth - 1, row + 1, 3, 1, CORAL)
            }
            Pose.LISTEN, Pose.THINK -> box(mouth, row, 2, 1, 0xAE5B64)
            Pose.ERROR -> {
                box(mouth - 1, row, 3, 1, 0xAE5B64)
                dot(mouth - 2, row + 1, 0xAE5B64)
                dot(mouth + 2, row + 1, 0xAE5B64)
            }
            else -> {
                box(mouth - 1, row + 1, 3, 1, 0xA73657)
                dot(mouth - 2, row, 0xCE6470)
                dot(mouth + 2, row, 0xCE6470)
            }
        }
    }

    private fun helmet(role: Role, x: Int, y: Int, pose: Pose, step: Int, blink: Boolean, color: Int, light: Int) {
        box(x - 10, y + 6, 21, 18, INK)
        box(x - 8, y + 4, 17, 21, INK)
        box(x - 9, y + 7, 19, 16, STEEL)
        box(x - 7, y + 5, 15, 19, WHITE)
        box(x - 8, y + 6, 17, 15, 0xDCEBFF)
        box(x - 9, y + 10, 19, 11, INK)
        box(x - 8, y + 9, 17, 13, INK)
        box(x - 7, y + 10, 15, 10, NIGHT)
        box(x - 6, y + 10, 13, 1, SKY)
        for (dir in -1..1 step 2) {
            val side = x + dir * 11
            box(side - 2, y + 12, 5, 8, INK)
            box(side - 1, y + 13, 3, 6, color)
            box(side - 1, y + 13, 3, 2, light)
            val gaze = if (pose == Pose.TYPE) step % 2 else 0
            val eye = x + dir * 4 + if (pose == Pose.WATCH || pose == Pose.PRESS) 1 else 0
            box(eye - 1, y + 14 + gaze, 3, if (blink) 1 else 4, light)
            if (!blink) box(eye - 1, y + 14 + gaze, 2, 1, WHITE)
        }
        box(x - 1, y + 19, 3, 1, color)
        when (role) {
            Role.SEARCH -> {
                box(x - 4, y + 1, 8, 7, INK)
                box(x - 3, y + 2, 6, 5, color)
                box(x - 2, y + 3, 4, 3, NIGHT)
                dot(x - 2, y + 3, WHITE)
                line(x + 3, y + 6, x + 5, y + 8, 2, INK)
            }
            Role.HOME -> {
                line(x - 9, y + 6, x, y, 4, INK)
                line(x, y, x + 9, y + 6, 4, INK)
                line(x - 9, y + 6, x, y, 2, color)
                line(x, y, x + 9, y + 6, 2, color)
                box(x - 1, y + 5, 3, 3, NIGHT)
            }
            Role.ARTIST -> {
                box(x - 9, y + 2, 15, 5, INK)
                box(x - 7, y + 1, 10, 5, INK)
                box(x - 11, y + 5, 20, 3, INK)
                box(x - 8, y + 3, 13, 4, color)
                box(x - 6, y + 2, 9, 2, light)
                box(x - 10, y + 5, 18, 2, color)
                box(x - 4, y - 1, 2, 3, INK)
                star(x + 3, y + 5, 1, WHITE)
            }
            Role.MEDIA -> {
                box(x - 8, y + 2, 17, 3, INK)
                box(x - 7, y + 3, 15, 1, color)
                for (dir in -1..1 step 2) {
                    line(x + dir * 12, y + 12, x + dir * 8, y + 4, 3, INK)
                    line(x + dir * 12, y + 12, x + dir * 8, y + 4, 1, color)
                }
                box(x, y + 2, 2, 5, NIGHT)
                box(x - 2, y + 6, 4, 2, NIGHT)
                box(x + 2, y + 3, 2, 2, NIGHT)
            }
            Role.SYSTEM -> {
                line(x - 5, y + 6, x - 6, y, 2, INK)
                box(x - 8, y - 1, 5, 4, INK)
                box(x - 7, y, 3, 2, if (step % 2 == 0) color else light)
                box(x - 2, y + 4, 6, 4, NIGHT)
                box(x - 1, y + 5, 4, 2, color)
            }
            Role.ALICE -> Unit
        }
    }

    private fun leg(side: Int, pose: Pose, step: Int, dy: Int, human: Boolean, color: Int) {
        val moving = pose == Pose.WALK || pose == Pose.RUN
        val hip = if (moving) side else side * 3
        val stride = swish[step]
        var foot = hip
        var lift = 0
        when (pose) {
            Pose.WALK -> { foot = walk[step]; lift = walkLift[step] }
            Pose.RUN -> { foot = run[step]; lift = walkLift[step] * 2 }
            Pose.CLIMB -> { foot += side * 2; lift = climb[step] }
            Pose.JUMP -> { foot += side * 2; lift = 2 + side - dy }
            Pose.PERCH -> { foot += 2 + stride; lift = 1 + stride }
            Pose.PRESS, Pose.DRAW -> foot += side
            else -> Unit
        }
        val heel = 44 - lift
        val knee = (hip + foot) / 2 + if (lift > 0) 2 else 0
        val mid = (35 + dy + heel) / 2
        line(hip, 34 + dy, knee, mid, 5, INK)
        line(knee, mid, foot, heel, 5, INK)
        line(hip, 34 + dy, knee, mid, 3, if (human) PEACH else STEEL)
        line(knee, mid, foot, heel, 3, if (moving && side < 0) HAIR else NIGHT)
        dot(knee - 1, mid - 1, if (human) WHITE else GLINT)
        box(foot - 2, heel - 1, 6, 4, INK)
        box(foot - 1, heel - 1, 4, 2, color)
        dot(foot - 1, heel - 1, PEACH)
        dot(foot + 2, heel - 1, WHITE)
    }

    private fun arm(side: Int, pose: Pose, step: Int, dy: Int, human: Boolean, color: Int, light: Int) {
        val phase = if (side > 0) step else (step + 4) % 8
        var hx = side * 9
        var hy = 32 + dy
        val right = side > 0
        when (pose) {
            Pose.IDLE -> hx += side * swish[step]
            Pose.WALK -> { hx = side * 4 - pace[phase] * 2; hy -= abs(pace[phase]) / 2 }
            Pose.RUN -> { hx = side * 4 - run[phase]; hy -= 4 + swish[phase] }
            Pose.JUMP -> { hx = side * 13; hy = 23 + dy + swish[phase] }
            Pose.CLIMB -> { hx = side * 11; hy = 26 - climb[phase] }
            Pose.PERCH -> { hx = side * 8; hy = 35 }
            Pose.LOOK -> if (right) { hx = 11; hy = 21 + swish[step] }
            Pose.LISTEN -> if (right) { hx = 12; hy = 19 + swish[step] }
            Pose.THINK -> {
                hx = if (right) 2 else -1
                hy = (if (right) 23 + swish[step] else 30) + dy
            }
            Pose.SPEAK -> if (right) { hx = 13; hy = 25 + swish[step] * 2 }
            Pose.SUMMON -> { hx = side * (11 + swish[step]); hy = 23 + swish[step] * 2 }
            Pose.WATCH -> { hx = side * 3; hy = 28 + dy + swish[phase] }
            Pose.TYPE -> { hx = if (right) 12 else 3; hy = 31 + swish[phase] * 2 }
            Pose.PRESS -> if (right) { hx = 10 + reach[step]; hy = 27 + dy }
            Pose.DRAW -> if (right) { hx = 12 + swish[step] * 2; hy = 26 + swish[(step + 2) % 8] * 3 }
            Pose.WAVE -> if (right) { hx = 12 + swish[step] * 2; hy = 18 + abs(swish[step]) }
            Pose.ERROR -> { hx = side * 7; hy = 25 + dy + swish[phase] }
        }
        val moving = pose == Pose.WALK || pose == Pose.RUN
        val shoulder = side * if (moving) 4 else 6
        val elbow = (hx + shoulder) / 2 + side * (if (hy < 26 || moving) 3 else 1)
        val bend = (hy + dy + 27) / 2 + if (hy < 26 || pose == Pose.RUN) 3 else 1
        line(shoulder, 27 + dy, elbow, bend, 6, INK)
        line(elbow, bend, hx, hy, 5, INK)
        line(shoulder, 27 + dy, elbow, bend, 4, color)
        line(elbow, bend, hx, hy, 3, color)
        if (human) {
            line(shoulder, 26 + dy, elbow, bend - 1, 1, 0xFF7380)
            line(elbow, bend + 1, hx, hy + 1, 1, 0xC52D54)
        }
        dot(shoulder, 26 + dy, light)
        box(hx - 2, hy - 2, 5, 5, INK)
        box(hx - 1, hy - 1, 3, 3, if (human) SKIN else WHITE)
        box(hx - 1, hy + 1, 3, 1, if (human) PEACH else STEEL)
        if (human) {
            val cuffX = hx + (elbow - hx).coerceIn(-1,1) * 2
            val cuffY = hy + (bend - hy).coerceIn(-1,1) * 2
            if (abs(hy - bend) >= abs(hx - elbow)) box(hx - 1, cuffY, 3, 1, WHITE)
            else box(cuffX, hy - 1, 1, 3, WHITE)
        }
        if (right && pose == Pose.DRAW) {
            line(hx - 2, hy + 4, hx + 4, hy - 4, 3, INK)
            line(hx - 2, hy + 4, hx + 4, hy - 4, 1, GOLD)
            box(hx + 3, hy - 5, 3, 3, color)
            dot(hx + 5, hy - 6, light)
        }
        if (right && pose == Pose.PRESS) box(hx + 2, hy - 1, 3, 2, WHITE)
    }

    private fun expression(x: Int, y: Int, pose: Pose, step: Int, voice: Int, light: Int) {
        when (pose) {
            Pose.LISTEN -> {
                for (i in 0..(voice / 2 + step % 2)) {
                    val ear = x + 16 + i * 2
                    box(ear, y + 15 - i, 1, 4 + i * 2, TEAL)
                    dot(ear - 1, y + 14 - i, WHITE)
                    dot(ear - 1, y + 19 + i, WHITE)
                }
            }
            Pose.THINK -> for (i in 0..step / 3) box(x + 12 + 4 * i, y + 7 - i * 2, 2, 2, WHITE)
            Pose.SUMMON -> {
                star(x + 16, y + 16 + swish[step], 2, GOLD)
                star(x - 15, y + 18 - swish[step], 1, TEAL)
            }
            Pose.PRESS -> if (step == 4) star(x + 20, y + 26, 2, light)
            Pose.ERROR -> {
                val drop = y + 8 + step
                box(x + 12, drop, 2, 4, TEAL)
                box(x + 11, drop + 2, 4, 2, TEAL)
                dot(x + 12, drop + 2, WHITE)
            }
            else -> Unit
        }
    }

    private fun dot(x: Int, y: Int, rgb: Int) {
        val col = W / 2 + x
        val row = y + TOP
        if (col in 0 until W && row in 0 until H) pixels[row * W + col] = rgb or -0x1000000
    }

    private fun box(x: Int, y: Int, w: Int, h: Int, rgb: Int) {
        for (i in y until y + h) for (j in x until x + w) dot(j, i, rgb)
    }

    private fun star(x: Int, y: Int, r: Int, rgb: Int) {
        box(x - r, y, r * 2 + 1, 1, rgb)
        box(x, y - r, 1, r * 2 + 1, rgb)
        dot(x, y, WHITE)
    }

    private fun line(x: Int, y: Int, x2: Int, y2: Int, size: Int, rgb: Int) {
        val count = max(abs(x - x2), abs(y - y2)).coerceAtLeast(1)
        for (i in 0..count) {
            val t = i.toFloat() / count
            box(x + ((x2 - x) * t).roundToInt() - size / 2, y + ((y2 - y) * t).roundToInt() - size / 2, size, size, rgb)
        }
    }

    private fun stamp(x: Int, y: Int, rows: Array<String>) {
        for (r in rows.indices) for (i in rows[r].indices) {
            val rgb = when (rows[r][i]) {
                '#' -> INK
                'n' -> NIGHT
                'h' -> HAIR
                's' -> SKY
                'g' -> GLINT
                'p' -> PEACH
                'f' -> SKIN
                'w' -> WHITE
                'r' -> CORAL
                'b' -> TEAL
                'd' -> 0xA72B57
                'o' -> GOLD
                else -> continue
            }
            dot(x + i, y + r, rgb)
        }
    }

    private companion object {
        // Share immutable textures across the launcher, tutorial and transient service windows.
        private val cache = LruCache<Int, Bitmap>(72)
        const val W = 50
        const val TOP = 6
        const val H = 54
        const val FLOOR = 47

        const val INK = 0x090D21
        const val NIGHT = 0x171C42
        const val HAIR = 0x263164
        const val SKY = 0x435597
        const val GLINT = 0x98B7FB
        const val SKIN = 0xFFF0DE
        const val PEACH = 0xFFBDAB
        const val CORAL = 0xFF5065
        const val GOLD = 0xFFD25C
        const val TEAL = 0x42E9D1
        const val WHITE = 0xF9FCFF
        const val STEEL = 0x8FA0C9
        val colors = intArrayOf(CORAL, 0x417BF0, 0x00B2A2, 0x9455F4, 0xE64279, 0xFA9738)
        val lights = intArrayOf(PEACH, 0x72DEFF, 0x78FDE8, 0xD5B2FF, 0xFFB4CC, 0xFFE979)
        val curve = intArrayOf(12,13,13,13,14,14,14,15,15,15,16,16,16,16,16,16,16,15,15,14,13,12)
        val width = intArrayOf(1,2,2,2,2,2,3,3,3,3,3,3,3,3,3,3,2,2,2,1,1,0)
        val swish = intArrayOf(0,1,1,1,0,-1,-1,-1)
        val chatter = intArrayOf(0,1,2,1,0,2,3,1)
        val pace = intArrayOf(-4,-2,0,3,4,2,0,-2)
        val walk = intArrayOf(-6,-4,0,4,6,3,0,-3)
        val run = intArrayOf(-9,-7,-1,6,9,6,1,-5)
        val walkLift = intArrayOf(0,2,3,2,0,0,0,0)
        val climb = intArrayOf(2,4,6,6,4,2,0,1)
        val leap = intArrayOf(1,0,-1,-2,-2,-1,0,1)
        val reach = intArrayOf(0,1,3,5,6,5,3,1)

        val head = arrayOf(
            ".........#######.........",
            "......###hhhhhhh###......",
            "....##hhssssssshhhh##....",
            "...#hhsshhhhhhhhhhhhh#...",
            "..#hsshhhhhhhhhhhhhhnh#..",
            "..#shhhhhhshhhhhhhhhhn#..",
            ".#hhssshhhsshhsshhshhnn#.",
            ".#hsggsshhgshhssshgshhn#.",
            "#nshsshhnhhshhhhhhshhnnn#",
            "#nhhhhhnnhhhhhnhhhhhhnnn#",
            "#nhhhnnhnhhnnhnpnhhhhnnn#",
            "#nhhnhnnnhnnnpffpnhhnnnn#",
            "#nnhnnpfnnnpfffffpnhnnhn#",
            "#nnhnppppppfffffffppnhhn#",
            "#nhhpfffffffffffffffphhn#",
            "#nhnpfffffffffffffffpnhn#",
            ".#hnpfffffffffffffffpnh#.",
            ".#nhpfffffffffffffffpnh#.",
            ".#nhpfffffffffffffffpnh#.",
            ".#nnpfffffffffffffffpnn#.",
            "..#nnppfffffffffffppnn#..",
            "..#nn##pppfffffppp##nn#..",
            "..#n#..###########..#n#..",
            "..##.................##.."
        )
        val jacket = arrayOf(
            "....###ppp###....",
            "..##rrwwpwwrr##..",
            ".#rrrwww#wwwrrr#.",
            ".#rrrbbbwbbbrrr#.",
            "..#drsbbbbbsrd#..",
            "..#drrr#b#rrrd#..",
            "..#drrr#w#rrrd#..",
            "..#drrr#o#rrrd#..",
            ".#drrrd#w#drrrd#.",
            ".#dddd#nnn#dddd#.",
            "..#nhsnhnhnhsn#..",
            ".#nnhsnhnhnhsnn#.",
            ".#hhhhhhhhhhhhh#.",
            "#################"
        )
    }
}
