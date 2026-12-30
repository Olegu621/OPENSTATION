package com.openstation.launcher

import android.app.Activity
import android.app.Application
import android.content.Context
import android.os.Bundle
import android.view.Display
import android.view.View
import java.net.HttpURLConnection
import java.net.Proxy
import java.net.URL
import org.json.JSONObject

/** Reapply window preferences on return from the TV settings or another app. */
class StationApplication : Application() {
    override fun onCreate() {
        super.onCreate()
        MenuNarrator.init(this)
        registerActivityLifecycleCallbacks(object : ActivityLifecycleCallbacks {
            override fun onActivityResumed(activity: Activity) {
                if (activity !is DisplaySettingsActivity) ScreenPreferences.applyTo(activity)
                MenuNarrator.resume(activity)
            }
            override fun onActivityCreated(a: Activity, saved: Bundle?) = Unit
            override fun onActivityStarted(a: Activity) = Unit
            override fun onActivityPaused(a: Activity) = MenuNarrator.pause(a)
            override fun onActivityStopped(a: Activity) = Unit
            override fun onActivityDestroyed(a: Activity) = Unit
            override fun onActivitySaveInstanceState(a: Activity, state: Bundle) = Unit
        })
    }
}

@Suppress("DEPRECATION")
internal object ScreenPreferences {
    private fun prefs(context: Context) = context.getSharedPreferences("os_display", Context.MODE_PRIVATE)
    fun margin(context: Context) = ScreenPolicy.margin(prefs(context).getInt("margin", 0))
    fun rate(context: Context) = prefs(context).getInt("milliHz", 0)
    fun save(context: Context, appMargin: Int, milliHz: Int) {
        prefs(context).edit().putInt("margin", ScreenPolicy.margin(appMargin)).putInt("milliHz", milliHz).apply()
    }

    // Only list rates Android advertises at the current pixel size.
    fun rates(display: Display): List<Int> {
        val current = display.mode
        return display.supportedModes.map {
            ScreenPolicy.rate(current.physicalWidth, current.physicalHeight, it.physicalWidth, it.physicalHeight, it.refreshRate)
        }.filter { it > 0 }.distinct().sortedDescending()
    }

    fun applyRate(a: Activity, requested: Int) {
        val lp = a.window.attributes
        val wanted = if (requested > 0 && requested in rates(a.windowManager.defaultDisplay)) requested / 1000f else 0f
        if (lp.preferredRefreshRate != wanted) {
            lp.preferredRefreshRate = wanted
            a.window.attributes = lp
        }
    }

    fun applyOverlay(view: View) {
        val scale = ScreenPolicy.scale(0, margin(view.context))
        if (view.scaleX != scale) view.scaleX = scale
        if (view.scaleY != scale) view.scaleY = scale
    }

    fun applyTo(a: Activity) {
        a.findViewById<View>(android.R.id.content)?.let(::applyOverlay)
        applyRate(a, rate(a))
    }

    // Always use the local daemon, including on a TV with a system proxy.
    fun request(action: String? = null, margin: Int = 0, ticket: Long = 0L): JSONObject? {
        return try {
            val conn = URL("http://127.0.0.1:8080/api/system/display").openConnection(Proxy.NO_PROXY) as HttpURLConnection
            try {
                conn.connectTimeout = 1100
                conn.readTimeout = if (action == null) 4900 else 14500
                conn.instanceFollowRedirects = false
                if (action != null) {
                    conn.requestMethod = "POST"
                    conn.doOutput = true
                    conn.setRequestProperty("Content-Type","application/json")
                    val payload = JSONObject().put("action", action).put("permille", margin).put("ticket", ticket)
                    val data = payload.toString().toByteArray(Charsets.UTF_8)
                    conn.setFixedLengthStreamingMode(data.size)
                    conn.outputStream.use { it.write(data) }
                }
                val status = conn.responseCode
                if (status == 404 || status == 501) return JSONObject().put("unsupported",true)
                val response = if (status in 200..299) conn.inputStream else conn.errorStream
                response?.bufferedReader(Charsets.UTF_8)?.use {
                    val text = CharArray(2048)
                    var count = 0
                    while (count < text.size) {
                        val read = it.read(text, count, text.size - count)
                        if (read <= 0) break
                        count += read
                    }
                    if (count in 1 until text.size) JSONObject(String(text, 0, count)) else null
                }
            } finally { conn.disconnect() }
        } catch (_: Exception) { null }
    }
}
