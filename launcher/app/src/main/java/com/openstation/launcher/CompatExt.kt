package com.openstation.launcher

import android.content.BroadcastReceiver
import android.annotation.TargetApi
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageInfo
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.os.Build
import android.view.WindowManager
import java.net.URLConnection

internal fun Context.registerReceiverCompat(
    receiver: BroadcastReceiver?,
    filter: IntentFilter,
    exported: Boolean = false
): Intent? {
    return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
        val flag = if (exported) Context.RECEIVER_EXPORTED else Context.RECEIVER_NOT_EXPORTED
        registerReceiver(receiver, filter, flag)
    } else {
        @Suppress("UnspecifiedRegisterReceiverFlag")
        registerReceiver(receiver, filter)
    }
}

internal fun Context.startPlaybackService(intent: Intent) {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) startForegroundService(intent)
    else startService(intent)
}

internal val URLConnection.responseLength: Long
    get() = getHeaderField("Content-Length")?.toLongOrNull() ?: -1L

@Suppress("DEPRECATION")
internal val PackageInfo.compatVersionCode: Long
    get() = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) longVersionCode else versionCode.toLong()

@Suppress("DEPRECATION")
internal fun overlayWindowType(): Int = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
    WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY
} else {
    WindowManager.LayoutParams.TYPE_PHONE
}

internal class PlaybackFocus(
    private val manager: AudioManager,
    private val listener: AudioManager.OnAudioFocusChangeListener,
    acceptsDelayedFocus: Boolean = true
) {
    private val modern = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
        ModernPlaybackFocus(manager, listener, acceptsDelayedFocus)
    } else null

    @Suppress("DEPRECATION")
    fun request(): Int = modern?.request()
        ?: manager.requestAudioFocus(listener, AudioManager.STREAM_MUSIC, AudioManager.AUDIOFOCUS_GAIN)

    @Suppress("DEPRECATION")
    fun abandon() {
        if (modern != null) modern.abandon() else manager.abandonAudioFocus(listener)
    }
}

@TargetApi(Build.VERSION_CODES.O)
private class ModernPlaybackFocus(
    private val manager: AudioManager,
    listener: AudioManager.OnAudioFocusChangeListener,
    acceptsDelayedFocus: Boolean
) {
    private val request = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
        .setAudioAttributes(AudioAttributes.Builder()
            .setUsage(AudioAttributes.USAGE_MEDIA)
            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
            .build())
        .setAcceptsDelayedFocusGain(acceptsDelayedFocus)
        .setWillPauseWhenDucked(false)
        .setOnAudioFocusChangeListener(listener)
        .build()

    fun request(): Int = manager.requestAudioFocus(request)

    fun abandon() {
        manager.abandonAudioFocusRequest(request)
    }
}
