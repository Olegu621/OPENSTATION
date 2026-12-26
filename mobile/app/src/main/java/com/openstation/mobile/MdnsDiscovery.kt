package com.openstation.mobile

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.net.wifi.WifiManager
import android.os.Handler
import android.os.Looper
import java.util.Locale

/**
 * Best-effort mDNS discovery for stations that advertise an HTTP service.
 * Manual IP entry is always available, so a network that blocks multicast
 * simply produces an empty result instead of blocking the app.
 */
class MdnsDiscovery(
    context: Context,
    private val onFound: (DiscoveredStation) -> Unit,
    private val onFinished: () -> Unit,
) {
    data class DiscoveredStation(val name: String, val host: String, val port: Int)

    private val appContext = context.applicationContext
    private val nsd = appContext.getSystemService(Context.NSD_SERVICE) as NsdManager
    private val handler = Handler(Looper.getMainLooper())
    private val lock = Any()
    private val seen = mutableSetOf<String>()
    private val resolving = mutableSetOf<String>()
    private val resolveQueue = ArrayDeque<NsdServiceInfo>()

    private var listener: NsdManager.DiscoveryListener? = null
    private var multicastLock: WifiManager.MulticastLock? = null
    private var running = false
    private var finished = false
    private var resolveActive = false

    fun start(timeoutMs: Long = 6500L) {
        synchronized(lock) {
            if (running) return
            running = true
            finished = false
            seen.clear()
            resolving.clear()
            resolveQueue.clear()
            resolveActive = false
        }
        acquireMulticastLock()

        val discoveryListener = object : NsdManager.DiscoveryListener {
            override fun onStartDiscoveryFailed(serviceType: String?, errorCode: Int) {
                handler.post { finish() }
            }

            override fun onStopDiscoveryFailed(serviceType: String?, errorCode: Int) {
                handler.post { finish() }
            }

            override fun onDiscoveryStarted(serviceType: String?) = Unit

            override fun onDiscoveryStopped(serviceType: String?) = Unit

            override fun onServiceFound(serviceInfo: NsdServiceInfo?) {
                if (serviceInfo == null) return
                val name = serviceInfo.serviceName.orEmpty()
                val key = name + "|" + serviceInfo.serviceType.orEmpty()
                var shouldKick = false
                synchronized(lock) {
                    if (!running) return
                    if (!resolving.add(key)) return
                    if (looksLikeStationName(name)) {
                        resolveQueue.addFirst(serviceInfo)
                    } else {
                        resolveQueue.addLast(serviceInfo)
                    }
                    if (!resolveActive) {
                        resolveActive = true
                        shouldKick = true
                    }
                }
                if (shouldKick) drainResolveQueue()
            }

            override fun onServiceLost(serviceInfo: NsdServiceInfo?) = Unit
        }

        synchronized(lock) {
            if (!running) {
                releaseMulticastLock()
                return
            }
            listener = discoveryListener
        }

        try {
            nsd.discoverServices(SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, discoveryListener)
        } catch (_: Exception) {
            handler.post { finish() }
            return
        }

        handler.postDelayed({ finish() }, timeoutMs)
    }

    private fun drainResolveQueue() {
        while (true) {
            val next = synchronized(lock) {
                if (!running || resolveQueue.isEmpty()) {
                    resolveActive = false
                    return
                }
                resolveQueue.removeFirst()
            }
            val started = try {
                nsd.resolveService(next, object : NsdManager.ResolveListener {
                    override fun onResolveFailed(serviceInfo: NsdServiceInfo?, errorCode: Int) {
                        drainResolveQueue()
                    }

                    override fun onServiceResolved(resolved: NsdServiceInfo?) {
                        handleResolved(resolved)
                        drainResolveQueue()
                    }
                })
                true
            } catch (_: Exception) {
                false
            }
            if (started) return
        }
    }

    private fun handleResolved(resolved: NsdServiceInfo?) {
        if (resolved == null) return
        val inet = resolved.host ?: return
        val host = inet.hostAddress ?: inet.canonicalHostName ?: return
        val port = resolved.port
        if (port !in 1..65535) return
        val rawName = resolved.serviceName.orEmpty()
        if (!looksLikeStation(rawName, port)) return
        val dedupe = "$host:$port"
        val shouldEmit = synchronized(lock) {
            running && seen.add(dedupe)
        }
        if (!shouldEmit) return
        val displayName = rawName.ifBlank { "OpenStation" }
        handler.post {
            val active = synchronized(lock) { running }
            if (active) {
                onFound(DiscoveredStation(displayName, host, port))
            }
        }
    }

    fun stop() {
        val activeListener = synchronized(lock) {
            if (!running && finished) return
            running = false
            finished = true
            resolveQueue.clear()
            resolveActive = false
            val current = listener
            listener = null
            current
        }
        handler.removeCallbacksAndMessages(null)
        activeListener?.let {
            try {
                nsd.stopServiceDiscovery(it)
            } catch (_: Exception) {
                // Discovery may already be stopped by the framework.
            }
        }
        releaseMulticastLock()
    }

    private fun finish() {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            handler.post { finish() }
            return
        }
        val alreadyFinished = synchronized(lock) { finished }
        if (alreadyFinished) return
        stop()
        onFinished()
    }

    private fun looksLikeStation(name: String, port: Int): Boolean {
        return port == 8080 || looksLikeStationName(name)
    }

    private fun looksLikeStationName(name: String): Boolean {
        val lower = name.lowercase(Locale.ROOT)
        return lower.contains("station") ||
            lower.contains("openstation") ||
            lower.contains("yandex") ||
            lower.contains("станция") ||
            lower.contains("макс") ||
            lower.contains("max") ||
            lower.contains("миди") ||
            lower.contains("midi") ||
            lower.contains("one") ||
            lower.contains("cucumber") ||
            lower.contains("tulip")
    }

    private fun acquireMulticastLock() {
        try {
            val wifi = appContext.applicationContext
                .getSystemService(Context.WIFI_SERVICE) as? WifiManager
            val acquired = wifi?.createMulticastLock("openstation-mdns")?.apply {
                setReferenceCounted(false)
                acquire()
            }
            var shouldRelease = false
            synchronized(lock) {
                if (running) {
                    multicastLock = acquired
                } else {
                    shouldRelease = true
                }
            }
            if (shouldRelease && acquired != null && acquired.isHeld) {
                acquired.release()
            }
        } catch (_: Exception) {
            synchronized(lock) { multicastLock = null }
        }
    }

    private fun releaseMulticastLock() {
        val held = synchronized(lock) {
            val current = multicastLock
            multicastLock = null
            current
        }
        try {
            held?.let {
                if (it.isHeld) it.release()
            }
        } catch (_: Exception) {
            // Ignore cleanup errors.
        }
    }

    companion object {
        private const val SERVICE_TYPE = "_http._tcp."
    }
}
