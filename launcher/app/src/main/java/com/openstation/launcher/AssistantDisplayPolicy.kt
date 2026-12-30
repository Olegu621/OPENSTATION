package com.openstation.launcher

internal object AssistantDisplayPolicy {
    const val IDLE_REPLY_MS = 15_000L
    const val OVERLAY_REPLY_MS = 4_200L

    // Speech heartbeats refresh activeAt even when there are no new transcription chunks.
    // The timeout is only a safety net if the daemon stops sending events.
    fun overlayDeadline(state: String, activeAt: Long, replyAt: Long, hasText: Boolean): Long {
        val mode = when (state) {
            "connecting", "listening", "thinking", "speaking" -> 1
            "error" -> 2
            "idle" -> 3
            else -> return 0L
        }
        if (NativeNavigation.enabled) return NativeNavigation.overlayDeadline(mode, activeAt, replyAt, hasText)
        val base = when (mode) {
            1 -> activeAt
            2 -> maxOf(replyAt, activeAt)
            else -> if (hasText) replyAt else 0L
        }
        if (base <= 0L) return 0L
        val ttl = when (mode) { 1 -> 45_000L; 2 -> 5_600L; else -> OVERLAY_REPLY_MS }
        return base.coerceAtMost(Long.MAX_VALUE - ttl) + ttl
    }

    fun text(state: String, liveModel: String, lastModel: String, liveUser: String,
             error: String, replyAtMs: Long, nowMs: Long): String {
        if (state == "error" && error.isNotBlank()) return "Ошибка: $error"
        if (state == "idle" && (replyAtMs <= 0L || nowMs - replyAtMs >= IDLE_REPLY_MS)) return ""
        val model = liveModel.trim().ifEmpty { lastModel.trim() }
        if (model.isNotEmpty()) return model
        val user = liveUser.trim()
        if (state != "idle" && user.isNotEmpty()) return "«$user»"
        if (error.isNotBlank() && replyAtMs > 0L && nowMs - replyAtMs < 6000L) return "Ошибка: $error"
        return ""
    }
}
