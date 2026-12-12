"use strict";
window.createStationPanel = function({api, switchTab, showToast, pushSystemVolume, loadApps, safeMediaUrl}) {
  const $ = id => document.getElementById(id);
  const el = (tag, text, cls="") => {
    const n=document.createElement(tag);
    if(text!=null) n.textContent=text;
    n.className=cls;
    return n;
  };
  const button=(text,action,title=text) => {
    const b=el("button",text,"btn btn-sm");
    b.type="button"; b.onclick=action; b.setAttribute("aria-label",title); return b;
  };
  const post=(action,body={})=>api("/api/panel","POST",{...body,action});
  const read=(key,d)=>{try{return JSON.parse(localStorage.getItem("panel."+key))??d;}catch{return d;}};
  const save=(key,v)=>{try{localStorage.setItem("panel."+key,JSON.stringify(v));}catch{}};
  const mode=level=>{
    document.body.classList.toggle("simple-panel",level==="simple");
    document.querySelectorAll("[data-level]").forEach(b=>{
      const active=b.dataset.level===level;
      b.classList.toggle("active",active);b.setAttribute("aria-pressed",active);
    });
    save("level",level);
  };
  document.querySelectorAll("[data-level]").forEach(b=>b.onclick=()=>mode(b.dataset.level));
  mode(read("level","simple")==="full"?"full":"simple");
  document.querySelectorAll("[data-close]").forEach(b=>b.onclick=()=>b.closest("dialog").close());
  document.querySelectorAll("[data-fire]").forEach(b=>b.onclick=()=>{
    $(b.dataset.fire==="btnMusicPlayPause"&&!hasTrack?"btnQuickMusic":b.dataset.fire).click();
  });
  document.querySelectorAll("[data-step]").forEach(b=>b.onclick=()=>volume(+$("dashVol").value+Number(b.dataset.step)));
  function volume(p) {
    $("dashVol").value=Math.min(100,Math.max(0,p));
    $("dashPercent").textContent=$("dashVol").value+"%";
    pushSystemVolume(+$("dashVol").value);
  }
  $("dashVol").oninput=e=>volume(+e.target.value);
  const go=(tab,target)=>{
    switchTab(tab);
    if(target) requestAnimationFrame(()=>$(target).scrollIntoView({block:"center"}));
    else window.scrollTo(0,0);
  };
  document.querySelectorAll("[data-goto]").forEach(b=>b.onclick=()=>go(b.dataset.goto,b.dataset.target));
  $("dashMore").onclick=()=>{
    $("moreButtons").replaceChildren();
    for(const tab of ["sound","home","plugins","system"]) {
      const t=document.querySelector('#tabNav [data-tab="'+tab+'"]');
      const b=button(t.dataset.title,()=>{$("morePanel").close();go(tab);});
      b.prepend(t.querySelector("svg").cloneNode(true));
      $("moreButtons").append(b);
    }
    $("morePanel").showModal();
  };
  const labels={music:"Музыка",volume:"Громкость",quick:"Быстрые действия",tv:"Телевизор",screen:"Матрица"};
  function orderList(root,items,refresh) {
    root.replaceChildren();
    items.forEach((item,i)=>{
      const row=el("div",null,"order-line");
      const check=el("input");check.type="checkbox";check.checked=!item.hidden;
      check.onchange=()=>{item.hidden=!check.checked;refresh();};
      const name=el("label",item.name);name.prepend(check);
      const shift=d=>{
        items.splice(i,1);items.splice(i+d,0,item);
        refresh();orderList(root,items,refresh);
        root.children[i+d]?.querySelector("input").focus({preventScroll:true});
      };
      const up=button("↑",()=>shift(-1),item.name+" выше");
      const down=button("↓",()=>shift(1),item.name+" ниже");
      up.disabled=i===0;down.disabled=i===items.length-1;
      row.append(name,up,down);root.append(row);
    });
  }
  const defaults=()=>Object.entries(labels).map(([id,name])=>({id,name,hidden:false}));
  let widgets=defaults();
  const prev=read("widgets",[]);
  if(Array.isArray(prev)) {
    const ids=[...new Set(prev.map(w=>w?.id).filter(id=>Object.keys(labels).includes(id)))];
    widgets=ids.map(id=>({id,name:labels[id],hidden:prev.find(w=>w?.id===id).hidden===true}))
      .concat(widgets.filter(w=>!ids.includes(w.id)));
  }
  function arrange(){
    for(const w of widgets) {
      const box=document.querySelector('[data-widget="'+w.id+'"]');
      box.hidden=w.hidden;
      $("dashGrid").append(box);
    }
    const grid=$("dashGrid");
    grid.classList.toggle("empty",widgets.every(w=>w.hidden));
    // Fill each row, keeping the order selected in the editor even with hidden tiles.
    let row=[];
    for(const w of widgets) {
      const tile=grid.querySelector('[data-widget="'+w.id+'"]');
      tile.style.removeProperty("--span");
      if(w.hidden)continue;
      if(w.id==="quick"){ row=[]; continue; }
      row.push(tile);
      if(row.length===1)tile.style.setProperty("--span","12");
      else{
        const n=row[0].dataset.widget==="music"?8:w.id==="music"?4:6;
        row[0].style.setProperty("--span",n);
        tile.style.setProperty("--span",12-n);
        row=[];
      }
    }
    save("widgets",widgets);
    if(document.body.classList.contains("tab-overview")) preview();
  }
  $("dashEdit").onclick=()=>{orderList($("widgetList"),widgets,arrange);$("dashDialog").showModal();};
  $("resetWidgets").onclick=()=>{widgets=defaults();arrange();orderList($("widgetList"),widgets,arrange);};
  let layout,layoutId=0;
  const widgetTitles={eq:"Эквалайзер",bt:"Bluetooth",weather:"Погода",remote:"Пульт"};
  function tvMock() {
    const theme=layout.themes.find(t=>t.id===layout.theme);
    $("tvMock").style.background="linear-gradient(140deg,"+theme.base+","+theme.accent+")";
    for(const [id,keys] of [["tvLeft",["eq","bt"]],["tvRight",["weather","remote"]]])
      $(id).replaceChildren(...keys.filter(k=>layout.widgets[k]).map(k=>el("span",widgetTitles[k])));
  }
  async function editor(){
    $("tvForm").hidden=true;$("layoutMsg").textContent="Получаю настройки ТВ…";
    try{
      const id=++layoutId;
      const reply=await post("layout");
      if(id!==layoutId || !$("tvLayout").open)return;
      layout=reply;
      $("tvTheme").replaceChildren(...layout.themes.map(t=>new Option(t.title,t.id)));
      $("tvTheme").value=layout.theme;
      $("tvTheme").onchange=e=>{layout.theme=e.target.value;tvMock();};
      $("tvWidgets").replaceChildren();
      for(const [k,name] of Object.entries(widgetTitles)){
        const label=el("label",name),check=el("input");check.type="checkbox";check.checked=layout.widgets[k];
        check.onchange=()=>{layout.widgets[k]=check.checked;tvMock();};
        label.prepend(check);$("tvWidgets").append(label);
      }
      tvMock();orderList($("tvApps"),layout.apps,()=>{});
      $("layoutMsg").textContent="Схема расположения виджетов и палитра обоев";
      $("tvForm").hidden=false;
    } catch(e){$("layoutMsg").textContent=e.message;}
  }
  $("tvApply").onclick=async()=>{
    $("tvApply").disabled=true;
    $("tvForm").inert=true;
    try{
      await post("save",{theme:layout.theme,widgets:layout.widgets,apps:layout.apps.map(({id,hidden})=>({id,hidden}))});
      $("tvLayout").close();showToast("Настройки ТВ сохранены");
    } catch(e){$("layoutMsg").textContent=e.message;$("tvLayout").scrollTop=0;}
    finally{$("tvApply").disabled=false;$("tvForm").inert=false;}
  };
  let market=[],filter="all",shopId=0,pollTimer,installing=false;
  const running=t=>["download","verify","install"].includes(t?.stage);
  function renderMarket(){
    const root=$("marketList");root.replaceChildren();
    const q=$("marketSearch").value.trim().toLowerCase();
    for(const item of market){
      if((filter==="installed"&&item.current<0)||(filter==="update"&&item.state!=="update"))continue;
      if(![item.name,item.group,item.id].join(" ").toLowerCase().includes(q))continue;
      const card=el("article",null,"market-card"),line=el("div",null,"row-between");
      const title=el("strong",item.name);
      line.append(title);
      if(["update","install"].includes(item.state)){
        const b=button(item.state==="update"?"Обновить":"Установить",async()=>{
          if(installing||!confirm(b.textContent+" «"+item.name+"» "+item.version+" на станции?"))return;
          installing=true;renderMarket();
          try{track(await post("install",{id:item.id,code:item.code,sha:item.sha}));}
          catch(e){installing=false;$("marketProgress").textContent=e.message;renderMarket();}
        });
        b.disabled=installing;b.classList.add("btn-accent");line.append(b);
      }else line.append(el("small",item.state==="blocked"?"Недоступно":"Установлено"));
      const details=el("details");
      details.append(el("summary",item.group+" · "+(item.installed?item.installed+(item.state==="update"?" → "+item.version:""):item.version)+" · "+item.size),
        el("p",item.description), el("p",item.changes),el("small",item.id));
      card.append(line,details);root.append(card);
    }
    if(!root.childElementCount)root.append(el("p","Нет подходящих приложений","hint"));
    $("marketFilter").querySelector('[data-filter="update"]').textContent="Обновления · "+market.filter(a=>a.state==="update").length;
  }
  function track(t){
    clearTimeout(pollTimer);installing=running(t);
    const stage={download:"Загрузка",verify:"Проверка",install:"Установка",done:"Готово",failed:"Ошибка"};
    $("marketProgress").textContent=stage[t?.stage]?t.name+" · "+stage[t.stage]+" "+(t.message||t.percent+"%"):"";
    if(!installing){renderMarket();return;}
    if(!$("tvMarket").open)return;
    pollTimer=setTimeout(async()=>{
      try{
        const next=await post("progress");
        track(next);
        if(next.stage==="done"&&$("tvMarket").open){loadApps();shop(false);}
      }catch(e){$("marketProgress").textContent=e.message;}
    },900);
  }
  async function shop(refresh){
    const id=++shopId;
    $("marketMsg").textContent="Проверяю каталог…";$("marketRefresh").disabled=true;
    try{
      const items=[];
      let page=0,reply,attempt=0;
      do{
        reply=await post("catalog",{page,refresh});
        refresh=false;
        if(id!==shopId)return;
        if(reply.checking){
          if(++attempt>75)throw Error("Проверка заняла слишком много времени");
          await new Promise(resolve=>setTimeout(resolve,700));continue;
        }
        items.push(...reply.items);page++;
      }while((reply.checking||reply.more)&&id===shopId);
      if(id!==shopId)return;
      market=items;
      $("marketMsg").textContent=(reply.warning||({NETWORK:"Онлайн",CACHE:"Сохранённый каталог",BUNDLED:"Встроенный каталог"})[reply.source])+" · "+items.length;
      track(reply.task);renderMarket();
    }catch(e){if(id===shopId)$("marketMsg").textContent=e.message;}
    finally{if(id===shopId)$("marketRefresh").disabled=false;}
  }
  $("marketSearch").oninput=renderMarket;
  $("marketFilter").querySelectorAll("button").forEach(b=>b.onclick=()=>{
    filter=b.dataset.filter;
    $("marketFilter").querySelectorAll("button").forEach(x=>x.classList.toggle("active",x===b));renderMarket();
  });
  $("tvMarket").onclose=()=>{shopId++;clearTimeout(pollTimer);};
  $("marketRefresh").onclick=()=>shop(true);
  document.querySelectorAll("[data-open]").forEach(b=>b.onclick=()=>{
    $(b.dataset.open).showModal();
    if(b.dataset.open==="tvLayout")editor();else shop(true);
  });
  const scratch=document.createElement("canvas");
  scratch.width=25;scratch.height=16;
  const buf=scratch.getContext("2d",{willReadFrequently:true});
  let timer=0,dialog=false,paused=matchMedia("(prefers-reduced-motion: reduce)").matches,
      pixels=null,lastKey="",seq=0,hasTrack=false,loaded=false;
  const settings=()=>({style:$("scrFace").value,...Object.fromEntries(["background","glitches","emotions","effects"].map(k=>
    [k,$("scr"+k[0].toUpperCase()+k.slice(1)).checked]))});
  function drawTime(time) {
    const digits=["6999996","2622227","691248f","e11611e","226aaf2","f88e11e","688e996","f112244","6996996","6997116"];
    [...time].forEach((ch,i)=>{
      if(ch===":"){buf.fillRect(12,6,1,1);buf.fillRect(12,9,1,1);return;}
      [...digits[Number(ch)]].forEach((row,y)=>{
        for(let x=0;x<4;x++)if(parseInt(row,16)&(8>>x))buf.fillRect([2,7,0,14,19][i]+x,5+y,1,1);
      });
    });
  }
  function draw(canvas,mode,i){
    const c=canvas.getContext("2d");
    c.clearRect(0,0,300,192);buf.clearRect(0,0,25,16);
    buf.fillStyle=$("scrColor").value;
    if(mode==="clock"){
      drawTime(new Date().toTimeString().slice(0,5));
    }else if(mode==="text"){
      const str=$("scrText").value;
      buf.font="bold 11px Arial";
      const w=buf.measureText(str).width;
      buf.fillText(str,Math.round(25-(i+23)%(26+w)),11);
    }else if(mode==="spectrum"){
      const style=$("visualizerStyle").value;
      for(let x=0;x<25;x+=2){
        const h=Math.round(2+11*Math.abs(Math.sin(.3*x+i*.13)*Math.cos(.5*x+i*.03)));
        buf.fillRect(x,/wave|mirror/.test(style)?8-h/2:16-h,1,h);
      }
    }else if(mode==="snake"){
      for(let n=0;n<28;n++){
        const p=(i+400-n)%400;
        buf.fillRect(Math.floor(p/25)%2?24-p%25:p%25,Math.floor(p/25),1,1);
      }
    }
    const data=buf.getImageData(0,0,25,16).data;
    for(let n=0;n<400;n++){
      const offset=1200*(i%60)+3*n;
      const rgb=mode==="face"?(pixels?pixels.slice(offset,offset+3):[0,0,0]):
        [0,1,2].map(j=>Math.round(data[4*n+j]*data[4*n+3]/255));
      c.fillStyle=rgb.some(v=>v>4)?"rgb("+rgb.join(",")+")":"#182131";
      c.beginPath();c.arc(n%25*12+6,Math.floor(n/25)*12+6,4.35,0,2*Math.PI);c.fill();
    }
  }
  async function preview(){
    clearInterval(timer);const request=++seq;
    if(!loaded||document.hidden)return;
    const main=document.body.classList.contains("tab-overview");
    if(main?document.querySelector('[data-widget="screen"]').hidden:!document.body.classList.contains("tab-sound"))return;
    const canvas=main?$("dashMatrix"):$("faceMatrix");
    const mode=(!main&&dialog)?"face":$("scrMode").value;
    $("previewPause").textContent=paused?"Запустить":"Пауза";
    $("previewFace").classList.toggle("active",dialog);
    $("previewScene").classList.toggle("active",!dialog);
    $("previewHint").textContent=mode==="face"?"Пример реакции на речь · 25 × 16":"Схематичный пример · 25 × 16";
    if(mode==="face"){
      const opts=settings(),key=JSON.stringify(opts);
      if(key!==lastKey){
        try{
          const reply=await post("preview",opts);
          if(request!==seq)return;
          const data=atob(reply.pixels);
          if(data.length!==72000)throw Error("Неполный кадр");
          pixels=Uint8Array.from(data,x=>x.charCodeAt(0));lastKey=key;
        }catch(e){
          if(request!==seq)return;
          $("previewHint").textContent=e.message;pixels=null;
        }
      }
    }
    let i=0;
    draw(canvas,mode,i);
    if(!paused&&mode!=="off")timer=setInterval(()=>draw(canvas,mode,++i),mode==="clock"?1000:84);
  }
  $("previewFace").onclick=()=>{dialog=true;preview();};
  $("previewScene").onclick=()=>{dialog=false;preview();};
  $("previewPause").onclick=()=>{paused=!paused;preview();};
  for(const id of ["scrFace","scrBackground","scrGlitches","scrEmotions","scrEffects","scrMode","scrText","scrColor","visualizerStyle","clockStyle"]){
    $(id).addEventListener("change",()=>{dialog=id==="scrFace"||!!$(id).closest("#faceStudio")&&$("scrMode").value!=="face";preview();});
  }
  document.addEventListener("visibilitychange",preview);
  arrange();
  $("dashArt").onerror=()=>{$("dashArt").hidden=true;};
  return {
    tab(name){
      $("dashMore").classList.toggle("active",["system","home","sound","plugins"].includes(name));
      if(name==="sound")lastKey="";
      preview();
    },
    sync(d,populate,pending){
      const cfg=d.config||{},m=d.music||{},au=d.audio||{},s=cfg.ledScreen||{};
      hasTrack=!!(m.playing||m.paused||m.title);
      $("dashDevice").textContent="OpenStation Max"+(d.firmwareVersion?"   ·   v"+d.firmwareVersion:"");
      $("dashSource").textContent=m.buffering?"Загрузка":m.playing?"Сейчас играет":m.paused?"На паузе":"Музыка";
      const src=safeMediaUrl(m.coverUrl);
      if($("dashArt").getAttribute("src")!==src){
        $("dashArt").hidden=!src;
        if(src)$("dashArt").src=src;else $("dashArt").removeAttribute("src");
      }
      $("dashMic").textContent=cfg.audio?.micMuted?"Выключен":"Включён";
      $("dashBt").textContent=d.bluetooth?.discoverable?"Поиск пары":d.bluetooth?.enabled?"Включён":"Выключен";
      $("dashTalk").textContent=d.assistant?.active?"Остановить":"Спросить";
      if(!pending&&typeof au.volumePercent==="number"){
        $("dashVol").value=au.volumePercent;
        $("dashPercent").textContent=au.volumePercent+"%";
      }
      $("dashScreenMode").textContent=({clock:"Часы",off:"Выключена",text:"Строка",face:"Лицо",snake:"Змейка",spectrum:"Спектр"})[s.mode]||"Экран";
      if(populate||!loaded){
        loaded=true;
        $("scrFace").value=s.faceStyle||"auto";
        for(const suffix of ["Background","Glitches","Emotions","Effects"])$("scr"+suffix).checked=s["face"+suffix]!==false;
        preview();
      }
    }
  };
};
