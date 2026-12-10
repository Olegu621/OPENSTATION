package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class MarketCatalogTest {

    private class JsonParser(private val s: String) {
        private var pos = 0

        fun parseValue(): Any? {
            skipWs()
            if (pos >= s.length) error("Unexpected EOF at $pos")
            return when (val ch = s[pos]) {
                '{' -> parseObj()
                '[' -> parseArr()
                '"' -> parseString()
                't', 'f' -> parseBool()
                'n' -> { pos += 4; null }
                '-', in '0'..'9' -> parseNumber()
                else -> error("Unexpected char '$ch' at $pos")
            }
        }

        private fun skipWs() {
            while (pos < s.length && s[pos].isWhitespace()) pos++
        }

        private fun parseObj(): Map<String, Any?> {
            val out = LinkedHashMap<String, Any?>()
            pos++ // {
            skipWs()
            if (pos < s.length && s[pos] == '}') { pos++; return out }
            while (pos < s.length) {
                skipWs()
                val key = parseString()
                skipWs()
                require(pos < s.length && s[pos] == ':') { "Expected ':' at $pos" }
                pos++
                out[key] = parseValue()
                skipWs()
                if (pos < s.length && s[pos] == ',') { pos++; continue }
                if (pos < s.length && s[pos] == '}') { pos++; break }
                error("Expected ',' or '}' at $pos")
            }
            return out
        }

        private fun parseArr(): List<Any?> {
            val out = ArrayList<Any?>()
            pos++ // [
            skipWs()
            if (pos < s.length && s[pos] == ']') { pos++; return out }
            while (pos < s.length) {
                out.add(parseValue())
                skipWs()
                if (pos < s.length && s[pos] == ',') { pos++; continue }
                if (pos < s.length && s[pos] == ']') { pos++; break }
                error("Expected ',' or ']' at $pos")
            }
            return out
        }

        private fun parseString(): String {
            require(s[pos] == '"') { "Expected '\"' at $pos" }
            pos++
            val sb = StringBuilder()
            while (pos < s.length) {
                val c = s[pos++]
                if (c == '"') return sb.toString()
                if (c == '\\') {
                    val esc = s[pos++]
                    when (esc) {
                        '"', '\\', '/' -> sb.append(esc)
                        'b' -> sb.append('\b')
                        'f' -> sb.append('\u000C')
                        'n' -> sb.append('\n')
                        'r' -> sb.append('\r')
                        't' -> sb.append('\t')
                        'u' -> {
                            val code = s.substring(pos, pos + 4).toInt(16)
                            sb.append(code.toChar())
                            pos += 4
                        }
                        else -> sb.append(esc)
                    }
                } else {
                    sb.append(c)
                }
            }
            error("Unterminated string")
        }

        private fun parseBool(): Boolean {
            return if (s.startsWith("true", pos)) { pos += 4; true }
            else { pos += 5; false }
        }

        private fun parseNumber(): Number {
            val start = pos
            while (pos < s.length && s[pos] in "-+0123456789.eE") pos++
            val numStr = s.substring(start, pos)
            return if ('.' in numStr || 'e' in numStr || 'E' in numStr) numStr.toDouble() else numStr.toLong()
        }
    }

    @Suppress("UNCHECKED_CAST")
    @Test
    fun bundledCatalogIsValidAndContainsVpnKinoTrendAndFreezeYou() {
        val candidates = listOf(
            File("src/main/assets/market_catalog.json"),
            File("app/src/main/assets/market_catalog.json")
        )
        val file = candidates.firstOrNull { it.isFile }
            ?: error("market_catalog.json not found in ${File(".").absolutePath}")

        val root = JsonParser(file.readText(Charsets.UTF_8)).parseValue() as Map<String, Any?>
        assertEquals(1L, (root["schema"] as Number).toLong())
        val apps = root["apps"] as List<Map<String, Any?>>
        assertTrue("Expected at least 50 apps in catalog", apps.size >= 50)

        val ids = HashSet<String>()
        val pkgs = HashSet<String>()
        val categories = HashSet<String>()
        val hexRe = Regex("^[0-9a-f]{64}$")

        for (a in apps) {
            val id = a["id"] as String
            val pkg = a["package"] as String
            val sha = (a["sha256"] as String).lowercase()
            val minSdk = (a["minSdk"] as Number).toInt()
            val sizeBytes = (a["sizeBytes"] as Number).toLong()
            val cat = a["category"] as String

            assertTrue("Duplicate catalog id: $id", ids.add(id))
            assertTrue("Duplicate catalog package: $pkg", pkgs.add(pkg))
            assertTrue("Invalid sha256 for $id: $sha", hexRe.matches(sha))
            assertTrue("Incompatible minSdk=$minSdk for $id on Android 9 (SDK 28)", minSdk in 1..28)
            assertTrue("Positive size required for $id", sizeBytes > 0L)
            assertTrue((a["downloadUrl"] as String).startsWith("https://"))
            assertTrue((a["iconUrl"] as String).startsWith("https://"))
            categories.add(cat)
        }

        assertTrue(categories.contains("VPN и сеть"))
        assertTrue(categories.contains("Кинотеатры"))
        assertTrue(categories.contains("Утилиты"))
        listOf(
            "amnezia_vpn",
            "amnezia_wg",
            "wireguard",
            "v2rayng",
            "hiddify",
            "nekobox",
            "byebyedpi",
            "openvpn",
            "kinotrend",
            "freezeyou",
            "artemis"
        ).forEach { expectedId ->
            assertTrue("Missing expected catalog entry: $expectedId", ids.contains(expectedId))
        }
    }
}
