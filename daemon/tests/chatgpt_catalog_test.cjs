"use strict";

const assert = require("node:assert/strict");
const test = require("node:test");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const source = fs.readFileSync(path.join(__dirname, "../web_ui/app.js"), "utf8");
const start = source.indexOf("function fillModelSelect(");
const end = source.indexOf("function syncProviderOptions(", start);
assert.ok(start > 0 && end > start);

function panel() {
  const calls = [];
  function select(ids) {
    return {
      options: ids.map(id => ({value: id, textContent: id})),
      value: ids[0] || "", dataset: {},
      set innerHTML(_) { this.options = []; this.value = ""; },
      appendChild(o) { this.options.push(o); if (!this.value) this.value = o.value; },
      ids() { return this.options.map(o => o.value); }
    };
  }
  const elements = {
    astOauthRealtimeModel: select(["gpt-realtime-1.5"]),
    astOauthVoice: select(["marin"]),
    astOauthModel: select(["gpt-6.2-sol", "gpt-6.3-astra"]),
    cgModelsHint: {}
  };
  const ctx = {
    $: id => elements[id],
    document: {body: {classList: {contains: () => true}}, createElement: () => ({})},
    FALLBACK_PROVIDERS: {openai: {models: ["gpt-realtime-1.5"]}},
    isChatGptOAuthActive: () => true,
    voicesForProvider: () => [{id: "marin", default: true}, {id: "echo"}, {id: "new-voice"}],
    api: path => new Promise((resolve, reject) => calls.push({path, resolve, reject}))
  };
  vm.runInNewContext(source.slice(start, end), ctx);
  const config = {
    openaiOauthRealtimeModel: "gpt-realtime-2",
    openaiOauthModel: "gpt-6.2-sol", openaiOauthVoice: "echo"
  };
  function render(accountId) {
    ctx.syncChatGptOptions({
      accountId, loggedIn: !!accountId, realtimeModels: ["gpt-realtime-2.1", "gpt-realtime-2"]
    }, config);
  }
  return {...elements, calls, render, config, document: ctx.document};
}
const settle = () => new Promise(resolve => setImmediate(resolve));

test("voices and Realtime come from the provider, selectable Codex models from the account", async () => {
  const p = panel();
  p.render("");
  assert.equal(p.calls.length, 0);
  assert.deepEqual(p.astOauthVoice.ids(), ["marin", "echo", "new-voice"]);
  assert.equal(p.astOauthVoice.value, "echo");
  assert.equal(p.astOauthRealtimeModel.value, "gpt-realtime-2");
  p.render("one");
  p.render("one");
  assert.equal(p.calls.length, 1);
  assert.equal(p.calls[0].path, "/api/assistant/chatgpt_oauth/models");
  p.calls[0].resolve({models: ["gpt-7.1-sol", "gpt-6.2-sol", "<invalid>"]});
  await settle();
  p.render("one");
  assert.deepEqual(p.astOauthModel.ids(), ["gpt-7.1-sol", "gpt-6.2-sol"]);
  assert.equal(p.astOauthModel.value, "gpt-6.2-sol");
  assert.equal(p.calls.length, 1);
});

test("a late response does not cross accounts or replace an in-progress selection", async () => {
  const p = panel();
  p.render("one");
  p.render("two");
  p.astOauthModel.value = "gpt-6.3-astra";
  p.calls[1].resolve({models: ["gpt-7-other"]});
  p.calls[0].resolve({models: ["gpt-7-private"]});
  await settle();
  assert.equal(p.astOauthModel.value, "gpt-6.3-astra");
  assert.deepEqual(p.astOauthModel.ids(), ["gpt-6.3-astra", "gpt-7-other"]);
  p.render("");
  assert.deepEqual(p.astOauthModel.ids(), ["gpt-6.2-sol", "gpt-6.3-astra"]);
});

test("offline and older firmware retain the saved model without polling on each status update", async () => {
  const p = panel();
  p.config.openaiOauthModel = "gpt-7-saved";
  p.config.openaiOauthRealtimeModel = "gpt-live-1.1-codex";
  p.document.hidden = true;
  p.render("one");
  assert.equal(p.calls.length, 0);
  p.document.hidden = false;
  p.render("one");
  p.calls[0].reject(new Error("offline"));
  await settle();
  p.render("one");
  assert.equal(p.calls.length, 1);
  assert.equal(p.astOauthModel.value, "gpt-7-saved");
  assert.equal(p.astOauthRealtimeModel.value, "gpt-live-1.1-codex");
});
