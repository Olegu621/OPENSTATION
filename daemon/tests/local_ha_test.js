// node --test daemon/tests/local_ha_test.js
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const vm = require("node:vm");
const { spawnSync } = require("node:child_process");

const source = name => fs.readFileSync(path.join(__dirname, "..", name), "utf8");
const app = source("web_ui/app.js");
const local = app.slice(app.indexOf("let localHaTimer;"), app.indexOf("async function loadHome()"));
const html = source("web_ui/index.html");
const installed = { state: "running", managed: true, installedVersion: "2026.12.3",
  installerAvailable: true, canUninstall: true, autostart: true };

function remotePanel(api, haEntities) {
  const notices = [], timers = [];
  const createElement = tag => ({
    tag, style: {}, children: [], append(...items) {this.children.push(...items);},
    appendChild(n) {this.append(n);}, addEventListener(event, fn) {this[event] = fn;},
    setAttribute() {}, classList: {add() {}, remove() {}}
  });
  const nodes = {haScenes: createElement("div"), haSensors: createElement("div"), haDevices: createElement("div")};
  const code = app.slice(app.indexOf("function haStateText("), app.indexOf('if ($("btnHaSave"))'));
  vm.runInNewContext(code + "\nrenderHome()", {
    api, haEntities, haRoom: "", HA_ON: ["on"], HA_ICONS: {light: "m0 0", climate: "m0 0"},
    $: id => nodes[id], document: {createElement}, showToast: (text, error) => notices.push({text, error}),
    setTimeout: fn => timers.push(fn), loadHome() {}
  });
  return {nodes, notices, timers};
}

for (const response of [async () => { throw Error("offline"); }, async () => ({ok:false, error:"not_configured"}), async () => ({})]) {
  test("HA refuses false scene success for " + response.toString(), async () => {
    const {nodes, notices, timers} = remotePanel(response, [{domain:"scene", entity_id:"scene.night"}]);
    const scene = nodes.haScenes.children[0];
    await scene.click();
    assert.equal(notices.length, 1);
    assert.equal(notices[0].error, true);
    assert.equal(timers.length, 0);
    assert.ok(!scene.disabled);
  });
}

test("HA ignores duplicate taps while sending the scene", async () => {
  let resolve;
  const calls = [];
  const {nodes, notices} = remotePanel((path, method, data) => {
    calls.push([path, method, {...data}]);
    return new Promise(done => { resolve = done; });
  }, [{domain:"scene", entity_id:"scene.night"}]);
  const scene = nodes.haScenes.children[0];
  const pending = scene.click();
  scene.click();
  assert.deepEqual(calls, [["/api/ha/service","POST",{domain:"scene",service:"turn_on",entity_id:"scene.night"}]]);
  resolve({ok:true});
  await pending;
  assert.equal(notices.length, 1);
  assert.match(notices[0].text, /Сценарий/);
});

test("HA offline contacts and motion sensors never imply a closed door or no movement", () => {
  const {nodes} = remotePanel(assert.fail, [
    {domain:"binary_sensor", device_class:"door", state:"unavailable"},
    {domain:"binary_sensor", device_class:"motion", state:"unknown"},
    {domain:"binary_sensor", device_class:"door", state:"off"},
    {domain:"sensor", state:"unavailable", unit:"°C"},
    {domain:"climate", state:"unavailable"}
  ]);
  assert.deepEqual(nodes.haSensors.children.map(c=>c.children[1].textContent),
    ["Недоступно", "Нет данных", "Закрыто", "Недоступно"]);
  const device = nodes.haDevices.children[0];
  assert.equal(device.disabled, true);
  assert.equal(device.children[0].children[1].textContent, "Недоступно");
});

