package com.openstation.mobile

import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.InputStream
import java.io.OutputStream
import java.util.Locale
import java.util.UUID
import java.util.zip.GZIPInputStream
import java.util.zip.GZIPOutputStream

/**
 * Shared wire framing & device-name matching for OpenStation Bluetooth remote control.
 * Kept pure JVM Kotlin (zero Android imports) so all framing & discovery filters are JUnit-tested.
 */
object BluetoothRpcFraming {
    val SERVICE_UUID: UUID = UUID.fromString("f057a710-0001-4000-8000-00805f9b34fb")
    val CHAR_REQ_UUID: UUID = UUID.fromString("f057a710-0002-4000-8000-00805f9b34fb")
    val CHAR_RESP_UUID: UUID = UUID.fromString("f057a710-0003-4000-8000-00805f9b34fb")
    val CCCD_UUID: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    val RFCOMM_UUID: UUID = UUID.fromString("f057a710-0004-4000-8000-00805f9b34fb")
    const val RFCOMM_SERVICE_NAME = "OpenStationRemote"

    const val FLAG_FIRST = 0x80
    const val FLAG_LAST = 0x40
    const val FLAG_GZIP = 0x20

    const val MAX_MESSAGE_BYTES = 2 * 1024 * 1024
    private const val GZIP_THRESHOLD_BYTES = 180
    private const val RFCOMM_MAGIC_0: Byte = 0x4F // 'O'
    private const val RFCOMM_MAGIC_1: Byte = 0x53 // 'S'
    private const val RFCOMM_VERSION: Byte = 0x01

    /** Matches OpenStation Max / Midi / One and freshly-flashed stock Yandex station adapter names. */
    fun isStationBluetoothName(rawName: String?): Boolean {
        val n = rawName?.trim()?.lowercase(Locale.US).orEmpty()
        if (n.isEmpty()) return false
        if (n.contains("remote") || n.contains("пульт")) return false
        return n.startsWith("openstation") ||
            n.startsWith("open-station") ||
            n.startsWith("yandex.max") ||
            n.startsWith("yandex.midi") ||
            n.startsWith("yandex.station") ||
            n.startsWith("station-max") ||
            n.startsWith("station-midi") ||
            n.startsWith("station-one") ||
            n.startsWith("yndx-0001") ||
            n.startsWith("yndx-0008") ||
            n.startsWith("yndx-00051") ||
            n.startsWith("yndx-00054")
    }

    /** Infers station platform ("max", "midi", "one") from edition/device/hostname/BT name. */
    fun inferStationPlatform(raw: String?): String {
        val n = raw?.trim()?.lowercase(Locale.ROOT).orEmpty()
        if (n.isEmpty()) return ""
        return when {
            n.contains("midi") || n.contains("миди") || n.contains("cucumber") || n.contains("00054") -> "midi"
            n.contains("openstation one") || n.contains("station-one") || n.contains("tulip") ||
                n.contains("yndx-0001") || n.contains("станция 1") || n == "yandexstation" -> "one"
            n.contains("max") || n.contains("макс") || n.contains("yandexstation_2") ||
                n.contains("0008") || n.contains("00051") -> "max"
            else -> ""
        }
    }

    fun compressIfBeneficial(utf8: ByteArray): Pair<ByteArray, Boolean> {
        if (utf8.size < GZIP_THRESHOLD_BYTES) return utf8 to false
        val bos = ByteArrayOutputStream(utf8.size / 2 + 64)
        GZIPOutputStream(bos).use { it.write(utf8) }
        val gz = bos.toByteArray()
        return if (gz.size + 16 < utf8.size) gz to true else utf8 to false
    }

