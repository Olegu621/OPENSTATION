package com.openstation.mobile

import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.net.ConnectException
import java.net.HttpURLConnection
import java.net.SocketTimeoutException
import java.net.URL
import java.net.UnknownHostException
import javax.net.ssl.SSLException

data class StationInfo(
    val address: StationAddress,
    val device: String,
    val edition: String = "",
    val platform: String = "",
    val isBeta: Boolean = false,
    val firmware: String,
    val hostname: String,
    val ip: String,
    val hasAndroid: Boolean = true,
    val hasHdmi: Boolean = true,
    val hasLedMatrix: Boolean = true,
    val hasZigbee: Boolean = true,
    val hasRotaryVolume: Boolean = false,
) {
    val displayName: String
        get() = edition.ifBlank { device.ifBlank { "OpenStation" } }
}

class ProbeException(
    val kind: Kind,
    val httpCode: Int = 0,
    val technical: String? = null,
    cause: Throwable? = null,
) : Exception(kind.name, cause) {
    enum class Kind {
        EMPTY,
        INVALID,
        TIMEOUT,
        REFUSED,
        UNKNOWN_HOST,
        SSL,
        HTTP,
        UNAUTHORIZED,
        NOT_OPENSTATION,
        IO,
    }
}

/**
 * Probes a station before opening the WebView. The probe is intentionally
 * tolerant: newer/older OpenStation builds may not expose every /api/status
 * field, so a readable panel at "/" is accepted as a fallback.
 */
object StationProbe {
    private val USER_AGENT = "OpenStationMobile/${BuildConfig.VERSION_NAME} (Android)"
    private const val MAX_BODY_BYTES = 512 * 1024

    fun probe(address: StationAddress): StationInfo {
        val base = address.baseUrl

        val status = get("$base/api/status", connectMs = 4000, readMs = 6000)
        if (status.code == 401 || status.code == 403) {
            throw ProbeException(ProbeException.Kind.UNAUTHORIZED, status.code)
        }

        if (status.code == 200) {
            val json = try {
                JSONObject(status.body)
            } catch (_: Exception) {
                null
            }
            if (json != null) {
                val looksLikeStatus = json.has("firmwareVersion") ||
                    json.has("device") ||
                    json.has("config") ||
                    json.has("audio") ||
                    json.has("music") ||
                    json.has("assistant")
                if (looksLikeStatus) {
                    val rawDev = json.optString("device").trim()
                    val rawEd = json.optString("edition").trim()
                    val rawHost = json.optString("hostname").trim()
                    val plat = json.optString("platform").trim().lowercase().ifBlank {
                        BluetoothRpcFraming.inferStationPlatform("$rawEd $rawDev $rawHost").ifBlank {
                            if (!json.optBoolean("hasAndroid", true)) "midi" else "max"
                        }
                    }
                    val edition = rawEd.ifBlank {
                        when (plat) {
                            "midi" -> "OpenStation Midi"
                            "one" -> "OpenStation One"
                            "max" -> "OpenStation Max"
                            else -> ""
                        }
                    }
                    val hasAndroid = json.optBoolean("hasAndroid", plat != "midi")
                    return StationInfo(
                        address = address,
                        device = rawDev,
                        edition = edition,
                        platform = plat,
                        isBeta = json.optBoolean("isBeta", plat == "midi" || plat == "one"),
                        firmware = json.optString("firmwareVersion").trim(),
                        hostname = rawHost,
                        ip = json.optString("ip").trim(),
                        hasAndroid = hasAndroid,
                        hasHdmi = json.optBoolean("hasHdmi", hasAndroid),
                        hasLedMatrix = json.optBoolean("hasLedMatrix", plat == "max"),
                        hasZigbee = json.optBoolean("hasZigbee", plat != "one"),
                        hasRotaryVolume = json.optBoolean("hasRotaryVolume", plat == "one"),
                    )
                }
            }
        }

        // Older/alternative builds may not expose /api/status. If the root
        // page is an OpenStation panel, allow the WebView to handle the rest.
        val root = get("$base/", connectMs = 4000, readMs = 7000)
        if (root.code in 200..399) {
            val body = root.body.lowercase()
            if (body.contains("openstation") || body.contains("station-max") ||
                body.contains("station-midi") || body.contains("station-one")
            ) {
                val plat = BluetoothRpcFraming.inferStationPlatform(body)
                val edition = when (plat) {
                    "midi" -> "OpenStation Midi"
                    "one" -> "OpenStation One"
                    "max" -> "OpenStation Max"
                    else -> "OpenStation"
                }
                return StationInfo(
                    address = address,
                    device = edition,
                    edition = edition,
                    platform = plat,
                    isBeta = plat == "midi" || plat == "one",
                    firmware = "",
                    hostname = "",
                    ip = "",
                )
            }
            throw ProbeException(ProbeException.Kind.NOT_OPENSTATION, root.code)
        }

        throw ProbeException(ProbeException.Kind.HTTP, status.code)
    }

    private data class HttpResult(val code: Int, val body: String)

    private fun get(url: String, connectMs: Int, readMs: Int): HttpResult {
        val connection = (URL(url).openConnection() as HttpURLConnection).apply {
            requestMethod = "GET"
            connectTimeout = connectMs
            readTimeout = readMs
            instanceFollowRedirects = true
            useCaches = false
            setRequestProperty("Accept", "application/json, text/html;q=0.9, */*;q=0.8")
            setRequestProperty("User-Agent", USER_AGENT)
            setRequestProperty("Connection", "close")
        }

        try {
            val code = connection.responseCode
            val stream: InputStream? = if (code in 200..299) {
                connection.inputStream
            } else {
                connection.errorStream
            }
            val body = stream?.use { readLimited(it) } ?: ""
            return HttpResult(code, body)
        } catch (e: SocketTimeoutException) {
            throw ProbeException(ProbeException.Kind.TIMEOUT, technical = e.message, cause = e)
        } catch (e: ConnectException) {
            throw ProbeException(ProbeException.Kind.REFUSED, technical = e.message, cause = e)
        } catch (e: UnknownHostException) {
            throw ProbeException(ProbeException.Kind.UNKNOWN_HOST, technical = e.message, cause = e)
        } catch (e: SSLException) {
            throw ProbeException(ProbeException.Kind.SSL, technical = e.message, cause = e)
        } catch (e: ProbeException) {
            throw e
        } catch (e: Exception) {
            throw ProbeException(ProbeException.Kind.IO, technical = e.message, cause = e)
        } finally {
            connection.disconnect()
        }
    }

    private fun readLimited(input: InputStream): String {
        val output = ByteArrayOutputStream()
        val buffer = ByteArray(8192)
        var total = 0
        while (total < MAX_BODY_BYTES) {
            val read = input.read(buffer)
            if (read <= 0) break
            val allowed = minOf(read, MAX_BODY_BYTES - total)
            output.write(buffer, 0, allowed)
            total += allowed
        }
        return output.toString("UTF-8")
    }
}
