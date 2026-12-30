// Run with node --test daemon/tests/pc_settings_test.js. No browser dependencies.
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

function fragment(file, start, end) {
  const src = fs.readFileSync(path.join(__dirname, "../web_ui", file), "utf8").replace(/\r\n/g, "\n");
  const a = src.indexOf(start), b = src.indexOf(end, a);
  assert.ok(a >= 0 && b > a, "Can't locate " + start);
  return src.slice(a, b);
}

const CUSTOM_SPEECH_KEYS = [
  "sttBackend", "ttsBackend", "sttUrl", "sttModel", "ttsUrl", "ttsVoice", "ttsModel",
  "sttApiKey", "ttsApiKey", "ttsProvider"
];

function pcPanel() {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  const nodes = {}, posts = [], otherPosts = [], toasts = [];
  const $ = id => nodes[id] ||= {
    id, value: "", checked: false, hidden: false, textContent: "", dataset: {}, listeners: {},
    selectedOptions: [{ textContent: id }],
    addEventListener(type, fn) { (this.listeners[type] ||= []).push(fn); },
    async dispatchEvent(ev) { await Promise.all((this.listeners[ev.type] || []).map(fn => fn(ev))); return true; },
    replaceChildren() {}, querySelectorAll() { return []; }
  };
  const savedAssistant = {
    enabled: true, mode: "gemini", routing: "pc", pcAddress: "192.168.1.40:1234", pcModel: "pc-model",
    sttBackend: "custom", sttUrl: "http://stored-stt.local/v1", sttModel: "stored-stt-model", sttApiKeySet: true,
    ttsBackend: "custom", ttsUrl: "http://stored-tts.local/v1", ttsVoice: "stored-voice", ttsModel: "stored-tts-model", ttsApiKeySet: true,
    voiceName: "Aoede"
  };
  const state = { config: { assistant: structuredClone(savedAssistant) } };

  $("astEnabled").checked = true;
  $("astKeyRow").hidden = true;
  $("astFreeLive").value = "gemini-live";
  $("astFreeAgent").hidden = true;
  $("astAgentModel").value = "agent-model";
  $("listenerPick").value = "Kitchen";
  $("astPcAddress").value = savedAssistant.pcAddress;
  $("astPcModel").value = savedAssistant.pcModel;

  // Fork fields dirty/stale in the DOM while hidden on PC.
  $("astSttBackend").value = "custom";
  $("astSttUrl").value = "://not-a-valid-url";
  $("astSttModel").value = "";
  $("astSttApiKey").value = "";
  $("astSttApiKeyClear").checked = true;
  $("astTtsBackend").value = "openai";
  $("astTtsUrl").value = "ftp://invalid-tts-url";
  $("astTtsModel").value = "";
  $("astTtsVoice").value = "";
  $("astTtsApiKey").value = "unsaved-tts-key";
  $("astTtsApiKeyClear").checked = true;

  let holdMode = false;
  const held = [];
  const code =
    fragment("app.js", "const ttsDraftDirty = {}", "  function applyTelemetry(") +
    fragment("app.js", "function assistantChoice(config)", "function assistantSaveStatus") +
    fragment("app.js", "function assistantSaveStatus", "async function refreshStatus") +
    fragment("app.js", "function sectionForControlId(id)", "  // Bind ring mode & route buttons") +
    fragment("app.js", "function scheduleConfigPush(section = null)", "  const ALICE_STATE_RU") +
    fragment("app.js", "async function fetchSpeechModelsList", "  async function fetchCloudModelsList") +
    // Real change-autosave list, speech draft listeners, Check/Preview buttons and explicit save button.
    fragment("app.js", '  [\n    "ringColor"', "  function showFollowUpStatus") +
    fragment("app.js", "  // Speech edits are drafts:", '  $("astCloudSave").onclick') +
    fragment("app.js", "  function saveSettings(...sections)", "  const agentTeams = [") +
    fragment("app.js", "  async function pushPartialConfig(", "  async function applyDnsHost(");

  const dirtySections = new Set();
  let failNext = false;
  const ctx = {
    $, state, dirtySections, pendingCity: null, document: { activeElement: null, createElement: () => ({}) }, currentMemoryNotes: [],
    GEMINI_MODEL: "gemini-default", configPushInFlight: 0, configPushPending: false, configPushPendingNotify: false,
    saveTimer: null, switchingListener: false, clearTimeout, setTimeout,
    defaultHostLabel: () => "fixture-host", uiProviderMode: () => ["pc", "cloud", "chatgpt_oauth"].includes($("astMode").value) ? "gemini" : $("astMode").value,
    providerEntry: () => ({ id: "gemini", defaultVoice: "Aoede", models: [] }),
    providerOf: ({ mode } = {}) => mode === "openai" ? "openai" : "gemini",
    voicesForProvider: () => [],
    getWakePhrase: () => "alisa",
    effectiveAssistantConfig: s => s.config.assistant,
    applyTelemetry(next) {
      if (next?.config?.assistant) {
        state.config.assistant = structuredClone(next.config.assistant);
        ctx.syncSpeechFields(state.config.assistant, false);
      }
    },
    showToast: (msg, isError) => { if (isError) toasts.push(msg); },
    async api(url, method, body) {
      assert.equal(method, "POST");
      const sent = JSON.parse(JSON.stringify(body));
      if (url !== "/api/config") {
        otherPosts.push({ url, body: sent });
        return { models: [], message: "ok" };
      }
      posts.push(sent);
      if (failNext) { failNext = false; throw new Error("network down"); }
      const respond = () => {
        const merged = { ...state.config.assistant, ...sent.assistant };
        if (sent.assistant && "sttApiKey" in sent.assistant) merged.sttApiKeySet = sent.assistant.sttApiKey !== null;
        if (sent.assistant && "ttsApiKey" in sent.assistant) merged.ttsApiKeySet = sent.assistant.ttsApiKey !== null;
        return { config: { assistant: merged } };
      };
      if (holdMode) return new Promise((resolve, reject) => held.push({ release: () => resolve(respond()), reject }));
      return respond();
    }
  };
  vm.runInNewContext(code + "\nthis.__test = { showRouting, updateSpeechBackendFieldVisibility, pushConfig, pushPartialConfig, scheduleConfigPush };", ctx);
  const fire = (id, type) => $(id).dispatchEvent({ type, target: $(id) });
  const click = async id => {
    const el = $(id);
    if (el.onclick) await el.onclick();
    else await el.dispatchEvent({ type: "click", target: el });
  };
  const settle = async () => {
    for (let i = 0; i < 100 && (ctx.configPushInFlight > 0 || held.length); i++) {
      await new Promise(r => setTimeout(r, 0));
    }
  };
  const releaseHeld = async () => {
    holdMode = false;
    for (const h of held.splice(0)) h.release();
    await settle();
  };
  const select = async v => { $("astTtsBackend").value = v; await fire("astTtsBackend", "change"); };
  const editTts = (url, model, voice) => [["astTtsUrl", url], ["astTtsModel", model], ["astTtsVoice", voice]].forEach(([id, v]) => { if (v !== undefined) { $(id).value = v; fire(id, "input"); } });
  const panel = { $, nodes, state, dirtySections, posts, otherPosts, toasts, savedAssistant, fire, click, select, editTts, applyTelemetry: ctx.applyTelemetry, ...ctx.__test,
    cloud() { $("astMode").value = "cloud"; ctx.showRouting(); return panel; },
    tele(patch = {}, baseCfg = panel.savedAssistant) { ctx.applyTelemetry({ config: { assistant: { ...baseCfg, routing: "cloud", ...patch } } }); },
    tts: () => ["astTtsBackend", "astTtsUrl", "astTtsModel", "astTtsVoice"].map(id => $(id).value),
    fail: () => { failNext = true; }, hold: () => { holdMode = true; }, releaseHeld, settle };
  return panel;
}