    fun decompressBounded(data: ByteArray, isGzip: Boolean): ByteArray {
        if (!isGzip) {
            require(data.size <= MAX_MESSAGE_BYTES) { "Payload exceeds limit: ${data.size}" }
            return data
        }
        val out = ByteArrayOutputStream(minOf(MAX_MESSAGE_BYTES, maxOf(256, data.size * 3)))
        val buf = ByteArray(8192)
        var total = 0
        GZIPInputStream(ByteArrayInputStream(data)).use { gis ->
            while (true) {
                val n = gis.read(buf)
                if (n < 0) break
                total += n
                if (total > MAX_MESSAGE_BYTES) {
                    throw IllegalArgumentException("Decompressed payload exceeds $MAX_MESSAGE_BYTES bytes")
                }
                out.write(buf, 0, n)
            }
        }
        return out.toByteArray()
    }

    fun encodeBleChunks(
        text: String,
        msgId: Int,
        maxChunkBytes: Int,
    ): List<ByteArray> {
        val cap = maxChunkBytes.coerceIn(20, 512)
        val raw = text.toByteArray(Charsets.UTF_8)
        require(raw.size <= MAX_MESSAGE_BYTES) { "Message too large: ${raw.size}" }
        val (payload, gzipped) = compressIfBeneficial(raw)
        val total = payload.size

        val chunks = ArrayList<ByteArray>()
        var offset = 0
        var seq = 0
        while (offset < total || seq == 0) {
            require(seq <= 0xFFFF) { "BLE chunk count exceeds uint16 limit" }
            val isFirst = (seq == 0)
            val headerLen = if (isFirst) 8 else 4
            val bodyTake = minOf(cap - headerLen, total - offset).coerceAtLeast(0)
            val isLast = (offset + bodyTake >= total)

            var flags = 0
            if (isFirst) flags = flags or FLAG_FIRST
            if (isLast) flags = flags or FLAG_LAST
            if (gzipped) flags = flags or FLAG_GZIP

            val frame = ByteArray(headerLen + bodyTake)
            frame[0] = flags.toByte()
            frame[1] = (msgId and 0xFF).toByte()
            frame[2] = ((seq ushr 8) and 0xFF).toByte()
            frame[3] = (seq and 0xFF).toByte()
            if (isFirst) {
                frame[4] = ((total ushr 24) and 0xFF).toByte()
                frame[5] = ((total ushr 16) and 0xFF).toByte()
                frame[6] = ((total ushr 8) and 0xFF).toByte()
                frame[7] = (total and 0xFF).toByte()
            }
            if (bodyTake > 0) {
                System.arraycopy(payload, offset, frame, headerLen, bodyTake)
            }
            chunks.add(frame)
            offset += bodyTake
            seq++
            if (isLast) break
        }
        return chunks
    }

    class BleChunkAssembler {
        private var currentMsgId = -1
        private var expectedSeq = 0
        private var expectedTotal = 0
        private var isGzip = false
        private var buffer: ByteArray? = null
        private var written = 0

        @Synchronized
        fun reset() {
            currentMsgId = -1
            expectedSeq = 0
            expectedTotal = 0
            isGzip = false
            buffer = null
            written = 0
        }

