// node --test daemon/tests/intercom_tuya_test.js
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const read = file => fs.readFileSync(path.join(__dirname, "../web_ui", file), "utf8");
const html = read("index.html");
const js = read("app.js");
function fragment(start, end) {
  const a = js.indexOf(start), b = js.indexOf(end, a);
  assert.ok(a >= 0 && b > a, "Can't locate " + start);
  return js.slice(a, b);
}
const uiCode = fragment("async function api(", "function saveJson(")
  + fragment("let tuyaQr", "async function loadCustomBgStatus")
  + "\n initIntercom(); initTuya(); ({renderIntercom, loadIntercom, loadTuya})";

const kitchen = { id: "station-a", room: "Кухня", ip: "192.168.1.2", online: true };
const other = { ...kitchen, id: "station-b", ip: "192.168.1.3" };
const status = { ok: true, enabled: true, selfRoom: "Зал", peers: [kitchen, other] };
const sent = { ok: true, delivered: [kitchen], failed: [] };
const qr = { ok: true, qrToken: "first", qrSvg: "<svg/>" };
const tick = () => new Promise(resolve => setImmediate(resolve));
function deferred() {
  let resolve;
  const promise = new Promise(r => { resolve = r; });
  return { promise, resolve };
}

function controls() {
  const nodes = {}, calls = [], toasts = [], timers = new Map(), responses = {};
  const $ = id => nodes[id];
  const document = { activeElement: null, createElement };
  function createElement(tag) {
    const listeners = {};
    let value = "";
    return {
      style: {}, children: [], checked: false, textContent: "", src: "",
      get value() { return value; },
      set value(v) {
        value = tag === "select" && !this.options.some(o => o.value === v) ? "" : v;
      },
      get options() { return this.children; },
      appendChild(el) {
        this.children.push(el);
        if (tag === "select" && this.children.length === 1) value = el.value;
      },
      replaceChildren() { this.children = []; value = ""; },
      focus() { document.activeElement = this; },
      removeAttribute(attr) { this[attr] = ""; },
      addEventListener(type, cb) { (listeners[type] ||= []).push(cb); },
      fire(type, event = {}) {
        return Promise.all((listeners[type] || []).map(cb => cb({preventDefault() {}, ...event})));
      },
      click() { if (!this.disabled) return this.fire("click"); }
    };
  }
  for (const [, id] of html.matchAll(/id="((?:btn)?(?:intercom|tuya)\w+)"/gi)) {
    assert.ok(!nodes[id], "duplicate control " + id);
    nodes[id] = createElement(id === "intercomTarget" ? "select" : "input");
  }
  let id = 0;
  function timer(fn, ms, once) {
    timers.set(++id, { fn, ms, once });
    return id;
  }
  const ui = vm.runInNewContext(uiCode, {
    $, document, TextEncoder, AbortController, confirm: () => true,
    showToast: (text, error = false) => toasts.push({ text, error }),
    setInterval: (fn, ms) => timer(fn, ms, false),
    setTimeout: (fn, ms) => timer(fn, ms, true),
    clearInterval: id => timers.delete(id), clearTimeout: id => timers.delete(id),
    fetch: async (url, opts) => {
      const body = opts.body && JSON.parse(opts.body);
      calls.push({url, body, signal: opts.signal});
      const data = await (responses[url]?.(body) ?? {ok: true});
      const code = data.code || 200;
      return {ok: code < 400, status: code, json: async () => data};
    }
  });
  responses["/api/intercom/status"] = () => status;
  responses["/api/intercom/send"] = () => sent;
  responses["/api/tuya/auth/start"] = () => qr;
  responses["/api/tuya/auth/poll"] = () => ({ok:true, authorized:false});
  ui.renderIntercom(status);
  $("tuyaUserCode").value = "code";
  $("intercomMsg").value = "Обед готов";
  return {
    ...ui, $, calls, responses, timers, toasts,
    targets: $("intercomTarget"), msg: $("intercomMsg"),
    send: () => $("btnIntercomSend").click(),
    start: () => $("btnTuyaQrStart").click(), cancel: () => $("btnTuyaQrCancel").click(),
    requests: url => calls.filter(c => c.url === url).map(c => c.body),
    runTimer(ms = 2500) {
      const entries = [...timers].filter(([, t]) => t.ms === ms);
      assert.equal(entries.length, 1, "expected exactly one timer at " + ms + " ms");
      const [id, t] = entries[0];
      if (t.once) timers.delete(id);
      return t.fn();
    }
  };
}

