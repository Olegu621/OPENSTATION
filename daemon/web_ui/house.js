"use strict";
window.createHouse = function({api,showToast,haCall,loadHome}) {
  const $=id=>document.getElementById(id);
  const hasMatrix=()=>!["one","midi"].includes(window.__OPENSTATION_PLATFORM__);
  const hasZigbee=()=>window.__OPENSTATION_PLATFORM__!=="one";
  const defaultAction=()=>({op:hasMatrix()?"matrix":"say"});
  const el=(tag,text,cls="")=>{
    const n=document.createElement(tag); n.className=cls;
    if(text!=null)n.textContent=text;
    return n;
  };
  const button=(text,action,cls="")=>{
    const b=el("button",text,"btn btn-sm "+cls); b.type="button";b.onclick=action;return b;
  };
  const options=(select,rows,value)=>{
    select.replaceChildren(...rows.map(([key,title])=>new Option(title,key)));
    if(rows.some(([key])=>key===value))select.value=value;
  };
  const presets=[
    ["arrival","Я дома","Добро пожаловать домой","face_cat"],
    ["night","Спокойной ночи","Спокойной ночи","face_classic"],
    ["cinema","Кино","Режим кино включён","face_robot"]
  ];
  const metrics={temperature:["Температура","°C"],humidity:["Влажность","%"],soil_moisture:["Влажность почвы","%"],power:["Мощность","Вт"],
    energy:["Счётчик энергии","кВт·ч"],open:["Контакт",""],on:["Питание",""],motion:["Движение",""],
    light:["Освещённость","лк"],battery:["Заряд","%"]};
  const binary={open:["Закрыто","Открыто"],motion:["Нет движения","Движение"],on:["Выключено","Включено"]};
  const kind=key=>key.split("/").pop();
  const fmt=(n,d=1)=>Number(n).toLocaleString("ru",{maximumFractionDigits:d});
  const reading=s=>{
    const k=kind(s.key);
    if(binary[k])return binary[k][s.value]??String(s.value??"");
    const unit=metrics[k]?.[1]||"";
    return fmt(s.value,k==="energy"?3:1)+(unit?" "+unit:"");
  };
  const title=s=>(s.key.startsWith("zb:")?"Zigbee":"HA")+" · "+(s.label||s.key.split("/")[0])+" · "+(metrics[kind(s.key)]?.[0]||kind(s.key));
  const stamp=t=>new Date(t*1000).toLocaleString("ru",{day:"2-digit",month:"2-digit",hour:"2-digit",minute:"2-digit"});
  let home={rules:[],sensors:[],haDevices:[],rev:0},devices=[],timer,token=0,chartToken=0,active=false;
  const post=(op,fields={})=>api("/api/home","POST",{op,rev:home.rev,...fields});
  function warn(e){$("houseError").textContent=e.message;showToast(e.message,true);}
  // Favorites belong to this browser. Only store identifiers, never readings or actions.
  const favoriteKey="panel.favorites";
  const maxFavorites=4;
  function readFavorites(){
    try{
      const saved=JSON.parse(localStorage.getItem(favoriteKey));
      if(Array.isArray(saved))return [...new Set(saved.filter(k=>typeof k==="string"&&/^(rule|sensor):.+/.test(k)))].slice(0,maxFavorites);
    }catch{}
    return [];
  }
  let favorites=readFavorites(),overview=false,selectedSensor="",tabVersion=0;
  const pendingRuns=new Set();
  const favoriteBox=el("section");
  favoriteBox.id="houseFavorites";
  favoriteBox.hidden=true;
  favoriteBox.setAttribute("aria-label","Избранное");
  const favoriteGrid=el("div",null,"favorite-grid");
  favoriteBox.append(el("h2","Избранное"),favoriteGrid);
  $("dashGrid").before(favoriteBox);
  function isAvailable(key,data){
    return key.startsWith("rule:")?data.rules.some(r=>r.trigger==="manual"&&"rule:"+r.id===key):
      data.sensors.some(s=>"sensor:"+s.key===key);
  }
  function saveFavorites(next){
    favorites=next;
    try{localStorage.setItem(favoriteKey,JSON.stringify(next));return true;}catch{return false;}
  }
  function pinState(b,key,name){
    const pinned=favorites.includes(key);
    b.setAttribute("aria-pressed",String(pinned));
    b.title=pinned?"Убрать с главной":"На главную";
    b.setAttribute("aria-label",b.title+" · "+name);
    b.onclick=()=>{
      if(!active)return;
      const add=!favorites.includes(key);
      let next=favorites.filter(k=>k!==key);
      // Disappeared devices should not permanently occupy all four slots.
      if(add&&next.length>=maxFavorites)next=next.filter(k=>isAvailable(k,home));
      if(add&&next.length>=maxFavorites){
        showToast("На главной уже четыре избранных. Снимите звезду с одного из них.");
        return;
      }
      if(add)next.push(key);
      const saved=saveFavorites(next);
      pinState(b,key,name);
      showToast((add?"Добавлено на главную":"Убрано с главной")+(saved?"":" · до закрытия страницы"));
    };
  }
  function star(){
    const b=button("",null,"house-pin");
    const icon=document.createElementNS("http://www.w3.org/2000/svg","svg");
    icon.setAttribute("viewBox","0 0 24 24");
    icon.setAttribute("aria-hidden","true");
    const path=document.createElementNS(icon.namespaceURI,"path");
    path.setAttribute("d","M12 2.4 15 8.6 22 9.5 17 14.4 18.2 21.3 12 18 5.8 21.3 7 14.4 2 9.5 9 8.6Z");
    icon.append(path);b.append(icon);
    return b;
  }
  const sensorPin=star();
  sensorPin.id="sensorFavorite";
  const picker=el("div",null,"house-selector");
  $("houseSensor").before(picker);
  picker.append($("houseSensor"),sensorPin);

  function renderFavorites(data){
    const focus=document.activeElement?.dataset.favorite;
    const tiles=[];
    for(const key of favorites){
      const rule=data.rules.find(r=>r.trigger==="manual"&&"rule:"+r.id===key);
      const sensor=data.sensors.find(s=>"sensor:"+s.key===key);
      let tile;
      if(rule){
        tile=button("",()=>run(rule.id,data.rev,tile),"favorite-tile favorite-rule");
        tile.dataset.runRule=rule.id;
        tile.disabled=!rule.enabled||pendingRuns.has(rule.id);
        tile.append(el("strong",rule.name),el("small",!rule.enabled?"Выключено":pendingRuns.has(rule.id)?"Запуск…":"Запустить"));
      }else if(sensor){
        tile=button("",()=>{
          selectedSensor=sensor.key;
          document.querySelector('#tabNav [data-tab="home"]').click();
        },"favorite-tile favorite-sensor");
        tile.dataset.sensorKey=sensor.key;
        tile.append(el("strong",sensor.fresh?reading(sensor):"Нет данных"),
          el("small",sensor.label||metrics[kind(sensor.key)]?.[0]||kind(sensor.key)));
        tile.title=title(sensor);
      }else continue;
      tile.dataset.favorite=key;
      tiles.push(tile);
    }
    favoriteGrid.replaceChildren(...tiles);
    favoriteBox.hidden=!tiles.length;
    if(focus)tiles.find(t=>t.dataset.favorite===focus)?.focus({preventScroll:true});
  }
  async function refresh(){
    if(document.hidden||!(active||(overview&&favorites.length)))return;
    const seq=++token;
    try{
      const data=await api("/api/home");
      if(seq!==token||!data.rules)return;
      if(active)render(data);
      else if(overview)renderFavorites(data);
    }catch(e){
      if(seq!==token)return;
      if(active)$("houseError").textContent=e.message;
      if(overview)favoriteBox.hidden=true;
    }
  }
  async function change(op,args){
    ++token;
    const response=await post(op,args);
    if(op==="delete"&&favorites.includes("rule:"+args.id))saveFavorites(favorites.filter(k=>k!=="rule:"+args.id));
    ++token;
    if(active)render(response);
    else if(overview)renderFavorites(response);
  }
  async function run(id,rev=home.rev,tile=null){
    if(pendingRuns.has(id))return;
    pendingRuns.add(id);
    const view=tabVersion;
    try{
      if(tile){
        tile.disabled=true;
        tile.querySelector("small").textContent="Запуск…";
        // The run endpoint accepts an id. Recheck the version before dispatch
        // so an edited scenario cannot be launched from a stale favorite.
        const fresh=await api("/api/home");
        if(view!==tabVersion||document.hidden||!overview||!favorites.includes("rule:"+id))return;
        if(!Number.isInteger(rev)||fresh.rev!==rev||
           !fresh.rules.some(r=>r.id===id&&r.trigger==="manual"&&r.enabled)){
          showToast("Сценарий изменился. Проверьте его перед запуском.");
          return;
        }
      }
      await post("run",{id,rev});
      showToast("Сценарий в очереди");
    }catch(e){warn(e);}
    finally{
      setTimeout(()=>{
        pendingRuns.delete(id);
        if(overview||active&&!$("ruleDialog").open)refresh();
      },1100);
    }
  }
  // An unclaimed HA installation needs the owner's immediate attention.
  const ownerNotice=$("haLocalOnboarding");
  const showOnboarding=()=>{if(!ownerNotice.hidden)$("houseAssistant").open=true;};
  new MutationObserver(showOnboarding).observe(ownerNotice,{attributes:true,attributeFilter:["hidden"]});
  showOnboarding();

  function render(data){
    home=data;
    $("houseError").textContent=home.historyError?"Ошибка записи истории датчиков":"";
    $("houseHA").checked=home.ha;
    $("houseHAStatus").textContent=({off:hasZigbee()?"Опрос отключён. Встроенный Zigbee работает независимо.":"Опрос Home Assistant отключён.",
      waiting:"Жду первый ответ Home Assistant…",ok:"Синхронизация каждые 30 секунд",
      error:"Нет связи с Home Assistant. Проверьте подключение ниже."})[home.haStatus];
    const tiles=$("housePresets");tiles.replaceChildren();
    for(const [id,name,speech,animation] of presets) {
      const match=home.rules.find(r=>r.trigger==="manual"&&r.name.toLowerCase()===name.toLowerCase());
      const b=button("",()=>match?.enabled?run(match.id):edit(match||{
        name,trigger:"manual",actions:[...(hasMatrix()?[{op:"animation",target:animation}]:[]),{op:"say",text:speech}]
      }));
      const icon=el("img");icon.src="/sprites/"+({arrival:"sun",night:"moon",cinema:"tv"})[id]+".svg";icon.alt="";
      b.append(icon,el("strong",name),el("small",match?(match.enabled?"Запустить":"Выключено"):"Настроить"));
      tiles.append(b);
    }
    const root=$("rulesList");root.replaceChildren();
    $("rulesHint").textContent=home.rules.length?"Правила работают и при закрытом браузере.":"Выберите готовый сценарий или создайте правило.";
    $("ruleLog").hidden=!home.log.length;
    for(const r of home.rules){
      const row=el("article",null,"house-rule");
      const sensor=home.sensors.find(s=>s.key===r.source);
      const btnEventLabel=ev=>{
        const m=/^([1-4])_(single|double|hold)$/.exec(String(ev||""));
        if(m)return `Кнопка ${m[1]} · ${({single:"одиночное",double:"двойное",hold:"удержание"})[m[2]]}`;
        return ({single:"Одиночное",double:"Двойное",triple:"Тройное",quadruple:"Четверное",quintuple:"Пятикратное",many:"Несколько",hold:"Удержание",release:"Отпускание"})[ev]||ev;
      };
      const what=({manual:"Кнопка или голос",time:r.time,above:"Выше "+r.threshold,below:"Ниже "+r.threshold,
        rise:"Включение",fall:"Выключение",
        button:((devices.find(d=>"zb:"+d.ieee===r.source)?.name||r.source||"Кнопка")+" · "+btnEventLabel(r.event))})[r.trigger];
      const detail=r.trigger==="button"?what:(sensor?title(sensor)+" · "+(binary[kind(sensor.key)]?.[r.trigger==="rise"?1:0]||what):what);
      const t=el("div",null,"row-between");
      const enabled=button(r.enabled?"Вкл":"Выкл",()=>change("toggle",{id:r.id}).catch(warn),r.enabled?"house-on":"");
      enabled.setAttribute("aria-pressed",r.enabled);enabled.setAttribute("aria-label",r.name+" • "+enabled.textContent);
      t.classList.add("house-rule-head");
      t.append(el("strong",r.name));
      if(r.trigger==="manual"){
        const pin=star();
        pin.dataset.pinRule=r.id;
        pinState(pin,"rule:"+r.id,r.name);
        t.append(pin);
      }
      t.append(enabled);
      const controls=el("div",null,"house-buttons");
      if(r.enabled)controls.append(button("Запустить",()=>run(r.id)));
      controls.append(button("Изменить",()=>edit(r)),button("Удалить",()=>{
        if(confirm("Удалить «"+r.name+"»?"))change("delete",{id:r.id}).catch(warn);
      }));
      row.append(t,el("p",detail+" · действий "+r.actions.length,"hint"),controls);root.append(row);
    }
    $("houseLog").replaceChildren(...home.log.map(item=>el("p",stamp(item.at)+" · "+item.name+" · "+item.status)));
    const sel=$("houseSensor");
    options(sel,home.sensors.map(s=>[s.key,title(s)]),selectedSensor||sel.value);
    $("sensorBox").hidden=!home.sensors.length;$("houseEmpty").hidden=!!home.sensors.length;
    renderXiaomi();sensorChanged();
    if(selectedSensor){
      const target=sel.value===selectedSensor?sel:$("sensorBox").closest(".house-block");
      selectedSensor="";
      window.revealSetting?.(target);
    }else{
      // Rules and charts can push the requested section below the viewport
      // after the initial tab switch. Respect any subsequent focus change.
      const target=document.activeElement?.closest("#tab-home .setting-match");
      if(target)target.scrollIntoView({block:"center"});
    }
  }
  function renderXiaomi(){
    const match=s=>/xiaomi|aqara|lumi[._ ]|mi[_ ]home|yeelight|mijia|сяоми|акара/i.test(s);
    const list=$("miList");list.replaceChildren();
    const seen=new Set();
    function add(id,name,status,toggle){
      if(seen.has(id))return;
      seen.add(id);
      const row=el("div",null,"row-between");
      row.append(el("span",name+" · "+status));
      if(toggle)row.append(button("Переключить",toggle));
      list.append(row);
    }
    for(const d of devices)if(match([d.manufacturer,d.model,d.name].join(" "))){
      const st=d.state||{};
      add("zb:"+d.ieee,d.name||d.model,"Zigbee",typeof st.on==="boolean"?async()=>{
        try{await api("/api/zigbee/device/control","POST",{ieee:d.ieee,command:"toggle"});loadHome();}
        catch(e){warn(e);}
      }:null);
    }
    if(home.ha){
      for(const d of home.haDevices)if(match(d.name+" "+d.id)){
        const id=d.id.slice(3);
        add(d.id,d.name,"HA",["on","off"].includes(d.state)&&!id.startsWith("scene.")?
          ()=>haCall(id.split(".")[0],"toggle",id):null);
      }
      for(const s of home.sensors)if(s.key.startsWith("ha:")&&match(s.label+" "+s.key))
        add(s.key.split("/")[0],s.label,s.fresh?reading(s):"нет данных");
    }
    $("miCount").textContent="Найдено "+seen.size;
    if(!seen.size)list.append(el("div","Здесь собраны совпадения по имени, модели и производителю. Переименованные устройства остаются в общем списке.","hint"));
  }
  function plot(points,hours,metric,now){
    const svg=$("houseChart");svg.replaceChildren();
    const start=now-hours*3600;
    const samples=points.filter(([t,x])=>t>=start&&t<=now&&Number.isFinite(x));
    const caption=$("chartCaption");
    if(!samples.length){caption.textContent="За этот период данных нет";svg.style.display="none";return;}
    svg.style.display="block";
    const node=(name,attrs,text)=>{
      const n=document.createElementNS("http://www.w3.org/2000/svg",name);
      for(const [key,value] of Object.entries(attrs))n.setAttribute(key,value);
      if(text!=null)n.textContent=text;
      svg.append(n);return n;
    };
    const values=samples.map(p=>p[1]),min=Math.min(...values),max=Math.max(...values);
    const ticks=min===max?[min]:[max,(min+max)/2,min];
    const labels=ticks.map(v=>fmt(v,metric==="energy"?3:1));
    const left=Math.max(62,16+7*Math.max(...labels.map(s=>s.length)));
    const x=t=>left+(350-left)*(t-start)/(hours*3600);
    const y=v=>max===min?72:120-100*(v-min)/(max-min);
    for(const [i,v] of ticks.entries()){
      node("line",{x1:left,x2:350,y1:y(v),y2:y(v),stroke:"#2a3c55"});
      node("text",{x:left-7,y:y(v)+4,"text-anchor":"end"},labels[i]);
    }
    for(let i=0;i<3;i++){
      const label=stamp(start+hours*1800*i);
      node("text",{x:left+(350-left)*i/2,y:148,"text-anchor":["start","middle","end"][i]},hours===24?label.slice(-5):label.slice(0,5));
    }
    let previous=null,path="";
    for(const [t,v] of samples){
      const gap=previous===null||t-previous>1800;
      path+=(gap?"M":"L")+x(t)+" "+y(v)+" ";
      if(gap||samples.length<50||t===samples[samples.length-1][0])
        node("circle",{cx:x(t),cy:y(v),r:3,fill:"#60ede6"});
      previous=t;
    }
    node("path",{d:path,stroke:"#60ede6","stroke-width":2,fill:"none"});
    const unit=metrics[metric]?.[1]||"";
    caption.textContent="Мин. "+fmt(min,3)+" · макс. "+fmt(max,3)+(unit?" "+unit:"")+" · "+samples.length+" точек";
    if(metric==="energy"&&samples.length>1){
      let sum=0;
      for(let i=1;i<values.length;i++)sum+=Math.max(0,values[i]-values[i-1]);
      caption.textContent+=" · прирост "+fmt(sum,3)+" кВт·ч";
    }
  }
  function fitSensorName(){
    const select=$("houseSensor");
    $("sensorName").hidden=select.clientWidth>0&&select.scrollWidth<=select.clientWidth+1;
  }
  async function sensorChanged(){
    const seq=++chartToken;
    const sensor=home.sensors.find(s=>s.key===$("houseSensor").value);
    if(!sensor){
      $("houseRange").hidden=true;
      return;
    }
    pinState(sensorPin,"sensor:"+sensor.key,title(sensor));
    const m=kind(sensor.key);
    $("sensorValue").textContent=reading(sensor);
    $("sensorName").textContent=title(sensor);
    fitSensorName();
    $("sensorAge").textContent=sensor.at?(sensor.fresh?"":"Устарело · ")+stamp(sensor.at):"";
    $("sensorDisplay").disabled=!sensor.fresh;
    const hasGraph=["temperature","humidity","power","energy"].includes(m);
    $("houseRange").hidden=!hasGraph;$("chartArea").hidden=!hasGraph;
    if(!hasGraph)return;
    // Keep an existing chart during polling only for the same signal and period.
    const chart=$("houseChart"), period=+$("houseRange").value;
    if(chart.dataset.source!==sensor.key || +chart.dataset.period!==period){
      chart.dataset.source=sensor.key;
      chart.dataset.period=period;
      chart.style.display="none";
      $("chartCaption").textContent="Загружаем показания…";
    }
    try{
      const data=await post("history",{key:sensor.key});
      if(seq===chartToken)plot(data.points,period,m,home.now);
    }catch(e){
      if(seq!==chartToken)return;
      $("houseChart").style.display="none";
      $("chartCaption").textContent=e.message;
    }
  }

  const stepTypes=[["on","Включить устройство"],["off","Выключить устройство"],["brightness","Яркость лампы"],
    ["color","Цвет света Zigbee"],
    ["scene","Сцена Home Assistant"],["volume","Громкость станции"],["matrix","Текст на матрице"],
    ["read","Показание на матрице"],["animation","Анимация"],["say","Голосовое уведомление"]];
  const animations=[["face_cat","Кот"],["face_robot","Робот"],["face_classic","Классика"],["face_kawaii","Каваи"],["wind","Ветер"],["sea_storm","Волны"]];
  const sensorOptions=()=>home.sensors.map(s=>[s.key,title(s)]);
  let yandexDevices=[], yandexRequest=0, yandexPending=false;
  const yandexStatus=el("div",null,"hint");
  yandexStatus.setAttribute("role","status");
  $("ruleSteps").after(yandexStatus);
  // Only the rule editor needs this list. Avoid an external request on every
  // timer refresh and never replace the user's selection when the reply arrives.
  async function loadYandexTargets(){
    const version=++yandexRequest;
    yandexPending=true;
    yandexStatus.textContent="Загружаем устройства Яндекса…";
    try {
      const result=await api("/api/yandex-iot/status");
      if(version!==yandexRequest||!$("ruleDialog").open)return;
      if(result.ok===false)throw new Error();
      yandexDevices=result.enabled && result.tokenSet && Array.isArray(result.devices)
        ? result.devices.filter(d=>d?.enabledForStation!==false && typeof d?.id==="string" && /^[\w.-]{1,128}$/.test(d.id)):[];
      yandexStatus.textContent="";
    }catch(_){
      if(version!==yandexRequest||!$("ruleDialog").open)return;
      yandexStatus.replaceChildren("Не удалось загрузить устройства Яндекса. ",button("Повторить",loadYandexTargets));
    }
    yandexPending=false;
    for(const row of $("ruleSteps").children)row.refreshTargets?.();
  }
  function targets(op){
    const rows=[];
    if(op!=="scene")for(const d of devices) {
      const capability=op==="color"?d.supportsColor:op==="brightness"?
        d.state?.brightness!=null||(d.supportsBrightness??(d.category==="light")):
        d.state?.on!=null||["light","switch","plug"].includes(d.category);
      if(capability)rows.push(["zb:"+d.ieee,"Zigbee · "+(d.name||d.model||"Устройство")+" · "+d.ieee.slice(-4)]);
    }
    if(op==="color")return rows;
    for(const d of home.haDevices){
      if(op==="scene"?!d.id.startsWith("ha:scene."):d.id.startsWith("ha:scene."))continue;
      if(op==="brightness"&&!d.id.startsWith("ha:light."))continue;
      rows.push([d.id,"HA · "+d.name+" · "+d.id.slice(3)]);
    }
    if(op==="on"||op==="off"||op==="brightness"){
      for(const d of yandexDevices){
        if(!(op==="brightness"?d.supportsBrightness:d.supportsOnOff))continue;
        rows.push(["yiot:"+d.id,["Яндекс",d.room,d.name||d.id].filter(Boolean).join(" · ")]);
      }
    }
    return rows;
  }
  function fillRequired(select,rows,existing,empty) {
    if(existing&&!rows.some(([id])=>id===existing))rows.unshift([existing,"Нет данных · "+existing]);
    options(select,rows.length?rows:[["",empty]],existing);
    select.required=true;
  }
  function addStep(action=defaultAction()){
    const root=$("ruleSteps");
    if(root.children.length>=10)return;
    const row=el("div",null,"house-step"),line=el("div",null,"house-buttons"),params=el("div");
    const type=el("select");type.setAttribute("aria-label","Действие");
    // Keep an imported action visible until the owner explicitly changes it.
    const supported=op=>(hasMatrix()||!["matrix","animation","read"].includes(op))&&(hasZigbee()||op!=="color");
    const available=stepTypes.filter(([op])=>supported(op)||action.op===op)
      .map(([op,label])=>[op,supported(op)?label:label+" · недоступно"]);
    options(type,available,action.op);
    const remove=button("Убрать",()=>{row.remove();$("stepAdd").disabled=false;});
    line.append(type,remove);row.append(line,params);
    function update(step={}){
      params.replaceChildren();
      row.refreshTargets=null;
      const op=type.value;
      if(["on","off","brightness","color","scene","read","animation"].includes(op)){
        const target=el("select");target.name="target";target.setAttribute("aria-label","Цель");
        const remote=["on","off","brightness"].includes(op);
        const fill=value=>fillRequired(target,op==="animation"?animations:op==="read"?sensorOptions():targets(op),value,
          op==="read"?"Пока нет показаний":remote&&yandexPending?"Загружаем устройства…":"Нет подходящих устройств");
        fill(step.target);
        if(remote)row.refreshTargets=()=>{
          fill(target.value);
          target.onchange?.();
        };
        params.append(target);
      }
      if(op==="color"){
        const label=el("label","Цвет света"),input=el("input");
        input.name="value";input.type="color";
        input.value="#"+(step.value??0xff8000).toString(16).padStart(6,"0");
        label.append(input);params.append(label,el("p","Чёрный цвет выключает свет.","hint"));
      }
      if(op==="volume"||op==="brightness"){
        const label=el("label","Проценты"),n=el("input");
        n.name="value";n.type="number";n.min=0;n.max=100;n.step=1;n.required=true;n.value=step.value??(op==="volume"?20:50);
        if(op==="brightness"){
          const target=params.querySelector('[name="target"]');
          target.onchange=()=>{n.min=target.value.startsWith("yiot:")?1:0;};
          target.onchange();
        }
        label.append(n);params.append(label);
      }
      if(op==="matrix"||op==="say"){
        const input=el("input");
        input.type="text";input.name="text";input.required=true;input.maxLength=80;
        input.value=step.text||"";input.placeholder=op==="matrix"?"Например, открыто окно":"Фраза для уведомления";
        input.setAttribute("aria-label",input.placeholder);
        if(op==="say"){
          input.setAttribute("list","presetSpeech");
          const preset=el("select");
          preset.setAttribute("aria-label","Готовая фраза");
          options(preset,[["","Выбрать готовую фразу"],...Array.from($("presetSpeech").options,o=>[o.value,o.value])],step.text);
          preset.onchange=()=>{input.value=preset.value;};
          input.oninput=()=>{preset.value="";};
          const help=hasMatrix()?"Без русского синтеза Android станция произносит готовые фразы. Свой текст показывается на матрице."
            :"Выберите готовую фразу. Свой текст требует поддержки синтеза речи на станции.";
          params.append(preset,el("p",help,"hint"));
        }
        params.append(input);
      }
    }
    type.onchange=()=>update();update(action);
    row.step=()=>{
      const a={op:type.value};
      for(const field of params.querySelectorAll("[name]")){
        a[field.name]=field.type==="color"?parseInt(field.value.slice(1),16):
          field.name==="value"?Number(field.value):field.value.trim();
      }
      return a;
    };
    root.append(row);$("stepAdd").disabled=root.children.length>=10;
  }
  for(const [i,d] of ["Пн","Вт","Ср","Чт","Пт","Сб","Вс"].entries()){
    const b=button(d,()=>b.setAttribute("aria-pressed",b.getAttribute("aria-pressed")!=="true"));
    b.dataset.day=1<<i;$("weekdays").append(b);
  }
  function condition(trigger){
    const k=kind($("ruleSource").value);
    const pair=binary[k];
    options($("ruleTest"),pair?[["rise",pair[1]],["fall",pair[0]]]:[["above","Выше"],["below","Ниже"]],trigger);
    $("ruleThreshold").hidden=!!pair;
    $("ruleThreshold").disabled=!!pair||$("ruleTrigger").value!=="sensor";
    $("ruleThreshold").required=!$("ruleThreshold").disabled;
    $("ruleSensorHint").textContent=metrics[k]?(pair?"Условие проверяется при смене состояния.":"Единицы измерения — "+metrics[k][1]):"Нужен первый отчёт датчика.";
  }
  function buttonEventOptions(src){
    const d=devices.find(x=>"zb:"+x.ieee===src);
    if(d&&d.model==="TS0044"){
      const rows=[];
      for(let b=1;b<=4;b++){
        rows.push([`${b}_single`,`Кнопка ${b} · одиночное нажатие`]);
        rows.push([`${b}_double`,`Кнопка ${b} · двойное нажатие`]);
        rows.push([`${b}_hold`,`Кнопка ${b} · удержание`]);
      }
      return rows;
    }
    return [["single","Одиночное нажатие"],["double","Двойное нажатие"],["triple","Тройное нажатие"],["hold","Удержание"],["release","Отпускание"],["quadruple","Четверное"],["quintuple","Пятикратное"],["many","Несколько нажатий"]];
  }
  function refreshButtonEvents(value){
    options($("ruleButtonEvent"),buttonEventOptions($("ruleButtonSource").value),value);
  }
  function triggerUI(trigger){
    const t=$("ruleTrigger").value;
    $("ruleSchedule").hidden=t!=="time";$("ruleCondition").hidden=t!=="sensor";$("ruleButton").hidden=t!=="button";
    $("ruleTime").disabled=t!=="time";$("ruleTime").required=t==="time";$("ruleSource").disabled=t!=="sensor";
    $("ruleButtonSource").disabled=t!=="button";$("ruleButtonEvent").disabled=t!=="button";
    condition(trigger);
    $("triggerHint").textContent=({manual:"Скажите «Запусти сценарий» и название. Для трёх готовых сценариев достаточно названия в режиме местных команд.",
      time:"Задайте время и дни недели. Пропущенные запуски не повторяются.",
      sensor:"Запуск при переходе через порог. Первое показание задаёт исходное состояние. Перерыв между запусками — минута.",
      button:"Мгновенный запуск по нажатию Zigbee-кнопки без Home Assistant и без минутной паузы."})[t];
  }
  let editId,editRev;
  function edit(r={}){
    editId=r.id||("h"+Date.now().toString(36)+Math.random().toString(36).slice(2,7));
    editRev=home.rev;
    $("editorTitle").textContent=r.id?"Изменить правило":"Новое правило";
    $("ruleName").value=r.name||"";$("ruleEnabled").checked=r.enabled!==false;
    const buttonTrigger=$("ruleTrigger").querySelector('[value="button"]');
    buttonTrigger.hidden=!hasZigbee()&&r.trigger!=="button";
    buttonTrigger.disabled=buttonTrigger.hidden;
    $("ruleTrigger").value=!r.trigger?"manual":["manual","time","button"].includes(r.trigger)?r.trigger:"sensor";
    $("ruleTime").value=r.time||"21:00";
    $("weekdays").querySelectorAll("button").forEach(b=>b.setAttribute("aria-pressed",!!((r.days??127)&+b.dataset.day)));
    fillRequired($("ruleSource"),sensorOptions(),r.source,"Нет датчиков");
    const btnRows=devices.filter(d=>d.category==="button").map(d=>["zb:"+d.ieee,(d.name||d.model||"Кнопка")+" · "+String(d.ieee).slice(-4)]);
    fillRequired($("ruleButtonSource"),btnRows,r.source,"Нет Zigbee-кнопок");
    refreshButtonEvents(r.event);
    $("ruleThreshold").value=r.threshold??25;
    triggerUI(r.trigger);
    yandexDevices=[];
    yandexPending=false;
    yandexStatus.textContent="";
    ++yandexRequest;
    if(window.__OPENSTATION_PLATFORM__!=="midi")loadYandexTargets();
    $("ruleSteps").replaceChildren();
    for(const s of r.actions||[defaultAction()])addStep(s);
    $("ruleError").textContent="";
    $("ruleDialog").showModal();
    $("ruleDialog").querySelector(".rule-body").scrollTop=0;
  }
  $("ruleForm").onsubmit=async e=>{
    e.preventDefault();
    const r={id:editId,name:$("ruleName").value.trim(),enabled:$("ruleEnabled").checked,
      trigger:$("ruleTrigger").value,actions:Array.from($("ruleSteps").children,s=>s.step())};
    if(r.trigger==="time"){
      r.time=$("ruleTime").value;
      r.days=Array.from($("weekdays").querySelectorAll('[aria-pressed="true"]')).reduce((n,b)=>n|+b.dataset.day,0);
      if(!r.days){$("ruleError").textContent="Выберите хотя бы один день";return;}
    }
    if(r.trigger==="sensor"){
      r.source=$("ruleSource").value;r.trigger=$("ruleTest").value;
      if(!binary[kind(r.source)])r.threshold=+$("ruleThreshold").value;
    }
    if(r.trigger==="button"){
      r.source=$("ruleButtonSource").value;
      r.event=$("ruleButtonEvent").value;
      if(!r.source||!r.event){$("ruleError").textContent="Выберите кнопку и событие";return;}
    }
    if(!r.actions.length){$("ruleError").textContent="Добавьте действие";return;}
    $("ruleSave").disabled=true;
    try{await change("save",{rule:r,rev:editRev});$("ruleDialog").close();showToast("Правило сохранено");}
    catch(err){$("ruleError").textContent=err.message;}
    finally{$("ruleSave").disabled=false;}
  };
  $("ruleNew").onclick=()=>edit();
  $("stepAdd").onclick=()=>addStep();
  $("ruleTrigger").onchange=()=>triggerUI();
  $("ruleSource").onchange=()=>condition();
  $("ruleButtonSource").onchange=()=>refreshButtonEvents();
  $("ruleClose").onclick=()=>$("ruleDialog").close();
  $("sensorRule").onclick=()=>edit({trigger:"above",source:$("houseSensor").value,
    actions:[hasMatrix()?{op:"read",target:$("houseSensor").value}:defaultAction()]});
  $("sensorDisplay").onclick=()=>post("show",{key:$("houseSensor").value}).then(()=>showToast("Отправлено на матрицу")).catch(warn);
  $("houseRange").onchange=sensorChanged;
  $("houseSensor").onchange=sensorChanged;
  if(typeof ResizeObserver!=="undefined")new ResizeObserver(fitSensorName).observe($("houseSensor"));
  else window.addEventListener("resize",fitSensorName);
  $("houseHA").onchange=async e=>{
    const box=e.target;box.disabled=true;
    try{await change("ha",{enabled:box.checked});setTimeout(refresh,2000);}
    catch(err){box.checked=home.ha;warn(err);}
    finally{box.disabled=false;}
  };
  $("houseRefresh").onclick=()=>{refresh();loadHome();};
  document.addEventListener("visibilitychange",()=>{
    if(document.hidden){++token;++tabVersion;if(overview)favoriteBox.hidden=true;}
    else refresh();
  });
  function watchHome(){
    clearInterval(timer);
    if(!active&&!(overview&&favorites.length))return;
    refresh();
    timer=setInterval(()=>{if(!$("ruleDialog").open)refresh();},15000);
  }
  window.addEventListener("storage",event=>{
    if(event.key!==favoriteKey&&event.key!==null)return;
    favorites=readFavorites();
    ++token;favoriteBox.hidden=true;
    watchHome();
  });
  return {
    tab(name){
      active=name==="home";overview=name==="overview";
      if(!active)selectedSensor="";
      ++tabVersion;++token;++chartToken;
      favoriteBox.hidden=true;
      watchHome();
    },
    zigbee(zb){
      devices=zb.devices||[];
      if(active)renderXiaomi();
    }
  };
};
