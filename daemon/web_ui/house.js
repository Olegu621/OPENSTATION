"use strict";
window.createHouse = function({api,showToast,haCall,loadHome}) {
  const $=id=>document.getElementById(id);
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
  const metrics={temperature:["Температура","°C"],humidity:["Влажность","%"],power:["Мощность","Вт"],
    energy:["Счётчик энергии","кВт·ч"],open:["Контакт",""],on:["Питание",""],motion:["Движение",""],
    light:["Освещённость","лк"],battery:["Заряд","%"]};
  const binary={open:["Закрыто","Открыто"],motion:["Нет движения","Движение"],on:["Выключено","Включено"]};
  const kind=key=>key.split("/").pop();
  const fmt=(n,d=1)=>Number(n).toLocaleString("ru",{maximumFractionDigits:d});
  const reading=s=>{
    const k=kind(s.key);
    return binary[k]?.[s.value]||fmt(s.value,k==="energy"?3:1)+" "+metrics[k][1];
  };
  const title=s=>(s.key.startsWith("zb:")?"Zigbee":"HA")+" · "+(s.label||s.key.split("/")[0])+" · "+metrics[kind(s.key)][0];
  const stamp=t=>new Date(t*1000).toLocaleString("ru",{day:"2-digit",month:"2-digit",hour:"2-digit",minute:"2-digit"});
  let home={rules:[],sensors:[],haDevices:[],rev:0},devices=[],timer,token=0,chartToken=0,active=false;
  const post=(op,fields={})=>api("/api/home","POST",{op,rev:home.rev,...fields});
  function warn(e){$("houseError").textContent=e.message;showToast(e.message,true);}
  async function refresh(){
    if(!active||document.hidden)return;
    const seq=++token;
    try{
      const data=await api("/api/home");
      if(seq===token&&active&&data.rules)render(data);
    }catch(e){if(seq===token)$("houseError").textContent=e.message;}
  }
  async function change(op,args){
    ++token;
    const response=await post(op,args);
    ++token;render(response);
  }
  async function run(id){
    try{await post("run",{id});showToast("Сценарий в очереди");setTimeout(refresh,1100);}
    catch(e){warn(e);}
  }
  function render(data){
    home=data;
    $("houseError").textContent=home.historyError?"Ошибка записи истории датчиков":"";
    $("houseHA").checked=home.ha;
    $("houseHAStatus").textContent=({off:"Опрос отключён. Встроенный Zigbee работает независимо.",
      waiting:"Жду первый ответ Home Assistant…",ok:"Синхронизация каждые 30 секунд",
      error:"Нет связи с Home Assistant. Проверьте подключение ниже."})[home.haStatus];
    const tiles=$("housePresets");tiles.replaceChildren();
    for(const [id,name,speech,animation] of presets) {
      const match=home.rules.find(r=>r.trigger==="manual"&&r.name.toLowerCase()===name.toLowerCase());
      const b=button("",()=>match?.enabled?run(match.id):edit(match||{
        name,trigger:"manual",actions:[{op:"animation",target:animation},{op:"say",text:speech}]
      }));
      const icon=el("img");icon.src="/sprites/"+({arrival:"sun",night:"moon",cinema:"tv"})[id]+".svg";icon.alt="";
      b.append(icon,el("strong",name),el("small",match?(match.enabled?"Запустить":"Выключено"):"Настроить"));
      tiles.append(b);
    }
    const root=$("rulesList");root.replaceChildren();
    if(!home.rules.length)root.append(el("p","Пока нет правил. Выберите готовый сценарий или создайте свой.","hint"));
    for(const r of home.rules){
      const row=el("article",null,"house-rule");
      const sensor=home.sensors.find(s=>s.key===r.source);
      const what=({manual:"Кнопка или голос",time:r.time,above:"Выше "+r.threshold,below:"Ниже "+r.threshold,
        rise:"Включение",fall:"Выключение"})[r.trigger];
      const detail=sensor?title(sensor)+" · "+(binary[kind(sensor.key)]?.[r.trigger==="rise"?1:0]||what):what;
      const t=el("div",null,"row-between");
      const enabled=button(r.enabled?"Вкл":"Выкл",()=>change("toggle",{id:r.id}).catch(warn),r.enabled?"house-on":"");
      enabled.setAttribute("aria-pressed",r.enabled);enabled.setAttribute("aria-label",r.name+" • "+enabled.textContent);
      t.append(el("strong",r.name),enabled);
      const controls=el("div",null,"house-buttons");
      if(r.enabled)controls.append(button("Запустить",()=>run(r.id)));
      controls.append(button("Изменить",()=>edit(r)),button("Удалить",()=>{
        if(confirm("Удалить «"+r.name+"»?"))change("delete",{id:r.id}).catch(warn);
      }));
      row.append(t,el("p",detail+" · действий "+r.actions.length,"hint"),controls);root.append(row);
    }
    $("houseLog").replaceChildren(...home.log.map(item=>el("p",stamp(item.at)+" · "+item.name+" · "+item.status)));
    if(!home.log.length)$("houseLog").textContent="После запуска станции записей пока нет";
    const sel=$("houseSensor");
    options(sel,home.sensors.map(s=>[s.key,title(s)]),sel.value);
    $("sensorBox").hidden=!home.sensors.length;$("houseEmpty").hidden=!!home.sensors.length;
    renderXiaomi();sensorChanged();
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
    const x=t=>62+288*(t-start)/(hours*3600);
    const y=v=>max===min?72:120-100*(v-min)/(max-min);
    for(const v of (min===max?[min]:[max,(min+max)/2,min])){
      node("line",{x1:62,x2:350,y1:y(v),y2:y(v),stroke:"#2a3c55"});
      node("text",{x:55,y:y(v)+4,"text-anchor":"end"},fmt(v,metric==="energy"?3:1));
    }
    for(let i=0;i<3;i++){
      const label=stamp(start+hours*1800*i);
      node("text",{x:62+144*i,y:148,"text-anchor":["start","middle","end"][i]},hours===24?label.slice(-5):label.slice(0,5));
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
    caption.textContent="Мин. "+fmt(min,3)+" · макс. "+fmt(max,3)+" "+metrics[metric][1]+" · "+samples.length+" точек";
    if(metric==="energy"&&samples.length>1){
      let sum=0;
      for(let i=1;i<values.length;i++)sum+=Math.max(0,values[i]-values[i-1]);
      caption.textContent+=" · прирост "+fmt(sum,3)+" кВт·ч";
    }
  }
  async function sensorChanged(){
    const seq=++chartToken;
    const sensor=home.sensors.find(s=>s.key===$("houseSensor").value);
    if(!sensor)return;
    const m=kind(sensor.key);
    $("sensorValue").textContent=reading(sensor);
    $("sensorAge").textContent=(sensor.fresh?"":"Устарело · ")+stamp(sensor.at);
    $("sensorDisplay").disabled=!sensor.fresh;
    const hasGraph=["temperature","humidity","power","energy"].includes(m);
    $("houseRange").hidden=!hasGraph;$("chartArea").hidden=!hasGraph;
    if(!hasGraph)return;
    try{
      const data=await post("history",{key:sensor.key});
      if(seq===chartToken)plot(data.points,+$("houseRange").value,m,home.now);
    }catch(e){if(seq===chartToken)$("chartCaption").textContent=e.message;}
  }

  const stepTypes=[["on","Включить устройство"],["off","Выключить устройство"],["brightness","Яркость лампы"],
    ["scene","Сцена Home Assistant"],["volume","Громкость станции"],["matrix","Текст на матрице"],
    ["read","Показание на матрице"],["animation","Анимация"],["say","Голосовое уведомление"]];
  const animations=[["face_cat","Кот"],["face_robot","Робот"],["face_classic","Классика"],["face_kawaii","Каваи"],["wind","Ветер"],["sea_storm","Волны"]];
  const sensorOptions=()=>home.sensors.map(s=>[s.key,title(s)]);
  function targets(op){
    const rows=[];
    if(op!=="scene")for(const d of devices) {
      const capability=op==="brightness"?
        d.state?.brightness!=null||d.category==="light":
        d.state?.on!=null||["light","switch","plug"].includes(d.category);
      if(capability)rows.push(["zb:"+d.ieee,"Zigbee · "+d.name+" · "+d.ieee.slice(-4)]);
    }
    for(const d of home.haDevices){
      if(op==="scene"?!d.id.startsWith("ha:scene."):d.id.startsWith("ha:scene."))continue;
      if(op==="brightness"&&!d.id.startsWith("ha:light."))continue;
      rows.push([d.id,"HA · "+d.name+" · "+d.id.slice(3)]);
    }
    return rows;
  }
  function fillRequired(select,rows,existing,empty) {
    if(existing&&!rows.some(([id])=>id===existing))rows.unshift([existing,"Нет данных · "+existing]);
    options(select,rows.length?rows:[["",empty]],existing);
    select.required=true;
  }
  function addStep(action={op:"matrix"}){
    const root=$("ruleSteps");
    if(root.children.length>=10)return;
    const row=el("div",null,"house-step"),line=el("div",null,"house-buttons"),params=el("div");
    const type=el("select");type.setAttribute("aria-label","Действие");
    options(type,stepTypes,action.op);
    const remove=button("Убрать",()=>{row.remove();$("stepAdd").disabled=false;});
    line.append(type,remove);row.append(line,params);
    function update(step={}){
      params.replaceChildren();
      const op=type.value;
      if(["on","off","brightness","scene","read","animation"].includes(op)){
        const target=el("select");target.name="target";target.setAttribute("aria-label","Цель");
        fillRequired(target,op==="animation"?animations:op==="read"?sensorOptions():targets(op),step.target,
          op==="read"?"Пока нет показаний":"Нет подходящих устройств");
        params.append(target);
      }
      if(op==="volume"||op==="brightness"){
        const label=el("label","Проценты"),n=el("input");
        n.name="value";n.type="number";n.min=0;n.max=100;n.step=1;n.required=true;n.value=step.value??(op==="volume"?20:50);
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
          params.append(preset,el("p","Без русского синтеза Android станция произносит готовые фразы. Свой текст показывается на матрице.","hint"));
        }
        params.append(input);
      }
    }
    type.onchange=()=>update();update(action);
    row.step=()=>{
      const a={op:type.value};
      for(const field of params.querySelectorAll("[name]"))a[field.name]=field.name==="value"?Number(field.value):field.value.trim();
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
  function triggerUI(trigger){
    const t=$("ruleTrigger").value;
    $("ruleSchedule").hidden=t!=="time";$("ruleCondition").hidden=t!=="sensor";
    $("ruleTime").disabled=t!=="time";$("ruleTime").required=t==="time";$("ruleSource").disabled=t!=="sensor";
    condition(trigger);
    $("triggerHint").textContent=({manual:"Скажите «Запусти сценарий» и название. Для трёх готовых сценариев достаточно названия в режиме местных команд.",
      time:"Задайте время и дни недели. Пропущенные запуски не повторяются.",
      sensor:"Запуск при переходе через порог. Первое показание задаёт исходное состояние. Перерыв между запусками — минута."})[t];
  }
  let editId,editRev;
  function edit(r={}){
    editId=r.id||("h"+Date.now().toString(36)+Math.random().toString(36).slice(2,7));
    editRev=home.rev;
    $("editorTitle").textContent=r.id?"Изменить правило":"Новое правило";
    $("ruleName").value=r.name||"";$("ruleEnabled").checked=r.enabled!==false;
    $("ruleTrigger").value=!r.trigger?"manual":["manual","time"].includes(r.trigger)?r.trigger:"sensor";
    $("ruleTime").value=r.time||"21:00";
    $("weekdays").querySelectorAll("button").forEach(b=>b.setAttribute("aria-pressed",!!((r.days??127)&+b.dataset.day)));
    fillRequired($("ruleSource"),sensorOptions(),r.source,"Нет датчиков");
    $("ruleThreshold").value=r.threshold??25;
    triggerUI(r.trigger);
    $("ruleSteps").replaceChildren();
    for(const s of r.actions||[{op:"matrix"}])addStep(s);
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
  $("ruleClose").onclick=()=>$("ruleDialog").close();
  $("sensorRule").onclick=()=>edit({trigger:"above",source:$("houseSensor").value,actions:[{op:"read",target:$("houseSensor").value}]});
  $("sensorDisplay").onclick=()=>post("show",{key:$("houseSensor").value}).then(()=>showToast("Отправлено на матрицу")).catch(warn);
  $("houseRange").onchange=sensorChanged;
  $("houseSensor").onchange=sensorChanged;
  $("houseHA").onchange=async e=>{
    const box=e.target;box.disabled=true;
    try{await change("ha",{enabled:box.checked});setTimeout(refresh,2000);}
    catch(err){box.checked=home.ha;warn(err);}
    finally{box.disabled=false;}
  };
  $("houseRefresh").onclick=()=>{refresh();loadHome();};
  document.addEventListener("visibilitychange",()=>{if(!document.hidden&&active)refresh();});
  return {
    tab(name){
      active=name==="home";clearInterval(timer);token++;chartToken++;
      if(active){refresh();timer=setInterval(()=>{if(!$("ruleDialog").open)refresh();},15000);}
    },
    zigbee(zb){
      devices=zb.devices||[];
      if(active)renderXiaomi();
    }
  };
};
