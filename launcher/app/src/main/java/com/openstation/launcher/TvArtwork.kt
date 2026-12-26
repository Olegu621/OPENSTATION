package com.openstation.launcher

import android.content.Context
import android.graphics.*
import android.os.*
import android.view.View
import android.widget.ImageView
import java.util.concurrent.Executors
import kotlin.math.*

/** Only visible rows submit requests. Recycled cells ignore late results. */
internal class TvArtwork(private val api:YandexMusicApi) {
    private val pool=Executors.newFixedThreadPool(3)
    private val pending=mutableMapOf<String,MutableList<ImageView>>()
    private val handler=Handler(Looper.getMainLooper())
    private var stopped=false
    fun close(){stopped=true;pool.shutdownNow();pending.clear()}
    fun bind(view:ImageView,uri:String,large:Boolean=false) {
        if(stopped)return
        val size=if(large) 300 else 100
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

/** The path depends on size and animation time, the gradient on size and hue. */
internal class WaveRibbon(context:Context,private val motion:Boolean):View(context){
    constructor(context:Context):this(context,false)

    private val brush=Paint(Paint.ANTI_ALIAS_FLAG).apply {style=Paint.Style.STROKE}
    private val curves=Path()
    private var last=-1L
    var hue=0
        set(value){
            val next=Math.floorMod(value,HUES.size)
            if(field==next)return
            field=next
            updateGradient(width,height)
            invalidate()
        }

    override fun onSizeChanged(w:Int,h:Int,oldw:Int,oldh:Int){
        super.onSizeChanged(w,h,oldw,oldh)
        last=-1L
        updateGradient(w,h)
    }

    private fun updateGradient(w:Int,h:Int){
        brush.strokeWidth=w/1220f
        brush.shader=if(w>0 && h>0)LinearGradient(.27f*w,0f,w.toFloat(),0f,
            intArrayOf(0x003366ff,0xa0707bff.toInt(),0xc0ad8cff.toInt(),0xcaff8dda.toInt(),HUES[hue]),
            null,Shader.TileMode.CLAMP) else null
    }

    override fun onWindowFocusChanged(hasWindowFocus:Boolean){
        super.onWindowFocusChanged(hasWindowFocus)
        if(motion && hasWindowFocus)invalidate()
    }

    override fun onDraw(canvas:Canvas){
        if(width<=0 || height<=0)return
        val w=width.toFloat()
        val h=height.toFloat()
        val now=SystemClock.elapsedRealtime()
        if(last<0L || motion && now-last>=60){
            last=now
            val t=if(motion)now%140000L*0.00036 else 0.1
            curves.rewind()
            for(j in 0..55){
                val z=j/55.0
                for(x in 0..124){
                    val u=x/124.0
                    val a=u*2*PI
                    val y=.49+(.105+.2*u)*sin(1.63*a+z*2.9+t)+.126*sin(2.33*a-z*3.1+t*.63)+
                        .25*(z-.5)*cos(a*1.3+t*.4)+.065*cos(a*3+z*1.2-t)
                    val xx=(w*(.27+.73*u)).toFloat()
                    if(x==0)curves.moveTo(xx,(y*h).toFloat())else curves.lineTo(xx,(y*h).toFloat())
                }
            }
        }
        canvas.drawPath(curves,brush)
        if(isShown && hasWindowFocus() && motion)postInvalidateDelayed(65)
    }

    private companion object {
        val HUES=intArrayOf(0xcaFF9835.toInt(),0xcaFF5111.toInt(),0xcaFF64cc.toInt(),0xca4EDCFF.toInt(),0xca9966ff.toInt())
    }
}