test("the HTML and the first status refresh never preselect a broadcast", async () => {
  const u = controls();
  assert.match(html, /id="intercomTarget">\s*<option value=""/);
  assert.equal(u.targets.value, "");
  await u.send();
  assert.equal(u.calls.length, 0);
});

test("two same-name rooms have distinct targets, including the peer card", async () => {
  const u = controls();
  await u.$("intercomPeersGrid").children[1].children[2].children[0].click();
  assert.equal(u.targets.value, "peer:station-b");
  await u.send();
  assert.deepEqual(u.requests("/api/intercom/send"), [{target:"peer:station-b", message:"Обед готов"}]);
});

test("a disappearing peer never redirects a draft to everyone", async () => {
  const u = controls();
  u.targets.value = u.targets.options.at(-1).value;
  u.renderIntercom({...status, peers: [kitchen]});
  await u.send();
  assert.equal(u.targets.value, "");
  assert.equal(u.calls.length, 0);
  assert.equal(u.msg.value, "Обед готов");
});

test("reply tracks sender ID across a room rename", async () => {
  const u = controls();
  u.renderIntercom({...status, history: [{direction:"in", fromId:other.id, fromRoom:"Зал"}]});
  await u.$("intercomHistory").children[0].children[0].children[1].click();
  assert.equal(u.targets.value, "peer:station-b");
  await u.send();
  assert.equal(u.requests("/api/intercom/send")[0].target, "peer:station-b");
});

test("unknown and legacy senders clear an old broadcast selection instead of guessing by name", async () => {
  for (const fromId of ["", "removed"]) {
    const u = controls();
    u.targets.value = "всем";
    u.renderIntercom({...status, history: [{direction:"in", fromRoom:kitchen.room, fromId}]});
    await u.$("intercomHistory").children[0].children[0].children[1].click();
    await u.send();
    assert.equal(u.targets.value, "");
    assert.equal(u.calls.length, 0);
  }
});

test("Enter repeat, IME composition, and another Enter during delivery never send again", async () => {
  const u = controls(), d = deferred();
  u.targets.value = "всем";
  u.responses["/api/intercom/send"] = () => d.promise;
  for (const event of [{repeat:true}, {isComposing:true}, {}, {}]) {
    u.msg.fire("keydown", {key:"Enter", ...event});
  }
  assert.equal(u.requests("/api/intercom/send").length, 1);
  d.resolve(sent);
  await tick();
  assert.equal(u.$("btnIntercomSend").disabled, false);
});

test("a completed send leaves text typed during the request alone", async () => {
  const u = controls(), d = deferred();
  u.targets.value = "всем";
  u.responses["/api/intercom/send"] = () => d.promise;
  const pending = u.send();
  u.msg.value = "Ещё одно сообщение";
  await u.msg.fire("input");
  d.resolve(sent);
  await pending;
  assert.equal(u.msg.value, "Ещё одно сообщение");
});

test("switching to a private recipient during a broadcast preserves the new draft", async () => {
  const u = controls(), d = deferred();
  u.targets.value = "всем";
  u.responses["/api/intercom/send"] = () => d.promise;
  const pending = u.send();
  u.targets.value = u.targets.options.at(-1).value;
  d.resolve(sent);
  await pending;
  assert.equal(u.msg.value, "Обед готов");
  assert.equal(u.targets.value, "peer:station-b");
});

