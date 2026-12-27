package com.openstation.launcher

import android.app.Activity
import android.content.Intent

/** The same TV picker is used from the full-size player, classic account views and radio. */
internal fun Activity.showMusicProviderPicker(selectedProvider: String) {
    startActivity(Intent(this, MusicTvActivity::class.java).apply {
        putExtra("provider", selectedProvider)
        putExtra("choose_provider", true)
        addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
    })
    finish()
}