test("PC mode hides custom speech controls and keeps them out of PATCH", async () => {
  const p = pcPanel();
  p.$("astMode").value = "pc";
  p.showRouting();

  assert.equal(p.$("astPcFields").hidden, false);
  assert.equal(p.$("astCustomSpeechFields").hidden, true);
  assert.equal(p.$("astSttCustomFields").hidden, true);
  assert.equal(p.$("astTtsCustomFields").hidden, true);

  // Explicit assistant save on PC also omits cloud speech.
  await p.click("btnSaveAlice");
  assert.equal(p.posts.length, 1);
  const ast = p.posts[0].assistant;
  assert.equal(ast.routing, "pc");
  assert.equal(ast.pcAddress, "192.168.1.40:1234");
  for (const key of CUSTOM_SPEECH_KEYS) {
    assert.ok(!(key in ast), "PC patch must omit " + key);
  }
  for (const key of CUSTOM_SPEECH_KEYS) {
    if (key in p.savedAssistant) assert.equal(p.state.config.assistant[key], p.savedAssistant[key], "preserved " + key);
  }
  assert.equal(p.dirtySections.size, 0);
  assert.equal(p.toasts.length, 0);

  // Upstream dirty handling: failed saves re-mark the sent section dirty for retry.
  p.fail();
  p.dirtySections.add("assistant");
  await p.pushConfig(false);
  assert.equal(p.dirtySections.has("assistant"), true);
});

