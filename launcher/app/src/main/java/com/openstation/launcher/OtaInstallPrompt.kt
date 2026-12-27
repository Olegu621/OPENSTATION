package com.openstation.launcher

import android.app.Activity
import android.app.AlertDialog
import android.graphics.Color

internal fun otaInstallPrompt(
    activity: Activity,
    installed: String?,
    latest: String?,
    force: Boolean,
    onInstall: () -> Unit,
): AlertDialog.Builder {
    val version = OtaUiGuard.normalizeVersion(latest).let { if (it.isEmpty()) "" else " v$it" }
    val replacing = force || OtaUiGuard.sameVersion(installed, latest)
    val title = when {
        force -> "Переустановить прошивку$version?"
        replacing -> "Заменить сборку$version?"
        else -> "Обновить станцию$version?"
    }
    val warning = if (replacing) "Локальные изменения в компонентах будут заменены. " else ""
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