test("message limit counts trimmed UTF-8 bytes", async () => {
  const u = controls();
  u.targets.value = "всем";
  u.msg.value = "я".repeat(301);
  await u.send();
  assert.equal(u.calls.length, 0);
  u.msg.value = " " + "я".repeat(300) + " ";
  await u.send();
  assert.deepEqual(u.requests("/api/intercom/send"), [{target:"всем", message:"я".repeat(300)}]);
});

test("partial delivery lists successes and failures with reasons", async () => {
  const u = controls();
  u.targets.value = "всем";
  u.responses["/api/intercom/send"] = () => ({...sent, partial:true, failed:[{room:"Зал", error:"Занято"}]});
  await u.send();
  const result = u.toasts.at(-1);
  assert.equal(result.error, true);
  assert.match(result.text, /Кухня.*Зал.*Занято/);
  assert.equal(u.$("intercomDelivery").textContent, result.text);
});

test("HTTP errors retain the draft and include each failed recipient", async () => {
  const u = controls();
  u.targets.value = "всем";
  u.responses["/api/intercom/send"] = () => ({
    code:502, ok:false, error:"Не доставлено", failed:[{room:"Зал",error:"Таймаут"},{room:"Офис",error:"PIN"}]
  });
  await u.send();
  assert.equal(u.msg.value, "Обед готов");
  assert.match(u.toasts.at(-1).text, /Зал.*Таймаут.*Офис.*PIN/);
});

test("a malformed HTTP 200 is not delivery confirmation", async () => {
  const u = controls();
  u.responses["/api/intercom/send"] = () => ({});
  u.targets.value = "всем";
  await u.send();
  assert.equal(u.msg.value, "Обед готов");
  assert.equal(u.toasts.at(-1).error, true);
});

test("status updates preserve drafts across blur, change, and an in-flight save", async () => {
  const u = controls(), d = deferred();
  const room = u.$("intercomRoom"), chime = u.$("intercomPlayChime");
  room.value = "Офис";
  await room.fire("input");
  chime.checked = false;
  await chime.fire("change");
  await u.loadIntercom();
  assert.equal(room.value, "Офис");
  assert.equal(chime.checked, false);
  u.responses["/api/intercom/config"] = () => d.promise;
  const saving = u.$("btnIntercomSave").click();
  room.value = "Кабинет";
  await room.fire("input");
  d.resolve({...status, selfRoom:"Офис",playChime:false});
  await saving;
  assert.equal(room.value, "Кабинет");
  await u.loadIntercom();
  assert.equal(chime.checked, true);
});

test("a late status response cannot restore an obsolete target list", async () => {
  const u = controls(), d = deferred();
  u.responses["/api/intercom/status"] = () => d.promise;
  const old = u.loadIntercom();
  u.renderIntercom({...status, peers:[]});
  d.resolve(status);
  await old;
  assert.equal(u.$("intercomPeersGrid").children.length, 0);
});

test("a toggle sends only its own field, leaving unsaved room and PIN untouched", async () => {
  const u = controls();
  u.$("intercomRoom").value = "Новая комната";
  await u.$("intercomRoom").fire("input");
  u.$("intercomPin").value = "1234";
  u.$("intercomAccept").checked = false;
  u.responses["/api/intercom/config"] = () => ({...status, acceptMessages:false});
  await u.$("intercomAccept").fire("change");
  assert.deepEqual(u.requests("/api/intercom/config"), [{acceptMessages:false}]);
  assert.equal(u.$("intercomRoom").value, "Новая комната");
  assert.equal(u.$("intercomPin").value, "1234");
});

test("missing config confirmation preserves a room draft through the next poll", async () => {
  const u = controls();
  const room = u.$("intercomRoom");
  room.value = "Офис";
  await room.fire("input");
  u.responses["/api/intercom/config"] = () => ({});
  await u.$("btnIntercomSave").click();
  await u.loadIntercom();
  assert.equal(room.value, "Офис");
  assert.equal(u.toasts.at(-1).error, true);
});

