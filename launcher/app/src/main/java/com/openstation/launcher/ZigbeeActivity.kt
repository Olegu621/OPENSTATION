package com.openstation.launcher

import android.app.Activity
import android.os.Bundle

/** A distinct focused window lets the station reserve held arrows for the light controls. */
class ZigbeeActivity : Activity() {
    private lateinit var screen: ZigbeeScreen

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        screen = ZigbeeScreen(this, onClose = { finish() })
        setContentView(screen)
        screen.focusFirst()
    }

    override fun onBackPressed() {
        if (!screen.backToDevices()) finish()
    }
}
