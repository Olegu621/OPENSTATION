package com.openstation.launcher

import kotlin.math.roundToInt

/** Snapshot from the local coordinator. Values from the last report can survive a disconnect. */
internal data class ZigbeeTvDevice(
    val ieee: String,
    val name: String,
    val model: String,
    val category: String,
    val online: Boolean,
    val on: Boolean? = null,
    val brightness: Int? = null,
    val supportsBrightness: Boolean = brightness != null,
    val supportsColor: Boolean = false,
    val supportsColorTemp: Boolean = false,
    val color: String? = null,
    val colorTemp: Int? = null,
    val colorMode: String = "",
    val readings: String = "",
    val room: String = ""
) {
    val canSwitch get() = online && (category == "light" || category == "plug" || category == "switch")
    val canDim get() = online && category == "light" && supportsBrightness
    val canSetRgb get() = online && supportsColor
    val canSetWhite get() = online && supportsColorTemp
    val powerCommand get() = when (on) {
        true -> "off"
        false -> "on"
        null -> "toggle"
    }

    val activeColor get() = color?.takeIf { supportsColor && on != false && colorMode != "color_temp" }
    val activeTemperature get() = colorTemp?.takeIf { supportsColorTemp && on != false && colorMode != "rgb" }

    fun allows(command: String) = when (command) {
        "toggle", "on", "off" -> canSwitch && command == powerCommand
        "brightness" -> canDim
        "color" -> canSetRgb
        "color_temp" -> canSetWhite
        else -> false
    }

    companion object {
        fun mireds(kelvin: Int) = (1_000_000.0 / kelvin.coerceIn(2000, 6500)).roundToInt()
        fun kelvin(mireds: Int) =
            ((20_000.0 / mireds.coerceIn(153, 500)).roundToInt() * 50).coerceIn(2000, 6500)
    }
}
