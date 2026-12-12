// Run with node --test daemon/tests/web_controls_test.js. No browser dependencies.
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

function fragment(file, start, end) {
  const src = fs.readFileSync(path.join(__dirname, "../web_ui", file), "utf8");
  const a = src.indexOf(start), b = src.indexOf(end, a);
  assert.ok(a >= 0 && b > a, "Can't locate " + start);
  return src.slice(a, b);
}

const queue = fragment("plugins.js", "let dspPushTimer", "const DSP_PRESETS");
function makeQueue() {
  const errors = [];
  const schedule = vm.runInNewContext(queue + "\nscheduleDspWrite", {
    setTimeout, clearTimeout, toast: msg => errors.push(msg)
  });
  return { schedule, errors };
}
const turn = () => new Promise(resolve => setImmediate(resolve));

test("a slow DSP response never overwrites newer slider edits", async () => {
  const { schedule } = makeQueue();
  const sent = [], rendered = [];
  let release;
  const wait = new Promise(resolve => { release = resolve; });
  for (const value of [1, 2, 3]) {
    schedule(async current => {
      sent.push(value);
      if (value === 1) await wait;
      if (current()) rendered.push(value);
    }, 0, true);
  }
  assert.deepEqual(sent, [1]);
  release();
  await turn();
  assert.deepEqual(sent, [1, 3]);
  assert.deepEqual(rendered, [3]);
});

test("actions stay ordered and a failed request does not stall the queue", async () => {
  const { schedule, errors } = makeQueue();
  const events = [];
  schedule(() => events.push(1), 300, true);
  schedule(() => events.push(2), 300, true);
  schedule(async () => { events.push("reset"); throw Error("offline"); });
  schedule(() => events.push(3), 0, true);
  await turn();
  assert.deepEqual(events, [2, "reset", 3]);
  assert.equal(errors.length, 1);
});

test("vertical scroll rolls back, an immediate new horizontal drag still works", () => {
  const events = {};
  const root = { dataset: {}, addEventListener(name, fn) { events[name] = fn; } };
  class Element {
    constructor() { this.value = "1"; this.dataset = {}; }
    matches(selector) { return selector === 'input[type="range"]'; }
    closest() { return null; }
    dispatchEvent(e) { events[e.type]({ target: this }); }
  }
  const slider = new Element();
  const guard = fragment("plugins.js", "let activeTouchRollback", "guardTouchScrollControls(tabEl);");
  vm.runInNewContext(guard + "\nguardTouchScrollControls(root)", { Element, Event, root, document: root });
  const touch = (type, x, y) => events[type]({ target: slider, touches: [{clientX: x, clientY: y}] });
  touch("touchstart", 10, 10);
  slider.value = "4";
  touch("touchmove", 12, 32);
  touch("touchend");
  assert.equal(slider.value, "1");
  touch("touchstart", 10, 10);
  slider.value = "6";
  touch("touchmove", 40, 11);
  events.scroll();
  touch("touchend");
  assert.equal(slider.value, "6");
  assert.equal(slider.dataset.touchPending, undefined);
});

test("leaving radio resets all covers and re-enables shuffle", () => {
  const controls = [0, 1, 2].map(() => ({
    classList: { toggle() {} }, setAttribute(name, val) { this[name] = val; }
  }));
  const covers = [0, 1, 2].map(() => ({ getAttribute(name) { return this[name]; } }));
  const document = {
    body: { classList: { toggle() {} } },
    getElementById(id) { return { playerCoverImg: covers[0], btnMusicShuffle: controls[0] }[id]; },
    querySelectorAll(sel) {
      if (sel === '[data-mini="cover"]') return covers.slice(1);
      if (sel === '[data-mini="shuffle"]') return controls.slice(1);
      return [];
    }
  };
  const apply = vm.runInNewContext(
    fragment("app.js", "const $ =", "const isPostOtaValid") +
    fragment("app.js", "function applyMusicState(", "function applyBootanimState(") +
    "\napplyMusicState", { document });
  apply({sourceType: "radio", shuffle: true});
  assert.ok(controls.every(e => e.disabled && e["aria-pressed"] === "false"));
  assert.ok(covers.every(e => e.src === "/sprites/antenna.svg"));
  apply({sourceType: "playlist", shuffle: true});
  assert.ok(controls.every(e => !e.disabled && e["aria-pressed"] === "true"));
  assert.ok(covers.every(e => e.src === "/sprites/vinyl.png"));
});