test("HA requires a fresh token on server change and rejects cross-origin MCP", async () => {
  const field = (value="") => ({value, addEventListener(event, fn) { this[event]=fn; }});
  const ui={haUrl:field(), haToken:field(), haMcpMode:field("rest"), haMcpUrl:field(), btnHaSave:field()};
  const saved={url:"http://old-host:8123", mcpMode:"rest", mcpUrl:"", tokenSet:false};
  const sent=[], notices=[], prompts=[];
  let clearedCatalog=0;
  let approved=false;
  const save = app.slice(app.indexOf('if ($("btnHaSave"))'), app.indexOf('if ($("btnHaReconfig"))'));
  vm.runInNewContext(save, {
    haResponses: {}, resetHaChoices: () => { ++clearedCatalog; },
    URL, $:id=>ui[id], state:{config:{homeAssistant:saved}}, haDraft:false,
    confirm:text=>{prompts.push(text);return approved;}, showToast:text=>notices.push(text), loadHome(){},
    pushPartialConfig:async patch=>{
      sent.push({...patch.homeAssistant});
      const {url, mcpMode, mcpUrl} = patch.homeAssistant;
      Object.assign(saved, {url, mcpMode, mcpUrl, tokenSet:true});
      return {config:{homeAssistant:{url:saved.url, mcpMode:saved.mcpMode, mcpUrl:saved.mcpUrl, tokenSet:saved.tokenSet}}};
    }
  });
  ui.haUrl.value="http://new-host:8123/";
  await ui.btnHaSave.click();
  assert.match(notices[0],/токен/);
  saved.tokenSet=true;
  await ui.btnHaSave.click();
  assert.equal(prompts.length,0);
  assert.equal(sent.length,0);
  ui.haUrl.value="http://old-host:8123/";
  ui.haMcpUrl.value="https://other/mcp";
  await ui.btnHaSave.click();
  assert.equal(sent.length,0);
  ui.haMcpUrl.value="";
  await ui.btnHaSave.click();
  assert.deepEqual(sent,[{url:"http://old-host:8123",mcpMode:"rest",mcpUrl:""}]);
  assert.equal(clearedCatalog,1);
  ui.haUrl.value="https://domain?wrong";
  ui.haToken.value="new-token";
  await ui.btnHaSave.click();
  assert.equal(sent.length,1);
  ui.haUrl.value="https://дом.рф/";
  await ui.btnHaSave.click();
  assert.equal(prompts.length,0);
  assert.deepEqual(sent[1],{url:"https://xn--d1aqf.xn--p1ai", mcpMode:"rest", mcpUrl:"", token:"new-token"});
  assert.equal(clearedCatalog,2);
  assert.equal(ui.haToken.value,"");
});

test("HA saves MCP mode and URL for the same host without resending the token", async () => {
  const field = (value="") => ({value, hidden:false, addEventListener(event, fn) { this[event]=fn; }});
  const ui={haUrl:field("http://same-host:8123"), haToken:field(), haMcpMode:field("rest"),
    haMcpUrl:field(), btnHaSave:field(), btnHaCancel:field(), haConnectionStatus:{}};
  const saved={url:"http://same-host:8123", mcpMode:"rest", mcpUrl:"", tokenSet:true};
  const sent=[];
  const save = app.slice(app.indexOf('if ($("btnHaSave"))'), app.indexOf('if ($("btnHaReconfig"))'));
  vm.runInNewContext(save, {
    URL, $:id=>ui[id], state:{config:{homeAssistant:saved}}, haDraft:false, haResponses:null,
    confirm:assert.fail, showToast:assert.fail, loadHome:async()=>{},
    pushPartialConfig:async patch=>{
      sent.push({...patch.homeAssistant});
      const {url, mcpMode, mcpUrl} = patch.homeAssistant;
      Object.assign(saved, {url, mcpMode, mcpUrl});
      return {config:{homeAssistant:{url:saved.url, mcpMode:saved.mcpMode, mcpUrl:saved.mcpUrl, tokenSet:saved.tokenSet}}};
    }
  });
  ui.haMcpMode.value="both";
  ui.haMcpUrl.value="http://same-host:8123/custom/mcp";
  await ui.btnHaSave.click();
  assert.deepEqual(sent, [{url:"http://same-host:8123", mcpMode:"both", mcpUrl:"http://same-host:8123/custom/mcp"}]);
  assert.equal(ui.haMcpMode.value, saved.mcpMode);
  assert.equal(ui.haMcpUrl.value, saved.mcpUrl);
  assert.equal(ui.btnHaCancel.hidden, true);
});

test("HA keeps a connection draft when an older device refresh completes", async () => {
  const field = () => ({value:"", addEventListener(event, fn) { this[event]=fn; }});
  const ui={haUrl:field(), haToken:field(), haSetupCard:{hidden:true}, haMain:{hidden:false},
    btnHaReconfig:field(), btnHaCancel:field(), haConnectionStatus:{}};
  let release;
  const script=app.slice(app.indexOf("let haEntities ="), app.indexOf("let localHaTimer;")) +
    app.slice(app.indexOf("async function loadHaEntities()"), app.indexOf("function haStateText(")) +
    app.slice(app.indexOf('if ($("btnHaReconfig"))'), app.indexOf('let lastZigbeeSig = ""'));
  const load=vm.runInNewContext(script+"\nloadHaEntities", {
    $:id=>ui[id], state:{config:{homeAssistant:{url:"http://saved",tokenSet:true}}},
    api:()=>new Promise(done=>{release=done;}), renderHome:assert.fail
  });
  const earlier=load();
  ui.btnHaReconfig.click();
  ui.haUrl.value="http://draft";
  ui.haToken.value="edited";
  release({entities:[]});
  await earlier;
  assert.ok(!ui.haSetupCard.hidden && ui.haMain.hidden && !ui.btnHaCancel.hidden);
  assert.equal(ui.haUrl.value,"http://draft");
  ui.btnHaCancel.click();
  assert.equal(ui.haUrl.value,"http://saved");
  assert.equal(ui.haToken.value,"");
  assert.ok(ui.btnHaCancel.hidden);
  release({ok:false,error:"not_configured"});
});