test("custom speech fields stay omitted outside cloud and on non-explicit autosave", async () => {
  const p = pcPanel();
  p.$("astMode").value = "cloud";
  p.$("astSttApiKeyClear").checked = false; // typed key is sent when clear is unchecked; STT clear=true still wins
  p.$("astTtsApiKeyClear").checked = false;
  p.showRouting();
  await p.fire("astSttUrl", "change"); // marks speech draft dirty
  assert.equal(p.$("astCustomSpeechFields").hidden, false);
  assert.equal(p.$("astSttCustomFields").hidden, false);
  assert.equal(p.$("astTtsCustomFields").hidden, false);

  // Unrelated assistant autosave does not submit cloud speech drafts.
  p.dirtySections.add("assistant");
  await p.pushConfig(false);
  const autoAst = p.posts[0].assistant;
  for (const key of CUSTOM_SPEECH_KEYS) assert.ok(!(key in autoAst), "autosave omits " + key);

  // Explicit Save sends active cloud custom fields (URLs, models and key edits atomically).
  p.$("astSttApiKeyClear").checked = true;
  await p.click("btnSaveAlice");
  const cloudAst = p.posts[1].assistant;
  assert.equal(cloudAst.routing, "cloud");
  assert.equal(cloudAst.sttBackend, "custom");
  assert.equal(cloudAst.sttUrl, "://not-a-valid-url");
  assert.equal(cloudAst.sttModel, "whisper-1");
  assert.equal(cloudAst.ttsModel, "tts-1");
  assert.equal(cloudAst.ttsProvider, "openai");
  assert.equal(cloudAst.sttApiKey, null);
  assert.equal(cloudAst.ttsApiKey, "unsaved-tts-key");

  // Non-cloud assistant (e.g. Gemini Live): custom speech omitted.
  p.$("astMode").value = "gemini";
  p.$("astSttApiKeyClear").checked = false;
  p.$("astTtsApiKeyClear").checked = false;
  p.showRouting();
  assert.equal(p.$("astCustomSpeechFields").hidden, true);

  p.dirtySections.add("assistant");
  await p.pushConfig(false);
  const liveAst = p.posts[2].assistant;
  for (const key of CUSTOM_SPEECH_KEYS) assert.ok(!(key in liveAst), "non-cloud omits " + key);
});

test("cloud speech edits/blur before Check or Preview never POST config; drafts survive telemetry until explicit Save", async () => {
  const p = pcPanel();
  p.$("astMode").value = "cloud";
  p.showRouting();

  // Real change/input listeners mark drafts; backend visibility still updates immediately.
  p.$("astSttBackend").value = "custom";
  p.fire("astSttBackend", "change");
  p.$("astTtsBackend").value = "fish";
  p.fire("astTtsBackend", "change");
  assert.equal(p.$("astSttCustomFields").hidden, false);
  assert.equal(p.$("astTtsCustomFields").hidden, false);

  const draft = { sttUrl: "http://draft-stt.local/v1", sttModel: "draft-whisper", sttKey: "draft-stt-key",
    ttsUrl: "http://draft-tts.local/v1", ttsVoice: "draft-voice", ttsKey: "draft-tts-key" };
  p.$("astSttUrl").value = draft.sttUrl; p.fire("astSttUrl", "input"); p.fire("astSttUrl", "change");
  p.$("astSttModel").value = draft.sttModel; p.fire("astSttModel", "change");
  p.$("astSttApiKeyClear").checked = false;
  p.$("astTtsApiKeyClear").checked = false;
  p.$("astSttApiKey").value = draft.sttKey; p.fire("astSttApiKey", "input"); p.fire("astSttApiKey", "change");
  p.$("astTtsUrl").value = draft.ttsUrl; p.fire("astTtsUrl", "input"); p.fire("astTtsUrl", "change");
  p.$("astTtsVoice").value = draft.ttsVoice; p.fire("astTtsVoice", "change");
  p.$("astTtsApiKey").value = draft.ttsKey; p.fire("astTtsApiKey", "change");

  // Blur lands directly on Check / Preview: neither posts /api/config nor auto-fetches model lists.
  await p.click("btnAstSttCheck");
  await p.click("btnAstTtsPreview");
  assert.equal(p.posts.length, 0, "no /api/config POST on edit/blur/Check/Preview");
  assert.deepEqual(p.otherPosts.map(r => r.url), ["/api/assistant/stt_check", "/api/assistant/tts_preview"]);
  assert.equal(p.otherPosts[1].body.url, draft.ttsUrl);
  assert.equal(p.otherPosts[1].body.apiKey, draft.ttsKey);
  assert.equal(p.otherPosts[1].body.ttsProvider, "fish");

  // Periodic telemetry with stale server values cannot overwrite non-focused drafts or clear flags.
  p.applyTelemetry({ config: { assistant: { ...p.savedAssistant, routing: "cloud" } } }, false);
  assert.equal(p.$("astSttUrl").value, draft.sttUrl);
  assert.equal(p.$("astSttApiKey").value, draft.sttKey);
  assert.equal(p.$("astTtsVoice").value, draft.ttsVoice);
  assert.equal(p.$("astTtsUrl").value, draft.ttsUrl);

  // Unrelated assistant autosave (real change listener -> scheduleConfigPush) leaks no speech draft.
  p.$("astVoice").value = "Aoede";
  p.fire("astVoice", "change");
  await p.pushConfig(false); // flushes scheduled timer
  assert.equal(p.posts.length, 1);
  for (const key of CUSTOM_SPEECH_KEYS) assert.ok(!(key in p.posts[0].assistant), "unrelated autosave leaks " + key);
  assert.equal(p.$("astSttUrl").value, draft.sttUrl, "draft still intact after autosave telemetry");

  // Explicit assistant Save commits URLs + key edits atomically and re-renders from saved state.
  await p.click("btnSaveAlice");
  assert.equal(p.posts.length, 2);
  const saved = p.posts[1].assistant;
  assert.equal(saved.sttBackend, "custom");
  assert.equal(saved.ttsBackend, "custom");
  assert.equal(saved.ttsProvider, "fish");
  assert.equal(saved.sttUrl, draft.sttUrl);
  assert.equal(saved.sttModel, draft.sttModel);
  assert.equal(saved.sttApiKey, draft.sttKey);
  assert.equal(saved.ttsUrl, draft.ttsUrl);
  assert.equal(saved.ttsVoice, draft.ttsVoice);
  assert.equal(saved.ttsApiKey, draft.ttsKey);
  assert.equal(p.state.config.assistant.sttUrl, draft.sttUrl);
  assert.equal(p.$("astTtsUrl").value, draft.ttsUrl);
  assert.equal(p.$("astSttApiKey").value, "", "saved key input cleared after explicit save");
  assert.equal(p.$("astSttApiKey").placeholder, "Ключ сохранён — оставьте пустым");
});