test("muted microphones are distinct from an unavailable capture device", () => {
  const label = vm.runInNewContext(fragment("app.js", "function micInputLabel(", "function applyAliceBanner(") + "\nmicInputLabel");
  assert.equal(label({ backend: "paused_muted", channels: 0 }), "Микрофон выключен");
  assert.equal(label({ backend: "alsa_unavailable", channels: 0 }), "Микрофон недоступен");
  assert.equal(label({ backend: "paused_for_app", channels: 0 }), "Захват приостановлен");
});

test("room recommendations require reliable data and can only trim bass", () => {
  const proposal = vm.runInNewContext(fragment("plugins.js", "function roomProposal", "function syncDspDomValues") + "\nroomProposal");
  for (const state of ["timeout", "noisy", "weak", "clipping", "cancelled", "measuring"]) {
    assert.throws(() => proposal({state, roomLowDb:-2, roomMidDb:0}));
  }
  for (const value of [-4, 1, NaN, Infinity, "0", null]) {
    assert.throws(() => proposal({state:"ready", roomLowDb:value, roomMidDb:0}));
  }
  const settings = proposal({state:"ready", roomLowDb:-2.5, roomMidDb:0, extra:true});
  assert.deepEqual({...settings}, {roomLowDb:-2.5, roomMidDb:0});
});

test("dashboard clock uses four bounded glyphs and two separator dots", () => {
  const script=fragment("panel.js","function drawTime(","function draw(canvas");
  const points=[];
  const draw=vm.runInNewContext(script+"\ndrawTime", {buf:{fillRect:(x,y)=>points.push([x,y])}});
  for(const time of ["00:00","12:34","15:56","17:08","23:59"]){
    points.length=0;
    draw(time);
    assert.ok(points.length>30);
    assert.ok(points.every(([x,y])=>x>=0&&x<25&&y>=0&&y<16));
    assert.equal(points.filter(([x])=>x===12).length,2);
  }
});

test("dashboard handles old browser preferences and drops invalid entries", () => {
  const script=fragment("panel.js","const defaults=()=>Object.entries(labels)","function arrange()");
  const restore=old=>JSON.parse(vm.runInNewContext(script+"\nJSON.stringify(widgets)",{
    labels:{music:"Music",volume:"Volume",screen:"Screen"},read:()=>old
  }));
  assert.deepEqual(restore(null).map(w=>w.id),["music","volume","screen"]);
  const widgets=restore([{id:"screen",hidden:true},null,{id:"screen"},{id:"bad"}]);
  assert.deepEqual(widgets.map(w=>w.id),["screen","music","volume"]);
  assert.equal(widgets[0].hidden,true);
});

test("Home readings distinguish power, energy and contact states", () => {
  const ui = vm.runInNewContext(fragment("house.js","const metrics=","let home=")+"\n({reading,title})");
  assert.equal(ui.reading({key:"zb:meter/power",value:0}), "0 Вт");
  assert.equal(ui.reading({key:"ha:sensor.m/energy",value:0.123}), "0,123 кВт·ч");
  assert.equal(ui.reading({key:"zb:door/open",value:0}), "Закрыто");
  assert.equal(ui.title({key:"zb:door/open",label:"Окно"}), "Zigbee · Окно · Контакт");
});

test("Home history respects time range, gaps, energy reset and empty data", () => {
  const nodes=[], caption={};
  const svg={style:{},replaceChildren:()=>{nodes.length=0;},append:n=>nodes.push(n)};
  const plot=vm.runInNewContext(fragment("house.js","function plot(","async function sensorChanged")+"\nplot",{
    $:id=>id==="houseChart"?svg:caption, fmt:String, stamp:String, metrics:{energy:["","кВт·ч"]},
    document:{createElementNS:(_,tag)=>({tag,setAttribute(k,v){this[k]=v;}})}
  });
  const now=100000;
  plot([[0,500],[90000,120],[90600,123],[99400,0],[now,2],[now+1,60]],24,"energy",now);
  assert.match(caption.textContent,/4 точек · прирост 5 кВт·ч/);
  assert.equal(nodes.find(n=>n.tag==="path").d.match(/M/g).length,2);
  plot([],24,"energy",now);
  assert.equal(svg.style.display,"none");
  assert.equal(nodes.length,0);
});
