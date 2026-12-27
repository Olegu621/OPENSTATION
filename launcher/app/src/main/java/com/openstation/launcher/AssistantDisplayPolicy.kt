package com.openstation.launcher

internal object AssistantDisplayPolicy {
    const val IDLE_REPLY_MS = 15_000L
    const val OVERLAY_REPLY_MS = 4_200L

    // Speech heartbeats refresh activeAt even when there are no new transcription chunks.
    // The timeout is only a safety net if the daemon stops sending events.
    fun overlayDeadline(state: String, activeAt: Long, replyAt: Long, hasText: Boolean): Long =
        when (state) {
            "connecting", "listening", "thinking", "speaking" ->
                if (activeAt > 0) activeAt + 45_000L else 0L
            "error" -> maxOf(replyAt, activeAt).takeIf { it > 0 }?.plus(5_600L) ?: 0L
            "idle" -> if (replyAt > 0 && hasText) replyAt + OVERLAY_REPLY_MS else 0L
            else -> 0L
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
