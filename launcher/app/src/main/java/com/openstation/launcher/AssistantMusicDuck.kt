package com.openstation.launcher

/** Mixer for explicit focus requests (also used by dictation) and voice monitoring.
 * The daemon repeats voice state every ~45 ms. A lost final UDP packet or crashed
 * daemon must not leave the built-in players attenuated for the rest of the track.
 * All calls are serialized on the service handler.
 */
internal class AssistantMusicDuck(private val apply: (Boolean) -> Unit) {
    private var explicitUntil = 0L
    private var voiceUntil = 0L
    private var applied = false

    fun focus(duck: Boolean, now: Long) {
        // The daemon renews the fallback request once per second, including dictation.
        explicitUntil = if (duck) now + TIMEOUT_MS else 0L
        refresh(now)
    }

    fun voice(state: String, now: Long, duckHint: Boolean? = null) {
        when (state) {
            // A post-reply pause and the initial request both look like "listening".
            // Follow the daemon's playback decision when available. Older daemons
            // keep their previous behavior, and independent dictation focus survives.
            "listening" -> voiceUntil = if (duckHint == false) 0L else now + TIMEOUT_MS
            "connecting", "thinking", "speaking" -> voiceUntil = now + TIMEOUT_MS
            "idle", "error" -> voiceUntil = 0L
            else -> return
        }
        refresh(now)
    }

    fun refresh(now: Long): Long {
        val until = maxOf(explicitUntil, voiceUntil)
        val needed = now < until
        if (needed != applied) {
            apply(needed)
            applied = needed
        }
        return (until - now).coerceAtLeast(0L)
    }

    companion object {
        const val TIMEOUT_MS = 4_000L

        // FocusHelper and voice state can report the same conversation.
        fun gain(assistantDucked: Boolean, focusDucked: Boolean): Float = when {
            assistantDucked -> 0.16f
            focusDucked -> 0.25f
            else -> 1f
        }
    }
}