test("double-clicking QR start launches one request and one non-overlapping poll", async () => {
  const u = controls(), d = deferred();
  u.responses["/api/tuya/auth/poll"] = () => d.promise;
  await Promise.all([u.start(), u.start()]);
  assert.equal(u.requests("/api/tuya/auth/start").length, 1);
  const pending = u.runTimer();
  await u.runTimer();
  assert.equal(u.requests("/api/tuya/auth/poll").length, 1);
  d.resolve({ok:true, authorized:true});
  await pending;
  assert.equal(u.timers.size, 0);
  assert.equal(u.$("tuyaQrBox").hidden, true);
});

test("cancel while QR start is pending discards the code and invalidates its token", async () => {
  const u = controls(), d = deferred();
  u.responses["/api/tuya/auth/start"] = () => d.promise;
  const pending = u.start();
  await u.cancel();
  d.resolve(qr);
  await pending;
  assert.equal(u.timers.size, 0);
  assert.equal(u.$("tuyaQrImg").src, "");
  assert.deepEqual(u.requests("/api/tuya/auth/cancel"), [{qrToken:"first"}]);
});

test("a stale poll result cannot finish or stop a new QR session", async () => {
  for (const result of [{ok:true, authorized:true}, {code:409, error:"expired"}]) {
    const u = controls(), d = deferred();
    u.responses["/api/tuya/auth/poll"] = () => d.promise;
    await u.start();
    const pending = u.runTimer();
    await u.cancel();
    u.responses["/api/tuya/auth/start"] = () => ({...qr, qrToken:"second"});
    await u.start();
    d.resolve(result);
    await pending;
    assert.equal(u.toasts.length, 0);
    assert.equal(u.$("tuyaQrBox").hidden, false);
    u.responses["/api/tuya/auth/poll"] = () => ({ok:true, authorized:false});
    await u.runTimer();
    assert.equal(u.requests("/api/tuya/auth/poll").at(-1).qrToken, "second");
  }
});

test("unlink during a QR poll ignores a late authorization", async () => {
  const u = controls(), d = deferred();
  u.responses["/api/tuya/auth/poll"] = () => d.promise;
  await u.start();
  const pending = u.runTimer();
  await u.$("btnTuyaClearCloud").click();
  d.resolve({ok:true, authorized:true});
  await pending;
  assert.equal(u.timers.size, 0);
  assert.equal(u.$("tuyaQrImg").src, "");
  assert.equal(u.requests("/api/tuya/status").length, 0);
  assert.deepEqual(u.requests("/api/tuya/config"), [{clearCloud:true}]);
});

test("QR timeout clears even a stalled poll and rejects a late response", async () => {
  const u = controls(), d = deferred();
  u.responses["/api/tuya/auth/poll"] = () => d.promise;
  await u.start();
  const pending = u.runTimer();
  await u.runTimer(180000);
  d.resolve({ok:true, authorized:true});
  await pending;
  assert.equal(u.timers.size, 0);
  assert.equal(u.$("tuyaQrImg").src, "");
  assert.match(u.$("tuyaQrStatus").textContent, /истекло/);
  assert.equal(u.requests("/api/tuya/status").length, 0);
});

test("stale Tuya status does not show a removed account or overwrite an edited code", async () => {
  const u = controls(), d = deferred();
  u.responses["/api/tuya/status"] = () => d.promise;
  u.responses["/api/tuya/status?probe=0"] = () => ({ok:true,cloudConnected:false,userCode:"old"});
  const pending = u.loadTuya();
  u.$("tuyaUserCode").value = "edited";
  await u.$("tuyaUserCode").fire("input");
  await u.$("btnTuyaClearCloud").click();
  await tick();
  d.resolve({ok:true,cloudConnected:true,userCode:"obsolete"});
  await pending;
  assert.equal(u.$("btnTuyaClearCloud").hidden, true);
  assert.equal(u.$("tuyaUserCode").value, "edited");
});