test("stock speech backends omit inactive custom details on explicit cloud Save", async () => {
  const p = pcPanel();
  p.$("astMode").value = "cloud";
  p.$("astSttBackend").value = "stock";
  p.fire("astSttBackend", "change");
  assert.equal(p.$("astSttCustomFields").hidden, true);
  p.$("astTtsBackend").value = "openai";
  p.fire("astTtsBackend", "change");
  p.$("astTtsApiKeyClear").checked = false;
  p.$("astTtsVoice").value = "stored-voice";
  await p.click("btnSaveAlice");

  const ast = p.posts[0].assistant;
  assert.equal(ast.sttBackend, "stock");
  for (const key of ["sttUrl", "sttModel", "sttApiKey"]) assert.ok(!(key in ast), "stock STT omits " + key);
  assert.equal(ast.ttsBackend, "custom");
  assert.equal(ast.ttsProvider, "openai");
  assert.equal(ast.ttsUrl, p.$("astTtsUrl").value);
  assert.equal(ast.ttsVoice, "stored-voice");
});

test("cloud TTS selector exposes stock/Fish/ElevenLabs/audio.cpp/OpenAI options with presets and no key transfer", async () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  const opts = [...html.match(/<select id="astTtsBackend">([\s\S]*?)<\/select>/)[1].matchAll(/<option value="([^"]+)">([^<]+)<\/option>/g)].map(m => [m[1], m[2]]);
  assert.deepEqual(opts, [["stock", "Стандартная (локальный синтез на станции)"], ["fish", "Fish Audio"], ["elevenlabs", "ElevenLabs"], ["audiocpp", "audio.cpp (self-hosted)"], ["openai", "OpenAI Compatible"]]);
  const p = pcPanel().cloud();
  for (const [sel, url, model, voice] of [
    ["fish", "https://api.fish.audio/v1/tts", "s3-pro", ""], ["elevenlabs", "https://api.elevenlabs.io", "eleven_multilingual_v2", ""],
    ["audiocpp", "", "tts-1", "alloy"], ["openai", "https://api.openai.com/v1", "tts-1", "alloy"]
  ]) {
    p.$("astTtsApiKey").value = "unsaved-key-for-" + sel;
    await p.select(sel);
    assert.deepEqual(p.tts().slice(1), [url, model, voice], sel + " preset");
    assert.equal(p.$("astTtsApiKey").value, "", "provider switch never carries typed key");
    assert.equal(p.$("astTtsCustomFields").hidden, false);
  }
  await p.select("audiocpp");
  assert.equal(p.$("astTtsUrl").placeholder, "http://192.168.1.20:8000/v1");
  assert.match(p.$("astTtsProviderHint").textContent, /audio\.cpp/);
  await p.select("stock");
  assert.equal(p.$("astTtsCustomFields").hidden, true);
  await p.click("btnSaveAlice");
  assert.equal(p.posts.at(-1).assistant.ttsBackend, "stock");
  assert.ok(!("ttsProvider" in p.posts.at(-1).assistant), "stock save omits ttsProvider so saved provider is preserved");
  for (const mode of ["pc", "gemini", "openai"]) {
    p.$("astMode").value = mode; p.showRouting();
    assert.equal(p.$("astCustomSpeechFields").hidden, true, mode + " hides cloud TTS choices");
    await p.click("btnSaveAlice");
    assert.ok(!("ttsProvider" in p.posts.at(-1).assistant), mode + " save omits ttsProvider");
  }
});

