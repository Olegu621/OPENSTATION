package com.openstation.mobile

/** UI thread only. A late reply must never complete a request in a reopened dialog. */
internal class WifiDialogRequests {
    class Request(val scan: Boolean)

    private var active: Request? = null
    val busy get() = active != null
    val scanning get() = active?.scan == true

    fun start(scan: Boolean): Request? {
        if (busy) return null
        return Request(scan).also { active = it }
    }

    fun finish(request: Request): Boolean {
        if (request !== active) return false
        active = null
        return true
    }

    fun clear() { active = null }
}
