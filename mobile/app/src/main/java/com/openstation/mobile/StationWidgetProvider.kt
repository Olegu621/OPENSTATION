package com.openstation.mobile

import android.app.PendingIntent
import android.appwidget.AppWidgetManager
import android.appwidget.AppWidgetProvider
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.widget.RemoteViews

/**
 * Home-screen widget from trial variant C. It renders the snapshot owned by
 * PlaybackService and sends actions straight to the same service, so it stays
 * in sync with the media notification and the station WebSocket.
 */
class StationWidgetProvider : AppWidgetProvider() {

    override fun onUpdate(
        context: Context,
        appWidgetManager: AppWidgetManager,
        appWidgetIds: IntArray,
    ) {
        updateWidgets(context, appWidgetManager, appWidgetIds)
    }

    override fun onEnabled(context: Context) {
        super.onEnabled(context)
        updateAll(context)
    }

    companion object {
        private const val REQ_OPEN = 200
        private const val REQ_PREV = 201
        private const val REQ_PLAY = 202
        private const val REQ_NEXT = 203
        private const val REQ_WAVE = 204
        private const val REQ_ALICE = 205

        fun updateAll(context: Context) {
            val manager = AppWidgetManager.getInstance(context) ?: return
            val ids = manager.getAppWidgetIds(
                ComponentName(context.applicationContext, StationWidgetProvider::class.java)
            )
            if (ids.isEmpty()) return
            updateWidgets(context, manager, ids)
        }

        private fun updateWidgets(
            context: Context,
            manager: AppWidgetManager,
            ids: IntArray,
        ) {
            val snapshot = StationStateBus.snapshot
            val cover = scaledCover(StationStateBus.cover)
            val views = buildViews(context, snapshot, cover)
            for (id in ids) manager.updateAppWidget(id, views)
        }

        private fun buildViews(
            context: Context,
            snapshot: StationSnapshot,
            cover: Bitmap?,
        ): RemoteViews {
            val views = RemoteViews(context.packageName, R.layout.widget_station)
            val m = snapshot.music
            val connected = snapshot.connected
            val active = m.isActive

            val openIntent = Intent(context, QuickPanelActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
            val openPending = PendingIntent.getActivity(
                context,
                REQ_OPEN,
                openIntent,
                pendingFlags(),
            )
            views.setOnClickPendingIntent(R.id.widgetRoot, openPending)
            views.setOnClickPendingIntent(R.id.widgetCover, openPending)

            views.setTextViewText(
                R.id.widgetHeader,
                context.getString(R.string.widget_title)
            )
            views.setTextViewText(
                R.id.widgetSource,
                when {
                    snapshot.assistant.isBusy -> context.getString(R.string.quick_alice_active)
                    m.sourceLabel.isNotBlank() -> m.sourceLabel
                    !connected -> context.getString(R.string.notif_no_connection)
                    else -> context.getString(R.string.widget_idle_source)
                }
            )
            views.setTextViewText(
                R.id.widgetTitle,
                when {
                    active && m.displayTitle.isNotBlank() -> m.displayTitle
                    m.title.isNotBlank() -> m.title
                    !connected -> context.getString(R.string.notif_no_connection)
                    else -> context.getString(R.string.widget_nothing_playing)
                }
            )
            views.setTextViewText(
                R.id.widgetArtist,
                when {
                    active -> m.displayArtist.ifBlank { context.getString(R.string.widget_open_hint) }
                    else -> context.getString(R.string.widget_open_hint)
                }
            )
            views.setImageViewResource(
                R.id.widgetPlayPause,
                if (m.playing) R.drawable.ic_pause else R.drawable.ic_play,
            )
            views.setContentDescription(
                R.id.widgetPlayPause,
                context.getString(if (m.playing) R.string.action_pause else R.string.action_play),
            )

            if (cover != null) {
                views.setImageViewBitmap(R.id.widgetCover, cover)
                views.setViewPadding(R.id.widgetCover, 0, 0, 0, 0)
            } else {
                views.setImageViewResource(R.id.widgetCover, R.drawable.ic_station)
                val pad = dp(context, 12)
                views.setViewPadding(R.id.widgetCover, pad, pad, pad, pad)
            }

            views.setOnClickPendingIntent(
                R.id.widgetPrev,
                servicePending(context, PlaybackService.ACTION_PREV, REQ_PREV),
            )
            views.setOnClickPendingIntent(
                R.id.widgetPlayPause,
                servicePending(context, PlaybackService.ACTION_PLAY_PAUSE, REQ_PLAY),
            )
            views.setOnClickPendingIntent(
                R.id.widgetNext,
                servicePending(context, PlaybackService.ACTION_NEXT, REQ_NEXT),
            )
            views.setOnClickPendingIntent(
                R.id.widgetWave,
                servicePending(context, PlaybackService.ACTION_MY_WAVE, REQ_WAVE),
            )
            views.setOnClickPendingIntent(
                R.id.widgetAlice,
                servicePending(context, PlaybackService.ACTION_ALICE, REQ_ALICE),
            )
            return views
        }

        private fun servicePending(context: Context, action: String, request: Int): PendingIntent {
            val intent = PlaybackService.commandIntent(context, action)
            return PendingIntent.getService(context, request, intent, pendingFlags())
        }

        private fun pendingFlags(): Int =
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE

        private fun scaledCover(bitmap: Bitmap?): Bitmap? {
            if (bitmap == null) return null
            return try {
                Bitmap.createScaledBitmap(bitmap, 96, 96, true)
            } catch (_: Exception) {
                bitmap
            }
        }

        private fun dp(context: Context, value: Int): Int =
            (value * context.resources.displayMetrics.density).toInt()
    }
}
