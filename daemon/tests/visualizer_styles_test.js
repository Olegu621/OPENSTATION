const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const read = file => fs.readFileSync(path.join(__dirname, "..", file), "utf8");
function fragment(file, start, end) {
  const src = read(file);
  const begin = src.indexOf(start), finish = src.indexOf(end, begin + start.length);
  assert.ok(begin >= 0 && finish > begin, file);
  return src.slice(begin + start.length, finish);
}
const strings = text => Array.from(text.matchAll(/"([a-z_]+)"/g), m => m[1]);

test("visualizer choices agree on the station, assistant, web panel and TV", () => {
  const options = fragment("web_ui/index.html", '<select id="visualizerStyle">', "</select>");
  const web = Array.from(options.matchAll(/value="([a-z_]+)">([^<]+)/g), m => [m[1], m[2]]);
  const kt = fragment("../launcher/app/src/main/java/com/openstation/launcher/MainActivity.kt",
    "val visualizerStyles", "private fun visualizerLabel");
  const tv = Array.from(kt.matchAll(/"([a-z_]+)" to "([^"]+)"/g), m => [m[1], m[2]]);
  for (const choices of [web, tv]) {
    assert.equal(new Map(choices).get("stock_bars"), "Столбики Макс");
    assert.equal(new Map(choices).size, choices.length);
  }
  const ids = list => list.map(([id]) => id);
  assert.deepEqual(ids(tv), ids(web));
  const expected = ids(web).sort();
  for (const [file, start, end] of [
    ["src/config.cpp", "is_one_of(led_screen.visualizer_style,", "})"],
    ["src/system/station_helpers.cpp", "bool is_valid_visualizer_style(", ";"],
    ["src/main.cpp", 'cap["visualizerStyles"]', ";"],
    ["src/assistant/assistant_catalog.cpp", 'p["visualizer_style"]', ";"]
  ]) assert.deepEqual(strings(fragment(file, start, end)).sort(), expected, file);
});

test("Max bars preview keeps 13 spaced columns anchored to the last row", () => {
  const code = new vm.Script(fragment("web_ui/panel.js", 'else if(mode==="spectrum"){', '}else if(mode==="snake")'));
  const heights = new Set();
  for (const i of [0, 10, 30, 60]) {
    const xs = [];
    code.runInNewContext({ i, $: () => ({value:"stock_bars"}), buf:{fillRect(x,y,w,h){
      assert.equal(w, 1);
      assert.ok(h >= 1 && h <= 16 && y + h === 16);
      heights.add(h);
      xs.push(x);
    }} });
    assert.deepEqual(xs, [0,2,4,6,8,10,12,14,16,18,20,22,24]);
  }
  assert.ok(heights.has(1) && heights.size > 1);
});
