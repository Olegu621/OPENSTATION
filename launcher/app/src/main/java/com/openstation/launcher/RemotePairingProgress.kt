package com.openstation.launcher

// Одна попытка в мастере. Этап сохраняется даже после ошибки BLE или отказа Android.
internal class RemotePairingProgress {
    enum class Step(val label: String) { SEARCH("Поиск"), PAIR("Сопряжение"), BUTTONS("Кнопки") }

    var step = Step.SEARCH
        private set
    var detail = "Подготовка Bluetooth…"
        private set
    private var state = "preparing"
    val failed get() = state == "error" || state == "not_found"
    val connected get() = state == "connected"
    val busy get() = !failed && !connected
    val searching get() = state == "searching"

    val title: String get() = when {
        connected -> "Пульт подключён"
        state == "not_found" -> "Пульт не найден"
        failed -> when (step) {
            Step.SEARCH -> "Ошибка Bluetooth"
            Step.PAIR -> "Сопряжение не удалось"
            Step.BUTTONS -> "Кнопки не отвечают"
        }
        step == Step.BUTTONS -> "Подключаем кнопки"
        step == Step.PAIR -> "Пульт найден"
        searching -> "Ищем пульт"
        else -> "Подключение пульта"
    }

    val hint: String get() = when {
        connected -> "Проверьте стрелки на пульте. Выберите «Готово» и нажмите ОК."
        state == "not_found" -> "Положите пульт рядом со станцией, проверьте батарейки и повторите поиск."
        failed && step == Step.BUTTONS -> "Пара уже создана. Нажмите ОК на пульте и проверьте стрелки."
        failed -> "Повторить попытку можно с помощью экранного пульта в веб-панели."
        step == Step.PAIR -> "Отпустите кнопки. Если Android запросит подтверждение, выберите «Подключить» на ТВ."
        step == Step.BUTTONS -> "Дождитесь подключения. Зажимать кнопки повторно не нужно."
        else -> "Удерживайте «Домой» и «Громкость −» около 5 секунд. Когда кольцо замигает синим, отпустите обе кнопки."
    }

    // Повторная команда не должна прерывать текущую попытку или сбрасывать готовую пару.
    fun canRestart(forceScan: Boolean) = !busy && (failed || forceScan)

    // Используем события менеджера, а не разбор локализованного текста или оценку по таймеру.
    fun update(event: String, message: String) {
        if (!busy) return
        step = when (event) {
            "found", "pairing" -> Step.PAIR
            "connecting", "connected" -> Step.BUTTONS
            else -> step
        }
        state = event
        detail = message
    }
}
