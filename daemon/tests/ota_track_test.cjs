"use strict";
const assert = require("node:assert/strict");
const test = require("node:test");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const source = fs.readFileSync(path.join(__dirname, "../web_ui/app.js"), "utf8");
function fragment(start, end) {
  const i = source.indexOf(start), j = source.indexOf(end, i);
  assert.ok(i >= 0 && j > i);
  return source.slice(i, j);
}
const program = fragment("function sameOtaVersion(", "let lastWakeWordStatus") +
  fragment("async function requestOta(", 'window.addEventListener("hashchange"');

function panel(ota, request, accept = true) {
  const elements = {}, notices = [], calls = [], prompts = [];
  function button(track) {
    return {
      style: {}, dataset: {track}, classList: {toggle() {}},
      setAttribute(key, value) { this[key] = value; },
      addEventListener(key, cb) { this[key] = cb; }
    };
  }
  const $ = id => elements[id] ||= button();
  const stable = button("stable"), beta = button("beta");
  $("otaTrackChoices").querySelectorAll = () => [stable, beta];
  const context = {
    $, document: {querySelectorAll: () => [stable, beta]},
    showToast: (message, error) => notices.push({message, error}),
    confirm: text => { prompts.push(text); return accept; },
    setSpriteText: (el, _, text) => { el.textContent = text; },
    otaRequest: false, otaPendingRestart: false, COMPONENT_RU: {},
    state: {ota, firmwareVersion:"2.0.46"}, editionName: () => "OpenStation",
    api: (url, method, body) => {
      calls.push({url, method, body: {...body}});
      return request(body);
    }
  };
  vm.runInNewContext(program, context);
  const sync = o => { context.state.ota = o; context.applyOtaState(o, "2.0.46"); };
  sync(ota);
  return {$, stable, beta, notices, calls, prompts, sync};
}

const stableStatus = {releaseTrack:"stable", installedTrack:"stable", state:"up_to_date",
  installedVersion:"2.0.46", latestVersion:"2.0.46", channel:"midi", isBeta:true};
const offered = {...stableStatus, releaseTrack:"beta", state:"available",
  updateAvailable:true, latestVersion:"2.0.47", latestBuildTime:"2026-12-29T13:00:00Z"};

test("Legacy stations have no selector and keep the original install contract", async () => {
  const old = {...offered, releaseTrack:undefined};
  const p = panel(old, () => ({ok:true, ota:old}));
  assert.equal(p.$("otaTrackRow").hidden, true);
  await p.beta.click();
  assert.equal(p.calls.length, 0);
  await p.$("btnOtaInstall").click();
  assert.deepEqual(p.calls[0].body, {force:false});
});

test("Switching only the track checks once, never installs, and leaves the installed version intact", async () => {
  let done;
  const p = panel(stableStatus, () => new Promise(resolve => { done = resolve; }));
  assert.equal(p.stable["aria-pressed"], "true");
  assert.equal(p.$("otaVersionBadge").textContent, "v2.0.46");
  await p.stable.click();
  const save = p.beta.click();
  assert.equal(p.beta.disabled, true);
  assert.equal(p.$("btnWizOtaCheck").disabled, true);
  await p.beta.click();
  await p.$("btnOtaReinstall").click();
  done({ok:true, started:true, ota:offered});
  await save;
  assert.deepEqual(p.calls, [{url:"/api/ota/check", method:"POST", body:{releaseTrack:"beta"}}]);
  assert.equal(p.beta["aria-pressed"], "true");
  assert.equal(p.$("otaVersionBadge").textContent, "v2.0.46");
  assert.match(p.$("otaStatusBanner").textContent, /бета-версия/);
  assert.equal(p.$("btnWizOtaInstall").disabled, false);
});

test("Rejected, malformed and unconfirmed channel changes do not report success", async () => {
  for (const response of [null, {}, {ok:false, started:false, message:"Занято"},
      {ok:true, started:true, ota:stableStatus}]) {
    const p = panel(stableStatus, () => response);
    await p.beta.click();
    assert.equal(p.notices.length, 1);
    assert.equal(p.notices[0].error, true);
    assert.equal(p.stable["aria-pressed"], "true");
    assert.equal(p.beta.disabled, false);
  }
});

test("No beta, older builds and errors hide stale offers and prohibit even forced install", async () => {
  for (const extra of [{betaUnavailable:true}, {olderBuild:true}, {state:"error"}]) {
    const p = panel({...offered, ...extra});
    assert.equal(p.$("btnOtaInstall").style.display, "none");
    assert.equal(p.$("btnOtaReinstall").style.display, "none");
    assert.equal(p.$("btnWizOtaInstall").style.display, "none");
    assert.equal(p.$("badgeOtaUpdate").style.display, "none");
    assert.equal(p.$("otaStatusBanner").textContent, p.$("wizOtaLiveText").textContent);
    await p.$("btnOtaReinstall").click();
    await p.$("btnWizOtaInstall").click();
    assert.equal(p.calls.length, 0);
  }
});

test("Track and install requests are blocked during checks, installation and trial boot", async () => {
  for (const extra of [{busy:true}, {state:"checking"}, {state:"installing"}, {awaitingBoot:true}]) {
    const p = panel({...offered, ...extra});
    assert.equal(p.stable.disabled, true);
    await p.stable.click();
    await p.$("btnOtaInstall").click();
    assert.equal(p.calls.length, 0);
  }
});

test("Both install buttons require confirmation and identify the exact advertised build", async () => {
  const p = panel(offered, () => ({ok:false, message:"Сборка изменилась", ota:stableStatus}));
  await p.$("btnWizOtaInstall").click();
  assert.match(p.prompts[0], /бета/);
  assert.deepEqual(p.calls[0], {url:"/api/ota/install", method:"POST", body:{
    force:false, releaseTrack:"beta", version:"2.0.47", buildTime:offered.latestBuildTime
  }});
  assert.equal(p.notices[0].error, true);
  assert.equal(p.stable["aria-pressed"], "true");
  assert.equal(p.$("btnOtaInstall").style.display, "none");
  const cancel = panel(offered, null, false);
  await cancel.$("btnOtaInstall").click();
  assert.equal(cancel.calls.length, 0);
});

test("A late checking acknowledgement does not supersede the completed check", async () => {
  const p = panel(stableStatus, () => {
    p.sync(offered);
    return {ok:true, started:true, ota:{...offered, busy:true, state:"checking"}};
  });
  await p.beta.click();
  assert.equal(p.$("btnOtaInstall").disabled, false);
  assert.equal(p.beta["aria-pressed"], "true");
});
