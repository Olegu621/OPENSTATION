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

    @Test fun staleCancellationCannotStopAnotherActivityOrAfterCompletion() {
        val sessions = RemoteScanSessions()
        val first = sessions.begin()
        val next = sessions.begin()
        assertFalse(sessions.owns(first))
        assertFalse(sessions.finish(first))
        assertTrue(sessions.owns(next))
        assertTrue(sessions.finish(next))
        assertFalse(sessions.finish(next))
        assertFalse(sessions.owns(next))
    }

    @Test fun waitingForBluetoothDiscoveryPairingAndHidIsBounded() {
        for ((phase, ms) in listOf("preparing" to 20_000L, "searching" to 62_000L,
                "found" to 37_000L, "pairing" to 37_000L, "connecting" to 23_000L)) {
            val start = 3_900_000_000L
            val attempt = RemotePairingProgress(start)
            attempt.update(phase, phase, start)
            val step = attempt.step
            attempt.update(phase, "New message", start + ms - 1L)
            assertEquals(phase, 1L, attempt.remainingMs(start + ms - 1L))
            assertFalse(attempt.expire(start + ms - 1L))
            assertTrue(attempt.expire(start + ms))
            assertFalse(attempt.expire(start + ms + 1L))
            assertFalse(attempt.update("connected", "Too late", start + ms + 1L))
            assertEquals(step, attempt.step)
            assertTrue(attempt.failed)
        }
    }

    @Test fun lateScanResultsDoNotRewindPairingOrExtendItsDeadline() {
        val attempt = RemotePairingProgress(100)
        assertTrue(attempt.update("searching", "Scan", 200))
        assertTrue(attempt.update("found", "Found", 400))
        assertTrue(attempt.update("pairing", "Confirm on TV", 800))
        for (event in listOf("preparing", "searching", "found", "not_found", "unknown")) {
            assertFalse(attempt.update(event, "Ignore", 1_000))
        }
        assertEquals("Confirm on TV", attempt.detail)
        assertEquals(36_400L, attempt.remainingMs(1_000))
        assertTrue(attempt.update("connecting", "HID", 34_000))
        assertEquals(23_000L, attempt.remainingMs(34_000))
        assertTrue(attempt.update("connected", "Ready", 35_000))
        assertEquals(0L, attempt.remainingMs(35_000))
        assertFalse(attempt.expire(80_000))
        assertTrue(attempt.connected)
    }
}
