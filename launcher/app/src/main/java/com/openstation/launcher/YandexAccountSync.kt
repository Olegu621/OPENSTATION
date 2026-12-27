package com.openstation.launcher

import org.json.JSONObject

internal object YandexAccountSync {
    fun verifiedAccount(code: Int, body: String): YmAccount {
        if (code == 401 || code == 403) {
            throw YandexMusicApi.AuthException(code, "Яндекс не принял токен входа")
        }
        if (code !in 200..299) throw IllegalStateException("Ошибка проверки аккаунта (HTTP $code)")
        val root = runCatching { JSONObject(body) }.getOrNull()
            ?: throw IllegalStateException("Яндекс не вернул данные аккаунта")
        val result = root.optJSONObject("result") ?: root
        val profile = result.optJSONObject("account") ?: result
        fun field(key: String): String = sequenceOf(profile, result)
            .filterNot { it.isNull(key) }
            .map { it.optString(key, "").trim() }
            .firstOrNull { it.isNotBlank() } ?: ""
        val uid = field("uid")
        if (uid.isBlank() || uid == "0" || uid == "null") {
            throw YandexMusicApi.AuthException(401, "Не удалось подтвердить вход в Яндекс Музыку")
        }
        val login = field("login")
        return YmAccount(
            loggedIn = true,
            uid = uid,
            login = login,
            fullName = field("fullName").ifBlank { field("displayName").ifBlank { login } },
            hasPlus = result.optBoolean("hasPlus") || profile.optBoolean("hasPlus") ||
                result.optJSONObject("plus")?.optBoolean("hasPlus") == true
        )
    }

    fun accountUpdate(account: YmAccount): JSONObject = JSONObject()
        .put("accountOnly", true)
        .put("hasAuth", account.loggedIn)
        .put("userLogin", if (account.loggedIn) account.login else "")
        .put("hasPlus", account.loggedIn && account.hasPlus)
}