test("cloud TTS provider survives explicit Save/telemetry, drives Check/Models/Preview and maps legacy URLs", async () => {
  for (const [sel, url, model, voice] of [
    ["fish", "http://fish-proxy.internal:9000/tts", "s3-pro-x", "fish-ref-1"], ["elevenlabs", "https://eleven-proxy.internal", "eleven_v3", "voice-42"],
    ["audiocpp", "http://192.168.1.77:8000/custom-root", "kokoro", "af_heart"], ["openai", "http://neutral-llm.local:11434/v1", "tts-1-hd", "nova"]
  ]) {
    const p = pcPanel().cloud();
    await p.select(sel);
    p.editTts(url, model, voice);
    for (const b of ["btnAstTtsModels", "btnAstTtsCheck", "btnAstTtsPreview"]) await p.click(b);
    assert.deepEqual(p.otherPosts.map(r => [r.url, r.body.ttsProvider, r.body.url]), ["/api/assistant/tts_models", "/api/assistant/tts_check", "/api/assistant/tts_preview"].map(u => [u, sel, url]));
    await p.click("btnSaveAlice");
    const a = p.posts.at(-1).assistant;
    assert.deepEqual([a.ttsBackend, a.ttsProvider, a.ttsUrl, a.ttsModel, a.ttsVoice], ["custom", sel, url, model, voice]);
    p.tele({}, p.state.config.assistant);
    assert.deepEqual(p.tts(), [sel, url, model, voice], sel + " survives telemetry on custom host");
  }
  const p = pcPanel().cloud();
  const mapCases = [
    [{ ttsBackend: "stock", ttsUrl: "https://api.fish.audio/v1/tts" }, "stock"],
    [{ ttsBackend: "custom", ttsUrl: "https://api.fish.audio/v1/tts" }, "fish"],
    [{ ttsBackend: "custom", ttsUrl: "https://api.elevenlabs.io/v1/text-to-speech/abc/stream" }, "elevenlabs"],
    [{ ttsBackend: "custom", ttsUrl: "http://legacy-tts.local:8080/v1" }, "openai"],
    [{ ttsBackend: "custom", ttsProvider: "audiocpp", ttsUrl: "https://api.fish.audio/v1/tts" }, "audiocpp"],
    [{ ttsBackend: "custom", ttsProvider: "openai", ttsUrl: "https://api.openai.com/v1", ttsModel: "tts-1", ttsVoice: "alloy" }, "openai"]
  ];
  for (const [cfg, expected] of mapCases) { p.tele(cfg); assert.equal(p.$("astTtsBackend").value, expected); }
  await p.click("btnSaveAlice");
  const a = p.posts.at(-1).assistant;
  assert.deepEqual([a.ttsProvider, a.ttsUrl, a.ttsModel, a.ttsVoice], ["openai", "https://api.openai.com/v1", "tts-1", "alloy"]);
});

test("queued explicit cloud Save retains explicitAssistant intent through pushConfig and pushPartialConfig drains", async () => {
  for (const blockerKind of ["pushConfig", "pushPartialConfig"]) {
    const p = pcPanel();
    p.$("astMode").value = "cloud";
    p.showRouting();
    p.$("astSttUrl").value = "http://queued-draft.local/v1";
    p.fire("astSttUrl", "input");
    p.$("astSttApiKeyClear").checked = true;

    p.hold();
    let blocker;
    if (blockerKind === "pushConfig") {
      p.dirtySections.add("device");
      blocker = p.pushConfig(false);
    } else {
      blocker = p.pushPartialConfig({ deviceHostname: "blocker" });
    }
    assert.equal(p.posts.length, 1, blockerKind + " started one in-flight POST");

    await p.click("btnSaveAlice"); // queued while blocker is in flight
    // Another non-explicit request joins the queue; it must not downgrade the explicit Save intent.
    p.dirtySections.add("device");
    await p.pushConfig(false);
    assert.equal(p.posts.length, 1, "Save stays queued behind " + blockerKind);

    await p.releaseHeld();
    await blocker;
    await p.settle();

    assert.equal(p.posts.length, 2, blockerKind + " drained exactly one queued POST");
    const saved = p.posts[1].assistant;
    assert.equal(saved.routing, "cloud");
    assert.equal(saved.sttUrl, "http://queued-draft.local/v1");
    assert.equal(saved.sttBackend, "custom");
    assert.equal(saved.sttApiKey, null);

    // Submitted draft was saved and flag cleared: fresh server telemetry now syncs speech fields.
    p.applyTelemetry({ config: { assistant: { ...p.savedAssistant, routing: "cloud" } } }, false);
    assert.equal(p.$("astSttUrl").value, p.savedAssistant.sttUrl);
  }
});

test("PC Save (direct and queued) never clears an unsent cloud speech draft", async () => {
  const p = pcPanel();
  p.$("astMode").value = "cloud";
  p.showRouting();
  const draft1 = "http://unsent-cloud-draft.local/v1";
  p.$("astSttUrl").value = draft1;
  p.fire("astSttUrl", "input");
  p.$("astSttApiKeyClear").checked = true;

  p.$("astMode").value = "pc";
  p.showRouting();
  await p.click("btnSaveAlice");
  assert.equal(p.posts[0].assistant.routing, "pc");
  assert.ok(!("sttUrl" in p.posts[0].assistant));

  p.applyTelemetry({ config: { assistant: { ...p.savedAssistant, routing: "pc" } } }, false);
  assert.equal(p.$("astSttUrl").value, draft1, "PC Save + telemetry keeps cloud draft URL");
  assert.equal(p.$("astSttApiKeyClear").checked, true, "PC Save + telemetry keeps draft clear flag");

  // Queued PC Save while another config POST is in flight must also leave the cloud draft dirty.
  const draft2 = "http://unsent-cloud-draft-2.local/v1";
  p.$("astSttUrl").value = draft2;
  p.fire("astSttUrl", "input");
  p.dirtySections.add("device");
  p.hold();
  const blocker = p.pushConfig(false);
  await p.click("btnSaveAlice");
  await p.releaseHeld();
  await blocker;
  await p.settle();

  assert.equal(p.posts.length, 3);
  assert.equal(p.posts[2].assistant.routing, "pc");
  p.applyTelemetry({ config: { assistant: { ...p.savedAssistant, routing: "pc" } } }, false);
  assert.equal(p.$("astSttUrl").value, draft2, "queued PC Save + telemetry still keeps cloud draft");

  // Later explicit cloud Save still submits the preserved draft.
  p.$("astMode").value = "cloud";
  p.showRouting();
  await p.click("btnSaveAlice");
  assert.equal(p.posts[3].assistant.sttUrl, draft2);
  assert.equal(p.posts[3].assistant.sttApiKey, null);
});

