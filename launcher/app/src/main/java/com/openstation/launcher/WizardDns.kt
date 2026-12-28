package com.openstation.launcher

/** A route chosen by OpenStation can use a named system resolver. Keep
 * automatic selection distinct from explicitly choosing that same host. */
internal data class WizardDns(
    val automatic: Boolean,
    val routeOnly: Boolean,
    val mode: String,
    val host: String,
    val providers: List<Provider>,
) {
    data class Provider(val host: String, val name: String)
    data class Choice(
        val label: String,
        val auto: Boolean? = null,
        val mode: String = "",
        val host: String = "",
    ) {
        val confirmation: String
            get() = when (auto) {
                true -> "Автоподбор DNS включён"
                false -> "Автоподбор DNS выключен"
                null -> when (mode) {
                    "hostname" -> "Сервер DNS выбран · $label"
                    "off" -> "Защищённый DNS выключен"
                    else -> "Сервер DNS выбирает Android"
                }
            }
    }

    val choices: List<Choice> = buildList {
        add(Choice(if (routeOnly) "Подбирать маршрут к Gemini" else "Автоподбор OpenStation", auto = true))
        if (routeOnly) {
            add(Choice("Без автоподбора", auto = false))
        } else {
            add(Choice("DNS сети · выбор Android", mode = "opportunistic"))
            val known = providers.filter { it.name.isNotBlank() && valid(it.host) }
                .distinctBy { it.host.lowercase() }
            if (mode == "hostname" && valid(host) && known.none { it.host.equals(host, true) }) {
                add(Choice("Свой сервер · " + host, mode = "hostname", host = host))
            }
            known.forEach { add(Choice(it.name, mode = "hostname", host = it.host)) }
            add(Choice("Отключить защищённый DNS", mode = "off"))
        }
    }

    val selected: Int = when {
        automatic -> 0
        routeOnly -> 1
        mode == "hostname" -> choices.indexOfFirst { it.mode == mode && it.host.equals(host, true) }
        mode == "off" -> choices.lastIndex
        else -> 1
    }

    val badge: String = when {
        automatic -> "DNS · авто"
        routeOnly -> "DNS · сеть"
        mode == "off" -> "DNS · выкл."
        mode == "hostname" -> "DNS · свой"
        else -> "DNS · сеть"
    }

    val subtitle: String = when {
        routeOnly -> "На Станции 1 меняется только подключение к Gemini. Системный DNS остаётся прежним."
        automatic -> "Станция проверяет серверы каждые 15 минут в паузах между диалогами. Ручной выбор отключит автоподбор."
        mode == "hostname" && valid(host) -> "Сейчас закреплён " + host + ". Для автоматической проверки выберите автоподбор."
        else -> "Автоподбор проверяет серверы в паузах между диалогами. DNS сети выбирает Android."
    }

    private fun valid(name: String): Boolean =
        name.length in 1..253 && name.split('.').all { part ->
            part.length in 1..63 && !part.startsWith('-') && !part.endsWith('-') &&
                part.all { it in 'a'..'z' || it in 'A'..'Z' || it in '0'..'9' || it == '-' }
        }
}
