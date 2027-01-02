const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const source = fs.readFileSync(path.join(__dirname, "../web_ui/app.js"), "utf8");
function fragment(a,b) {
  const i = source.indexOf(a), j = source.indexOf(b,i);
  assert.ok(i >= 0 && j > i, a);
  return source.slice(i,j);
}

function controller(tab = "overview") {
  const requests = [], calls = [], polls = new Set(), noop = () => {};
  const ctx = {
    AbortController, setTimeout, clearTimeout, clearInterval: id => polls.delete(id),
    setInterval(callback, ms) { if (ms === 3500) polls.add(callback); return callback; },
    document: {}, window:{}, location:{host:"station.local"}, WebSocket: class {close(){}},
    localStorage:{ getItem:() => tab }, sessionStorage:{ getItem:() => null },
    openSpotifyFromLink:false, openSoundCloudFromLink:false, openRadioFromLink:false,
    isMidi:false, connFails:0, $: () => ({style:{}}), parseWizardHashStep:()=>0,
    initYandexIot:noop, initIntercom:noop, initTuya:noop, initCustomBg:noop, showToast:noop,
    pushPartialConfig:noop,
    renderAgentBanner:noop, renderAgentProfiles:noop, renderSearchSources:noop,
    setConn(ok) { ctx.connFails = ok ? 0 : ctx.connFails+1; },
    api(url) {
      if (url !== "/api/status") { calls.push(url); return Promise.resolve({}); }
      return new Promise((resolve,reject) => requests.push({resolve,reject}));
    },
    populate:[], calls
  };
  for (const op of ["loadApps","syncMusicProvider","loadIntercom","loadTuya",
      "loadYandexIot","loadCustomBgStatus","refreshGigaAmAsrStatus","openWizard"])
    ctx[op] = async () => calls.push(op);
  vm.runInNewContext(
    fragment('const isPostOtaValid =', 'let volTimer =') +
    fragment("let statusRequest =", "function renderSearchSources(") +
    fragment("let wsHadDisconnect =", 'document.addEventListener("visibilitychange", () => {') +
    fragment("function selectInitialTab()", "  init();") +
    `function switchTab(tab){activeTab=tab;}
    function loadTabData(tab){if(tab==="music") syncMusicProvider();}
    function applyTelemetry(d, fill){
      state=d; isMidi=d.platform==="midi"; populate.push(fill);
      if (!startupComplete && isStationStatus(d)) finishStartup(d);
    }
    function notify(data){ ws.onmessage({data:JSON.stringify({type:"telemetry",data})}); }
    function getState(){ return {state, startupComplete, activeTab}; }
    function opened(){ ws.readyState=1; ws.onopen(); }
    function edit(){ dirtySections.add("assistant"); }
    `,ctx);
  return {ctx, requests, calls, polls};
}

const ready = {platform:"max", firmwareVersion:"2.0.42", config:{setupCompleted:true}};

test("A late 503 cannot undo successful socket telemetry, and a real 503 counts once", async () => {
  const {ctx, polls} = controller();
  vm.runInNewContext(fragment("async function api(","function saveJson("),ctx);
  const response = {ok:false,status:503,json:async()=>({reason:"daemon_unavailable"})};
  ctx.fetch = async () => response;
  await ctx.init();
  assert.equal(ctx.connFails,1);
  let reply;
  ctx.fetch = url => url === "/api/status" ? new Promise(done=>{ reply = done; }) :
    Promise.resolve({ok:true,status:200,json:async()=>({})});
  const retry = ctx.pollStatus();
  ctx.notify(ready);
  reply(response);
  await retry;
  assert.equal(ctx.connFails,0);
  assert.equal(polls.size,0);
  assert.equal(ctx.getState().startupComplete,true);
});

test("A Bluetooth socket without status keeps polling until the first usable reply", async () => {
  const {ctx, requests, calls, polls} = controller("music");
  const start = ctx.init();
  requests[0].reject(Object.assign(new Error("not ready"),{reason:"daemon_unavailable"}));
  await start;
  ctx.opened();
  for (const s of [null, {}, {config:{}}, {ok:false,config:{setupCompleted:false}}]) ctx.notify(s);
  assert.equal(polls.size,1);
  assert.equal(ctx.getState().startupComplete,false);
  assert.deepEqual(calls,[]);
  ctx.notify({...ready,config:{setupCompleted:false}});
  ctx.notify(ready);
  assert.equal(polls.size,0);
  assert.equal(ctx.connFails,0);
  assert.deepEqual(ctx.populate,[true,false]);
  for (const action of ["openWizard","loadApps","syncMusicProvider","loadIntercom","loadTuya",
      "loadYandexIot","loadCustomBgStatus","refreshGigaAmAsrStatus","/api/assistant/agents"])
    assert.equal(calls.filter(x=>x===action).length,1,action);
});

test("A newer socket response wins over an older HTTP reply and leaves edited fields alone", async () => {
  const {ctx,requests,calls} = controller();
  const start = ctx.init();
  ctx.edit();
  ctx.switchTab("alice");
  await ctx.pollStatus();
  assert.equal(requests.length,1);
  ctx.notify(ready);
  requests[0].resolve({config:{setupCompleted:false}});
  await start;
  assert.equal(ctx.getState().activeTab,"alice");
  assert.equal(ctx.getState().state.config.setupCompleted,true);
  assert.deepEqual(ctx.populate,[false]);
  assert.ok(!calls.includes("openWizard"));
});

test("Failed settings suppress the OTA wizard until a verified reload", async () => {
  const {ctx,requests,calls} = controller();
  const start = ctx.init();
  const pending = {...ready,postOtaWizardPending:true,postOtaWizardVersion:"2.0.42"};
  requests[0].resolve({...pending,settingsReadFailed:true});
  await start;
  assert.deepEqual(calls,[]);
  ctx.applyTelemetry(pending,true);
  ctx.notify(pending);
  assert.equal(calls.filter(x=>x==="openWizard").length,1);
});

test("An empty HTTP response retries and a late Midi reply skips Android-specific modules", async () => {
  const {ctx,requests,calls,polls} = controller();
  const start = ctx.init();
  requests[0].resolve({});
  await start;
  assert.equal(polls.size,1);
  const retry = ctx.pollStatus();
  requests[1].resolve({platform:"midi",config:{setupCompleted:false}});
  await retry;
  assert.equal(ctx.getState().startupComplete,true);
  assert.ok(calls.includes("syncMusicProvider"));
  for (const action of ["openWizard","loadApps","loadYandexIot","loadCustomBgStatus","refreshGigaAmAsrStatus"])
    assert.ok(!calls.includes(action),action);
});