test("HA service errors explain unavailable servers and expired credentials", async () => {
  let reason = "unauthorized";
  const script = app.slice(app.indexOf("async function api("), app.indexOf("function saveJson("));
  const api=vm.runInNewContext(script+"\napi", {
    fetch:async()=>({ok:false,status:502,json:async()=>({ok:false,error:reason})})
  });
  await assert.rejects(api("/api/ha/states"),/токен/);
  reason="network";
  await assert.rejects(api("/api/ha/service","POST",{}),/связи/);
});

function panel(api, approve = () => true, loadHaEntities = () => {}) {
  const ui = {};
  for (const [, id, action] of html.matchAll(/id="(haLocal\w+)"(?: data-action="(\w+)")?/g)) {
    ui[id] = {dataset: {action}, addEventListener(event, fn) { this[event] = fn; }};
  }
  const methods = vm.runInNewContext(local + "\n({displayLocalHa,loadLocalHa})", {
    URL, location: {href: "http://station:8080/"}, $: id => ui[id], api, confirm: approve, loadHaEntities,
    setTimeout: () => 1, clearTimeout() {}, showToast: msg => assert.fail(msg)
  });
  return {ui, render: methods.displayLocalHa, load: methods.loadLocalHa,
    click: name => ui[name].click({currentTarget: ui[name]})};
}

test("HA refreshes remote entities once after the local server starts", () => {
  let count=0;
  const {render}=panel(assert.fail, undefined, ()=>{++count;});
  render({...installed,state:"starting"});
  render({...installed,operation:"switching"});
  assert.equal(count,0);
  render(installed);
  render(installed);
  assert.equal(count,1);
});

test("HA maintenance targets the local instance only and respects pending jobs", () => {
  const {ui, render} = panel(assert.fail);
  const remove = ui.haLocalUninstall, reinstall = ui.haLocalReinstall;
  for (const data of [{state: "not_installed"}, {...installed, managed: false}]) {
    render(data);
    assert.ok(remove.hidden && reinstall.hidden);
  }
  render(installed);
  assert.ok(!remove.hidden && !reinstall.hidden && !remove.disabled && !reinstall.disabled);
  for (const operation of ["reinstalling", "uninstalling", "switching", "rolling_back"]) {
    render({...installed, operation});
    assert.ok(remove.disabled && reinstall.disabled && ui.haLocalAction.disabled);
  }
  render({...installed, managed: false, state: "stopped", installerAvailable: false});
  assert.ok(!remove.hidden && !remove.disabled && reinstall.hidden);
  render({...installed, state: "not_installed", managed: false});
  assert.ok(ui.haLocalAction.hidden && ui.haLocalUpdate.hidden && !reinstall.hidden);
  render({state: "recovery_pending", managed: false, installerAvailable: true});
  assert.equal(ui.haLocalAction.dataset.action, "start");
  assert.match(ui.haLocalAction.textContent, /Восстановить/);
  assert.ok(!ui.haLocalAction.hidden && ui.haLocalUpdate.hidden && reinstall.hidden);
  render({...installed, state: "starting"});
  assert.equal(ui.haLocalAction.dataset.action, "stop");
  assert.ok(!ui.haLocalAction.disabled && remove.disabled && reinstall.disabled);
  render({state: "not_installed", installerAvailable: true, configSaved: true, removalPending: true, canUninstall: true});
  assert.ok(!remove.hidden && ui.haLocalAction.hidden);
  assert.match(remove.textContent, /Завершить/);
  render({state: "not_installed", installerAvailable: true, configSaved: true});
  assert.equal(ui.haLocalAction.dataset.action, "install");
  assert.match(ui.haLocalStatus.textContent, /сохранены/);
});

