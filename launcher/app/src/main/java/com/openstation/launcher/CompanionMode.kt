package com.openstation.launcher

internal enum class CompanionMode(val id: String, val title: String) {
    ALWAYS("always", "Всегда"),
    ACTIVE("active", "При обращении"),
    OFF("off", "Скрыты");

    fun next() = when (this) {
        ALWAYS -> ACTIVE
        ACTIVE -> OFF
        OFF -> ALWAYS
    }

    companion object {
        const val KEY = "tvCompanion"
        private val modes = values().associateBy { it.id }
        fun parse(id: String?) = modes[id] ?: ALWAYS
    }
}
