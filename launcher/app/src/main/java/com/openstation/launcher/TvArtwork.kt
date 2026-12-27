package com.openstation.launcher

import android.os.*
import android.widget.ImageView
import java.util.concurrent.Executors

/** Only visible rows submit requests. Recycled cells ignore late results. */
internal class TvArtwork(private val api:YandexMusicApi) {
    private val pool=Executors.newFixedThreadPool(3)
    private val pending=mutableMapOf<String,MutableList<ImageView>>()
    private val handler=Handler(Looper.getMainLooper())
    private var stopped=false
    fun close(){stopped=true;pool.shutdownNow();pending.clear()}
    fun bind(view:ImageView,uri:String,large:Boolean=false,poster:Boolean=false) {
        if(stopped)return
        val size=when { poster -> 600; large -> 300; else -> 100 }
        val key="$size:$uri"
        if(view.tag==key)return
        view.tag=key
        view.setImageResource(R.drawable.cover_placeholder)
        if(uri.isBlank())return
        pending[key]?.let { it.add(view);return }
        pending[key]=mutableListOf(view)
        pool.execute {
            val bmp=runCatching {api.loadCoverBitmap(uri,size)}.getOrNull()
            handler.post {
                val targets=pending.remove(key) ?: return@post
                if(bmp!=null && !bmp.isRecycled) for(target in targets)if(target.tag==key) {
                    target.setImageBitmap(bmp)
                    if(target.isShown){
                        target.alpha=.45f
                        target.animate().alpha(1f).setDuration(220).start()
                    }
                }
            }
        }
    }
}
