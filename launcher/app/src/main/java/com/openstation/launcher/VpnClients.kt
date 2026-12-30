package com.openstation.launcher

import android.Manifest
import android.content.Context
import android.content.Intent
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.VpnService
import android.provider.Settings

/** Show existing Android clients; the chosen client owns the profile and consent UI. */
internal object VpnClients {
    const val MARKET = "@market"
    const val SETTINGS = "@settings"
    data class Menu(val entries: Map<String, String>, val description: String)

    @Suppress("DEPRECATION")
    fun inspect(context: Context): Menu {
        val pm = context.packageManager
        val clients = linkedMapOf<String,String>()
        val services = runCatching { pm.queryIntentServices(Intent(VpnService.SERVICE_INTERFACE), 0) }.getOrNull()
        services?.forEach { service ->
            val info = service.serviceInfo ?: return@forEach
            val pkg = info.packageName
            if (info.permission != Manifest.permission.BIND_VPN_SERVICE || pkg in clients) return@forEach
            runCatching {
                if (pm.getLeanbackLaunchIntentForPackage(pkg) != null || pm.getLaunchIntentForPackage(pkg) != null) {
                    clients[pkg] = info.applicationInfo.loadLabel(pm).toString()
                        .filterNot { it.isISOControl() || it in '\u202A'..'\u202E' || it in '\u2066'..'\u2069' }
                        .trim().take(50).ifBlank { pkg }
                }
            }
        }
        val hasSettings = runCatching {
            Intent(Settings.ACTION_VPN_SETTINGS).resolveActivity(pm) != null
        }.getOrDefault(false)
        val connected = runCatching {
            val cm = context.getSystemService(ConnectivityManager::class.java)
            cm.getNetworkCapabilities(cm.activeNetwork)?.hasTransport(NetworkCapabilities.TRANSPORT_VPN)
        }.getOrNull()
        return menu(clients,hasSettings,connected,services != null)
    }

    internal fun menu(clients: Map<String,String>, settings: Boolean, connected: Boolean?, loaded: Boolean): Menu {
        val options = linkedMapOf<String,String>()
        for ((key,label) in clients.entries.sortedBy { it.value.lowercase() }) {
            val unique = clients.values.count { it.equals(label, ignoreCase = true) } == 1
            options[key] = "Открыть " + if (unique) label else "$label ($key)"
        }
        options[MARKET] = "VPN-клиенты в Маркете"
        if (settings) options[SETTINGS] = "Настройки VPN в Android"
        val status = when (connected) {
            true -> "Лаунчер подключён через VPN."
            false -> "Лаунчер работает без VPN."
            null -> "Статус подключения неизвестен."
        }
        val hint = when {
            !loaded -> "Не удалось получить список клиентов."
            clients.isEmpty() -> "Выберите клиент в Маркете и добавьте в него свой профиль."
            else -> "Откройте клиент, чтобы выбрать сервер или изменить подключение."
        }
        return Menu(options, "$status\n$hint")
    }
}