test("initial HA status failure is visible, and the next response restores controls", async () => {
  let first = true;
  const {ui, load} = panel(async () => {
    if (first) { first = false; throw Error("offline"); }
    return installed;
  });
  ui.haLocalCard.hidden = true;
  await load();
  assert.ok(!ui.haLocalCard.hidden);
  assert.match(ui.haLocalStatus.textContent, /Повторяем/);
  assert.ok(ui.haLocalReinstall.disabled);
  await load();
  assert.ok(!ui.haLocalReinstall.disabled);
  assert.equal(ui.haLocalAction.dataset.action, "stop");
});

for (const action of ["reinstall", "uninstall"]) {
  test("HA " + action + " requires confirmation and ignores outdated status", async () => {
    let confirmed = false, calls = 0, release;
    const pending = new Promise(resolve => { release = resolve; });
    const ui = panel(async (url, method, data) => {
      assert.equal(url, "/api/ha/local");
      if (!method) return pending;
      assert.equal(method, "POST");
      assert.deepEqual({...data}, {action, confirm: true});
      ++calls;
      return {...installed, operation: action + "ing"};
    }, text => { assert.match(text, /история/); return confirmed; });
    ui.render(installed);
    const name = action === "reinstall" ? "haLocalReinstall" : "haLocalUninstall";
    await ui.click(name);
    assert.equal(calls, 0);
    confirmed = true;
    const earlier = ui.load();
    await Promise.all([ui.click(name), ui.click(name)]);
    release(installed);
    await earlier;
    assert.equal(calls, 1);
    assert.ok(ui.ui.haLocalReinstall.disabled && ui.ui.haLocalUninstall.disabled);
  });
}

// Exercise the exact image/config transaction on synthetic data. Never use
// the station's absolute directory or interpolate an external path into sh.
const manager = source("src/net/local_home_assistant.cpp").replaceAll("\r", "");
const sh = process.platform === "win32" ? path.join(process.env.ProgramFiles, "Git/usr/bin/bash.exe") : "/bin/sh";
function fixture(t) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "openstation-ha-test-"));
  t.after(() => fs.rmSync(root, {recursive: true, force: true}));
  const write = (name, value) => {
    const file = path.join(root, name);
    fs.mkdirSync(path.dirname(file), {recursive: true});
    fs.writeFileSync(file, value);
  };
  const read = name => fs.readFileSync(path.join(root, name), "utf8");
  const exists = name => fs.existsSync(path.join(root, name));
  const run = (name, success = true) => {
    const block = manager.split('constexpr char k' + name + '[] = R"SH(')[1].split(')SH";')[0];
    const command = block.replace("cd /data/local/tmp/openstation-home-assistant", "test -e .sandbox");
    assert.notEqual(command, block);
    assert.doesNotMatch(command, /\/data\/|(^|\s)cd\s/);
    const result = spawnSync(sh, ["-c", "PATH=/usr/bin:/bin\n" + command], {cwd: root, encoding: "utf8"});
    assert.ifError(result.error);
    assert.equal(result.status === 0, success, result.stderr);
  };
  write(".sandbox", "");
  write("runtime/release.json", '{"version":"2026.12.3"}');
  write("runtime/image", "old");
  write("ha-config/.storage/auth", "owner");
  write("ha-config/history.db", "history");
  write("other/image", "unrelated");
  const move = (from, to) => fs.renameSync(path.join(root, from), path.join(root, to));
  return {run, write, read, exists, move};
}

test("HA uninstall keeps data, rollback restores the config and fresh install reuses it", t => {
  const {run, read, write, exists} = fixture(t);
  run("Uninstall");
  assert.ok(!exists("runtime"));
  assert.equal(JSON.parse(read("saved-release.json")).version, "2026.12.3");
  run("Recover");
  write("runtime.next/image", "bad");
  run("Switch");
  write("ha-config/history.db", "migrated");
  run("Recover");
  assert.equal(read("ha-config/history.db"), "history");
  assert.ok(!exists("runtime/image") && exists("saved-release.json"));
  write("runtime.next/image", "working");
  run("Switch");
  run("Commit");
  assert.ok(!exists("saved-release.json"));
  assert.equal(read("runtime/image"), "working");
  assert.equal(read("ha-config/.storage/auth"), "owner");
  assert.equal(read("ha-config/history.db"), "history");
  assert.equal(read("other/image"), "unrelated");
});

test("HA reinstall can roll back a same-version replacement and blocks removal during recovery", t => {
  const {run, read, write, exists} = fixture(t);
  write("runtime.next/release.json", read("runtime/release.json"));
  write("runtime.next/image", "bad");
  run("Switch");
  assert.equal(read("runtime/image"), "bad");
  run("Uninstall", false);
  write("ha-config/.storage/auth", "migrated");
  run("Recover");
  assert.equal(read("runtime/image"), "old");
  assert.equal(read("ha-config/.storage/auth"), "owner");
  assert.ok(!exists("runtime.previous") && !exists("ha-config.snapshot"));
});

