"use strict";
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

function setup(request) {
  const src = fs.readFileSync(path.join(__dirname, "../web_ui/app.js"), "utf8");
  const code = src.slice(src.indexOf("function createMusicLogin("), src.indexOf("const musicLogin = createMusicLogin("));
  const pending = new Map(), phases = [];
  let counter = 0, time = 0;
  const create = vm.runInNewContext(code + "\ncreateMusicLogin", {
    setTimeout(cb, ms) { pending.set(++counter, {cb, ms}); return counter; },
    clearTimeout(id) { pending.delete(id); },
    Date:{now: () => time}, AbortController
  });
  const session = create(request, (phase, data) => phases.push([phase, data]));
  const tick = ms => {
    const [id, timer] = pending.entries().next().value;
    assert.equal(ms, timer.ms);
    time += ms;
    pending.delete(id);
    return timer.cb();
  };
  return {...session, phases, pending, tick};
}

const code = {user_code:"ABC", device_code:"a+b/==", expires_in:63, interval:6};

test("login preserves the device code and waits after a transient fault or slowdown", async () => {
  let polls = 0;
  const login = setup(async (url, method, data) => {
    if (url.endsWith("/start")) return code;
    assert.equal(url, "/api/music/yandex/oauth/poll");
    assert.equal(method, "POST");
    assert.equal(data.device_code, "a+b/==");
    if (++polls === 1) throw Object.assign(Error(), {status:502});
    if (polls === 2) return {status:"pending",error:"slow_down"};
    return {status:"authorized"};
  });
  await login.start();
  await login.tick(6000);
  await login.tick(6000);
  await login.tick(11000);
  assert.deepEqual(login.phases.map(a => a[0]), ["starting","waiting","reconnecting","restored","authorized"]);
  assert.equal(login.pending.size, 0);
});

test("cancel and restart cannot leave a parallel poll or repaint with a late result", async () => {
  let complete;
  const login = setup(async url => url.endsWith("/start") ? code : new Promise(resolve => { complete = resolve; }));
  await login.start();
  const first = login.tick(6000);
  assert.equal(login.pending.size, 1); // only the request deadline
  assert.equal([...login.pending.values()][0].ms, 20000);
  login.cancel();
  await login.start();
  complete({status:"authorized"});
  await first;
  assert.equal(login.pending.size, 1);
  assert.equal(login.phases.at(-1)[0], "waiting");
  login.cancel();
  assert.equal(login.pending.size, 0);
});

test("expiry stops at the provider deadline, even before the next poll", async () => {
  const login = setup(async () => ({...code, expires_in:2}));
  await login.start();
  await login.tick(2000);
  assert.equal(login.phases.at(-1)[0],"error");
  assert.match(login.phases.at(-1)[1].message, /истёк/);
  assert.equal(login.pending.size, 0);
});

test("a refusal ends the flow without another exchange", async () => {
  const login = setup(async url => {
    if (url.endsWith("/start")) return code;
    throw Object.assign(Error("Вход отменён"), {status:400,reason:"denied"});
  });
  await login.start();
  await login.tick(6000);
  assert.equal(login.phases.at(-1)[1].reason, "denied");
  assert.equal(login.pending.size, 0);
});
