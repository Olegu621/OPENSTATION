package com.openstation.launcher

import android.os.Build
import android.util.Log
import java.io.BufferedInputStream
import java.io.File
import java.io.FileInputStream
import java.security.KeyStore
import java.security.SecureRandom
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import java.util.concurrent.atomic.AtomicBoolean
import javax.net.ssl.HttpsURLConnection
import javax.net.ssl.SSLContext
import javax.net.ssl.TrustManagerFactory

/**
 * Installs an updated CA bundle (/data/local/openstation/cacert.pem) into the process-wide
 * HttpsURLConnection default SSLSocketFactory on Android 6.0 / 7.x (SDK <= 25), where the
 * stock 2016 system trust store lacks modern ISRG Root X1 / GTS root certificates.
 */
internal object ModernTlsCompat {
    private const val TAG = "ModernTlsCompat"
    private val installed = AtomicBoolean(false)

    fun installGlobal() {
        if (Build.VERSION.SDK_INT > Build.VERSION_CODES.N_MR1) return
        if (!installed.compareAndSet(false, true)) return
        try {
            val pemFile = sequenceOf(
                File("/data/local/openstation/cacert.pem"),
                File("/data/openstation/cacert.pem")
            ).firstOrNull { it.isFile && it.canRead() && it.length() > 1024L } ?: return

            val ks = KeyStore.getInstance(KeyStore.getDefaultType())
            ks.load(null, null)

            // Keep existing Android system roots
            try {
                val sysKs = KeyStore.getInstance("AndroidCAStore")
                sysKs.load(null, null)
                val aliases = sysKs.aliases()
                var sysIdx = 0
                while (aliases.hasMoreElements()) {
                    val alias = aliases.nextElement()
                    val cert = sysKs.getCertificate(alias)
                    if (cert != null) {
                        ks.setCertificateEntry("sys_${sysIdx++}", cert)
                    }
                }
            } catch (_: Throwable) {}

            // Append modern PEM roots from OpenStation cacert.pem
            val cf = CertificateFactory.getInstance("X.509")
            var pemCount = 0
            BufferedInputStream(FileInputStream(pemFile)).use { bis ->
                for (cert in cf.generateCertificates(bis)) {
                    if (cert is X509Certificate) {
                        ks.setCertificateEntry("pem_${pemCount++}", cert)
                    }
                }
            }
            if (pemCount == 0) return

            val tmf = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm())
            tmf.init(ks)
            val sslCtx = SSLContext.getInstance("TLS")
            sslCtx.init(null, tmf.trustManagers, SecureRandom())
            HttpsURLConnection.setDefaultSSLSocketFactory(sslCtx.socketFactory)
            Log.i(TAG, "Installed modern TLS CA bundle ($pemCount certs from ${pemFile.absolutePath})")
        } catch (t: Throwable) {
            Log.w(TAG, "ModernTlsCompat init skipped: ${t.message}")
        }
    }
}