test("explicit cloud Save clears only the submitted draft, not newer edits made in flight", async () => {
  const p = pcPanel();
  p.$("astMode").value = "cloud";
  p.showRouting();
  p.$("astSttUrl").value = "http://submitted.local/v1";
  p.fire("astSttUrl", "input");

  p.hold();
  const saving = p.click("btnSaveAlice");
  assert.equal(p.posts.length, 1);

  // User types a newer edit before the POST response arrives.
  p.$("astSttUrl").value = "http://newer.local/v1";
  p.fire("astSttUrl", "input");
  await p.releaseHeld();
  await saving;
  await p.settle();

  assert.equal(p.posts[0].assistant.sttUrl, "http://submitted.local/v1");
  assert.equal(p.$("astSttUrl").value, "http://newer.local/v1", "in-flight edit not overwritten by save response telemetry");

  // Saving again submits the newer edit and cleanly re-syncs after completion.
  await p.click("btnSaveAlice");
  assert.equal(p.posts[1].assistant.sttUrl, "http://newer.local/v1");
  assert.equal(p.$("astSttUrl").value, "http://newer.local/v1");
});

test("legacy custom TTS infers visible dropdown like daemon URL parser but keeps wire ttsProvider empty until user changes provider", async () => {
  for (const [url, opt] of [
    ["https://proxy.local/v1/tts//", "fish"], ["http://fish-lan.internal:9000/v1/tts///", "fish"],
    ["HTTPS://API.FISH.AUDIO:443/custom", "fish"], // host case + port normalized
    ["https://proxy.local/v1", "openai"], ["https://proxy.local/v1/", "openai"], // trailing /v1 stripped once
    ["https://proxy.local/V1/TTS", "openai"], // daemon path match is case-sensitive
    ["https://api.elevenlabs.io/v1/tts//", "elevenlabs"], // EL host wins over Fish path
    ["https://api.fish.audio/v1/text-to-speech/voice-1/stream", "elevenlabs"], // EL path wins over Fish host
    ["https://eu.ElevenLabs.io:443/v1", "elevenlabs"], ["http://[::1]:8000/v1", "openai"]
  ]) {
    const p = pcPanel().cloud();
    p.tele({ ttsBackend: "custom", ttsProvider: "", ttsUrl: url, ttsModel: "", ttsVoice: "" });
    const voice = opt === "fish" || opt === "elevenlabs" ? "" : "alloy";
    assert.deepEqual([p.tts()[0], p.tts()[1], p.tts()[3]], [opt, url, voice], url + " loaded dropdown/voice");
    p.$("astTtsApiKey").value = "probe-key"; p.$("astTtsApiKeyClear").checked = false;
    for (const b of ["btnAstTtsModels", "btnAstTtsCheck", "btnAstTtsPreview"]) await p.click(b);
    assert.deepEqual(p.otherPosts.map(r => r.body.ttsProvider), ["", "", ""], url + " probes keep legacy empty provider");
    assert.deepEqual(p.otherPosts.slice(1).map(r => r.body.voice), [voice, voice]);
    assert.equal(p.posts.length, 0, "probes never POST config");
    await p.click("btnSaveAlice"); const s = p.posts.at(-1).assistant;
    assert.deepEqual([s.ttsBackend, s.ttsProvider, s.ttsUrl, s.ttsVoice], ["custom", "", url, voice], url + " legacy Save");
  }
});

test("explicit provider override and actual user provider change win over legacy URL heuristics", async () => {
  const p = pcPanel().cloud();
  p.tele({ ttsBackend: "custom", ttsProvider: "audiocpp", ttsUrl: "https://api.fish.audio/v1/tts/", ttsModel: "kokoro", ttsVoice: "af_heart" });
  assert.equal(p.$("astTtsBackend").value, "audiocpp");
  await p.click("btnAstTtsCheck"); assert.equal(p.otherPosts.at(-1).body.ttsProvider, "audiocpp");
  await p.click("btnSaveAlice");
  assert.deepEqual([p.posts.at(-1).assistant.ttsProvider, p.posts.at(-1).assistant.ttsUrl], ["audiocpp", "https://api.fish.audio/v1/tts/"]);
  const q = pcPanel().cloud();
  q.tele({ ttsBackend: "custom", ttsProvider: "", ttsUrl: "https://proxy.local/v1/tts//", ttsModel: "s3-pro", ttsVoice: "" });
  assert.equal(q.$("astTtsBackend").value, "fish");
  await q.select("openai");
  assert.equal(q.$("astTtsVoice").value, "alloy"); // openai preset default only on user switch
  await q.click("btnAstTtsCheck"); assert.equal(q.otherPosts.at(-1).body.ttsProvider, "openai");
  await q.click("btnSaveAlice");
  assert.deepEqual([q.posts.at(-1).assistant.ttsProvider, q.posts.at(-1).assistant.ttsBackend], ["openai", "custom"]);
});

