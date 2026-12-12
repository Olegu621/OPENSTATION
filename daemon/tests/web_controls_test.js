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
