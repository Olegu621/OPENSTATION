// node --test daemon/tests/agent_profiles_test.js
const {test} = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

function panel() {
  const read = file => fs.readFileSync(path.join(__dirname, "../web_ui", file),"utf8");
  const source = read("app.js");
  const start = source.indexOf("const agentTeams =");
  const end = source.indexOf("function refreshAgentProfiles()", start);
  assert.ok(start >= 0 && end > start);
  class Node {
    constructor() { this.children = []; this.dataset = {}; this.textContent = ""; }
    // DOM Node.textContent coerces numbers to strings, including badge counts.
    set textContent(value) { this._text = String(value ?? ""); }
    get textContent() { return this._text; }
    append(...nodes) { this.children.push(...nodes); }
    appendChild(node) { this.append(node); }
    replaceChildren(...nodes) { this.children = nodes; }
    text() { return [this.textContent, ...this.children.map(n => n.text())].join(" "); }
  }
  const controls = {agentProfilesList:new Node(), agentProfilesHint:new Node(), agentProfilesCount:new Node()};
  const box = controls.agentProfilesList;
  box.dataset.legacyRoles = read("index.html").match(/data-legacy-roles="([^"]+)"/)[1];
  const ctx = vm.createContext({$:id => controls[id], document:{createElement:()=>new Node()}});
  vm.runInContext(source.slice(start,end),ctx);
  return {controls, box, render:ctx.renderAgentProfiles, team:id=>box.children.find(el=>el.dataset.role===id)};
}

test("Explicit team wins over legacy mapping and unknown roles remain visible", () => {
  const {controls,box,render,team} = panel();
  render({profiles:[
    {id:"radio",title:"Эфир"},
    {id:"artist",role:"SEARCH",title:"Галерея"},
    {id:"new_profile",title:"Помощь",role:"OTHER",available:false,requiresAgentMode:true},
    {id:"timers",title:"Часы"},
    {id:"painter",role:"ARTIST",title:"Кисть",vision:true}
  ]});
  assert.equal(controls.agentProfilesCount.textContent,"5");
  assert.equal(box.children.length,5);
  assert.match(team("MEDIA").text(),/Эфир/);
  assert.match(team("SEARCH").text(),/Галерея/);
  assert.match(team("HOME").text(),/Часы/);
  assert.match(team("SYSTEM").text(),/Нужен режим агента/);
  assert.match(team("ARTIST").text(),/Видит экран/);
  assert.doesNotMatch(box.text(),/radio|new_profile|painter/);
});

test("Metrics refresh keeps the expanded team and its focused summary", () => {
  const {controls,box,render,team} = panel();
  const profiles = [{id:"artist",title:"Художник"}];
  render({profiles});
  const group = team("ARTIST");
  group.open = true;
  const summary = group.children[0];
  const rows = group.children[1].children;
  render({profiles});
  assert.strictEqual(group.children[1].children, rows);
  render({profiles, stats:{byAgent:{artist:{runs:2,ok:1,avgElapsedMs:123.9}}}});
  assert.equal(box.children.length,5);
  assert.ok(group.open && !group.hidden);
  assert.strictEqual(team("ARTIST").children[0],summary);
  assert.match(group.text(),/1 из 2 · в среднем 124 мс/);
  render({profiles:[]});
  assert.equal(controls.agentProfilesHint.hidden,false);
  assert.equal(group.hidden,true);
});
