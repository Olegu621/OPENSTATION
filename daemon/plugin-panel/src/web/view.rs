//! The only markup that can enter the panel comes from these bundled views.
//! Plugin labels, telemetry and application names are always text nodes.
use super::net::doc;
use wasm_bindgen::JsCast;
use web_sys::{
    Element, HtmlElement, HtmlSelectElement, ShadowRoot, ShadowRootInit, ShadowRootMode,
};

const STYLE: &str = r#"
:host{display:block;min-width:0;grid-column:1/-1;color:var(--text);font:inherit;margin:0 0 16px}
:host([hidden]),[hidden]{display:none!important}
:host([data-module-of]){margin:0}
:host([data-module-of]) .frame{border-radius:0;background:transparent}
:host([data-module-of]) .bar{min-height:64px;padding-block:10px}
:host([data-module-of]) h3{font-size:.98rem}
:host([data-status]) #open{background:var(--raised);color:var(--text);border-radius:11px;min-height:42px}
:host([data-status]) .sub{display:block;font-variant-numeric:tabular-nums;font-size:.81rem}
#modules{padding-bottom:6px}
#modules{border-top:1px solid var(--stroke)}
#modules>h4{padding:14px 18px 2px;color:var(--muted);font-size:.88rem}
::slotted([data-plugin-tab]){margin:10px 0 12px 18px}
*{box-sizing:border-box}button,input,select{font:inherit;color:inherit;min-width:0;min-height:42px}
button,input,select,.frame{border:0;border-radius:10px;background:var(--raised);font-size:.93rem}
button,select{cursor:pointer}button{padding:9px 14px;display:inline-flex;align-items:center;justify-content:center;gap:8px;font-weight:600;line-height:1.28}
button:hover,select:hover{background:var(--surface-2)}button:active{filter:brightness(.91)}
button:disabled{opacity:.55;cursor:default}
button:focus-visible,select:focus-visible,input:focus-visible,#screen:focus-visible{outline:2px solid var(--accent);outline-offset:3px}
input,select{padding:9px 11px}input{background:var(--bg);border:1px solid var(--border)}
input::placeholder{color:var(--faint)}.bar a{color:var(--accent);font-weight:600;min-width:0;font-size:.92rem;text-decoration:none;padding-block:10px}.primary,.primary:hover{color:var(--primary-ink);background:var(--primary)}
svg{width:21px;height:21px;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round;flex:none}
.frame{font-size:1rem;background:var(--card);border-radius:16px;container-type:inline-size}
.bar{display:flex;align-items:center;gap:14px;padding:14px 18px;min-height:78px}
.bar>svg{width:30px;height:30px;color:var(--accent);stroke-width:1.6}
.name{min-width:0;flex:1;overflow-wrap:anywhere}
h3,p,h4{margin:0}h3{font-size:1.05rem;line-height:1.28;font-weight:630}p,.muted,small{font-size:.86rem;line-height:1.43;color:var(--muted)}
h4{font-size:1rem;font-weight:620}.sub{margin-top:3px}
.main{border-top:1px solid var(--stroke);padding:16px 18px 18px}
#notice{color:var(--muted);font-size:.92rem;margin:0 18px 16px;line-height:1.5;padding:12px 14px;border:1px solid var(--stroke);border-radius:10px;overflow-wrap:anywhere}
#notice[data-error]{border-color:#e47e7950;background:#d84d3e12;color:var(--text)}
#pinbox{display:flex;align-items:center;justify-content:space-between;gap:20px;flex-wrap:wrap}
#pinbox .name{flex:1 1 190px}
#pinbox .fields{display:flex;gap:9px;min-width:0}
#code{letter-spacing:.24em;text-align:center;padding-left:13px;width:144px;font-size:1.15rem;font-family:ui-monospace,monospace;font-variant-numeric:tabular-nums}
.toolbar,.tools,.fields,.seg,.line,.controls{display:flex;align-items:center;gap:10px;min-width:0}
.toolbar,.controls{justify-content:space-between;flex-wrap:wrap}
.seg{padding:3px;border-radius:11px;background:var(--bg);gap:2px;max-width:100%}
.seg button{font-size:.88rem;min-height:36px;padding:7px 13px;border-radius:8px;color:var(--muted);background:transparent}
.seg [aria-selected=true]{background:var(--raised);color:var(--text)}
.tool{min-width:42px;padding:10px}.flat{background:transparent;color:var(--muted)}
#screen{position:relative;display:grid;place-items:center;aspect-ratio:16/9;min-width:0;overflow:hidden;border-radius:10px;margin-top:14px;background:#090c12;outline-offset:2px;touch-action:none;user-select:none;isolation:isolate}
#screen:fullscreen{width:100%;height:100%;margin:0;border-radius:0}
canvas,video{position:absolute;inset:0;width:100%;height:100%;object-fit:contain;pointer-events:none}
#screen h4{font-size:1rem;color:#f2f6ff}
#shade{z-index:1;display:grid;justify-items:center;align-content:center;gap:12px;position:absolute;inset:0;background:#090c12e8;text-align:center;padding:12px}
#shade button{font-size:.88rem}
#spinner{display:inline-block;width:25px;height:25px;border:2px solid #ffffff36;border-top-color:#b3dcff;border-radius:50%;animation:spin 900ms linear infinite}
@keyframes spin{to{transform:rotate(360deg)}}@media(prefers-reduced-motion:reduce){#spinner{animation:none}}
#rate{position:absolute;bottom:10px;left:12px;background:#111720cc;border-radius:5px;color:#e3eaf7;font-size:.76rem;padding:5px 8px;line-height:1.3;font-variant-numeric:tabular-nums;pointer-events:none}
#exit{position:absolute;right:10px;top:10px;background:#111720cc;color:white;display:none}
#screen:fullscreen #exit{display:inline-flex}
.controls{margin-top:13px}.controls .tools{gap:6px}.controls button{padding-inline:10px;min-width:42px}
#extra{display:grid;grid-template-columns:1.2fr 1fr;gap:13px;margin-top:12px}#extra .fields{gap:6px}
#extra input,#extra select{flex:1;width:100%;text-overflow:ellipsis}
#help{margin-top:13px}
#commands{min-width:0;margin:0;padding:0;border:0}
#commands:disabled {opacity:.55}
#commands:disabled button{cursor:default}
#directions{display:none}
@container(min-width:925px){
 #watch{display:grid;grid-template-columns:minmax(0,1fr) clamp(248px,23cqw,286px);gap:20px;align-items:center;margin-top:16px}
 #screen{width:100%;margin:0}
 #directions{display:grid;grid-template-columns:repeat(3,minmax(42px,1fr));gap:5px;width:78%;margin:0 auto 15px}
 #key-up,#key-down{grid-column:2}
 #key-left{grid-column:1}
 #key-center{background:var(--primary);color:var(--primary-ink);padding:6px;border-radius:20px}
 .controls{margin-top:0;padding-top:13px;border-top:1px solid var(--stroke);gap:8px}
 .controls .tools{gap:5px}
 #extra{grid-template-columns:1fr;gap:8px}
 #help{font-size:.82rem;margin-top:12px}
}
#metrics{margin-top:14px}
#metrics .line{justify-content:space-between;flex-wrap:wrap}label{cursor:pointer;font-size:.9rem;display:flex;align-items:center;gap:7px}input[type=checkbox]{min-height:18px;width:18px;height:18px;accent-color:var(--accent)}
.stat{display:grid;grid-template-columns:1fr 1fr;gap:14px;margin:12px 0}
.stat article{min-width:0;padding:13px;background:var(--bg);border-radius:10px}
.stat b{display:block;margin:5px 0 7px;font-size:1.32rem;letter-spacing:-.02em;font-weight:600}
.stat b,.stat p,#tasks{font-variant-numeric:tabular-nums}
.stat p{overflow-wrap:anywhere}.rail{height:5px;border-radius:5px;background:var(--raised);overflow:hidden;margin-bottom:8px}
.rail span{height:100%;display:block;background:var(--accent);border-radius:5px}
#devices{display:grid;grid-template-columns:1fr 1fr;gap:10px 24px}
#devices>div{min-width:0}#devices p{overflow-wrap:anywhere}
details{margin-top:13px;border-top:1px solid var(--stroke)}
summary{padding-top:13px;cursor:pointer;font-weight:600;line-height:1.5}
.table{max-height:300px;overflow:auto;margin-top:10px}
table{width:100%;border-collapse:collapse;font-size:.85rem;table-layout:fixed}
td,th{text-align:right;font-weight:400;border-bottom:1px solid var(--stroke);padding:8px 4px;overflow:hidden;white-space:nowrap;text-overflow:ellipsis}
th{position:sticky;top:0;background:var(--card);color:var(--muted)}
td:first-child,th:first-child{text-align:left;width:42%}
td:last-child,th:last-child{width:24%}
td:nth-child(2),th:nth-child(2){width:18%}
@container(max-width:625px){
  .bar{padding:13px;gap:10px}.bar>svg{width:24px;height:24px}
  .main{padding:12px}.bar button{font-size:.86rem;padding-inline:10px}
  .tools button{min-width:40px;padding-inline:8px}#extra,#devices{grid-template-columns:1fr}
  .stat{gap:8px}.stat article{padding:10px}.seg button{padding:7px 10px}
  #notice{margin:0 12px 12px}#pinbox{gap:13px}#pinbox .fields{width:100%}
  #code{flex:auto;width:120px;max-width:195px;min-width:0}#submit{flex:none}
  #help{font-size:.8rem}.table{font-size:.8rem}
}
@container(max-width:405px){
 .bar .sub{display:none}.bar>svg{width:21px;height:21px}
 .bar{gap:8px}.bar h3{font-size:.97rem}
 .tools{gap:6px}.controls {gap:6px}.controls .tools{gap:3px}.controls button{min-width:38px;padding-inline:6px}
 #quality{flex:1}#videoTools{width:100%}.stat b{font-size:1.08rem}
 #screen #shade{gap:7px}#shade h4{font-size:.91rem}#rate{font-size:.68rem}
 table{font-size:.78rem}td:nth-child(2),th:nth-child(2){display:none}
 td:nth-child(3),th:nth-child(3){width:22%}td:last-child,th:last-child{width:29%}
}
"#;

pub fn glyph(path: &str) -> String {
    format!(r#"<svg viewBox="0 0 24 24" aria-hidden="true"><path d="{path}"/></svg>"#)
}
fn btn(id: &str, title: &str, path: &str) -> String {
    format!(
        r#"<button type="button" class="tool" id="{id}" aria-label="{title}" title="{title}">{}</button>"#,
        glyph(path)
    )
}
pub fn mount(node: &Element, icon: &str) -> Option<ShadowRoot> {
    let root = node
        .attach_shadow(&ShadowRootInit::new(ShadowRootMode::Open))
        .ok()?;
    // Closed icon catalogue. Never insert markup supplied by an extension.
    let header = glyph(match icon {
        "monitor" => "M4 4h16q2 0 2 2v10q0 2-2 2H4q-2 0-2-2V6q0-2 2-2 M9 21h6m-3 0v-3",
        "calendar" => {
            "M5 5h14q2 0 2 2v12q0 2-2 2H5q-2 0-2-2V7q0-2 2-2 M7 3v4m10-4v4M3 10h18M8 14h1m3 0h1m3 0h1M8 17h1m3 0h1"
        }
        "notes" => "M6 3h12q2 0 2 2v10l-6 6H6q-2 0-2-2V5q0-2 2-2 M14 21v-4q0-2 2-2h4M8 8h8M8 12h5",
        "tasks" => {
            "M3 6l1.5 1.5L7 4.5M11 6h10M3 12l1.5 1.5L7 10.5M11 12h10M3 18l1.5 1.5L7 16.5M11 18h10"
        }
        "mail" => "M5 5h14q3 0 3 3v8q0 3-3 3H5q-3 0-3-3V8q0-3 3-3M3 7l9 6 9-6",
        "voice" => "M3 10v4m4-8v12m5-15v18m5-14v10m4-7v4",
        _ => "M4 4h6v6H4zM14 4h6v6h-6zM4 14h6v6H4zM14 17h6m-3-3v6",
    });
    let full = btn(
        "full",
        "На весь экран",
        "M4 9V4h5m6 0h5v5m0 6v5h-5m-6 0H4v-5",
    );
    let north = btn("key-up", "Вверх", "m5 15 7-7 7 7");
    let south = btn("key-down", "Вниз", "m5 9 7 7 7-7");
    let left = btn("key-left", "Влево", "m15 5-7 7 7 7");
    let right = btn("key-right", "Вправо", "m9 5 7 7-7 7");
    let back = btn("key-back", "Назад", "M10 5 3 12l7 7M3 12h17");
    let home = btn(
        "key-home",
        "На главный экран",
        "m3 10 9-7 9 7v10h-6v-6H9v6H3Z",
    );
    let down = btn("key-vol_down", "Тише", "M2 9h4l5-4v14l-5-4H2ZM15 12h7");
    let up = btn(
        "key-vol_up",
        "Громче",
        "M2 9h4l5-4v14l-5-4H2ZM15 12h7m-3.5-3.5v7",
    );
    let pause = btn(
        "key-play_pause",
        "Пауза или воспроизведение",
        "M3 5v14l10-7ZM16 5v14m4-14v14",
    );
    let send = btn("send", "Отправить текст", "m4 4 17 8-17 8 3-8Zm3 8h14");
    let go = btn(
        "launch",
        "Запустить приложение",
        "M5 6H3v15h15v-2m-7-6L21 3m-7 0h7v7",
    );
    root.set_inner_html(&format!(r#"<style>{STYLE}</style>
<section class="frame" aria-labelledby="name">
  <div class="bar">{header}
    <div class="name"><h3 id="name"></h3><p class="sub" id="sub"></p></div>
    <button id="open" class="primary" aria-expanded="false">Подключить</button>
    <a id="browser" hidden>Открыть в браузере</a>
    <button id="disconnect" hidden>Отключить</button>
  </div>
  <div id="notice" role="status" hidden></div>
  <div class="main" id="body" hidden>
    <div id="pinbox" hidden>
      <div class="name"><h4>Код с дисплея станции</h4><p class="sub" id="limit">Введите шесть цифр</p></div>
      <div class="fields">
        <input id="code" aria-label="Шесть цифр с дисплея станции" maxlength="6" inputmode="numeric" autocomplete="one-time-code" placeholder="······">
        <button id="submit" class="primary" disabled>Войти</button>
      </div>
      <button id="again" hidden>Новый код</button>
    </div>
    <div id="inside" hidden>
      <nav class="toolbar" id="toolbar" aria-label="Режим просмотра">
        <div class="seg" role="tablist">
          <button role="tab" id="viewer" aria-selected="true">Экран</button>
          <button role="tab" id="system" aria-selected="false">Нагрузка</button>
        </div>
        <div id="videoTools" class="tools">
          <select id="quality" aria-label="Качество видео"><option value="480p">480p</option><option value="720p" selected>720p</option><option value="1080p">1080p</option><option value="1080p-max">1080p Max</option></select>
          <button id="stop">Остановить</button>{full}
        </div>
      </nav>
      <div id="watch" hidden>
        <div id="screen" tabindex="0" role="group" aria-label="Экран станции и сенсорная панель">
          <canvas id="canvas" hidden></canvas><video id="video" muted playsinline hidden></video>
          <div id="shade"><span id="spinner"></span><h4 id="state" role="status">Подключаем экран</h4><button id="resume" hidden>Продолжить</button></div>
          <div id="rate" hidden></div><button id="exit">Свернуть</button>
        </div>
        <fieldset id="commands" aria-label="Управление станцией" disabled>
        <div id="directions">{north}{left}<button id="key-center" aria-label="Подтвердить">ОК</button>{right}{south}</div>
        <div class="controls"><div class="tools">{back}{home}</div><div class="tools">{down}{pause}{up}</div></div>
        <div id="extra">
          <div class="fields"><input id="text" aria-label="Текст для станции" placeholder="Текст для станции" maxlength="1024">{send}</div>
          <div class="fields"><select id="apps" aria-label="Приложение"><option value="">Приложения</option></select>{go}</div>
        </div>
        <p id="help">Проведите по экрану, чтобы переместить курсор. Коснитесь для выбора. На клавиатуре используйте стрелки и Enter.</p>
        </fieldset>
      </div>
      <div id="metrics" hidden>
        <div class="line"><button id="refresh">Обновить</button><label><input id="auto" type="checkbox">Каждые 3 с</label></div>
        <p id="last" role="status" class="sub"></p>
        <div class="stat"><article><small>Процессор</small><b id="cpu"></b><div class="rail"><span id="cpuFill"></span></div><p id="cores"></p></article>
          <article><small>Память</small><b id="ram"></b><div class="rail"><span id="ramFill"></span></div><p id="swap"></p></article></div>
        <div id="devices"></div>
        <details id="processes"><summary id="summary">Процессы</summary>
          <div class="table"><table><thead><tr><th>Процесс</th><th>PID</th><th>CPU</th><th>Память</th></tr></thead><tbody id="tasks"></tbody></table></div>
        </details>
      </div>
      <div id="events" hidden></div>
    </div>
  </div>
  <div id="modules" hidden role="group" aria-labelledby="moduleTitle"><h4 id="moduleTitle">Модули</h4><slot></slot></div>
</section>"#));
    Some(root)
}
pub fn element(root: &ShadowRoot, id: &str) -> HtmlElement {
    root.get_element_by_id(id)
        .expect("bundled element")
        .unchecked_into()
}
pub fn show(root: &ShadowRoot, id: &str, visible: bool) {
    element(root, id).set_hidden(!visible);
}
pub fn text(root: &ShadowRoot, id: &str, s: &str) {
    element(root, id).set_text_content(Some(s));
}
pub fn select(root: &ShadowRoot, id: &str) -> HtmlSelectElement {
    element(root, id).unchecked_into()
}
pub fn option(value: &str, label: &str) -> Option<Element> {
    let el = doc().create_element("option").ok()?;
    el.set_attribute("value", value).ok()?;
    el.set_text_content(Some(label));
    Some(el)
}
