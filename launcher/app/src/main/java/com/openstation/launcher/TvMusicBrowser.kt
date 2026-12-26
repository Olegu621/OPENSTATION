package com.openstation.launcher

import android.app.Activity
import android.content.*
import android.graphics.*
import android.graphics.drawable.GradientDrawable
import android.os.*
import android.text.*
import android.util.TypedValue
import android.view.*
import android.view.inputmethod.*
import android.widget.*
import android.widget.LinearLayout.VERTICAL
import org.json.JSONArray
import java.util.concurrent.Executors
import java.util.concurrent.Future

internal class TvMusicBrowser(
    private val host: MusicTvActivity,
    private val p: YandexMusicPlayer,
    private val exit: (Int) -> Unit
) : FrameLayout(host) {
    companion object { const val ACCOUNT=20 }
    private val prefs = host.getSharedPreferences("music_tv", Context.MODE_PRIVATE)
    private val api = p.api
    private val bg = Executors.newFixedThreadPool(2)
    private val ui = Handler(Looper.getMainLooper())
    private var task: Future<*>? = null
    private var version = 0
    private val gold = 0xffffda25.toInt()
    private val unit = resources.displayMetrics.widthPixels / 1440f
    private fun px(v:Int) = (v * unit).toInt()
    private val fill = -1
    private val wrap = -2
    private val pages = ArrayList<() -> Unit>()
    private var result: ListView? = null
    private var wave: View? = null
    private var rowFocus = 0
    private val account get() = p.getSnapshot().account.uid.ifBlank { api.getCachedAccount().uid }
    private val types = listOf("all","track","album","artist","playlist")
    private val labels = listOf("Всё","Треки","Альбомы","Артисты","Плейлисты")
    private var category = 0
    private var currentTab: View? = null
    private var query = ""
    private val duration get() = when(prefs.getInt("motion",0)){1->110L;2->0L;else->230L}
    private data class Entry(val title:String, val info:String="", val image:String="", val circle:Boolean=false, val end:String="", val now:Boolean=false, val hold:(()->Unit)?=null, val kind:Int=0, val run:()->Unit)
    private fun shape(color:Int) = GradientDrawable().apply { setColor(color);cornerRadius=px(16).toFloat() }
    private fun text(value:String, size:Int=25) = TextView(host).apply {
        text=value
        setTextSize(TypedValue.COMPLEX_UNIT_PX,px(size).toFloat())
        setTextColor(Color.WHITE)
        gravity=Gravity.CENTER_VERTICAL
        isSingleLine=true
        ellipsize=TextUtils.TruncateAt.END
        setPadding(px(18),0,px(18),0)
    }
    private fun button(value:String, selected:Boolean=false, action:()->Unit) = text(value,23).apply {
        isFocusable=true
        gravity=Gravity.CENTER
        fun style(f:Boolean) {
            background=shape(if(f)gold else if(selected)0x55ffffff else 0x18ffffff)
            setTextColor(if(f) Color.BLACK else Color.WHITE)
        }
        style(false)
        onFocusChangeListener=OnFocusChangeListener { v,f ->
            style(f)
            val s=if(f)1.015f else 1f
            v.animate().scaleX(s).scaleY(s).setDuration(duration/2).start()
        }
        setOnClickListener { action() }
    }
    private fun LinearLayout.cell(v:View,weight:Float=1f) {
        addView(v,LinearLayout.LayoutParams(0,px(60),weight).apply {setMargins(px(7),px(6),px(7),px(6))})
    }
    private fun line() = LinearLayout(host).also {body.addView(it,fill,px(76))}
    private fun cancel() {
        qrVisible=false
        version++
        task?.cancel(true)
        ui.removeCallbacksAndMessages(null)
        wave?.animate()?.cancel()
        wave=null
    }
    fun suspendPage(){ hideIme();cancel() }
    fun dispose() { authDialog?.dismiss();art.close();cancel(); bg.shutdownNow() }
    private fun hideIme() {
        (host.getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager)
            .hideSoftInputFromWindow(windowToken,0)
    }
    fun back() {
        val editing = findFocus() is EditText
        hideIme()
        if(editing) {
            if(currentTab?.requestFocus()==true)return
        }
        when {
            avatar.hasFocus() || rail.hasFocus()->returnToContent()
            qrVisible->accountPage()
            current==ACCOUNT && !api.hasToken()->host.finish()
            pages.isNotEmpty()->pages.removeAt(pages.lastIndex).invoke()
            current==1 -> host.finish()
            current==6 || current==2 -> exit(2)
            else -> open(1)
        }
    }
    private val art=TvArtwork(api)
    private val body=LinearLayout(host).apply {orientation=VERTICAL;clipChildren=true;clipToPadding=true}
    private val rail=LinearLayout(host).apply {orientation=VERTICAL;clipChildren=false}
    private val destinations=TvNavigation.drawerTargets
    private val labelsNav=listOf("Главная","Поиск","Моя волна","Коллекция","Недавние","Очередь","Сервисы","Настройки")
    private val iconsNav=listOf(R.drawable.ic_home,R.drawable.ic_search,R.drawable.ic_wave,R.drawable.ic_heart_outline,
        R.drawable.ic_sp_timer,R.drawable.ic_chart,R.drawable.ic_hw_apps,R.drawable.ic_settings)
    private var current=1
    private var lastContent:View?=null
    var fromPlayer=false
        private set
    private var railTouched=false
    private var returnCard=""
    private fun icon(id:Int,size:Int=30)=ImageView(host).apply {
        setImageResource(id)
        setColorFilter(Color.WHITE)
        setPadding(px((60-size)/2),px((60-size)/2),px((60-size)/2),px((60-size)/2))
    }
    private fun coverView(circle:Boolean=false)=ImageView(host).apply{
        scaleType=ImageView.ScaleType.CENTER_CROP
        background=shape(0xff302d40.toInt()).apply{cornerRadius=px(if(circle)300 else 13).toFloat()}
        clipToOutline=true
    }
    private fun View.action(block:()->Unit) {
        isFocusable=true
        setOnClickListener{block()}
        setOnFocusChangeListener{v,f->
            v.background=if(f)shape(0x33ffffff).apply{setStroke(px(3),Color.WHITE)} else null
        }
    }
    private fun FrameLayout.at(view:View,x:Int,y:Int,w:Int,h:Int){
        addView(view,FrameLayout.LayoutParams(px(w),px(h)).apply{leftMargin=px(x);topMargin=px(y)})
    }
    private fun LinearLayout.fixed(v:View,w:Int,h:Int){
        addView(v,LinearLayout.LayoutParams(px(w),px(h)))
    }
    private fun stamp(ms:Long)="${ms/60000}:"+((ms/1000)%60).toString().padStart(2,'0')
    private val shade=View(host).apply{setBackgroundColor(0x99060610.toInt());visibility=GONE}
    private fun updateRail() {
        val expanded=rail.hasFocus() && railTouched
        shade.visibility=if(expanded)VISIBLE else GONE
        rail.layoutParams=rail.layoutParams.apply{width=px(if(expanded)314 else 116)}
        rail.setBackgroundColor(if(expanded)0xff13131f.toInt() else Color.TRANSPARENT)
        for(i in destinations.indices){
            val item=rail.getChildAt(i) as LinearLayout
            val selected=current==destinations[i]
            val active=expanded && item.hasFocus()
            val color=if(active)Color.BLACK else if(selected)gold else 0xffb7b4c6.toInt()
            item.background=shape(if(active)gold else if(selected)0x22ffda24 else Color.TRANSPARENT)
            (item.getChildAt(0) as ImageView).setColorFilter(color)
            (item.getChildAt(1) as TextView).apply{
                visibility=if(expanded)VISIBLE else GONE
                setTextColor(color)
            }
        }
    }
    private var authDialog:android.app.AlertDialog?=null
    private var qrVisible=false
    private val avatar by lazy {
        text("Я",21).apply{
            contentDescription="Аккаунт Яндекса"
            setPadding(0,0,0,0)
            gravity=Gravity.CENTER
            isFocusable=true
            fun style(f:Boolean){
                background=shape(0xff8953b9.toInt()).apply{
                    cornerRadius=px(24).toFloat()
                    if(f)setStroke(px(3),gold)
                }
            }
            style(false)
            setOnFocusChangeListener{v,focused->
                style(focused)
                val scale=if(focused)1.22f else 1f
                v.animate().scaleX(scale).scaleY(scale).setDuration(140).start()
            }
            setOnClickListener{open(ACCOUNT)}
        }
    }

    init {
        clipChildren=false
        background=GradientDrawable(GradientDrawable.Orientation.TR_BL,intArrayOf(0xff21172f.toInt(),0xff0e0e16.toInt(),0xff0c0c13.toInt()))
        at(body,127,92,1260,697)
        val sun=object:View(host){
            val paint=Paint(Paint.ANTI_ALIAS_FLAG).apply{color=gold;strokeWidth=px(3).toFloat();strokeCap=Paint.Cap.ROUND}
            override fun onDraw(c:Canvas){
                val mid=width/2f
                repeat(22){c.drawLine(mid,mid,mid,if(it%2==0)3f else mid*.26f,paint);c.rotate(360f/22,mid,mid)}
            }
        }
        at(sun,36,23,48,48)
        at(text("Яндекс Музыка",28).apply{setTypeface(null,Typeface.BOLD)},81,12,510,70)
        at(TextClock(host).apply{format24Hour="HH:mm";format12Hour="HH:mm";gravity=Gravity.CENTER;setTextColor(Color.WHITE);setTextSize(TypedValue.COMPLEX_UNIT_PX,px(23).toFloat())},1224,12,100,70)
        updateAvatar()
        at(avatar,1340,25,43,43)
        at(shade,0,85,1440,725)
        rail.setPadding(px(29),px(24),px(27),0)
        at(rail,0,85,116,725)
        destinations.forEachIndexed{i,id->
            val item=LinearLayout(host).apply{
                gravity=Gravity.CENTER_VERTICAL
                isFocusable=true
                fixed(icon(iconsNav[i]),60,60)
                fixed(text(labelsNav[i],23),198,58)
                setOnClickListener {host.openBrowser(id)}
                setOnFocusChangeListener{_,_->rail.post{updateRail()}}
            }
            rail.addView(item,LinearLayout.LayoutParams(fill,px(62)).apply{bottomMargin=px(25)})
        }
        updateRail()
    }
    private fun returnToContent(){
        railTouched=false
        if(fromPlayer){exit(2);return}
        if(lastContent?.isShown==true && lastContent?.requestFocus()==true)return
        body.getFocusables(FOCUS_FORWARD).firstOrNull{it!==body}?.requestFocus()
    }
    private var heldEntry:Entry?=null
    private var heldLong=false
    fun key(event:KeyEvent):Boolean{
        if(event.keyCode in setOf(23,66,160)){
            val view=findFocus()
            val entry=(if(view is ListView)view.selectedItem else view?.tag) as? Entry
            if(event.action==KeyEvent.ACTION_DOWN){
                if(event.repeatCount==0){
                    heldEntry=entry?.takeIf{it.hold!=null}
                    heldLong=false
                }
                if(event.isLongPress)heldLong=true
                if(heldEntry!=null)return true
            }else if(event.action==KeyEvent.ACTION_UP && heldEntry!=null){
                val pending=heldEntry
                heldEntry=null
                if(!event.isCanceled && entry!=null && pending===entry){
                    if(view is ListView)rowFocus=view.selectedItemPosition
                    if(heldLong || event.eventTime-event.downTime>=android.view.ViewConfiguration.getLongPressTimeout())entry.hold?.invoke()
                    else if(view is ListView)entry.run() else view?.performClick()
                }
                return true
            }
        }
        val v=findFocus()?:return false
        if(v===avatar && event.keyCode==20 && event.action==KeyEvent.ACTION_DOWN){returnToContent();return true}
        if(rail.hasFocus()){
            if(event.keyCode in 19..23 || event.keyCode==66 || event.keyCode==160){
                if(event.action==KeyEvent.ACTION_DOWN){
                    railTouched=true
                    val i=rail.indexOfChild(rail.focusedChild)
                    if(i==0 && event.keyCode==KeyEvent.KEYCODE_DPAD_UP && avatar.isShown){
                        railTouched=false
                        avatar.requestFocus()
                        updateRail()
                        return true
                    }
                    when(event.keyCode){
                        19,20 -> rail.getChildAt((i+if(event.keyCode==19)-1 else 1).coerceIn(destinations.indices)).requestFocus()
                        22 -> returnToContent()
                        21 -> Unit
                        else -> if(event.repeatCount==0)v.performClick()
                    }
                    updateRail()
                }
                return true
            }
            return false
        }
        if(v is EditText && v.selectionStart>0)return false
        if(event.action==KeyEvent.ACTION_DOWN && event.keyCode==21){
            if(v is GridView && v.selectedItemPosition % v.numColumns>0)return false
            val left=v.focusSearch(FOCUS_LEFT)
            if(v===result || left==null || left.parent===rail || left===v){
                railTouched=true
                lastContent=v
                rail.getChildAt(destinations.indexOf(current).coerceAtLeast(0)).requestFocus()
                return true
            }
        }
        return false
    }
    private var homeVisible=false
    val canStartListening get() = homeVisible && !fromPlayer && !rail.hasFocus() && !avatar.hasFocus()

    private fun page(title:String){
        homeVisible=false
        cancel()
        hideIme()
        railTouched=false
        body.removeAllViews()
        overview=null
        currentTab=null
        result=null
        lastContent=null
        if(title.isNotEmpty())body.addView(text(title,36).apply{setTypeface(null,Typeface.BOLD)},fill,px(66))
        body.alpha=.4f
        body.translationX=px(24).toFloat()
        body.animate().alpha(1f).translationX(0f).setDuration(duration).start()
    }
    private fun list(){
        val l=ListView(host).apply{
            setSelector(android.R.color.transparent)
            divider=null
            dividerHeight=px(5)
            isVerticalScrollBarEnabled=true
            setPadding(px(8),px(6),px(8),px(10))
            onFocusChangeListener=OnFocusChangeListener{_,_->repaintRows(this)}
            setOnKeyListener{_,code,event->
                if(event.action==KeyEvent.ACTION_DOWN && code==20 && selectedItemPosition==count-1){
                    true
                }else false
            }
        }
        result=l
        body.addView(l,LinearLayout.LayoutParams(fill,0,1f))
    }
    private fun repaintRows(l:ListView){
        for(i in 0 until l.childCount){
            val child=l.getChildAt(i)
            val selected=l.hasFocus() && l.firstVisiblePosition+i==l.selectedItemPosition
            child.background=if(selected)shape(0x24ffffff) else null
            child.isSelected=selected
        }
        wave?.invalidate()
    }
    private inner class Cell:LinearLayout(host){
        val pic=coverView()
        val name=text("",24)
        val info=text("",19)
        val mark=View(host)
        val end=text("",20)
        init{
            gravity=Gravity.CENTER_VERTICAL
            fixed(mark,4,43)
            addView(pic,LinearLayout.LayoutParams(px(57),px(57)).apply{leftMargin=px(18)})
            val col=LinearLayout(host).apply{
                orientation=VERTICAL
                gravity=Gravity.CENTER_VERTICAL
                name.ellipsize=TextUtils.TruncateAt.MARQUEE
                name.marqueeRepeatLimit=-1
                info.setTextColor(0xffbbb6ce.toInt())
                addView(name,fill,px(33))
                addView(info,fill,px(28))
            }
            addView(col,LinearLayout.LayoutParams(0,fill,1f))
            end.setTextColor(0xffc7c4d5.toInt())
            addView(end,wrap,fill)
            layoutParams=AbsListView.LayoutParams(fill,px(74))
        }
        override fun setSelected(selected:Boolean){
            super.setSelected(selected)
            mark.setBackgroundColor(if(selected)gold else Color.TRANSPARENT)
            name.isSelected=selected
        }
        fun bind(entry:Entry){
            name.text=entry.title
            name.setTextColor(if(entry.now)gold else Color.WHITE)
            info.text=entry.info
            info.visibility=if(entry.info.isBlank())GONE else VISIBLE
            end.text=entry.end
            pic.visibility=if(entry.image.isBlank())GONE else VISIBLE
            if(pic.visibility==VISIBLE){
                pic.background=shape(0xff33313d.toInt()).apply{cornerRadius=px(if(entry.circle)40 else 9).toFloat()}
                art.bind(pic,entry.image)
            }
        }
    }
    private fun show(entries:List<Entry>, index:Int=0, focus:Boolean=true,empty:String="Ничего не найдено"){
        val l=result?:return
        overview?.let { body.removeView(it) }
        overview=null
        if(currentTab!=null && category==0 && entries.firstOrNull()?.kind in 1..4){
            l.visibility=GONE
            searchOverview(entries,index,focus)
            return
        }
        l.visibility=VISIBLE
        val rows=entries.ifEmpty{listOf(Entry(empty){})}
        l.adapter=object:BaseAdapter(){
            override fun getCount()=rows.size
            override fun getItem(i:Int)=rows[i]
            override fun getItemId(i:Int)=i.toLong()
            override fun getView(i:Int,old:View?,parent:ViewGroup):View{
                val v=old as? Cell ?: Cell()
                v.bind(rows[i])
                val on=l.hasFocus() && l.selectedItemPosition==i
                v.isSelected=on
                v.background=if(on)shape(0x24ffffff) else null
                return v
            }
        }
        l.onItemSelectedListener=object:AdapterView.OnItemSelectedListener{
            override fun onItemSelected(a:AdapterView<*>?,v:View?,i:Int,id:Long){rowFocus=i;repaintRows(l)}
            override fun onNothingSelected(a:AdapterView<*>?){}
        }
        l.setOnItemClickListener{_,_,i,_->rowFocus=i;rows[i].run()}
        l.setOnItemLongClickListener{_,_,i,_->rows[i].hold?.invoke()!=null}
        if(focus && !(railTouched && rail.hasFocus()))l.requestFocus()
        l.setSelection(index.coerceIn(0,rows.lastIndex))
    }
    private fun songs(tracks:List<YmTrack>,kind:String,title:String):List<Entry>{
        val now=p.getSnapshot().currentTrack?.stableId
        return tracks.mapIndexed{i,t->
            val album=kind=="album"
            val prefix=if(album) (if(t.stableId==now)"♫" else (i+1).toString())+"     " else ""
            Entry(prefix+t.displayTitle,if(album)"" else t.artists,if(album)"" else t.coverUri,
                end=stamp(t.durationMs),now=t.stableId==now,hold={actions(t)}){
                if(kind=="history")p.playRecent(t) else p.playTrackList(tracks,i,kind,title)
                exit(2)
            }
        }
    }
    private fun details(name:String,info:String,image:String,round:Boolean,kind:String,id:String,artist:String,play:()->Unit,mix:()->Unit){
        val box=LinearLayout(host).apply{gravity=Gravity.CENTER_VERTICAL}
        val pic=coverView(round)
        art.bind(pic,image,true)
        box.fixed(pic,190,190)
        val col=LinearLayout(host).apply{
            orientation=VERTICAL
            addView(text(name,39).apply{setTypeface(null,Typeface.BOLD)},fill,px(60))
            addView(text(info,22).apply{setTextColor(0xffc5bfd5.toInt())},fill,px(50))
            val bar=LinearLayout(host)
            bar.fixed(button("▶   Слушать",true,play),231,58)
            bar.fixed(View(host),18,1)
            bar.fixed(button("Перемешать",false,mix),245,58)
            if(kind=="album"){
                val key="albums"+account
                val saved=org.json.JSONObject(prefs.getString(key,"{}") ?: "{}")
                bar.fixed(View(host),18,1)
                lateinit var heart:TextView
                heart=button(if(saved.has(id))"♥" else "♡"){
                    if(saved.has(id))saved.remove(id) else saved.put(id,org.json.JSONObject()
                        .put("title",name).put("art",image).put("artist",artist))
                    prefs.edit().putString(key,saved.toString()).apply()
                    heart.text=if(saved.has(id))"♥" else "♡"
                    notice(if(saved.has(id))"Альбом сохранён на станции" else "Альбом убран с этой станции")
                }
                bar.fixed(heart,85,58)
                if(artist.isNotEmpty()){
                    bar.fixed(View(host),18,1)
                    bar.fixed(button("К артисту"){chooseArtist(artist)},197,58)
                }
            }
            addView(bar,fill,px(64))
        }
        box.addView(col,LinearLayout.LayoutParams(0,wrap,1f).apply{leftMargin=px(24)})
        body.addView(box,fill,px(209))
        col.getFocusables(FOCUS_FORWARD).firstOrNull()?.requestFocus()
    }
    fun openAlbum(t:YmTrack){
        if(t.albumId.isBlank()){notice("Нет данных об альбоме");exit(2);return}
        pages.clear()
        openGroup("album",t.albumId,"",t.album,t.coverUri,t.artists,t.stableId)
    }
    private fun openGroup(kind:String,id:String,uid:String,name:String,image:String="",artist:String="",anchor:String="",restore:((Int)->Unit)?=null){
        val old=rowFocus
        if(restore!=null)pages.add{restore(old)}
        if(kind=="artist"){artistPage(id,name,image);return}
        page("")
        var loaded=emptyList<YmTrack>()
        fun start(mix:Boolean){
            if(loaded.isEmpty()){notice("Список ещё загружается");return}
            p.playTrackList(if(mix)loaded.shuffled() else loaded,0,kind,name)
            exit(2)
        }
        details(name,artist.ifEmpty{when(kind){"artist"->"Исполнитель";"album"->"Альбом";else->"Плейлист"}},image,kind=="artist",kind,id,artist,{start(false)},{start(true)})
        list()
        val token=version
        show(emptyList(),focus=false,empty="Загрузка…")
        task=bg.submit{
            val tracks=runCatching{api.loadTracksForExactPlay(kind,id,uid).second}.getOrDefault(emptyList())
            val data=songs(tracks,kind,name)
            ui.post{
                if(token==version && isAttachedToWindow){
                    loaded=tracks
                    show(data,tracks.indexOfFirst{it.stableId==anchor}.coerceAtLeast(0),
                        empty="Нет доступных треков")
                }
            }
        }
    }
    private inner class AlbumTile:FrameLayout(host){
        val cover=coverView()
        val title=text("",21)
        init{
            at(cover,12,9,184,184)
            at(title,0,194,208,46)
            layoutParams=AbsListView.LayoutParams(px(208),px(248))
            title.ellipsize=TextUtils.TruncateAt.MARQUEE
            title.marqueeRepeatLimit=-1
        }
        override fun setSelected(selected:Boolean){
            super.setSelected(selected)
            title.isSelected=selected
            background=if(selected)shape(0x24ffffff).apply{setStroke(px(3),Color.WHITE)} else null
        }
    }

    private fun artistCatalog(id:String,name:String,image:String,section:String,number:Int,
                              selected:Int,initial:YandexMusicApi.ArtistPage,header:LinearLayout){
        val token=version
        val tracks=section=="tracks"
        var data=initial
        var loaded=number
        var busy=false
        var failed=false
        val status=text("",19).apply{gravity=Gravity.END or Gravity.CENTER_VERTICAL}
        header.fixed(status,310,64)
        val rows=songs(data.tracks,"artist",name).toMutableList()
        val view:AbsListView
        val adapter:BaseAdapter
        if(tracks){
            list()
            show(rows,selected,empty="Нет доступных треков")
            view=result!!
            adapter=view.adapter as BaseAdapter
        }else{
            val grid=GridView(host).apply{
                numColumns=6
                verticalSpacing=px(12)
                setSelector(android.R.color.transparent)
                isVerticalScrollBarEnabled=false
            }
            view=grid
            adapter=object:BaseAdapter(){
                override fun getCount()=data.albums.size
                override fun getItem(i:Int)=data.albums[i]
                override fun getItemId(i:Int)=i.toLong()
                override fun getView(i:Int,old:View?,parent:ViewGroup):View{
                    val tile=old as? AlbumTile ?: AlbumTile()
                    val album=getItem(i)
                    art.bind(tile.cover,album.image,true)
                    tile.title.text=album.title
                    tile.isSelected=grid.hasFocus() && grid.selectedItemPosition==i
                    return tile
                }
            }
            grid.adapter=adapter
            body.addView(grid,LinearLayout.LayoutParams(fill,0,1f))
            grid.setOnItemClickListener{_,_,i,_->
                val album=data.albums[i]
                val snapshot=data
                val last=loaded
                pages.add{artistPage(id,name,image,section,last,i,snapshot)}
                openGroup("album",album.id,"",album.title,album.image,name)
            }
            if(!railTouched)grid.requestFocus()
            grid.setSelection(selected)
            if(data.albums.isEmpty())status.text="Нет альбомов"
        }
        fun more(){
            if(busy || !data.hasMore || version!=token)return
            busy=true
            failed=false
            status.text="Загрузка…"
            val next=loaded+1
            task=bg.submit{
                val answer=runCatching{api.artistPage(id,section,next)}
                ui.post{
                    if(token!=version || !isAttachedToWindow)return@post
                    busy=false
                    answer.onSuccess{part->
                        loaded=next
                        status.text=""
                        val songs=(data.tracks+part.tracks).distinctBy{it.id}
                        val albums=(data.albums+part.albums).distinctBy{it.id}
                        val grew=songs.size>data.tracks.size || albums.size>data.albums.size
                        data=part.copy(tracks=songs,albums=albums,hasMore=part.hasMore && grew)
                        if(tracks){
                            rows.clear()
                            rows.addAll(songs(data.tracks,"artist",name))
                        }
                        adapter.notifyDataSetChanged()
                    }.onFailure{
                        failed=true
                        status.text="↓  Повторить загрузку"
                    }
                }
            }
        }
        val columns=if(tracks)1 else 6
        view.setOnKeyListener{_,key,event->
            if(event.action!=KeyEvent.ACTION_DOWN)false
            else if(key==19 && view.selectedItemPosition<columns)true
            else if(key==20 && view.selectedItemPosition/columns>=(view.count-1)/columns){
                if(failed)more()
                true
            }else false
        }
        view.setOnScrollListener(object:AbsListView.OnScrollListener{
            override fun onScrollStateChanged(v:AbsListView,state:Int){}
            override fun onScroll(v:AbsListView,first:Int,visible:Int,total:Int){
                if(!failed && total>0 && first+visible+6>=total)more()
            }
        })
    }

    private fun artistPage(id:String,name:String,image:String,section:String="overview",number:Int=0,
                           selected:Int=0,cached:YandexMusicApi.ArtistPage?=null){
        page("")
        val token=version
        val wait=text("Загружаем музыку…")
        body.addView(wait,fill,px(80))
        fun render(data:YandexMusicApi.ArtistPage){
            val portrait=image.ifBlank{data.portrait}
            body.removeView(wait)
            val summary=section=="overview"
            val header=LinearLayout(host).apply{gravity=Gravity.CENTER_VERTICAL}
            body.addView(header,fill,px(112))
            val pic=coverView(true)
            header.fixed(pic,96,96)
            art.bind(pic,portrait)
            val title=if(summary)name else name+"  ·  "+(if(section=="tracks")"Все треки" else "Все альбомы")
            header.addView(text(title,31).apply{setTypeface(null,Typeface.BOLD)},LinearLayout.LayoutParams(0,fill,1f))
            fun restore(position:Int){pages.add{artistPage(id,name,portrait,section,number,position,data)}}
            fun buttonAt(label:String,fn:()->Unit){
                header.fixed(button(label,false,fn),218,58)
                header.fixed(View(host),12,1)
            }
            if(!summary){
                artistCatalog(id,name,image,section,number,selected,data,header)
                return
            }
            buttonAt("Все треки"){restore(-1);artistPage(id,name,portrait,"tracks")}
            buttonAt("Все альбомы"){restore(-2);artistPage(id,name,portrait,"albums")}
            fun heading(label:String){
                body.addView(text(label,25).apply{setTypeface(null,Typeface.BOLD)},fill,px(48))
            }
            val buttons=header.getFocusables(FOCUS_FORWARD)
            val entries=songs(data.tracks,"artist",name)
            val targets=mutableListOf<View>()
            if(entries.isNotEmpty()){
                heading("Популярные треки")
                entries.take(3).forEach{e->
                    val cell=Cell().apply{
                        bind(e)
                        tag=e
                        action{e.run()}
                        e.hold?.let{fn->setOnLongClickListener{fn();true}}
                    }
                    body.addView(cell,LinearLayout.LayoutParams(fill,px(70)))
                    targets.add(cell)
                }
            }
            if(data.albums.isNotEmpty())heading(data.albumHeading)
            data.albums.take(6).chunked(6).forEach { discs->
                val row=LinearLayout(host)
                body.addView(row,fill,px(252))
                discs.forEach { album->
                    val position=targets.size
                    val tile=FrameLayout(host)
                    val artView=coverView()
                    tile.at(artView,12,9,184,184)
                    art.bind(artView,album.image)
                    tile.at(text(album.title,21),0,194,208,46)
                    tile.action{
                        restore(position)
                        openGroup("album",album.id,"",album.title,album.image,name)
                    }
                    row.fixed(tile,208,248)
                    targets.add(tile)
                }
            }
            targets.take(if(entries.isNotEmpty())1 else 6).forEach{v->
                v.setOnKeyListener{_,key,event->
                    key==19 && event.action==KeyEvent.ACTION_DOWN && buttons.first().requestFocus()
                }
            }
            val focus=if(selected<0)buttons.getOrNull(-selected-1) else targets.getOrNull(selected)
            if(!rail.hasFocus() || !railTouched)(focus ?: buttons.firstOrNull())?.requestFocus()
        }
        if(cached!=null){render(cached);return}
        task=bg.submit{
            val response=runCatching{api.artistPage(id,section,number)}
            ui.post{
                if(version!=token || !isAttachedToWindow)return@post
                response.onSuccess{render(it)}.onFailure{
                    wait.text="Не удалось загрузить. Повторить"
                    wait.action{artistPage(id,name,image,section,number)}
                    if(!railTouched)wait.requestFocus()
                }
            }
        }
    }

    private fun notice(msg:String)=Toast.makeText(host,msg,Toast.LENGTH_SHORT).show()
    private fun actOnId(id:String){
        bg.execute{
            val track=runCatching{api.getTracksMeta(listOf(id)).firstOrNull()}.getOrNull()
            ui.post{if(isShown && track!=null)actions(track)}
        }
    }
    private fun directArtist(artist:YmArtist){
        if(artist.id.isNotBlank()){
            artistPage(artist.id,artist.name,"")
            return
        }
        page(artist.name)
        val token=version
        val wait=text("Загружаем исполнителя…")
        body.addView(wait,fill,px(80))
        task=bg.submit{
            val found=runCatching{api.resolveArtistId(artist.name)}
            ui.post{
                if(token!=version || !isAttachedToWindow)return@post
                val id=found.getOrNull()
                if(id!=null)artistPage(id,artist.name,"")
                else{
                    wait.text=if(found.isFailure)"Не удалось загрузить. Повторить" else "Нет однозначного совпадения. Открыть поиск"
                    wait.action{
                        if(found.isFailure)directArtist(artist)
                        else{query=artist.name;category=3;host.openBrowser(8)}
                    }
                    if(!railTouched)wait.requestFocus()
                }
            }
        }
    }

    private fun chooseArtist(label:String,credits:List<YmArtist> = emptyList()){
        fun find(artist:YmArtist){
            if(!isShown)host.openBrowser(2,artist)
            else{
                val previous=current
                pages.add{if(previous==2)exit(2) else open(previous)}
                directArtist(artist)
            }
        }
        val artists=credits.filter{it.name.isNotBlank()}.distinct().ifEmpty{
            TvNavigation.artistChoices(label,emptyList()).map{YmArtist(it)}
        }
        if(artists.isEmpty()){notice("Исполнитель не указан");return}
        if(artists.size==1){find(artists.first());return}
        val dialog=android.app.Dialog(host)
        val column=LinearLayout(host).apply{
            orientation=VERTICAL
            background=shape(0xff201e2c.toInt())
            setPadding(px(24),px(20),px(24),px(20))
            fixed(text("Выберите исполнителя",28).apply{setTypeface(null,Typeface.BOLD)},540,62)
        }
        val choices=LinearLayout(host).apply{orientation=VERTICAL}
        artists.forEach { artist->
            val row=text(artist.name,24)
            row.action{dialog.dismiss();find(artist)}
            choices.fixed(row,540,65)
        }
        column.fixed(ScrollView(host).apply{addView(choices,fill,wrap)},540,65*artists.size.coerceAtMost(8))
        dialog.setContentView(column)
        dialog.window?.setBackgroundDrawableResource(android.R.color.transparent)
        dialog.show()
        choices.getChildAt(0).requestFocus()
    }

    fun actions(t:YmTrack){
        val dialog=android.app.Dialog(host)
        val col=LinearLayout(host).apply{
            orientation=VERTICAL
            background=shape(0xff201e2c.toInt())
            setPadding(px(24),px(25),px(24),px(25))
            fixed(text(t.displayTitle,29).apply{setTypeface(null,Typeface.BOLD)},540,48)
            fixed(text(t.artists,21).apply{setTextColor(0xffbbb7ca.toInt())},540,43)
        }
        fun item(label:String,doIt:()->Unit){
            val v=text(label,23)
            v.action{dialog.dismiss();doIt()}
            col.fixed(v,540,60)
        }
        item("Воспроизвести"){p.playTrackList(listOf(t),0,"track",t.title);exit(2)}
        item(if(t.liked)"Убрать из избранного" else "Мне нравится"){
            if(p.getSnapshot().currentTrack?.stableId==t.stableId)p.toggleLikeCurrent()
            else {
                val uid=account
                bg.execute{
                    val ok=runCatching{api.setTrackLiked(uid,t.id,!t.liked)}.getOrDefault(false)
                    ui.post{notice(if(ok)"Коллекция обновлена" else "Не удалось изменить коллекцию")}
                }
            }
        }
        if(p.getSnapshot().currentTrack!=null){
            item("Добавить в очередь"){p.insertTvTrack(t,false);notice("Добавлено в очередь")}
            item("Воспроизвести следующим"){p.insertTvTrack(t,true);notice("Добавлено следующим")}
        }
        if(t.albumId.isNotBlank())item("Перейти к альбому"){
            if(isShown){val prev=current;pages.add{open(prev)};openGroup("album",t.albumId,"",t.album,t.coverUri,t.artists,t.stableId)}
            else exit(6)
        }
        item("Найти исполнителя"){chooseArtist(t.artists,t.credits)}
        item("Волна по треку"){p.playMyWave("any","track:"+t.id);exit(2)}
        item("Отмена"){}
        dialog.setContentView(col)
        dialog.window?.setBackgroundDrawableResource(android.R.color.transparent)
        dialog.show()
        col.getChildAt(2).requestFocus()
    }
    private fun queuePage(){
        page("Очередь")
        list()
        val s=p.getSnapshot()
        show(p.tvQueue().mapIndexed{i,t->
            Entry(t.displayTitle,t.artists,t.coverUri,end=stamp(t.durationMs),now=i==s.currentIndex,hold={actions(t)}){
                p.playQueueIndex(i,t.stableId);exit(2)
            }
        },s.currentIndex,empty="Очередь пуста")
    }

    private fun home(){
        page("")
        homeVisible=true
        val stack=object:LinearLayout(host){
            override fun onMeasure(widthMeasureSpec:Int,heightMeasureSpec:Int){
                // Measure all shelves, including those outside the clipped viewport.
                super.onMeasure(widthMeasureSpec,View.MeasureSpec.makeMeasureSpec(0,View.MeasureSpec.UNSPECIFIED))
            }
        }.apply{orientation=VERTICAL;clipChildren=true}
        val scroller=FrameLayout(host).apply{
            clipChildren=true
            addView(stack,fill,wrap)
        }
        var targetY=0
        fun reveal(offset:Int){
            val y=offset.coerceIn(0,(stack.height-scroller.height).coerceAtLeast(0))
            if(y==targetY)return
            targetY=y
            stack.animate().cancel()
            if(duration==0L)stack.translationY=-y.toFloat()
            else stack.animate().translationY(-y.toFloat()).setDuration(duration+60)
                .setInterpolator(android.view.animation.DecelerateInterpolator()).start()
        }
        body.addView(scroller,fill,fill)
        val hero=FrameLayout(host).apply{
            background=GradientDrawable(GradientDrawable.Orientation.TL_BR,
                intArrayOf(0xff29164e.toInt(),0xff4a2090.toInt(),0xffae2167.toInt())).apply{cornerRadius=px(29).toFloat()}
            clipToOutline=true
        }
        val ribbon=WaveRibbon(host,duration>150)
        wave=ribbon
        hero.addView(ribbon,fill,fill)
        hero.at(text("Моя волна",62).apply{setTypeface(null,Typeface.BOLD)},30,29,610,90)
        val play=text("▶   Слушать",24).apply{
            setTypeface(null,Typeface.BOLD)
            gravity=Gravity.CENTER
            setTextColor(Color.BLACK)
            isFocusable=true
            fun style(f:Boolean){
                background=shape(gold).apply{cornerRadius=px(33).toFloat();if(f)setStroke(px(4),Color.WHITE)}
            }
            style(false)
            setOnFocusChangeListener{_,f->style(f)}
            setOnClickListener{
                val state=p.getSnapshot()
                // play() resumes the saved position or starts My Wave on an empty queue.
                if(!state.playing && !state.buffering)p.play()
                exit(2)
            }
        }
        hero.at(play,48,145,194,61)
        val tune=icon(R.drawable.ic_settings)
        tune.action{open(10)}
        tune.contentDescription="Настроение волны"
        hero.at(tune,265,146,60,60)
        stack.addView(hero,fill,px(251))
        val rows=mutableListOf<List<View>>(listOf(play,tune))
        fun navigate(view:View,row:Int,column:Int){
            view.setOnKeyListener{_,code,event->
                if(event.action!=KeyEvent.ACTION_DOWN || (code!=19 && code!=20))false
                else {
                    val next=row+if(code==19)-1 else 1
                    val choices=rows.getOrNull(next)
                    if(next<0){
                        lastContent=view
                        avatar.requestFocus()
                    }else if(choices!=null){
                        if(next==0)reveal(0)
                        choices[column.coerceAtMost(choices.lastIndex)].requestFocus()
                    }else true
                }
            }
        }
        navigate(play,0,0)
        navigate(tune,0,1)
        play.requestFocus()
        val token=version
        val ids=previous("recent")
        val uid=account
        val wait=text("Загружаем музыку…",23)
        stack.fixed(wait,800,102)
        fun shelf(title:String,data:List<YmTrack>,history:Boolean){
            if(data.isEmpty())return
            ui.post{
                if(token!=version || !isAttachedToWindow)return@post
                stack.removeView(wait)
                stack.fixed(text(title,31).apply{
                    setPadding(0,px(10),0,0);setTypeface(null,Typeface.BOLD)
                },1100,76)
                val belt=LinearLayout(host).apply{clipChildren=false;setPadding(px(5),px(6),0,px(8))}
                val strip=HorizontalScrollView(host).apply{
                    isHorizontalScrollBarEnabled=false
                    isFocusable=false
                    addView(belt,wrap,fill)
                }
                stack.addView(strip,fill,px(275))
                val tiles=mutableListOf<View>()
                val row=rows.size
                rows.add(tiles)
                data.take(14).forEachIndexed{i,t->
                    val tile=LinearLayout(host).apply{
                        orientation=VERTICAL
                        isFocusable=true
                        val pic=coverView()
                        fixed(pic,186,186)
                        art.bind(pic,t.coverUri,true)
                        val primary=text(t.displayTitle,22).apply{
                            setPadding(0,px(7),0,0);setTypeface(null,Typeface.BOLD)
                            ellipsize=TextUtils.TruncateAt.MARQUEE
                        }
                        fixed(primary,186,38)
                        fixed(text(t.artists,19).apply{setPadding(0,0,0,0);setTextColor(0xffb7b3c5.toInt())},186,28)
                        setOnFocusChangeListener{_,f->
                            primary.isSelected=f
                            pic.foreground=if(f)shape(Color.TRANSPARENT).apply{setStroke(px(5),Color.WHITE)}else null
                            if(f)reveal(strip.top-px(77))
                        }
                        tag=Entry(t.title,hold={actions(t)}){}
                        setOnClickListener{
                            returnCard=title+t.id
                            if(history)p.playRecent(t) else p.playTrackList(data,i,"playlist",title)
                            exit(2)
                        }
                        setOnLongClickListener{actions(t);true}
                    }
                    tiles.add(tile)
                    navigate(tile,row,i)
                    belt.fixed(tile,210,257)
                    if(returnCard==title+t.id){returnCard="";tile.post{if(tile.isShown && !railTouched)tile.requestFocus()}}
                }
            }
        }
        task=bg.submit{
            val recent=runCatching{historyTracks(ids)}.getOrDefault(emptyList())
            shelf("Недавно слушали",recent,true)
            val liked=runCatching{api.getLikedTracks(uid,40)}.getOrDefault(emptyList())
            shelf("Мне нравится",liked,false)
            val charts=runCatching{api.getChartTracks().second}.getOrDefault(emptyList())
            shelf("Чарт Яндекс Музыки",charts,false)
            ui.post{if(token==version && wait.parent!=null)wait.text="Нет подборок. Откройте поиск или запустите волну."}
        }
    }

    private fun previous(key:String):List<String> {
        val arr=JSONArray(prefs.getString(key+account,"[]"))
        return List(arr.length()){arr.optString(it)}
    }
    private fun historyTracks(ids:List<String>):List<YmTrack>{
        if(ids.isEmpty())return emptyList()
        val byId=api.getTracksMeta(ids).associateBy{it.id}
        return ids.mapNotNull{byId[it]}
    }
    private fun remember(key:String,value:String,n:Int) {
        if(value.isBlank() || account.isBlank()) return
        val values=(listOf(value)+previous(key)).distinct().take(n)
        prefs.edit().putString(key+account,JSONArray(values).toString()).apply()
    }
    private fun load(index:Int=0,focus:Boolean=true,fetch:()->List<Entry>){
        cancel()
        val token=version
        show(emptyList(),focus=false,empty="Загрузка…")
        task=bg.submit {
            val answer=runCatching {fetch()}
            ui.post {
                if(token==version && isAttachedToWindow) {
                    val retry=Entry("Не удалось загрузить. Повторить"){load(index,true,fetch)}
                    show(answer.getOrElse{listOf(retry)},index,focus)
                }
            }
        }
    }
    private var overview:ScrollView?=null
    private fun searchOverview(rows:List<Entry>, index:Int, focus:Boolean){
        val exact=rows.filter{it.title.equals(query.trim(),true)}
        val best=exact.firstOrNull{it.kind==3} ?: exact.firstOrNull() ?: rows.first()
        val stack=LinearLayout(host).apply{orientation=VERTICAL}
        val scroll=ScrollView(host).apply{
            isVerticalScrollBarEnabled=false
            isFocusable=false
            addView(stack,fill,wrap)
        }
        overview=scroll
        body.addView(scroll,LinearLayout.LayoutParams(fill,0,1f))
        var target:View?=null
        fun View.link(e:Entry){
            tag=e
            val pos=rows.indexOf(e)
            if(pos==index)target=this
            action { rowFocus=pos; e.run() }
            e.hold?.let { fn->setOnLongClickListener{fn();true} }
        }
        fun heading(s:String)=text(s,25).apply{setTypeface(typeface,android.graphics.Typeface.BOLD)}
        val top=LinearLayout(host)
        stack.addView(top,fill,px(314))
        val lead=LinearLayout(host).apply{orientation=VERTICAL}
        top.fixed(lead,445,314)
        lead.fixed(heading("Лучший результат"),435,48)
        val card=FrameLayout(host)
        lead.fixed(card,430,266)
        card.at(View(host).apply{background=shape(0x28b29aff)},4,4,422,258)
        val pic=coverView(best.circle)
        card.at(pic,22,17,150,150)
        art.bind(pic,best.image)
        card.at(heading(best.title),4,172,420,45)
        card.at(text(best.info.ifBlank{"Трек"},20).apply{alpha=.75f},4,212,420,39)
        card.link(best)
        val rest=rows.filter{it!==best}
        val tracks=rest.filter{it.kind==1}.take(4)
        val side=LinearLayout(host).apply{orientation=VERTICAL}
        top.addView(side,LinearLayout.LayoutParams(0,fill,1f))
        if(tracks.isNotEmpty()){
            side.addView(heading("Треки"),fill,px(48))
            tracks.forEach{ e->side.addView(Cell().apply{bind(e);link(e)},LinearLayout.LayoutParams(fill,px(66))) }
        }
        for((kind,label) in listOf(2 to "Альбомы",3 to "Исполнители",4 to "Плейлисты")){
            val items=rest.filter{it.kind==kind}.take(8)
            if(items.isEmpty())continue
            stack.addView(heading(label),fill,px(58))
            val strip=LinearLayout(host)
            stack.addView(HorizontalScrollView(host).apply{
                isHorizontalScrollBarEnabled=false
                isFocusable=false
                addView(strip,wrap,fill)
            },fill,px(232))
            items.forEach{ e->
                val tile=FrameLayout(host)
                strip.fixed(tile,205,232)
                val image=coverView(e.circle)
                tile.at(image,14,10,177,177)
                art.bind(image,e.image)
                tile.at(text(e.title,20),0,188,205,40)
                tile.link(e)
            }
        }
        if(focus)scroll.post{if(overview===scroll)(if(index<0)card else target ?: card).requestFocus()}
    }

    private fun searchRows(q:String,tab:Int):List<Entry> {
        val catalog=api.searchCatalogForAgent(q,types[tab],15,tvImages=true)
        if(!catalog.optBoolean("ok"))error("search")
        val groups=(1..4).filter{tab==0 || it==tab}.map { k ->
            val array=catalog.optJSONArray(types[k]+"s") ?: JSONArray()
            List(array.length()){i->
                val obj=array.getJSONObject(i)
                val id=obj.optString(if(k==4)"kind" else "id")
                val title=obj.optString("title").ifBlank{obj.optString("name")}
                val artist=obj.optString("artist").ifBlank{obj.optString("owner")}
                val uid=obj.optString("uid")
                val uri=obj.optString("art")
                val extra=listOf("","","Альбом","Исполнитель","Плейлист")[k]
                Entry(title,listOf(extra,artist).filter{it.isNotBlank()}.joinToString("  ·  "),uri,k==3,
                    kind=k,hold=if(k==1)({actOnId(id)}) else null){
                    remember("queries",q,10)
                    if(k==1){
                        p.playExact(kind="track",id=id,label=title,
                            trackIds=List(array.length()){j->array.getJSONObject(j).optString("id")}.drop(i+1))
                        exit(2)
                    }else openGroup(types[k],id,uid,title,uri,artist){ search(it) }
                }
            }
        }
        return TvNavigation.searchOrder(groups,tab==0)
    }
    private fun search(index:Int=-1,tabFocus:Boolean=false){
        page("")
        val field=EditText(host).apply{
            setText(query)
            setSelection(query.length)
            hint="Название песни, альбома или исполнитель"
            setTextColor(Color.WHITE)
            setHintTextColor(0xffc7c1d3.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_PX,px(28).toFloat())
            setSingleLine()
            imeOptions=EditorInfo.IME_ACTION_SEARCH
            setPadding(px(22),0,px(22),0)
            background=shape(0x28ffffff)
        }
        body.addView(field,fill,px(68))
        val tabs=line()
        labels.forEachIndexed{i,name->
            tabs.cell(button(name,i==category){category=i;search(tabFocus=true)})
        }
        currentTab=tabs.getChildAt(category)
        list()
        fun runQuery(focus:Boolean){
            val q=query.trim()
            val tab=category
            if(q.isEmpty())show(previous("queries").map {value->Entry(value,"Искали ранее"){query=value;search(0)}},
                focus=focus,empty="Введите запрос или выберите категорию")
            else load(if(tab==0)index else index.coerceAtLeast(0),focus){searchRows(q,tab)}
        }
        field.addTextChangedListener(object:TextWatcher{
            override fun beforeTextChanged(s:CharSequence?,a:Int,b:Int,c:Int){}
            override fun afterTextChanged(s:Editable?){}
            override fun onTextChanged(s:CharSequence?,a:Int,b:Int,c:Int){
                query=s.toString()
                cancel()
                show(emptyList(),focus=false,empty="Ищем…")
                ui.postDelayed({runQuery(false)},400)
            }
        })
        field.setOnEditorActionListener { _,_,_ ->
            hideIme()
            remember("queries",query.trim(),10)
            runQuery(true)
            true
        }
        field.setOnKeyListener { _,key,event ->
            if(key==KeyEvent.KEYCODE_DPAD_DOWN && event.action==KeyEvent.ACTION_DOWN){
                hideIme()
                tabs.getChildAt(category).requestFocus()
            }else false
        }
        field.onFocusChangeListener=OnFocusChangeListener{_,focused->
            if(!focused)hideIme()
            field.background=shape(if(focused)0x55ffffff else 0x28ffffff)
        }
        if(tabFocus || index>=0)tabs.getChildAt(category).requestFocus() else field.requestFocus()
        runQuery(index>=0)
    }
    private fun collection(tab:Int=0,index:Int=0){
        page("Коллекция")
        val tabs=line()
        listOf("Мне нравится","Плейлисты","Альбомы","Недавние").forEachIndexed{i,label->
            tabs.cell(button(label,tab==i){collection(i)})
        }
        list()
        val uid=account
        val recent=previous("recent")
        load(index){
            when(tab){
                1->api.getUserPlaylists(uid).map { pl->
                    Entry(pl.title,"Треков   "+pl.trackCount,pl.coverUrl){openGroup("playlist",pl.kind,pl.uid,pl.title,pl.coverUrl){collection(tab,it)}}
                }
                2->{
                    val saved=org.json.JSONObject(prefs.getString("albums"+uid,"{}") ?: "{}")
                    val local=saved.keys().asSequence().map{id->
                        val obj=saved.getJSONObject(id)
                        val name=obj.optString("title")
                        val image=obj.optString("art")
                        val who=obj.optString("artist")
                        Entry("♥  "+name,who,image){openGroup("album",id,"",name,image,who){collection(tab,it)}}
                    }.toList()
                    local+api.getLikedCollection(uid).tracks.filter {it.albumId.isNotBlank()&&!saved.has(it.albumId)}.distinctBy{it.albumId}.map {t->
                    Entry(t.album,t.artists,t.coverUri){openGroup("album",t.albumId,"",t.album,t.coverUri,t.artists){collection(tab,it)}}
                }
                }
                3->{
                    songs(historyTracks(recent),"history","Недавние")
                }
                else->songs(api.getLikedCollection(uid).tracks,"likes","Мне нравится")
            }
        }
    }
    private fun moods(){
        page("Моя волна")
        val orb=object:View(host){
            private val brush=Paint(Paint.ANTI_ALIAS_FLAG)
            override fun onDraw(canvas:Canvas){
                val time=if(duration==0L)0.0 else SystemClock.uptimeMillis()/650.0
                val colors=intArrayOf(0xffffb731.toInt(),0xffff7633.toInt(),0xffef59b9.toInt(),0xff45b8ed.toInt(),0xff9782fa.toInt())
                brush.color=colors[rowFocus.coerceIn(0,4)]
                for(i in -27..27){
                    val h=(14+45*kotlin.math.abs(kotlin.math.sin(time+i*.29))*kotlin.math.cos(i*.052)).toFloat()*unit
                    val x=width/2f+i*px(13)
                    canvas.drawRoundRect(x,height/2f-h,x+px(7),height/2f+h,8f,8f,brush)
                }
                if(duration>150 && isShown && hasWindowFocus())postInvalidateDelayed(40)
            }
        }
        wave=orb
        body.addView(orb,fill,px(157))
        list()
        show(YmWaveMood.values().map{m->Entry(m.label){p.playMyWave(m.key);exit(2)}})
    }
    private fun updateAvatar(){
        avatar.text=api.getCachedAccount().login.take(1).uppercase().ifEmpty{"Я"}
    }

    private fun accountPage(){
        page("")
        updateAvatar()
        val user=api.getCachedAccount()
        val signed=user.loggedIn
        val panel=FrameLayout(host).apply{
            background=GradientDrawable(GradientDrawable.Orientation.TL_BR,
                intArrayOf(0xff39265a.toInt(),0xff1a1729.toInt(),0xff191821.toInt())).apply{
                cornerRadius=px(34).toFloat()
            }
        }
        body.addView(panel,fill,px(634))
        val badge=text(if(signed)avatar.text.toString() else "Я",76).apply{
            gravity=Gravity.CENTER
            setTypeface(null,Typeface.BOLD)
            background=shape(0xff8953b9.toInt()).apply{cornerRadius=px(96).toFloat()}
        }
        panel.at(badge,68,67,184,184)
        panel.at(text(if(signed)"ВАШ АККАУНТ" else "ЯНДЕКС ID",20).apply{setTextColor(gold)},285,76,860,48)
        val title=if(signed)user.fullName.ifBlank{user.login} else "Вход в Яндекс Музыку"
        panel.at(text(title,43).apply{setTypeface(null,Typeface.BOLD)},285,123,878,74)
        val subtitle=when{
            !signed->"Выберите способ входа"
            user.hasPlus->"Яндекс Плюс  ·  Стандартное качество MP3/AAC"
            else->"Базовый аккаунт  ·  Стандартное качество MP3/AAC"
        }
        panel.at(text(subtitle,23).apply{setTextColor(0xffd3cde4.toInt())},285,197,882,50)
        val actions=LinearLayout(host)
        panel.at(actions,56,320,1148,84)
        if(signed){
            actions.cell(button("Настройки",true){open(11);pages.add{open(ACCOUNT)}})
            actions.cell(button("К музыке"){open(1)})
            actions.cell(button("Сервисы"){open(16)})
            actions.cell(button("Выйти из аккаунта"){
                authDialog=android.app.AlertDialog.Builder(host)
                    .setTitle("Выйти из Яндекс Музыки?")
                    .setMessage("Воспроизведение остановится. Для входа потребуется повторная авторизация.")
                    .setNegativeButton("Отмена",null)
                    .setPositiveButton("Выйти"){_,_->
                        pages.clear()
                        page("Выходим из аккаунта…")
                        val token=version
                        p.logout{ui.post{
                            updateAvatar()
                            if(version==token && isShown)open(ACCOUNT)
                        }}
                    }.show()
            })
        }else{
            actions.cell(button("Войти по QR",true){qrPage()})
            actions.cell(button("Браузер ТВ"){
                authDialog=host.showMusicPassport{verifyAccount(it)}
            })
            actions.cell(button("OAuth-токен"){tokenDialog()})
        }
        if(!signed)panel.at(button("Другие сервисы"){open(16)},64,446,341,64)
        else panel.at(text("Для смены аккаунта сначала выйдите из текущего.",22).apply{
            setTextColor(0xffbbb6ce.toInt())
        },49,448,1110,60)
        actions.getChildAt(0).requestFocus()
    }

    private fun tokenDialog(){
        val field=EditText(host).apply{
            hint="OAuth-токен или ссылка после входа"
            inputType=InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
            setSingleLine()
            isSaveEnabled=false
            if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.O) {
                importantForAutofill=View.IMPORTANT_FOR_AUTOFILL_NO
            }
        }
        authDialog=android.app.AlertDialog.Builder(host)
            .setTitle("Вход в Яндекс Музыку").setView(field)
            .setPositiveButton("Войти"){_,_->verifyAccount(field.text.toString())}
            .setNegativeButton("Отмена",null).show()
    }

    private fun verifyAccount(raw:String){
        val value=YandexMusicApi.normalizeOAuthToken(raw)
        if(value.isBlank()){notice("Введите токен");return}
        page("Проверяем вход…")
        val token=version
        p.setOAuthToken(value,onResult={ok->
            ui.post{
                if(token==version && isShown){
                    updateAvatar()
                    if(ok)open(1)
                    else{
                        notice("Войти не удалось. Проверьте подключение и повторите вход")
                        accountPage()
                    }
                }
            }
        })
    }

    fun startAccountQr(){
        if(current==ACCOUNT && !api.hasToken())qrPage()
    }

    fun pauseLogin(){
        if(qrVisible)accountPage()
    }

    private fun qrPage(){
        page("")
        qrVisible=true
        val token=version
        val pane=FrameLayout(host).apply{background=shape(0xff1c1929.toInt())}
        body.addView(pane,fill,px(640))
        val qr=ImageView(host).apply{
            setBackgroundColor(Color.WHITE)
            setPadding(px(20),px(20),px(20),px(20))
            visibility=INVISIBLE
        }
        pane.at(qr,55,98,440,440)
        pane.at(text("Вход по QR-коду",39).apply{setTypeface(null,Typeface.BOLD)},536,86,675,80)
        pane.at(text("Наведите камеру телефона на код или откройте ya.ru/device и введите код подтверждения.",25).apply{
            isSingleLine=false
            maxLines=4
            setTextColor(0xffccc7dd.toInt())
        },536,170,643,147)
        val code=text("Получаем код…",34).apply{setTextColor(gold)}
        pane.at(code,536,324,668,89)
        val retry=button("Новый код"){qrPage()}
        pane.at(retry,554,459,240,64)
        pane.at(button("Назад"){accountPage()},810,459,185,64)
        retry.requestFocus()
        fun publish(block:()->Unit){
            ui.post{if(version==token && isShown && qrVisible)block()}
        }
        task=bg.submit{
            val session=api.requestDeviceCode().getOrNull()
            if(session==null){publish{code.text="Не удалось получить код"};return@submit}
            if(Thread.currentThread().isInterrupted)return@submit
            val bitmap=QrGenerator.generateBitmap(session.verificationUrl,px(400))
            publish{
                if(bitmap!=null){qr.setImageBitmap(bitmap);qr.visibility=VISIBLE}
                code.text=session.userCode
            }
            val end=SystemClock.elapsedRealtime()+session.expiresInSec*1000L
            var interval=session.intervalSec.coerceAtLeast(3)
            var failures=0
            while(SystemClock.elapsedRealtime()<end){
                try{Thread.sleep(interval*1000L)}catch(_:InterruptedException){return@submit}
                if(SystemClock.elapsedRealtime()>=end)break
                when(val answer=api.pollDeviceToken(session.deviceCode)){
                    is YandexMusicApi.DevicePollResult.Pending->failures=0
                    is YandexMusicApi.DevicePollResult.SlowDown->interval+=5
                    is YandexMusicApi.DevicePollResult.Authorized->{
                        publish{verifyAccount(answer.accessToken)}
                        return@submit
                    }
                    is YandexMusicApi.DevicePollResult.Expired->break
                    is YandexMusicApi.DevicePollResult.Error->if(++failures>=3)break
                }
            }
            publish{qr.visibility=INVISIBLE;code.text="Запросите новый код"}
        }
    }

    private fun legacy(tab:String="",provider:String="yandex"){
        host.startActivity(Intent(host,YandexMusicActivity::class.java).putExtra("provider",provider)
            .putExtra("tab",tab).putExtra("from_tv",true))
    }
    private fun providers(){
        page("Музыкальный сервис")
        list()
        show(TvNavigation.services.map{provider->
            Entry(MusicHomeDisplayPolicy.sourceLabel(provider)){
                if(provider=="yandex" || provider=="radio"){
                    val token=version
                    if(task?.isDone==false)return@Entry
                    task=bg.submit{
                        val ok=runCatching{providerRequest(provider)}.isSuccess
                        ui.post{
                            if(token!=version || !isShown)return@post
                            if(!ok)notice("Не удалось сохранить выбор сервиса")
                            if(provider=="yandex")open(1)
                            else host.startActivity(Intent(host,RadioActivity::class.java))
                        }
                    }
                }else legacy(provider=provider)
            }
        })
    }
    private fun options(index:Int=0){
        page("Настройки музыки")
        list()
        fun toggle(key:String,name:String,default:Boolean=true):Entry{
            val on=prefs.getBoolean(key,default)
            return Entry(name,if(on)"Вкл" else "Выкл"){prefs.edit().putBoolean(key,!on).apply();options(rowFocus)}
        }
        val mode=prefs.getInt("motion",0)
        val idle=prefs.getInt("idle",15)
        show(listOf(
            Entry("Музыкальный сервис"){pages.add{options(0)};providers()},
            Entry("Аккаунт Яндекса",api.getCachedAccount().login.ifBlank{"Войти"}){
                open(ACCOUNT)
                pages.add{open(11);result?.setSelection(1)}
            },
            toggle("auto","Открывать при запуске музыки"),
            Entry("Режим прослушивания",if(idle==0)"Выкл" else "$idle с"){
                prefs.edit().putInt("idle",when(idle){15->30;30->60;60->0;else->15}).apply();options(rowFocus)
            },
            toggle("saver","Музыкальная заставка через минуту"),
            toggle("color","Динамический фон"),toggle("preview","Дальше в очереди"),
            toggle("oled","Смещение обложки для OLED"),
            Entry("Анимации",listOf("Полные","Лёгкие","Выкл")[mode]){
                prefs.edit().putInt("motion",(mode+1)%3).apply();options(rowFocus)
            },
            Entry("Защита от повторов в «Моей волне»",
                if(p.repeatWindow==0)"Выкл" else "Последние "+p.repeatWindow+" треков"){
                val windows=WaveRepeatFilter.windows
                p.repeatWindow=windows[(windows.indexOf(p.repeatWindow)+1)%windows.size]
                options(rowFocus)
            },
            Entry("Всегда перемешивать треки", if(p.alwaysShuffle)"Вкл" else "Выкл"){
                p.setAlwaysShuffle(!p.alwaysShuffle)
                options(rowFocus)
            },
            Entry("F_ckCensor"){legacy("fkcensor")},
            Entry("Вернуть классический интерфейс","Обратно через кнопку «ТВ»"){
                prefs.edit().putBoolean("classic",true).apply()
                legacy()
                host.finish()
            },
            Entry("Очистить локальную историю"){
                prefs.edit().remove("queries"+account).remove("recent"+account).apply()
                Toast.makeText(host,"История очищена",Toast.LENGTH_SHORT).show()
            }
        ),index)
    }
    fun open(id:Int,artist:YmArtist?=null){
        if(TvNavigation.requiresLogin(id,api.hasToken())){open(ACCOUNT);return}
        pages.clear()
        fromPlayer=id==0
        current=id
        background.alpha=if(fromPlayer)0 else 255
        for(i in 0 until childCount){
            val child=getChildAt(i)
            if(child!==rail && child!==shade)child.visibility=if(fromPlayer)INVISIBLE else VISIBLE
        }
        shade.layoutParams=FrameLayout.LayoutParams(fill,if(fromPlayer)fill else px(725)).apply{
            topMargin=if(fromPlayer)0 else px(85)
        }
        railTouched=false
        if(rail.hasFocus())findFocus()?.clearFocus()
        updateRail()
        when(id){
            0->{
                cancel()
                hideIme()
                railTouched=true
                rail.getChildAt(0).requestFocus()
                updateRail()
            }
            ACCOUNT->accountPage()
            1->home()
            2->artist?.let{directArtist(it)}
            6->p.getSnapshot().currentTrack?.let{openAlbum(it)}
            7->queuePage()

            8->search()
            9->collection()
            10->moods()
            11->options()
            16->providers()
            17->collection(3)
        }
    }
}
