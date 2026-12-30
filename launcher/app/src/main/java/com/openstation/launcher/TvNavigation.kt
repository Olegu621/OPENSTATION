package com.openstation.launcher

internal object TvNavigation {
    val services=listOf("yandex","spotify","soundcloud","qobuz","tidal","radio")
    fun requiresLogin(page:Int,hasToken:Boolean)=!hasToken && page in listOf(1,2,6,7,8,9,10,17)

    val drawerTargets = listOf(1,8,10,9,17,7,16,11)

    fun recentIds(id:String,old:List<String>) =
        (listOf(id)+old).filter { it.isNotBlank() }.distinct().take(40)

    fun artistChoices(label:String,names:List<String>):List<String> =
        names.ifEmpty { label.split(", ") }.map { it.trim() }.filter { it.isNotEmpty() }.distinct()

    fun insertionIndex(index:Int,size:Int,next:Boolean):Int? =
        if(index !in 0 until size) null else if(next) index+1 else size

    // In the music saver only. The launcher saver uses the arrows for scenes.
    fun listeningTransport(quiet: Boolean, key: Int): Int = if (!quiet) key else when (key) {
        21 -> 88 // DPAD_LEFT -> MEDIA_PREVIOUS
        22 -> 87 // DPAD_RIGHT -> MEDIA_NEXT
        else -> key
    }

    fun keepListening(quiet:Boolean,key:Int) = quiet && key!=19 && key!=20 && key!=4 && key!=111

    fun <T> searchOrder(groups: List<List<T>>, all: Boolean): List<T> =
        if (all) groups.flatMap { it.take(1) } + groups.flatMap { it.drop(1) } else groups.flatten()

    fun listening(playing: Boolean, busy: Boolean, delaySeconds: Int, elapsed: Long) =
        playing && !busy && delaySeconds > 0 && elapsed >= delaySeconds * 1000L

    fun mayOpen(enabled: Boolean, home: Boolean, overlay: Boolean, displayOn: Boolean,
                hdmi: Boolean, newSession: Boolean, reconnect: Boolean): Boolean =
        enabled && home && !overlay && displayOn && hdmi && (newSession || reconnect)

    // A held arrow should scroll to the edge without closing Music.
    fun leaveShelf(column:Int, lastColumn:Int, repeatCount:Int) =
        column >= 0 && column == lastColumn && repeatCount == 0

    fun leavePlayer(focus:Int, previewCount:Int, repeatCount:Int) =
        repeatCount == 0 && (focus == 4 || focus == 22 ||
            (previewCount > 0 && focus == 12 + previewCount))

    fun move(id: Int, x: Int, y: Int, count: Int): Int = when(id) {
        in 8..12 -> if(x>0) 2 else (id+y).coerceIn(8,12)
        5 -> if(y>0) 2 else if(y<0) 8 else 5
        in 0..4 -> when {
            y<0 -> 5
            y>0 -> if(id<=2) 6 else 7
            id==0 && x<0 -> 8
            else -> (id+x).coerceIn(0,4)
        }
        6,7 -> when {
            y<0 -> if(id==6) 2 else 3
            y>0 && count>0 -> if(id==6) 13 else 12+count
            x<0 && id==6 -> 10
            else -> (id+x).coerceIn(6,7)
        }
        else -> when {
            y<0 -> if(id==15) 7 else 6
            count==0 -> 2
            id==13 && x<0 -> 12
            else -> (id+x).coerceIn(13,12+count)
        }
    }
}
