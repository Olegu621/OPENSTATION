package com.openstation.launcher

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.TextView

/** The three transport keys preview real shelves while idle and control the queue during playback. */
internal class MusicStageHero(
    context: Context,
    private val unit: Float,
    private val player: YandexMusicPlayer,
    initialSnapshot: YmPlayerSnapshot?,
    private val service: String,
    private val command: (String) -> Unit,
    private val artwork: TvArtwork,
    private val openMoods: () -> Unit,
    private val openLikes: () -> Unit,
    private val openRadio: () -> Unit,
    private val openActions: (YmTrack) -> Unit,
    private val openPlaylistOfDay: () -> Unit = {}
) : FrameLayout(context) {
    private val native = service == "yandex"
    private val radio = service == "radio"
    private val source = TvMusicServices.title(service)
    private data class Shelf(val label: String, val tracks: List<YmTrack>, val play: () -> Unit)

    private val shelves = mutableListOf<Shelf>()
    private var chosen = 0
    private var current: YmPlayerSnapshot? = null
    private var shownCover: Bitmap? = null
    private var shownPreview = ""
    private var shownIdleHint = ""
    private var pauseShown = false
    private var displayedSeconds = -1L
    private var displayedLength = -1L
    private fun px(v: Int) = (v * unit).toInt()
    private fun place(view: View, x: Int, y: Int, w: Int, h: Int) {
        addView(view, LayoutParams(px(w), px(h)).apply {
            leftMargin = px(x)
            topMargin = px(y)
        })
    }

    private fun rounded(fill: Int, radius: Int) = GradientDrawable().apply {
        setColor(fill)
        cornerRadius = px(radius).toFloat()
    }

    private fun label(size: Int, color: Int, strong: Boolean = false) = TextView(context).apply {
        setTextSize(TypedValue.COMPLEX_UNIT_PX, px(size).toFloat())
        gravity = Gravity.CENTER_VERTICAL
        setTextColor(color)
        isSingleLine = true
        ellipsize = TextUtils.TruncateAt.END
        if (strong) typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
    }

    private val section = label(23, TvStage.GOLD, true).apply { letterSpacing = .07f }
    private val headline = label(66, TvStage.WHITE, true).apply {
        ellipsize = TextUtils.TruncateAt.MARQUEE
        marqueeRepeatLimit = -1
        isSelected = true
    }
    private val byline = label(30, TvStage.MUTED)
    private val hint = label(24, TvStage.MUTED)
    private val wave = StationWaveCover(context, service)
    private val square = FrameLayout(context).apply {
        background = rounded(0xff0a1021.toInt(), 36)
        clipToOutline = true
        elevation = px(10).toFloat()
        addView(wave, MATCH_PARENT, MATCH_PARENT)
    }
    private val photo = ImageView(context).apply {
        scaleType = ImageView.ScaleType.CENTER_CROP
        visibility = GONE
    }
    private val progress = View(context).apply { background = rounded(TvStage.GOLD, 2) }
    private val track = View(context).apply { background = rounded(0x47ffffff, 2) }
    private val elapsed = label(21, TvStage.MUTED)
    private val remaining = label(21, TvStage.MUTED).apply { gravity = Gravity.END or Gravity.CENTER_VERTICAL }

    private fun transport(resource: Int, description: String, center: Boolean = false, action: () -> Unit) =
        ImageView(context).apply {
            setImageResource(resource)
            scaleType = ImageView.ScaleType.FIT_CENTER
            isFocusable = true
            contentDescription = description
            SpatialUiKit.disableSystemHighlight(this)
            val pad = px(if (center) 20 else 22)
            setPadding(pad, pad, pad, pad)
            fun style(focused: Boolean) {
                val fill = when {
                    focused -> TvStage.WHITE
                    center -> 0x33ffffff
                    else -> Color.TRANSPARENT
                }
                background = rounded(fill, 52)
                setColorFilter(if (focused) TvStage.INK else TvStage.WHITE)
            }
            style(false)
            setOnFocusChangeListener { _, has -> style(has) }
            setOnClickListener { action() }
        }

    private fun shortcut(
        drawable: Int,
        title: String,
        buttonWidth: Int,
        accent: Boolean = false,
        textSizePx: Int = 22,
        iconPx: Int = 28,
        gapPx: Int = 11,
        action: () -> Unit
    ) =
        label(textSizePx, TvStage.WHITE, true).apply {
            text = title
            gravity = Gravity.CENTER
            isFocusable = true
            SpatialUiKit.disableSystemHighlight(this)
            val mark = context.getDrawable(drawable)?.mutate()
            mark?.setBounds(0, 0, px(iconPx), px(iconPx))
            setCompoundDrawables(mark, null, null, null)
            compoundDrawablePadding = px(gapPx)
            val inset = ((px(buttonWidth) - px(iconPx + gapPx) - paint.measureText(title)) / 2f).toInt().coerceAtLeast(0)
            setPadding(inset, 0, inset, 0)
            fun style(focused: Boolean) {
                background = rounded(if (focused) TvStage.WHITE else 0x1dffffff, 36)
                val color = if (focused) TvStage.INK else TvStage.WHITE
                setTextColor(color)
                mark?.setTint(if (!focused && accent) TvStage.GOLD else color)
            }
            style(false)
            setOnFocusChangeListener { _, has -> style(has) }
            setOnClickListener { action() }
        }

    private val previous = transport(R.drawable.ic_prev, "Предыдущая подборка") { move(-1) }
    val play = transport(R.drawable.ic_play, "Слушать", center = true) {
        if (native) {
            val state = player.getSnapshot()
            val shelf = shelves.getOrNull(chosen - 1)
            if (state.currentTrack == null && !state.buffering && shelf != null) shelf.play()
            else player.togglePlayPause()
        } else command("play_pause")
    }
    private val next = transport(R.drawable.ic_next, "Следующая подборка") { move(1) }
    val transportRow: List<View> = listOf(previous, play, next)
    val shortcuts: List<View> = if (native) listOf(
        shortcut(R.drawable.ic_wave, "Моя волна", 164, textSizePx = 18, iconPx = 22, gapPx = 8, action = openMoods),
        shortcut(R.drawable.ic_chart, "Плейлист дня", 184, textSizePx = 18, iconPx = 22, gapPx = 8, action = openPlaylistOfDay),
        shortcut(R.drawable.ic_heart_filled, "Мне нравится", 176, true, textSizePx = 18, iconPx = 22, gapPx = 8, action = openLikes),
        shortcut(R.drawable.ic_sp_antenna, "Радио", 124, textSizePx = 18, iconPx = 22, gapPx = 8, action = openRadio)
    ) else listOf(
        shortcut(R.drawable.ic_wave, if (radio) "Станции" else "Подборка", 208, action = openMoods),
        shortcut(R.drawable.ic_heart_filled, "Избранное", 207, true, action = openLikes),
        shortcut(R.drawable.ic_sp_pin, "Плееры", 206, action = openRadio)
    )

    init {
        place(section, 3, 73, 655, 58)
        place(headline, 0, 181, 682, 101)
        place(byline, 2, 290, 665, 54)
        place(hint, 2, 373, 682, 50)
        place(previous, 126, 443, 88, 88)
        place(play, 276, 440, 94, 94)
        place(next, 433, 443, 88, 88)
        if (native) {
            place(shortcuts[0], 0, 564, 164, 66)
            place(shortcuts[1], 174, 564, 184, 66)
            place(shortcuts[2], 368, 564, 176, 66)
            place(shortcuts[3], 554, 564, 124, 66)
        } else {
            place(shortcuts[0], 0, 564, 208, 66)
            place(shortcuts[1], 220, 564, 207, 66)
            place(shortcuts[2], 439, 564, 206, 66)
        }
        place(track, 2, 374, 642, 4)
        place(progress, 2, 374, 642, 4)
        progress.pivotX = 0f
        place(elapsed, 2, 386, 240, 32)
        place(remaining, 404, 386, 240, 32)
        square.addView(photo, MATCH_PARENT, MATCH_PARENT)
        place(square, 737, 57, 537, 537)
        play.setOnLongClickListener {
            val t = if (native) player.getSnapshot().currentTrack else current?.currentTrack
            if (t != null) openActions(t) else openMoods()
            true
        }
        render(if (native) initialSnapshot ?: player.getSnapshot() else YmPlayerSnapshot(sourceType = service), null)
    }

    fun addShelf(title: String, tracks: List<YmTrack>, play: () -> Unit) {
        shelves.add(Shelf(title, tracks, play))
    }

    private fun move(delta: Int) {
        if (!native) {
            val visible = current
            if (visible?.currentTrack == null && visible?.playing != true && !radio) {
                if (delta < 0) openMoods() else openLikes()
            } else command(if (delta < 0) "prev" else "next")
            return
        }
        val state = player.getSnapshot()
        when {
            state.currentTrack != null -> if (delta < 0) player.prev() else player.next()
            state.buffering -> return
            shelves.isEmpty() -> openMoods()
            else -> {
                chosen = Math.floorMod(chosen + delta, shelves.size + 1)
                render(state, null, true)
            }
        }
    }

    private fun stamp(ms: Long) = (ms / 60000).toString() + ":" + ((ms / 1000) % 60).toString().padStart(2, '0')

    private fun TextView.showText(value: String) {
        if (!TextUtils.equals(text, value)) text = value
    }

    fun render(state: YmPlayerSnapshot, bitmap: Bitmap?, force: Boolean = false, idleHint: String = "") {
        val t = state.currentTrack
        if (t != null) chosen = 0
        val shelf = shelves.getOrNull(chosen - 1)
        val duration = state.durationMs.takeIf { it > 0 } ?: t?.durationMs ?: 0L
        val prior = current
        current = state
        val timed = t != null && duration > 0 && (state.playing || state.paused) &&
            !state.buffering && state.lastError.isBlank()
        if (timed) {
            val position = state.positionMs.coerceIn(0L, duration)
            progress.scaleX = position.toFloat() / duration
            if (displayedSeconds != position / 1000) {
                displayedSeconds = position / 1000
                elapsed.text = stamp(position)
            }
            if (displayedLength != duration) {
                displayedLength = duration
                remaining.text = stamp(duration)
            }
        }
        // Artwork often arrives after the text. Do not restart the marquee or
        // rebind transport controls when only the cover or position changes.
        val cover = bitmap?.takeIf { t != null && !it.isRecycled }
        val preview = shelf?.tracks?.firstOrNull()?.coverUri.orEmpty()
        if (shownCover !== cover || shownPreview != preview) updateArtwork(cover, preview)
        if (!force && prior != null && prior.currentTrack == t && prior.playing == state.playing &&
            prior.paused == state.paused && prior.buffering == state.buffering && prior.lastError == state.lastError &&
            prior.durationMs == state.durationMs && prior.codecLabel == state.codecLabel && shownIdleHint == idleHint) return

        shownIdleHint = idleHint
        val pause = state.playing || state.buffering
        if (pause != pauseShown) {
            play.setImageResource(if (pause) R.drawable.ic_pause else R.drawable.ic_play)
            pauseShown = pause
        }
        play.contentDescription = if (pause) "Пауза" else "Слушать"
        previous.contentDescription = when {
            radio -> "Предыдущая станция"
            t != null -> "Предыдущий трек"
            native -> "Предыдущая подборка"
            else -> "Открыть подборку"
        }
        next.contentDescription = when {
            radio -> "Следующая станция"
            t != null -> "Следующий трек"
            native -> "Следующая подборка"
            else -> "Открыть избранное"
        }
        val failure = state.playbackFailure()
        val label = MusicHomeDisplayPolicy.playbackLabel(state)
        section.showText(when {
            state.buffering || failure != null -> label
            t == null -> if (radio) "ПРЯМОЙ ЭФИР" else "ДЛЯ ВАС"
            !native -> source.uppercase() + "  ·  " + label
            else -> label
        })
        val name = t?.displayTitle ?: shelf?.label ?: if (native) "Моя волна" else source
        if (!TextUtils.equals(headline.text, name)) {
            headline.setTextSize(TypedValue.COMPLEX_UNIT_PX, px(if (name.length > 18) 49 else 66).toFloat())
            headline.text = name
        }
        byline.showText(t?.artists?.ifBlank { t.album.ifBlank { source } } ?: shelf?.tracks?.firstOrNull()?.artists
            ?: if (native) "Персональная подборка" else TvMusicServices.description(service))
        hint.showText(when {
            failure != null -> failure
            state.lastError.isNotBlank() -> state.lastError
            state.buffering -> "Загружаем музыку…"
            t != null -> t.album.ifBlank { state.codecLabel }
            shelf != null -> shelf.tracks.first().displayTitle
            idleHint.isNotBlank() -> idleHint
            radio -> "Выберите станцию или включите эфир"
            !native -> "Нажмите ▶ или найдите музыку в поиске"
            else -> "Выберите музыку или включите свою волну"
        })
        hint.visibility = if (timed) GONE else VISIBLE
        for (v in listOf(track, progress, elapsed, remaining)) v.visibility = if (timed) VISIBLE else GONE
    }

    private fun updateArtwork(bitmap: Bitmap?, preview: String) {
        photo.animate().cancel()
        photo.alpha = 1f
        photo.tag = null
        if (bitmap != null) {
            photo.setImageBitmap(bitmap)
            photo.visibility = VISIBLE
        } else if (preview.isNotBlank()) {
            artwork.bind(photo, preview, poster = true)
            photo.visibility = VISIBLE
        } else {
            photo.setImageDrawable(null)
            photo.visibility = GONE
        }
        wave.visibility = if (photo.visibility == VISIBLE) INVISIBLE else VISIBLE
        shownCover = bitmap
        shownPreview = preview
    }
}
