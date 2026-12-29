"use strict";
const assert = require("node:assert/strict");
const test = require("node:test");
const path = require("node:path");
const fs = require("node:fs");
const vm = require("node:vm");
const script = fs.readFileSync(path.join(__dirname, "../web_ui/settings.js"), "utf8");

function fragment(a,b) {
  const i = script.indexOf(a), j = script.indexOf(b,i);
  assert.ok(i >= 0 && j > i);
  return script.slice(i,j);
}

function catalog() {
  const hidden = new Set(), tabs = {astVoice:"alice", astVoiceBargeIn:"alice", remoteLong:"system", btnPairBleRemote:"remote",
    mqttPass:"system", otaTrackChoices:"system", sysDnsChoice:"system", tvCompanion:"alice"};
  const node = id => ({
    id,
    matches: () => false,
    closest(selector) {
      if (selector === ".panel") return {id:"tab-" + (tabs[id] || "overview")};
      if (selector === "[hidden]") return hidden.has(id);
      if (selector === "#timersCard") return id === "tmKind";
      return null;
    },
    get value() { throw Error("The catalog must not read user values"); }
  });
  const field = node("mqttPass");
  field.labels = [{childNodes:[{nodeType:3, textContent:"Пароль"}, {nodeType:1, textContent:"sensitive"}]}];
  const settings = fragment("const entries = [", "// Navigate without") +
    fragment("const known = new Set(entries", 'const title = el("h2"') +
    fragment("const categories = [", "function render()") +
    "\n (q, all = true) => findSettings(normalize(q), all)";
  const lookup = vm.runInNewContext(settings, {
    $:node, Node:{TEXT_NODE:3}, document:{querySelectorAll:() => [field], querySelector:() => null}
  });
  return {lookup, hidden};
}

test("Catalog covers controls beyond the old suggestion list and preserves the actual target ID", () => {
  const {lookup} = catalog();
  const entries = lookup("");
  assert.equal(lookup("", false).length, 8);
  assert.ok(entries.length > 80);
  for (const [id, group] of Object.entries({
    astVoice:"alice", astVoiceBargeIn:"alice", tvCompanion:"alice", btnPairBleRemote:"remote", remoteLong:"remote",
    otaTrackChoices:"system", sysDnsChoice:"network", tmKind:"timers"
  })) assert.equal(entries.find(hit => hit.id === id).group, group);
  assert.equal(lookup("отключить перебивание")[0].id, "astVoiceBargeIn");
  assert.equal(lookup("команды bluetooth")[0].id, "astQuickMusic");
  assert.equal(lookup("канал обновлений")[0].id, "otaTrackChoices");
  assert.equal(lookup("автоподбор днс")[0].id, "sysAutoDns");
  assert.equal(lookup("выбрать dns вручную")[0].id, "sysDnsChoice");
  assert.equal(lookup("будильник")[0].kind, "alarm");
  assert.equal(lookup("таймер")[0].kind, undefined);
});

test("Static form labels support search without leaking values, including hidden provider settings", () => {
  const {lookup, hidden} = catalog();
  assert.equal(lookup("mqtt пароль")[0].id, "mqttPass");
  assert.equal(lookup("sensitive").length, 0);
  hidden.add("mqttPass");
  hidden.add("otaTrackChoices");
  assert.equal(lookup("mqtt пароль").length, 0);
  assert.equal(lookup("").some(x => hidden.has(x.id)), false);
  assert.equal(lookup("канал обновлений").length, 0);
  assert.equal(lookup("проверка обновлений")[0].id, "btnOtaCheck");
});
