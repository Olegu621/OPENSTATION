// Run with node --test daemon/tests/weather_location_test.js.
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const source = fs.readFileSync(path.join(__dirname, "../web_ui/app.js"), "utf8");
function fragment(start, end) {
  const a = source.indexOf(start), b = source.indexOf(end, a);
  assert.ok(a >= 0 && b > a, start);
  return source.slice(a, b);
}

function panel() {
  const nodes = {}, calls = [];
  for (const id of ["locCity", "btnDetectLocation", "btnRetryCity", "locCityMode",
    "btnTestWeather", "weatherTestResult", "devHost"]) {
    nodes[id] = { value: "", addEventListener(event, handler) { this[event] = handler; } };
  }
  const context = {
    $: id => nodes[id], document: {}, saveTimer: null, dirtySections: new Set(),
    setTimeout: () => 1, clearTimeout() {}, configPushInFlight: 0,
    verifyAssistantSave() {}, applyTelemetry() {}, showToast() {},
    setSpriteText(el, icon, text) { el.textContent = text; },
    api(url, method, data) {
      return new Promise((resolve, reject) => {
        calls.push({url, data: data && JSON.parse(JSON.stringify(data)), resolve, reject});
      });
    }
  };
  const api = vm.runInNewContext([
    fragment("let pendingCity =", "const ALICE_STATE_RU ="),
    fragment("function cityHint(", 'if ($("micSensitivity"))'), "}",
    "function populate(cfg) {",
    fragment('if ($("locCity") && typeof cfg.location', 'if ($("actShort"))'), "}",
    "initAliceMemoryAndLocation(); ({populate, save: pushConfig, schedule: scheduleConfigPush})"
  ].join("\n"), context);
  function edit(value) {
    nodes.locCity.value = value;
    nodes.locCity.input();
    nodes.locCity.change();
  }
  return {...nodes, ...api, calls, edit, document: context.document};
}

test("manual location disables IP lookup and the weather preview uses the pending city", async () => {
  const p = panel();
  p.edit("  Ростов-на-Дону  ");
  await p.btnDetectLocation.click();
  assert.equal(p.calls.length, 0);
  const preview = p.btnTestWeather.click();
  assert.equal(p.calls[0].url, "/api/weather?city=" + encodeURIComponent("Ростов-на-Дону"));
  const write = p.save();
  await p.btnDetectLocation.click();
  assert.equal(p.calls.length, 2);
  assert.deepEqual(p.calls[1].data, {location:{city:"Ростов-на-Дону", autoDetect:false}});
  p.calls[1].resolve({config:p.calls[1].data});
  await write;
  assert.match(p.locCityMode.textContent, /вручную/);
  p.edit("");
  p.calls[0].resolve({ok:true, city:"Ростов-на-Дону"});
  await preview;
  assert.equal(p.weatherTestResult.textContent, "");
  const clear = p.save();
  assert.deepEqual(p.calls[2].data, {location:{city:"", autoDetect:true}});
  p.calls[2].resolve({config:p.calls[2].data});
  await clear;
  assert.match(p.locCityMode.textContent, /по IP/i);
});

test("a late IP result cannot overwrite a newer manual edit", async () => {
  const p = panel();
  p.populate({location:{city:"Тула", autoDetect:false}});
  const detecting = p.btnDetectLocation.click();
  assert.equal(p.calls[0].url, "/api/location/detect");
  assert.equal(p.btnDetectLocation.disabled, true);
  p.edit("Казань");
  await p.save();
  assert.equal(p.calls.length, 1);
  p.calls[0].resolve({ok:true, city:"Самара"});
  await detecting;
  assert.equal(p.locCity.value, "Казань");
  assert.equal(p.btnDetectLocation.disabled, false);
  const saving = p.save();
  assert.deepEqual(p.calls[1].data, {location:{city:"Казань", autoDetect:false}});
  p.calls[1].resolve({config:p.calls[1].data});
  await saving;
  const retry = p.btnDetectLocation.click();
  p.calls[2].resolve({ok:true, city:"Самара"});
  await retry;
  assert.equal(p.locCity.value, "");
  assert.match(p.locCityMode.textContent, /По IP.*Самара/);
});

test("invalid or failed IP detection and incomplete reconnect keep manual settings visible", async () => {
  const p = panel();
  p.populate({location:{city:"Тула", autoDetect:false}});
  p.populate({});
  p.document.activeElement = p.locCity;
  p.populate({location:{city:""}});
  p.document.activeElement = null;
  const failed = p.btnDetectLocation.click();
  p.calls[0].reject(new Error("offline"));
  await failed;
  const empty = p.btnDetectLocation.click();
  p.calls[1].resolve({ok:true, city:""});
  await empty;
  assert.equal(p.locCity.value, "Тула");
  assert.match(p.locCityMode.textContent, /вручную/);
});

test("a failed edit survives reconnect and is never replayed by unrelated settings", async () => {
  const p = panel();
  const location = {city:"", autoDetect:false, lat:59.94, lon:30.3};
  p.populate({location});
  assert.match(p.locCityMode.textContent, /координатам/);
  p.edit("Пермь");
  const first = p.save();
  p.calls[0].reject(new Error("offline"));
  await first;
  p.populate({location});
  assert.equal(p.locCity.value, "Пермь");
  assert.equal(p.btnRetryCity.hidden, false);
  p.devHost.value = "station";
  p.schedule("device");
  const unrelated = p.save();
  assert.deepEqual(p.calls[1].data, {deviceHostname:"station"});
  p.calls[1].resolve({config:p.calls[1].data});
  await unrelated;
  p.btnRetryCity.click();
  const retried = p.save();
  assert.deepEqual(p.calls[2].data, {location:{city:"Пермь", autoDetect:false}});
  p.calls[2].resolve({config:p.calls[2].data});
  await retried;
  assert.equal(p.btnRetryCity.hidden, true);
});
