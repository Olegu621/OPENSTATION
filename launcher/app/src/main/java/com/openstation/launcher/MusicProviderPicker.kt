package com.openstation.launcher

import android.app.Activity
import android.app.AlertDialog

internal fun Activity.showMusicProviderPicker(selectedProvider: String, onChoice: (String) -> Unit) {
    val ids = arrayOf("yandex", "soundcloud", "spotify", "qobuz", "tidal", "radio")
    val labels = arrayOf("Яндекс Музыка", "SoundCloud", "Spotify", "Qobuz", "Tidal", "Интернет-радио")
    val checked = ids.indexOf(selectedProvider).coerceAtLeast(0)
    AlertDialog.Builder(this)
        .setTitle("Единый плеер станции")
        .setSingleChoiceItems(labels, checked) { dialog, which ->
            dialog.dismiss()
            onChoice(ids[which])
        }
        .setNegativeButton("Отмена", null)
        .show()
}
