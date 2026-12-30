package com.openstation.launcher

import android.app.Activity
import android.app.AlertDialog
import android.graphics.Color
import org.json.JSONObject

// The same version can appear on two tracks or be rebuilt with new bytes.
internal data class OtaSelection(val version: String, val track: String, val buildTime: String) {
    val beta get() = track == "beta"
    val known get() = track == "stable" || beta
    val installable get() = track.isEmpty() || (known && version.isNotBlank())

    fun request(force: Boolean) = JSONObject().put("force", force).apply {
        if (known) {
            put("version", version)
            put("releaseTrack", track)
            if (buildTime.isNotBlank()) put("buildTime", buildTime)
        }
    }

    companion object {
        fun from(status: JSONObject?) = OtaSelection(
            status?.optString("latestVersion").orEmpty(),
            status?.optString("releaseTrack").orEmpty(),
            status?.optString("latestBuildTime").orEmpty()
        )
    }
}

internal fun otaInstallPrompt(
    activity: Activity,
    installed: String?,
    latest: String?,
    force: Boolean,
    beta: Boolean = false,
    onInstall: () -> Unit,
): AlertDialog.Builder {
    val version = OtaUiGuard.normalizeVersion(latest).let { if (it.isEmpty()) "" else " v$it" }
    val replacing = force || OtaUiGuard.sameVersion(installed, latest)
    val title = when {
        force -> "Переустановить прошивку$version?"
        replacing -> "Заменить сборку$version?"
        else -> "Обновить станцию$version?"
    }
    val warning = (if (beta) "Это тестовая версия. Некоторые функции могут работать нестабильно. " else "") +
        (if (replacing) "Локальные изменения в компонентах будут заменены. " else "")
    return AlertDialog.Builder(activity, android.R.style.Theme_DeviceDefault_Dialog_Alert)
        .setTitle(title)
        .setMessage(warning + "Станция перезагрузится. Оставьте её подключённой к питанию до конца установки.")
        .setNegativeButton("Отмена", null)
        .setPositiveButton("Установить") { _, _ -> onInstall() }
}

internal fun focusOtaCancel(dialog: AlertDialog) {
    val cancel = dialog.getButton(AlertDialog.BUTTON_NEGATIVE)
    listOf(cancel, dialog.getButton(AlertDialog.BUTTON_POSITIVE)).forEach {
        it.isAllCaps = false
        it.setTextColor(Color.WHITE)
        it.setBackgroundResource(R.drawable.bg_choice_tv)
        it.isFocusable = true
    }
    cancel.requestFocus()
}
