package com.openstation.mobile

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.assertThrows
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream

class BluetoothRpcFramingMobileTest {
    @Test fun truncatedChunkInvalidatesPendingMessage() {
        val assembler = BluetoothRpcFraming.BleChunkAssembler()
        val payload = "0123456789012345"
        val chunks = BluetoothRpcFraming.encodeBleChunks(payload, 2, 20)
        assertNull(assembler.feed(chunks.first()))
        assertNull(assembler.feed(byteArrayOf(1, 2, 3)))
        assertNull(assembler.feed(chunks.last()))
        assertNull(assembler.feed(chunks.first()))
        assertEquals(payload, assembler.feed(chunks.last()))
    }

    @Test fun rejectsChangedCompressionFlag() {
        val assembler = BluetoothRpcFraming.BleChunkAssembler()
        val chunks = BluetoothRpcFraming.encodeBleChunks("0123456789012345", 2, 20)
        assertNull(assembler.feed(chunks.first()))
        val last = chunks.last()
        last[0] = (last[0].toInt() xor BluetoothRpcFraming.FLAG_GZIP).toByte()
        assertNull(assembler.feed(last))
    }

    @Test fun rejectsUnsupportedRfcommVersion() {
        val out = ByteArrayOutputStream()
        BluetoothRpcFraming.writeRfcommFrame(out, "payload")
        val bad = out.toByteArray().apply { this[3] = 2 }
        assertThrows(IllegalArgumentException::class.java) {
            BluetoothRpcFraming.readRfcommFrame(ByteArrayInputStream(bad))
        }
    }

    @Test fun rejectsUnknownRfcommFlag() {
        val out = ByteArrayOutputStream()
        BluetoothRpcFraming.writeRfcommFrame(out, "payload")
        val bad = out.toByteArray().apply { this[2] = 1 }
        assertThrows(IllegalArgumentException::class.java) {
            BluetoothRpcFraming.readRfcommFrame(ByteArrayInputStream(bad))
        }
    }

    @Test
    fun matchesOpenStationAndFreshYandexMaxNamesWithoutMatchingBleRemotes() {
        assertTrue(BluetoothRpcFraming.isStationBluetoothName("OpenStation Max"))
        assertTrue(BluetoothRpcFraming.isStationBluetoothName("OpenStation Max (0ZFNDK)"))
        assertTrue(BluetoothRpcFraming.isStationBluetoothName("OpenStation Midi"))
        assertTrue(BluetoothRpcFraming.isStationBluetoothName("OpenStation One (1A2B3C)"))
        assertTrue(BluetoothRpcFraming.isStationBluetoothName("Yandex.Max-0ZFNDK"))
        assertTrue(BluetoothRpcFraming.isStationBluetoothName("Yandex.Station-0001"))
        assertTrue(BluetoothRpcFraming.isStationBluetoothName("Yandex.Station.Max"))
        assertTrue(BluetoothRpcFraming.isStationBluetoothName("station-one"))
        assertTrue(BluetoothRpcFraming.isStationBluetoothName("station-midi"))
        assertEquals("max", BluetoothRpcFraming.inferStationPlatform("OpenStation Max (0ZFNDK)"))
        assertEquals("midi", BluetoothRpcFraming.inferStationPlatform("OpenStation Midi / cucumber"))
        assertEquals("one", BluetoothRpcFraming.inferStationPlatform("OpenStation One (tulip-d1)"))
        assertFalse(BluetoothRpcFraming.isStationBluetoothName("Yandex Remote 2"))
        assertFalse(BluetoothRpcFraming.isStationBluetoothName("Galaxy S24"))
        assertFalse(BluetoothRpcFraming.isStationBluetoothName(""))
    }

    @Test
    fun bleAndRfcommFramingRoundTripLargeStatusAndWifiPayloads() {
        val payload = buildString {
            append("""{"id":99,"s":200,"ct":"application/json","b":""")
            append('"')
            repeat(500) { i ->
                append("WiFi_Сеть_${i}_OpenStation_Bluetooth_2.4GHz_5GHz_")
            }
            append(""""}""")
        }

        val assembler = BluetoothRpcFraming.BleChunkAssembler()
        val chunks = BluetoothRpcFraming.encodeBleChunks(payload, msgId = 19, maxChunkBytes = 509)
        assertTrue(chunks.size < 12)
        var assembled: String? = null
        for (c in chunks) assembled = assembler.feed(c)
        assertEquals(payload, assembled)

        val bos = ByteArrayOutputStream()
        BluetoothRpcFraming.writeRfcommFrame(bos, payload)
        val bis = ByteArrayInputStream(bos.toByteArray())
        assertEquals(payload, BluetoothRpcFraming.readRfcommFrame(bis))
        assertNull(BluetoothRpcFraming.readRfcommFrame(bis))
    }
}
