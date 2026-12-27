package com.openstation.mobile

/** The phone only collects credentials supported by the station. */
internal object WifiForm {
    enum class Problem { NAME, PASSWORD, LENGTH, ENTERPRISE, WPA3 }

    fun problem(
        ssid: String, password: String, security: String,
        saved: Boolean, platform: String,
    ): Problem? = when {
        ssid.isBlank() || ssid.toByteArray().size > 32 -> Problem.NAME
        security == "OPEN" || security == "NONE" -> null
        password.isEmpty() && saved -> null
        security.contains("EAP") || security == "ENTERPRISE" -> Problem.ENTERPRISE
        security == "WPA3" && platform.lowercase() in setOf("max", "one") -> Problem.WPA3
        password.isEmpty() -> Problem.PASSWORD
        security == "WEP" -> null
        password.length == 64 && password.all { it in '0'..'9' || it in 'a'..'f' || it in 'A'..'F' } -> null
        password.length !in 8..63 -> Problem.LENGTH
        else -> null
    }
}