test("native blank Fish and ElevenLabs voices stay blank across reload, probes and explicit Save", async () => {
  for (const [provider, url] of [["fish", "https://api.fish.audio/v1/tts"], ["elevenlabs", "https://api.elevenlabs.io/v1/text-to-speech/abc_123/stream"]]) {
    const p = pcPanel().cloud();
    p.tele({ ttsBackend: "custom", ttsProvider: provider, ttsUrl: url, ttsModel: "", ttsVoice: "" });
    assert.deepEqual([p.tts()[0], p.tts()[3]], [provider, ""], provider + " reload keeps native blank voice");
    await p.click("btnAstTtsCheck"); await p.click("btnAstTtsPreview");
    assert.deepEqual(p.otherPosts.map(r => [r.body.ttsProvider, r.body.voice]), [[provider, ""], [provider, ""]]);
    await p.click("btnSaveAlice");
    assert.deepEqual([p.posts.at(-1).assistant.ttsProvider, p.posts.at(-1).assistant.ttsVoice], [provider, ""], provider + " Save keeps blank voice");
    p.tele({}, p.state.config.assistant); assert.equal(p.$("astTtsVoice").value, "", provider + " second reload still blank");
  }
});

test("switching TTS through stock restores previous provider endpoint/voice and never restores typed keys", async () => {
  const p = pcPanel().cloud();
  await p.select("fish");
  p.editTts("http://my-fish.local:9000/v1/tts", "s2-custom", "my-ref-id");
  p.$("astTtsApiKey").value = "unsaved-fish-key";
  await p.select("stock");
  assert.equal(p.$("astTtsCustomFields").hidden, true);
  assert.equal(p.$("astTtsApiKey").value, "", "key cleared when leaving Fish for stock");
  await p.select("fish");
  assert.deepEqual(p.tts().slice(1), ["http://my-fish.local:9000/v1/tts", "s2-custom", "my-ref-id"]);
  assert.equal(p.$("astTtsApiKey").value, "", "typed key never comes back after stock round-trip");
  await p.click("btnSaveAlice"); const a = p.posts.at(-1).assistant;
  assert.deepEqual([a.ttsProvider, a.ttsUrl, a.ttsVoice], ["fish", "http://my-fish.local:9000/v1/tts", "my-ref-id"]);
});

test("provider change resets pending TTS key deletion so a replacement key saves while explicit deletion still works", async () => {
  const p = pcPanel().cloud();
  p.tele({ ttsBackend: "custom", ttsProvider: "fish", ttsUrl: "https://api.fish.audio/v1/tts", ttsModel: "s3-pro", ttsVoice: "ref-1", ttsApiKeySet: true });
  p.$("astTtsApiKeyClear").checked = true; await p.select("elevenlabs");
  assert.deepEqual([p.$("astTtsApiKeyClear").checked, p.$("astTtsApiKey").value], [false, ""], "switch resets clear flag and drops old typed key");
  p.$("astTtsApiKey").value = "dummy-el-key"; await p.click("btnAstTtsPreview");
  assert.deepEqual([p.posts.length, p.otherPosts.at(-1).url, p.otherPosts.at(-1).body.apiKey, p.otherPosts.at(-1).body.ttsProvider], [0, "/api/assistant/tts_preview", "dummy-el-key", "elevenlabs"]);
  await p.click("btnSaveAlice"); const saved = p.posts.at(-1).assistant;
  assert.notEqual(saved.ttsApiKey, null); assert.deepEqual([saved.ttsProvider, saved.ttsApiKey], ["elevenlabs", "dummy-el-key"]);
  p.$("astTtsApiKeyClear").checked = true; await p.click("btnSaveAlice");
  assert.equal(p.posts.at(-1).assistant.ttsApiKey, null, "explicit deletion still sends null");
});
test("stock Save and reload restore saved custom preset draft including legacy inference without keys", async () => {
  for (const [provider, url, model, voice, expectedProvider] of [
    ["fish", "https://fish-saved.example/v1/tts", "s2-pro", "native-ref", "fish"],
    ["audiocpp", "http://acpp-saved.local:8000/v1", "kokoro", "af_heart", "audiocpp"],
    ["", "https://legacy-fish.local/v1/tts", "s3-pro", "legacy-ref", "fish"]
  ]) {
    const p = pcPanel().cloud();
    p.tele({ ttsBackend: "custom", ttsProvider: provider, ttsUrl: url, ttsModel: model, ttsVoice: voice, ttsApiKeySet: true });
    await p.select("stock");
    p.tele({}, p.state.config.assistant);
    assert.equal(p.tts()[0], "stock", "stock selection survives pre-Save telemetry"); await p.click("btnSaveAlice");
    const stock = p.posts.at(-1).assistant; assert.equal(stock.ttsBackend, "stock");
    for (const k of ["ttsProvider", "ttsUrl", "ttsModel", "ttsVoice", "ttsApiKey"]) assert.ok(!(k in stock), "stock omits " + k);
    assert.equal(p.state.config.assistant.ttsProvider, provider, "saved provider retained by daemon merge");
    p.tele({}, p.state.config.assistant); assert.equal(p.tts()[0], "stock", "saved stock survives reload");
    await p.select(expectedProvider);
    assert.deepEqual([p.$("astTtsUrl").value, p.$("astTtsModel").value, p.$("astTtsVoice").value], [url, model, voice]);
    assert.equal(p.$("astTtsApiKey").value, "", "no credential transferred into restored draft");
    await p.click("btnSaveAlice");
    const r = p.posts.at(-1).assistant;
    assert.deepEqual([r.ttsProvider, r.ttsUrl, r.ttsModel, r.ttsVoice], [expectedProvider, url, model, voice]); assert.ok(!("ttsApiKey" in r));
  }
});