test("HA uninstall can finish interrupted cleanup without touching config", t => {
  const {run, write, exists, read} = fixture(t);
  write("runtime.next/image", "partial download");
  write("runtime.retired/image", "previous install");
  run("Uninstall");
  assert.ok(!exists("runtime.next") && !exists("runtime.retired"));
  write("runtime.removing/image", "partial");
  run("Recover");
  assert.ok(exists("runtime.removing"));
  run("Uninstall");
  assert.ok(!exists("runtime.removing"));
  assert.equal(read("ha-config/.storage/auth"), "owner");
  run("Uninstall", false);
});

test("HA recovery handles power loss between the two runtime renames", t => {
  const {run, write, read, exists, move} = fixture(t);
  write("runtime.next/image", "untested");
  write("ha-config.snapshot/history.db", "history");
  write("ha-config.snapshot/.storage/auth", "owner");
  move("runtime", "runtime.previous");
  run("Uninstall", false);
  run("Recover");
  assert.ok(!exists("runtime.previous") && !exists("runtime.next"));
  assert.equal(read("runtime/image"), "old");
  assert.equal(read("ha-config/history.db"), "history");
  assert.equal(read("ha-config/.storage/auth"), "owner");
});

test("HA uninstall refuses an unrecognized runtime", t => {
  const {run, write, read} = fixture(t);
  run("Uninstall");
  write("runtime/file", "foreign");
  run("Uninstall", false);
  assert.equal(read("runtime/file"), "foreign");
  assert.equal(read("ha-config/history.db"), "history");
});

test("HA purge removes runtime and config cleanly while keeping rollback & foreign-runtime guards", t => {
  const {run, write, read, exists} = fixture(t);
  write("runtime.next/image", "partial");
  write("work/tmpfile", "scratch");
  write("saved-release.json", '{"version":"2026.12.3"}');
  run("UninstallPurge");
  assert.ok(!exists("runtime") && !exists("runtime.next") && !exists("runtime.removing"));
  assert.ok(!exists("ha-config") && !exists("work") && !exists("saved-release.json"));
  assert.equal(read("other/image"), "unrelated");

  // Also works when only saved config remains after a keep-config uninstall
  const fx2 = fixture(t);
  fx2.run("Uninstall");
  assert.ok(fx2.exists("ha-config/.storage/auth") && fx2.exists("saved-release.json"));
  fx2.run("UninstallPurge");
  assert.ok(!fx2.exists("ha-config") && !fx2.exists("saved-release.json"));
  assert.equal(fx2.read("other/image"), "unrelated");

  // Refuses during rollback snapshot
  const fx3 = fixture(t);
  fx3.write("runtime.next/image", "new");
  fx3.run("Switch");
  fx3.run("UninstallPurge", false);
  assert.ok(fx3.exists("ha-config/.storage/auth"));

  // Refuses unrecognized runtime without release.json
  const fx4 = fixture(t);
  fx4.run("Uninstall");
  fx4.write("runtime/file", "foreign");
  fx4.run("UninstallPurge", false);
  assert.equal(fx4.read("runtime/file"), "foreign");
  assert.equal(fx4.read("ha-config/history.db"), "history");
});

test("HA purge UI button confirms and sends purgeConfig:true", async () => {
  let confirmed = false, sent = null;
  const {ui, render, click} = panel(async (url, method, data) => {
    assert.equal(url, "/api/ha/local");
    assert.equal(method, "POST");
    sent = {...data};
    return {...installed, operation: "purging"};
  }, text => { assert.match(text, /настройк/i); return confirmed; });
  render({state: "not_installed"});
  assert.ok(ui.haLocalPurge.hidden);
  render({...installed, canPurgeConfig: true});
  assert.ok(!ui.haLocalPurge.hidden && !ui.haLocalPurge.disabled);
  assert.match(ui.haLocalPurge.textContent, /с настройками/);
  await click("haLocalPurge");
  assert.equal(sent, null);
  confirmed = true;
  await click("haLocalPurge");
  assert.deepEqual(sent, {action: "uninstall", confirm: true, purgeConfig: true});
  assert.ok(ui.haLocalPurge.disabled && ui.haLocalUninstall.disabled);
  render({state: "not_installed", installerAvailable: true, configSaved: true, canPurgeConfig: true});
  assert.ok(!ui.haLocalPurge.hidden && ui.haLocalUninstall.hidden);
  assert.match(ui.haLocalPurge.textContent, /сохранённые настройки/);
});
