package com.openstation.launcher

import android.content.Context
import android.os.Build
import android.util.Log
import java.io.BufferedInputStream
import java.io.File
import java.io.FileInputStream
import java.net.HttpURLConnection
import java.security.KeyStore
import java.security.SecureRandom
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import javax.net.ssl.HttpsURLConnection
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocketFactory
import javax.net.ssl.TrustManagerFactory

/**
 * Installs an updated CA bundle (Android system roots + /data/local/openstation/cacert.pem +
 * bundled res/raw/fallback_ca_roots.pem incl. ISRG Root X1/X2, GTS R1..R4, DigiCert G2/G3, GlobalSign)
 * on Android 6.0 / 7.x (SDK <= 25), keeping strict TLS certificate verification enabled.
 */
internal object ModernTlsCompat {
    private const val TAG = "ModernTlsCompat"
    private val lock = Any()

    @Volatile
    private var installedFactory: SSLSocketFactory? = null
    @Volatile
    private var loadedWithContext = false

    fun sslSocketFactory(): SSLSocketFactory? = installedFactory

    fun applyTo(conn: HttpURLConnection) {
        if (conn is HttpsURLConnection) {
            installedFactory?.let { conn.sslSocketFactory = it }
        }
    }

    /** API 23-safe replacement for HttpURLConnection.getContentLengthLong() (which requires API 24+). */
    fun contentLengthLong(conn: HttpURLConnection): Long {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
            return conn.contentLengthLong
        }
        conn.getHeaderField("Content-Length")?.trim()?.toLongOrNull()?.let {
            if (it >= 0L) return it
        }
        return conn.contentLength.toLong()
    }

    fun installGlobal(context: Context? = null) {
        if (Build.VERSION.SDK_INT > Build.VERSION_CODES.N_MR1) return
        val hasCtx = context != null
        synchronized(lock) {
            if (installedFactory != null && (loadedWithContext || !hasCtx)) return
            try {
                val ks = KeyStore.getInstance(KeyStore.getDefaultType())
                ks.load(null, null)

                // 1. Keep existing Android system roots
                var sysCount = 0
                try {
                    val sysKs = KeyStore.getInstance("AndroidCAStore")
                    sysKs.load(null, null)
                    val aliases = sysKs.aliases()
                    while (aliases.hasMoreElements()) {
                        val alias = aliases.nextElement()
                        val cert = sysKs.getCertificate(alias)
                        if (cert != null) {
                            ks.setCertificateEntry("sys_${sysCount++}", cert)
                        }
                    }
                } catch (_: Throwable) {}

                val cf = CertificateFactory.getInstance("X.509")
                var extraCount = 0

                // 2. Append OpenStation cacert.pem bundle when present on device
                val pemFile = sequenceOf(
                    File("/data/local/openstation/cacert.pem"),
                    File("/data/openstation/cacert.pem")
                ).firstOrNull { it.isFile && it.canRead() && it.length() > 1024L }
                if (pemFile != null) {
                    try {
                        BufferedInputStream(FileInputStream(pemFile)).use { bis ->
                            for (cert in cf.generateCertificates(bis)) {
                                if (cert is X509Certificate) {
                                    ks.setCertificateEntry("pem_${extraCount++}", cert)
                                }
                            }
                        }
                    } catch (t: Throwable) {
                        Log.w(TAG, "Failed reading ${pemFile.absolutePath}: ${t.javaClass.simpleName}: ${t.message}")
                    }
                }

                // 3. Always append bundled fallback roots (ISRG Root X1/X2, GTS R1..R4, DigiCert, GlobalSign)
                //    so HTTPS radio/API still verify cleanly even if cacert.pem is missing on Android 6.0.1.
                if (context != null) {
                    try {
                        context.resources.openRawResource(R.raw.fallback_ca_roots).use { raw ->
                            BufferedInputStream(raw).use { bis ->
                                for (cert in cf.generateCertificates(bis)) {
                                    if (cert is X509Certificate) {
                                        ks.setCertificateEntry("fb_${extraCount++}", cert)
                                    }
                                }
                            }
                        }
                        loadedWithContext = true
                    } catch (t: Throwable) {
                        Log.w(TAG, "Failed reading fallback_ca_roots: ${t.javaClass.simpleName}: ${t.message}")
                    }
                }

                if (extraCount == 0) {
                    Log.w(TAG, "No extra CA roots loaded (sys=$sysCount, pem=${pemFile?.absolutePath ?: "missing"}, ctx=$hasCtx)")
                    return
                }

                val tmf = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm())
                tmf.init(ks)
                val sslCtx = SSLContext.getInstance("TLS")
                sslCtx.init(null, tmf.trustManagers, SecureRandom())
                val sf = sslCtx.socketFactory
                installedFactory = sf
                HttpsURLConnection.setDefaultSSLSocketFactory(sf)
                Log.i(TAG, "Installed modern TLS CA bundle (sys=$sysCount, extra=$extraCount, pem=${pemFile?.absolutePath ?: "none"}, ctx=$hasCtx)")
            } catch (t: Throwable) {
                Log.w(TAG, "ModernTlsCompat init skipped: ${t.javaClass.simpleName}: ${t.message}")
            }
        }
    }
}
