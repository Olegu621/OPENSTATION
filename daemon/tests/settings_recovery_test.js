const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const source = fs.readFileSync(path.join(__dirname, "../web_ui/app.js"), "utf8");
const start = source.indexOf("let undoSettings =");
const end = source.indexOf('  $("settingsReload")?.addEventListener', start);
assert.ok(start > 0 && end > start);
const backup = {format:"openstation-max-settings-v1", device:"yandexstation_2", settings:{audio:{}}};
const file = {size:124, text:async () => JSON.stringify(backup)};

function panel(failed, malformed) {
  const nodes = {}, calls = [];
  const ctx = {
    $:id => nodes[id] ||= {}, calls,
    state:{settingsReadFailed:failed, settingsMalformed:malformed, config:{}},
    dirtySections:new Set(), configPushInFlight:0, saveTimer:null, isOne:false, isMidi:false,
    confirm(){ return true; }, showToast(){}, refreshStatus(){},
    applyTelemetry(d){ ctx.state=d; },
    async api(url) {
      calls.push(url);
      if (url === "/api/settings/backup") return backup;
      return {config:{setupCompleted:true}};
    }
  };
  vm.runInNewContext(source.slice(start,end) + "\nsyncSettingsRecovery(state);",ctx);
  return ctx;
}

test("Unavailable storage offers retry only and never exports transient defaults", async () => {
  const p = panel(true,false);
  assert.equal(p.$("settingsReadWarning").hidden,false);
  assert.equal(p.$("settingsDownload").disabled,true);
  assert.equal(p.$("settingsRecover").hidden,true);
  await p.settingsAction("download");
  await p.settingsAction("restore", file);
  assert.deepEqual(p.calls,[]);
  await p.settingsAction("reload");
  assert.deepEqual(p.calls,["/api/settings/reload"]);
  assert.equal(p.$("settingsReadWarning").hidden,true);
  assert.equal(p.$("settingsDownload").disabled,false);
});

test("Recovering corrupt settings requires consent and skips an invalid undo snapshot", async () => {
  const p = panel(true,true);
  assert.equal(p.$("settingsRecover").hidden,false);
  p.confirm = () => false;
  await p.settingsAction("restore", file);
  assert.deepEqual(p.calls,[]);
  p.confirm = () => true;
  await p.settingsAction("restore", file);
  assert.deepEqual(p.calls,["/api/settings/restore?preserveDamaged=1"]);
  assert.equal(p.$("settingsUndo").hidden,true);
  assert.equal(p.$("settingsReadWarning").hidden,true);
});

test("Failed reload does not enable copying or replacing inaccessible settings", async () => {
  const p = panel(true,false);
  p.api = async () => { throw new Error("read failed"); };
  await p.settingsAction("reload");
  assert.equal(p.$("settingsReload").disabled,false);
  assert.equal(p.$("settingsDownload").disabled,true);
  assert.equal(p.$("settingsReadWarning").hidden,false);
});

test("Ordinary restore keeps the previous preferences for undo", async () => {
  const p = panel(false,false);
  await p.settingsAction("restore", file);
  assert.deepEqual(p.calls,["/api/settings/backup","/api/settings/restore"]);
  assert.equal(p.$("settingsUndo").hidden,false);
  await p.settingsAction("undo");
  assert.equal(p.calls.at(-1),"/api/settings/restore");
  assert.equal(p.$("settingsUndo").hidden,true);
});
