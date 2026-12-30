package com.openstation.launcher

internal enum class CompanionMode(val id: String, val title: String, val patrol: Boolean, val helpers: Boolean) {
    ALWAYS("always", "Все персонажи · всегда", true, true),
    ACTIVE("active", "Все персонажи · при вызове", false, true),
    ALICE("alice", "Только Алиса · всегда", true, false),
    ALICE_ACTIVE("alice_active", "Только Алиса · при вызове", false, false),
    OFF("off", "Персонажи скрыты", false, false);

    fun next() = when (this) {
        ALWAYS -> ACTIVE
        ACTIVE -> ALICE
        ALICE -> ALICE_ACTIVE
        ALICE_ACTIVE -> OFF
        OFF -> ALWAYS
    }

    companion object {
        const val KEY = "tvCompanion"
        private val modes = values().associateBy { it.id }
        fun parse(id: String?) = modes[id] ?: ALWAYS
    }
}
