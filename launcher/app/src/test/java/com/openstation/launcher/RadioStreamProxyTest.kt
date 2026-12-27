package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.charset.Charset

class RadioStreamProxyTest {
    @Test
    fun aacStartsOnceAfterPrimingAndHandlesShortNativeQueues() {
        val stereo = AdtsAacStreamPlayer.PcmStart(48000, 2)
        assertFalse(stereo.accept(0))
        assertFalse(stereo.accept(23996))
        assertTrue(stereo.accept(4))
        assertTrue(stereo.started)
        assertFalse(stereo.accept(4096))
        val smallQueue = AdtsAacStreamPlayer.PcmStart(44100, 1)
        assertFalse(smallQueue.accept(1024))
        assertFalse(smallQueue.accept(-6))
        assertTrue(smallQueue.accept(0))
        assertFalse(smallQueue.accept(0))
    }

    @Test
    fun parsesIcyStreamTitleAndSplitsArtistTrack() {
        val raw = "StreamTitle='Depeche Mode - Enjoy the Silence';StreamUrl='https://example.org';"
        val parsed = RadioStreamProxy.parseIcyStreamTitle(raw)
        assertEquals("Depeche Mode - Enjoy the Silence", parsed)
        val (artist, title) = RadioStreamProxy.splitArtistAndTitle(parsed, "Наше Радио")
        assertEquals("Depeche Mode", artist)
        assertEquals("Enjoy the Silence", title)
    }

    @Test
    fun parsesCp1251IcyBytesCleanly() {
        val cp1251 = "StreamTitle='Кино — Группа крови';".toByteArray(Charset.forName("windows-1251"))
        val decoded = RadioStreamProxy.decodeIcyText(cp1251, cp1251.size)
        val title = RadioStreamProxy.parseIcyStreamTitle(decoded)
        assertEquals("Кино — Группа крови", title)
        val (artist, track) = RadioStreamProxy.splitArtistAndTitle(title, "Наше Радио")
        assertEquals("Кино", artist)
        assertEquals("Группа крови", track)
    }

    @Test
    fun extractsUrlsFromPlsAndM3uWhileLeavingHlsIntact() {
        val pls = "[playlist]\nNumberOfEntries=1\nFile1=https://stream.example.org/live.aac\nTitle1=Live"
        assertEquals(
            "https://stream.example.org/live.aac",
            RadioStreamProxy.extractStreamUrlFromPlaylist(pls, "https://example.org/listen.pls")
        )

        val m3u = "#EXTM3U\n#EXTINF:-1,Station\n/audio/main.mp3\n"
        assertEquals(
            "https://example.org/audio/main.mp3",
            RadioStreamProxy.extractStreamUrlFromPlaylist(m3u, "https://example.org/live.m3u")
        )

        val hls = "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=128000\nchunklist.m3u8"
        assertTrue(RadioStreamProxy.isHlsContent(hls))
        assertNull(RadioStreamProxy.extractStreamUrlFromPlaylist(hls, "https://example.org/playlist.m3u8"))
        assertTrue(RadioStreamProxy.isHlsUrl("https://example.org/20/playlist.m3u8?token=1"))
        assertFalse(RadioStreamProxy.isHlsUrl("https://example.org/stream.mp3"))
        assertTrue(RadioStreamProxy.isAacStream("https://example.org/rr_main96.aacp", ""))
        assertTrue(RadioStreamProxy.isAacStream("https://example.org/live", "audio/aacp; charset=utf-8"))
        assertFalse(RadioStreamProxy.isAacStream("https://example.org/live.mp3", "audio/mpeg"))
    }

    @Test
    fun keepsProtectedAacFrameWhenTheReadEndsInsideTheCrc() {
        // The ICY block or HTTP read ends after the fixed header or the first CRC byte.
        // A null result here would advance the player's sync scan past this frame.
        val protectedHeader = byteArrayOf(-1, -16, 0x50, -128, 0x10, 0x1f, -4, 0x12, 0x34)
        val stream = ByteArray(128) + protectedHeader
        assertNull(AdtsAacStreamPlayer.parseAdtsHeader(stream, 128, 6))
        for (available in 7..9) {
            val chunk = stream.copyOf(128 + available)
            val header = checkNotNull(AdtsAacStreamPlayer.parseAdtsHeader(chunk, 128, available))
            assertEquals(9, header.headerSize)
            assertEquals(128, header.frameLength)
        }
        val noPayload = protectedHeader.copyOf().apply { this[4] = 1; this[5] = 0x3f }
        assertNull(AdtsAacStreamPlayer.parseAdtsHeader(noPayload, 0, noPayload.size))
    }

    @Test
    fun keepsPcmTailAcrossShortAndZeroLengthAudioWrites() {
        val pcm = ByteBuffer.allocateDirect(12).apply {
            put(ByteArray(12) { it.toByte() })
            flip()
            position(2)
            limit(10)
        }
        val offsets = mutableListOf<Int>()
        val chunks = listOf(4, 0, 2, 2).iterator()
        AdtsAacStreamPlayer.writePcmFully(pcm, { false }) { buffer ->
            offsets += buffer.position()
            val n = chunks.next()
            buffer.position(buffer.position() + n)
            n
        }
        assertEquals(listOf(2, 6, 6, 8), offsets)
        assertEquals(10, pcm.position())
    }

