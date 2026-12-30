package com.openstation.launcher

import java.util.concurrent.atomic.AtomicInteger

// Different activities may be alive together. A delayed cancel belongs to its own search.
internal class RemoteScanSessions {
    private val current = AtomicInteger()
    fun begin(): Int = current.incrementAndGet()
    fun owns(id: Int) = current.get() == id
    fun finish(id: Int) = current.compareAndSet(id, id + 1)
}

// Одна попытка в мастере. Этап сохраняется даже после ошибки BLE или отказа Android.
internal class RemotePairingProgress(startedMs: Long = 0L) {
    enum class Step(val label: String) { SEARCH("Поиск"), PAIR("Сопряжение"), BUTTONS("Кнопки") }

    // Ordinals match pairing.rs. The last three states remember which step failed.
    private enum class Phase(val step: Step, val timeoutMs: Int = 0) {
        PREPARE(Step.SEARCH, 20_000), SCAN(Step.SEARCH, 62_000),
        FOUND(Step.PAIR, 37_000), BOND(Step.PAIR, 37_000), HID(Step.BUTTONS, 23_000),
        READY(Step.BUTTONS), MISSING(Step.SEARCH),
        SEARCH_ERROR(Step.SEARCH), PAIR_ERROR(Step.PAIR), HID_ERROR(Step.BUTTONS)
    }

    private var state = Phase.PREPARE
    private var phaseStartMs = startedMs
    val step get() = state.step
    var detail = "Подготовка Bluetooth…"
        private set
    val failed get() = state >= Phase.MISSING
    val connected get() = state == Phase.READY
    val busy get() = state < Phase.READY
    val searching get() = state == Phase.SCAN
    fun remainingMs(now: Long): Long {
        val limit = if (NativeNavigation.enabled) NativeNavigation.remoteTimeout(state.ordinal) else state.timeoutMs
        return (limit - (now - phaseStartMs).coerceAtLeast(0L)).coerceAtLeast(0L)
    }

    fun expire(now: Long): Boolean {
        if (!busy || remainingMs(now) > 0) return false
        return update("error", when (state) {
            Phase.PREPARE -> "Bluetooth не ответил. Проверьте, включён ли он."
            Phase.SCAN -> "Поиск прерван. Повторите попытку."
            Phase.HID -> "Пульт сопряжён, но станция не получила ответ от кнопок."
            else -> "Время ожидания сопряжения истекло. Повторите поиск."
        }, now)
    }

    val title: String get() = when {
        connected -> "Пульт подключён"
        state == Phase.MISSING -> "Пульт не найден"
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
        state == Phase.MISSING -> "Положите пульт рядом со станцией, проверьте батарейки и повторите поиск."
        failed && step == Step.BUTTONS -> "Пара уже создана. Нажмите ОК на пульте и проверьте стрелки."
        failed -> "Повторить попытку можно с помощью экранного пульта в веб-панели."
        step == Step.PAIR -> "Отпустите кнопки. Если Android запросит подтверждение, выберите «Подключить» на ТВ."
        step == Step.BUTTONS -> "Дождитесь подключения. Зажимать кнопки повторно не нужно."
        else -> "Удерживайте «Домой» и «Громкость −» около 5 секунд. Когда кольцо замигает синим, отпустите обе кнопки."
    }

    // Повторная команда не должна прерывать текущую попытку или сбрасывать готовую пару.
    fun canRestart(forceScan: Boolean) = !busy && (failed || forceScan)

    // Используем события менеджера, а не разбор локализованного текста или оценку по таймеру.
    fun update(event: String, message: String, now: Long = phaseStartMs): Boolean {
        if (!busy) return false
        val signal = when (event) {
            "preparing" -> Phase.PREPARE
            "searching" -> Phase.SCAN
            "found" -> Phase.FOUND
            "pairing" -> Phase.BOND
            "connecting" -> Phase.HID
            "connected" -> Phase.READY
            "not_found" -> Phase.MISSING
            "error" -> Phase.SEARCH_ERROR
            else -> return false
        }
        val next = if (NativeNavigation.enabled) {
            Phase.values().getOrNull(NativeNavigation.remotePairing(state.ordinal, signal.ordinal)) ?: return false
        } else when {
            signal == Phase.SEARCH_ERROR -> Phase.values()[signal.ordinal + step.ordinal]
            signal == Phase.MISSING && !searching && state != Phase.PREPARE -> return false
            signal < state -> return false
            else -> signal
        }
        if (next == state && message == detail) return false
        if (next != state && !(state == Phase.FOUND && next == Phase.BOND)) phaseStartMs = now
        state = next
        detail = message
        return true
    }
}
