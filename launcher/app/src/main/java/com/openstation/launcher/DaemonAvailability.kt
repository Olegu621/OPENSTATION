package com.openstation.launcher

/** UI-thread state for the launcher's existing local status poll. */
internal class DaemonAvailability {
    companion object {
        private const val GRACE_MS = 15_000L
        const val BLUETOOTH_ERROR =
            """{"ok":false,"reason":"daemon_unavailable","error":"Bluetooth подключён. Служба OpenStation не отвечает. Повторите попытку позже."}"""
    }

    private var firstFailureMs = -1L
    var showWarning = false
        private set

    fun failed(elapsedMs: Long) {
        if (firstFailureMs < 0L) firstFailureMs = elapsedMs
        showWarning = elapsedMs - firstFailureMs >= GRACE_MS
    }

    fun restored() {
        firstFailureMs = -1L
        showWarning = false
    }
}