    @Test
    fun stopWhileWritingReleasesTheCodecWithoutRetrying() {
        var stopped = false
        var writes = 0
        AdtsAacStreamPlayer.writePcmFully(ByteBuffer.allocate(16), { stopped }) {
            writes++
            stopped = true
            -3
        }
        assertEquals(1, writes)
    }

    @Test(expected = IllegalStateException::class)
    fun playbackErrorsReachRadioReconnectInsteadOfDroppingPcm() {
        AdtsAacStreamPlayer.writePcmFully(ByteBuffer.allocate(16), { false }) { -6 }
    }

    @Test
    fun parsesAdtsAacHeaderAndBuildsAudioSpecificConfig() {
        // Construct a valid 7-byte ADTS AAC-LC 44.1kHz stereo header, frameLen=128 (0x080)
        // Byte0: 0xFF, Byte1: 0xF1 (MPEG-4, layer 0, no CRC)
        // profileMinus1=1 (LC -> bits 7..6 = 01), freqIdx=4 (44100 -> bits 5..2 = 0100), chanCfg=2 -> Byte2 = 01010000 = 0x50
        // chanCfg=2 in bits 7..6 = 10 -> Byte3 = 0x80 | (frameLen >> 11) = 0x80
        // frameLen=128 = 0x080 -> Byte4 = (0x080 >> 3) = 0x10, Byte5 = ((0x080 & 7) << 5) | 0x1F = 0x1F, Byte6 = 0xFC
        val adts = byteArrayOf(
            0xFF.toByte(),
            0xF1.toByte(),
            0x50.toByte(),
            0x80.toByte(),
            0x10.toByte(),
            0x1F.toByte(),
            0xFC.toByte()
        )
        val hdr = AdtsAacStreamPlayer.parseAdtsHeader(adts, 0, adts.size)!!
        assertEquals(1, hdr.profileMinus1)
        assertEquals(4, hdr.freqIdx)
        assertEquals(44100, hdr.sampleRate)
        assertEquals(2, hdr.channelCount)
        assertEquals(7, hdr.headerSize)
        assertEquals(128, hdr.frameLength)

        val csd = AdtsAacStreamPlayer.buildAudioSpecificConfig(hdr.profileMinus1, hdr.freqIdx, hdr.channelCount)
        // AOT=2 (00010), freqIdx=4 (0100), ch=2 (0010) -> 00010_0100_0010_000 = 0x1210
        assertEquals(0x12.toByte(), csd[0])
        assertEquals(0x10.toByte(), csd[1])
    }

    @Test
    fun rewritesHlsPlaylistUrisThroughLoopbackProxyAndDescribesFailures() {
        val m3u8 = """
            #EXTM3U
            #EXT-X-VERSION:3
            #EXT-X-KEY:METHOD=AES-128,URI="keys/enc.key"
            #EXT-X-MAP:URI="https://cdn.example.org/init.mp4"
            #EXTINF:4.0,
            seg001.ts
            #EXTINF:4.0,
            https://edge.example.org/live/seg002.ts?a=1
        """.trimIndent()
        val out = RadioStreamProxy.rewriteHlsPlaylist(
            body = m3u8,
            baseUrl = "https://cdn.example.org/radio/index.m3u8",
            localBaseUrl = "http://127.0.0.1:45678/hls/tok1"
        )
        assertTrue(out.contains("""#EXT-X-KEY:METHOD=AES-128,URI="http://127.0.0.1:45678/hls/tok1?u=https%3A%2F%2Fcdn.example.org%2Fradio%2Fkeys%2Fenc.key""""))
        assertTrue(out.contains("""#EXT-X-MAP:URI="http://127.0.0.1:45678/hls/tok1?u=https%3A%2F%2Fcdn.example.org%2Finit.mp4""""))
        assertTrue(out.contains("http://127.0.0.1:45678/hls/tok1?u=https%3A%2F%2Fcdn.example.org%2Fradio%2Fseg001.ts"))
        assertTrue(out.contains("http://127.0.0.1:45678/hls/tok1?u=https%3A%2F%2Fedge.example.org%2Flive%2Fseg002.ts%3Fa%3D1"))
        assertTrue(out.contains("#EXTM3U"))

        val msg = RadioStreamProxy.describeFailure("https://radio.example/live", 403, null)
        assertTrue(msg.contains("HTTP 403"))
        assertTrue(msg.contains("https://radio.example/live"))
        val tlsMsg = RadioStreamProxy.describeFailure(
            "https://radio.example/live",
            0,
            javax.net.ssl.SSLHandshakeException("Trust anchor for certification path not found")
        )
        assertTrue(tlsMsg.contains("SSLHandshakeException"))
        assertTrue(tlsMsg.contains("Trust anchor"))
    }
}