        @Synchronized
        fun feed(chunk: ByteArray): String? {
            if (chunk.size < 4) {
                reset()
                return null
            }
            val flags = chunk[0].toInt() and 0xFF
            val msgId = chunk[1].toInt() and 0xFF
            val seq = ((chunk[2].toInt() and 0xFF) shl 8) or (chunk[3].toInt() and 0xFF)
            val isFirst = (flags and FLAG_FIRST) != 0
            val isLast = (flags and FLAG_LAST) != 0
            val gz = (flags and FLAG_GZIP) != 0

            if (isFirst) {
                if (chunk.size < 8 || seq != 0) {
                    reset()
                    return null
                }
                val total = ((chunk[4].toInt() and 0xFF) shl 24) or
                    ((chunk[5].toInt() and 0xFF) shl 16) or
                    ((chunk[6].toInt() and 0xFF) shl 8) or
                    (chunk[7].toInt() and 0xFF)
                if (total < 0 || total > MAX_MESSAGE_BYTES) {
                    reset()
                    return null
                }
                currentMsgId = msgId
                expectedSeq = 1
                expectedTotal = total
                isGzip = gz
                buffer = ByteArray(total)
                written = 0
                val bodyLen = chunk.size - 8
                if (bodyLen > total) {
                    reset()
                    return null
                }
                if (bodyLen > 0) {
                    System.arraycopy(chunk, 8, buffer!!, 0, bodyLen)
                    written = bodyLen
                }
            } else {
                val buf = buffer
                if (buf == null || msgId != currentMsgId || seq != expectedSeq || gz != isGzip) {
                    reset()
                    return null
                }
                val bodyLen = chunk.size - 4
                if (written + bodyLen > expectedTotal) {
                    reset()
                    return null
                }
                if (bodyLen > 0) {
                    System.arraycopy(chunk, 4, buf, written, bodyLen)
                    written += bodyLen
                }
                expectedSeq++
            }

            if (isLast) {
                val buf = buffer
                val complete = buf != null && written == expectedTotal
                val gzFlag = isGzip
                reset()
                if (!complete || buf == null) return null
                val utf8 = decompressBounded(buf, gzFlag)
                return String(utf8, Charsets.UTF_8)
            }
            return null
        }
    }

    fun writeRfcommFrame(out: OutputStream, text: String) {
        val raw = text.toByteArray(Charsets.UTF_8)
        require(raw.size <= MAX_MESSAGE_BYTES) { "RFCOMM message too large: ${raw.size}" }
        val (payload, gzipped) = compressIfBeneficial(raw)
        val len = payload.size
        val hdr = ByteArray(8)
        hdr[0] = RFCOMM_MAGIC_0
        hdr[1] = RFCOMM_MAGIC_1
        hdr[2] = (if (gzipped) FLAG_GZIP else 0).toByte()
        hdr[3] = RFCOMM_VERSION
        hdr[4] = ((len ushr 24) and 0xFF).toByte()
        hdr[5] = ((len ushr 16) and 0xFF).toByte()
        hdr[6] = ((len ushr 8) and 0xFF).toByte()
        hdr[7] = (len and 0xFF).toByte()
        synchronized(out) {
            out.write(hdr)
            if (len > 0) out.write(payload)
            out.flush()
        }
    }

    fun readRfcommFrame(input: InputStream): String? {
        val hdr = ByteArray(8)
        val first = input.read()
        if (first < 0) return null
        hdr[0] = first.toByte()
        readExact(input, hdr, 1, 7)
        if (hdr[0] != RFCOMM_MAGIC_0 || hdr[1] != RFCOMM_MAGIC_1) {
            throw IllegalArgumentException("Invalid RFCOMM frame magic")
        }
        val flags = hdr[2].toInt() and 0xFF
        require(hdr[3] == RFCOMM_VERSION) { "Unsupported RFCOMM frame version" }
        require(flags == 0 || flags == FLAG_GZIP) { "Unsupported RFCOMM frame flags" }
        val len = ((hdr[4].toInt() and 0xFF) shl 24) or
            ((hdr[5].toInt() and 0xFF) shl 16) or
            ((hdr[6].toInt() and 0xFF) shl 8) or
            (hdr[7].toInt() and 0xFF)
        if (len < 0 || len > MAX_MESSAGE_BYTES) {
            throw IllegalArgumentException("Invalid RFCOMM frame length: $len")
        }
        val payload = ByteArray(len)
        if (len > 0) readExact(input, payload, 0, len)
        val utf8 = decompressBounded(payload, (flags and FLAG_GZIP) != 0)
        return String(utf8, Charsets.UTF_8)
    }

    private fun readExact(input: InputStream, dst: ByteArray, offset: Int, len: Int) {
        var off = offset
        var rem = len
        while (rem > 0) {
            val n = input.read(dst, off, rem)
            if (n < 0) throw EOFException("Unexpected EOF on RFCOMM stream")
            off += n
            rem -= n
        }
    }
}
