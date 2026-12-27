package com.openstation.mobile

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.provider.Settings
import android.widget.Toast

/** Show a route to app permissions after Android stops displaying its own prompt. */
internal fun Activity.explainBluetoothAccess(onSettings: () -> Unit = {}) {
    if (isFinishing || isDestroyed) return
    AlertDialog.Builder(this)
        .setTitle(R.string.setup_access_title)
        .setMessage(if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S)
            R.string.setup_access_message else R.string.setup_access_legacy)
        .setNegativeButton(R.string.setup_access_cancel, null)
        .setPositiveButton(R.string.setup_access_settings) { _, _ ->
            try {
                startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:$packageName")))
                onSettings()
            } catch (_: android.content.ActivityNotFoundException) {
                Toast.makeText(this, R.string.setup_bt_off, Toast.LENGTH_LONG).show()
            }
        }
        .show()
}