test("pending explicit Save acknowledgement does not wipe edits to another preset after switching back", async () => {
  const p = pcPanel().cloud();
  await p.select("openai");
  p.editTts("http://submitted-openai.local/v1");
  p.hold();
  const saving = p.click("btnSaveAlice");
  assert.equal(p.posts.length, 1);
  await p.select("elevenlabs");
  p.editTts("https://newer-el.local", "eleven_v3");
  await p.select("openai"); // visible snapshot now matches the in-flight request
  assert.equal(p.$("astTtsUrl").value, "http://submitted-openai.local/v1");
  await p.releaseHeld(); await saving; await p.settle();
  await p.select("elevenlabs");
  assert.deepEqual([p.$("astTtsUrl").value, p.$("astTtsModel").value], ["https://newer-el.local", "eleven_v3"], "newer dormant preset edits survive stale ack");
});

test("unsaved preset draft survives before-save telemetry, another preset Save and switch-back", async () => {
  for (const target of ["fish", "stock"]) {
    const p = pcPanel().cloud();
    p.tele({ ttsBackend: "custom", ttsProvider: "elevenlabs", ttsUrl: "https://saved-el.local", ttsModel: "el-v1", ttsVoice: "saved-voice", ttsApiKeySet: true });
    p.editTts("https://unsaved-el.local", "el-v2-unsaved", "unsaved-voice");
    p.$("astTtsApiKey").value = "unsaved-el-secret";
    p.tele({}); // stale periodic telemetry before Save
    assert.deepEqual(p.tts().slice(1), ["https://unsaved-el.local", "el-v2-unsaved", "unsaved-voice"], "before-save telemetry keeps draft");
    await p.select(target);
    if (target === "fish") p.editTts("http://fish-before-save.local/v1/tts", "s3-pro", "fish-ref");
    await p.click("btnSaveAlice");
    const sent = p.posts.at(-1).assistant;
    assert.equal(sent.ttsBackend, target === "stock" ? "stock" : "custom");
    if (target === "stock") assert.ok(!("ttsUrl" in sent) && !("ttsProvider" in sent) && !("ttsApiKey" in sent));
    else assert.deepEqual([sent.ttsProvider, sent.ttsUrl], ["fish", "http://fish-before-save.local/v1/tts"]);
    p.tele({}, p.state.config.assistant); // ack + extra periodic telemetry
    await p.select("elevenlabs");
    assert.deepEqual(p.tts().slice(1), ["https://unsaved-el.local", "el-v2-unsaved", "unsaved-voice"], target + " Save keeps dormant EL draft");
    assert.equal(p.$("astTtsApiKey").value, "", "unsaved key is never cached or restored");
    await p.click("btnSaveAlice");
    const savedEl = p.posts.at(-1).assistant;
    assert.deepEqual([savedEl.ttsProvider, savedEl.ttsUrl, savedEl.ttsModel, savedEl.ttsVoice], ["elevenlabs", "https://unsaved-el.local", "el-v2-unsaved", "unsaved-voice"]);
    assert.ok(!("ttsApiKey" in savedEl), "dormant key was not submitted");
  }
});

test("fresh stock to openai uses preset and Save/reload; audio.cpp stays self-hosted editable", async () => {
  const p = pcPanel().cloud();
  p.tele({ ttsBackend: "stock", ttsProvider: "", ttsUrl: "", ttsModel: "", ttsVoice: "" });
  await p.select("openai");
  assert.deepEqual(p.tts().slice(1), ["https://api.openai.com/v1", "tts-1", "alloy"]);
  await p.click("btnSaveAlice"); assert.deepEqual([p.posts.at(-1).assistant.ttsBackend, p.posts.at(-1).assistant.ttsProvider, p.posts.at(-1).assistant.ttsUrl, p.posts.at(-1).assistant.ttsModel, p.posts.at(-1).assistant.ttsVoice], ["custom", "openai", "https://api.openai.com/v1", "tts-1", "alloy"]);
  p.tele({}, p.state.config.assistant); assert.deepEqual(p.tts(), ["openai", "https://api.openai.com/v1", "tts-1", "alloy"]);
  await p.select("stock"); await p.select("audiocpp");
  assert.deepEqual(p.tts().slice(1), ["", "tts-1", "alloy"]);
  assert.ok(!p.$("astTtsUrl").disabled && p.$("astTtsUrl").placeholder === "http://192.168.1.20:8000/v1", "self-hosted URL stays editable");
});
