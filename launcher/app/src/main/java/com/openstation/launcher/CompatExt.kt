package com.openstation.launcher

import android.Manifest
import android.annotation.TargetApi
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.os.Build
import android.os.Handler
import java.io.File
import java.io.IOException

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

internal fun Context.startForegroundServiceCompat(intent: Intent) {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
        startForegroundService(intent)
    } else {
        startService(intent)
    }
}

internal fun atomicMoveFileCompat(src: File, dst: File) {
    dst.parentFile?.mkdirs()
    if (src.renameTo(dst)) return
    if (dst.exists()) dst.delete()
    if (src.renameTo(dst)) return
    src.copyTo(dst, overwrite = true)
    if (!src.delete() && src.exists()) {
        throw IOException("Failed to remove temporary file ${src.absolutePath}")
    }
}

@TargetApi(Build.VERSION_CODES.O)
private object Api26AudioFocusHelper {
    fun request(
        am: AudioManager,
        existing: Any?,
        listener: AudioManager.OnAudioFocusChangeListener,
        handler: Handler?
    ): Pair<Boolean, Any> {
        val req = (existing as? AudioFocusRequest) ?: run {
            val attrs = AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                .build()
            val b = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(attrs)
                .setAcceptsDelayedFocusGain(false)
                .setWillPauseWhenDucked(false)
            if (handler != null) b.setOnAudioFocusChangeListener(listener, handler)
            else b.setOnAudioFocusChangeListener(listener)
            b.build()
        }
        val granted = am.requestAudioFocus(req) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED
        return granted to req
    }

    fun abandon(am: AudioManager, token: Any?) {
        (token as? AudioFocusRequest)?.let { am.abandonAudioFocusRequest(it) }
    }
}

internal fun AudioManager.requestMusicFocusCompat(
    existingToken: Any?,
    listener: AudioManager.OnAudioFocusChangeListener,
    handler: Handler? = null
): Pair<Boolean, Any?> {
    return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
        Api26AudioFocusHelper.request(this, existingToken, listener, handler)
    } else {
        @Suppress("DEPRECATION")
        val granted = requestAudioFocus(
            listener,
            AudioManager.STREAM_MUSIC,
            AudioManager.AUDIOFOCUS_GAIN
        ) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED
        granted to listener
    }
}

internal fun AudioManager.abandonMusicFocusCompat(
    token: Any?,
    listener: AudioManager.OnAudioFocusChangeListener
) {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
        Api26AudioFocusHelper.abandon(this, token)
    } else {
        @Suppress("DEPRECATION")
        abandonAudioFocus(listener)
    }
}

internal fun Context.checkBluetoothPermission(scan: Boolean = false): Boolean {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return true
    if (checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) return false
    return !scan || checkSelfPermission(Manifest.permission.BLUETOOTH_SCAN) == PackageManager.PERMISSION_GRANTED
}

internal fun android.bluetooth.BluetoothGatt.disconnectAndClose() {
    // close() is still needed if the adapter disappeared during disconnect().
    try { disconnect() } catch (_: SecurityException) {} catch (_: IllegalStateException) {}
    try { close() } catch (_: SecurityException) {} catch (_: IllegalStateException) {}
}
