package com.openstation.launcher

import com.openstation.launcher.RemotePairingProgress.Step
import org.junit.Assert.*
import org.junit.Test

class RemotePairingProgressTest {
    // Быстрые события обнаружения и создания пары не должны стирать пройденный этап.
    @Test fun failureKeepsItsStepAndReasonUntilRetry() {
        val progress = RemotePairingProgress()
        progress.update("searching", "Поиск")
        progress.update("found", "Пульт найден")
        progress.update("pairing", "Сопрягаю")
        progress.update("error", "Android отклонил сопряжение")
        progress.update("searching", "Запоздалый ответ")
        assertEquals(Step.PAIR, progress.step)
        assertEquals("Android отклонил сопряжение", progress.detail)
        assertTrue(progress.failed)
        assertFalse(progress.busy)
        assertTrue(progress.canRestart(false))
    }

    // Двойная команда не обрывает поиск или подтверждение Android.
    @Test fun repeatedRequestsDoNotInterruptAnAttempt() {
        val progress = RemotePairingProgress()
        for (event in listOf("preparing", "searching", "found", "pairing", "connecting")) {
            progress.update(event, event)
            assertTrue(progress.busy)
            assertFalse(progress.canRestart(true))
            assertFalse(progress.canRestart(false))
        }
        assertEquals(Step.BUTTONS, progress.step)
        progress.update("error", "Кнопки не ответили")
        assertEquals(Step.BUTTONS, progress.step)
        assertTrue(progress.failed)
        assertFalse(progress.connected)
    }

    // Существующая пара может сразу ответить без нового сопряжения.
    @Test fun connectedIsNotMistakenForBondedOrRestartedByVoice() {
        val progress = RemotePairingProgress()
        progress.update("connected", "Пульт подключён")
        assertTrue(progress.connected)
        assertFalse(progress.busy)
        assertFalse(progress.canRestart(false))
        assertTrue(progress.canRestart(true))
    }

    // Отсутствие результата отличается от отказа Bluetooth до запуска сканера.
    @Test fun timeoutAndAdapterErrorRemainDistinct() {
        val timeout = RemotePairingProgress().apply { update("not_found", "Пульт не найден") }
        val denied = RemotePairingProgress().apply { update("error", "Нет доступа") }
        assertEquals(Step.SEARCH, timeout.step)
        assertEquals(Step.SEARCH, denied.step)
        assertTrue(timeout.failed && denied.failed)
        assertNotEquals(timeout.title, denied.title)
    }
}
