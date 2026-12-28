package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class LocalSpeechTest {
    @Test
    fun cleanSpokenTextStripsMarkdownAndLinks() {
        val cleaned = LocalSpeech.cleanSpokenText("**Привет**, посмотри [погоду](https://example.com) и `#код`!\nСейчас +5.")
        assertEquals("Привет, посмотри погоду и код! Сейчас +5.", cleaned)
    }

    @Test
    fun splitTtsChunksSplitsAtSentenceAndWordBoundaries() {
        val text = "Сегодня в Москве солнечно и около пяти градусов тепла. " +
            "Ветер слабый, осадков до вечера не ожидается. " +
            "Если пойдёте гулять, возьмите лёгкую куртку, вечером станет немного прохладнее."
        val chunks = LocalSpeech.splitTtsChunks(text, maxLen = 110)
        assertTrue(chunks.size >= 2)
        for (c in chunks) {
            assertTrue("chunk exceeds limit: ${c.length}", c.length <= 110)
            assertTrue(c.isNotBlank())
        }
        assertTrue(chunks.first().endsWith("."))
    }

    @Test
    fun splitTtsChunksHandlesEmptyAndLongToken() {
        assertTrue(LocalSpeech.splitTtsChunks("   \n\t  ").isEmpty())
        val longToken = "а".repeat(250)
        val chunks = LocalSpeech.splitTtsChunks(longToken, maxLen = 100)
        assertEquals(3, chunks.size)
        assertEquals(100, chunks[0].length)
        assertEquals(100, chunks[1].length)
        assertEquals(50, chunks[2].length)
    }

    @Test
    fun trackedPlaybackHeadRequiresRealWrittenFrames() {
        assertFalse(LocalSpeech.playbackHeadReached(0L, 0L))
        assertFalse(LocalSpeech.playbackHeadReached(999L, 1000L))
        assertTrue(LocalSpeech.playbackHeadReached(1000L, 1000L))
        assertTrue(LocalSpeech.playbackHeadReached(1001L, 1000L))
    }

    @Test
    fun parseWavPcmAcceptsValidMonoAndRejectsTruncatedOrNonPcm() {
        val pcm = byteArrayOf(1, 0, -2, 0)
        val header = java.io.ByteArrayOutputStream().apply {
            write("RIFF".toByteArray()); write(le32(36 + pcm.size)); write("WAVE".toByteArray())
            write("fmt ".toByteArray()); write(le32(16)); write(le16(1)); write(le16(1))
            write(le32(24000)); write(le32(48000)); write(le16(2)); write(le16(16))
            write("data".toByteArray()); write(le32(pcm.size))
        }.toByteArray()
        val full = header + pcm
        val parsed = LocalSpeech.parseWavPcm(full)
        assertEquals(24000, parsed?.sampleRate)
        assertEquals(1, parsed?.channels)
        assertTrue(pcm.contentEquals(parsed?.pcm))
        assertEquals(null, LocalSpeech.parseWavPcm(full.copyOf(full.size - 2)))
        assertEquals(null, LocalSpeech.parseWavPcm(ByteArray(44)))
    }

    private fun le16(v: Int) = byteArrayOf((v and 0xFF).toByte(), ((v shr 8) and 0xFF).toByte())
    private fun le32(v: Int) = byteArrayOf(
        (v and 0xFF).toByte(), ((v shr 8) and 0xFF).toByte(),
        ((v shr 16) and 0xFF).toByte(), ((v shr 24) and 0xFF).toByte()
    )

    @Test
    fun containsCyrillicDetectsRussian() {
        assertTrue(LocalSpeech.containsCyrillic("Привет, Алиса"))
        assertFalse(LocalSpeech.containsCyrillic("Hello OpenStation 123"))
    }
}
