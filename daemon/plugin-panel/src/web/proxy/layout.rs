//! Static templates only. Never interpolate a subscription or network response into HTML.
pub const CARD: &str = r##"
<button type="button" class="px-entry" data-px="open" aria-haspopup="dialog">
  <svg width="26" height="26" aria-hidden="true" viewBox="0 0 24 24"><circle cx="5" cy="6" r="2.6"/><circle cx="19" cy="18" r="2.6"/><path d="M8 6h9a3 3 0 1 1 0 6H7a3 3 0 0 0 0 6h9"/></svg>
  <span><strong>Прокси для сервисов</strong><small class="px-phase"></small></span>
  <svg width="20" height="20" aria-hidden="true" viewBox="0 0 24 24"><path d="m9 6 6 6-6 6"/></svg>
</button>
<p class="px-desc"></p>
<div class="px-tools">
  <button type="button" data-px="open" aria-haspopup="dialog">Настроить</button>
  <button type="button" data-px="off" hidden>Выключить</button>
</div>
<button type="button" class="px-test" data-px="test" hidden>К проверке связи ассистента
    <svg aria-hidden="true" width="17" height="17" viewBox="0 0 24 24"><path d="M4 12h16M13 5l7 7-7 7"/></svg>
  </button>
<div role="status" class="px-msg"></div>"##;

pub const DIALOG: &str = r##"
<div class="px-shell">
  <header class="px-head">
    <h2 tabindex="-1" id="px-title">Прокси для сервисов</h2>
    <button type="button" class="px-icon" data-px="close" aria-label="Закрыть">
      <svg width="22" height="22" aria-hidden="true" viewBox="0 0 24 24"><path d="m6 6 12 12M6 18 18 6"/></svg>
    </button>
  </header>
  <div class="px-main">
    <section class="px-state" aria-label="Состояние на станции">
      <div class="px-row">
        <strong class="px-phase"></strong>
        <button type="button" class="px-icon" data-px="refresh" aria-label="Обновить статус" title="Обновить статус">
          <svg width="20" height="20" aria-hidden="true" viewBox="0 0 24 24"><path d="M20 5v6h-6m6-1A8 8 0 1 0 19 16"/></svg>
      </button></div>
      <small class="px-count" aria-live="polite"></small>
      <small class="px-alert" hidden></small>
      <button type="button" data-px="off" hidden>Выключить прокси</button>
    </section>
    <fieldset id="px-edit">
      <fieldset class="px-method">
        <legend>Способ подключения</legend>
        <div class="px-options">
          <label><input type="radio" name="px-method" value="0"><span>HTTP</span></label>
          <label><input type="radio" name="px-method" value="1"><span>SOCKS5</span></label>
          <label><input type="radio" name="px-method" value="2"><span>VLESS</span></label>
        </div>
      </fieldset>
      <small class="px-how" id="px-how"></small>
      <div class="px-managed" hidden>
        <label for="px-secret">Ссылка VLESS или подписка</label>
        <input id="px-secret" type="password" maxlength="24576" autocomplete="new-password" spellcheck="false" autocapitalize="off" aria-describedby="px-private">
        <small id="px-private"></small>
      </div>
      <div class="px-numbers">
        <label for="px-port">Порт на станции<input type="text" inputmode="numeric" id="px-port" maxlength="5" autocomplete="off" aria-describedby="px-how"></label>
        <label for="px-nodes" class="px-managed" hidden>Лимит узлов<input type="text" inputmode="numeric" id="px-nodes" maxlength="2" autocomplete="off"></label>
      </div>
      <label class="px-wipe" hidden><input type="checkbox" id="px-remove"><span>Удалить сохранённую ссылку VLESS</span></label>
      <fieldset class="px-services">
        <legend>Через прокси</legend>
        <div class="px-options">
          <label><input type="checkbox" id="px-gemini"><span>Gemini</span></label>
          <label><input type="checkbox" id="px-openai"><span>OpenAI</span></label>
          <label><input type="checkbox" id="px-telegram"><span>Telegram</span></label>
        </div>
      </fieldset>
      <small>Если прокси недоступен, выбранные сервисы останутся без связи. Остальные приложения работают как обычно.</small>
    </fieldset>
  </div>
  <footer class="px-foot">
    <div role="status" class="px-msg"></div>
    <button data-px="reload" type="button" hidden>Заменить черновик настройками станции</button>
    <div class="px-actions">
      <button data-px="save" type="button">Сохранить</button>
      <button data-px="enable" type="button" class="px-go">Сохранить и включить</button>
    </div>
  </footer>
</div>"##;

pub const STYLE: &str = r##"<style>
:is(.px-card,dialog.px) {
  color:var(--text);font:inherit;text-align:left;overflow-wrap:anywhere;box-sizing:border-box;
  --px-pad:clamp(14px,4vw,24px);--px-radius:var(--round,12px)
}
#serviceProxyMount .px-card {display:block;margin:8px 0 16px;min-width:0;padding:14px 16px 8px;
  background:var(--subtle);border:1px solid var(--stroke);border-radius:var(--px-radius)}
:is(.px-card,dialog.px) [hidden]{display:none!important}
:is(.px-card,dialog.px) :is(button,input){
  font:inherit;min-width:0;box-sizing:border-box;margin:0
}
:is(.px-card,dialog.px) button{
  display:inline-flex;align-items:center;justify-content:center;min-height:44px;
  padding:0 12px;line-height:1.28;text-align:center;white-space:normal;
  border:none;box-shadow:none;background:none;border-radius:var(--px-radius);
  color:inherit;cursor:pointer;touch-action:manipulation;-webkit-tap-highlight-color:transparent
}
:is(.px-card,dialog.px) button:focus-visible,dialog.px :is(input:focus-visible,.px-options input:focus-visible + span){
  outline:2px solid var(--accent);outline-offset:-2px
}
:is(.px-card,dialog.px) button:disabled,dialog.px fieldset:disabled{opacity:.55;cursor:default}
:is(.px-card,dialog.px) svg{
  stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round;
  stroke:currentColor;fill:none;flex:none
}
:is(.px-card,dialog.px) small,.px-card .px-desc{
  display:block;color:var(--muted);font-size:.875rem;line-height:1.43;font-weight:400;margin:0
}
.px-card button.px-entry{
  width:100%;text-align:left;padding:0;gap:12px;justify-content:start
}
.px-card .px-entry svg:first-child {color:var(--accent)}
.px-card .px-entry svg:last-child{margin-left:auto;color:var(--muted)}
.px-card .px-entry strong{font-size:1.025rem;font-weight:600;display:block;margin:0 0 3px}
.px-card .px-desc {margin:9px 0 1px}
.px-card .px-tools{display:flex;flex-wrap:wrap;justify-content:space-between}
.px-card button.px-test{color:var(--accent);width:100%;justify-content:space-between;font-size:.9rem;padding:0;gap:8px;text-align:left;border-top:1px solid var(--stroke);border-radius:0}
.px-card .px-tools button,dialog.px button:is([data-px=off],[data-px=reload]){
  padding:0;color:var(--accent);font-size:.94rem;font-weight:550
}
:is(.px-card,dialog.px) .px-msg{color:var(--success);font-size:.89rem;line-height:1.33;margin:0 0 8px}
:is(.px-card,dialog.px) .px-msg:empty{display:none}
:is(.px-card,dialog.px) .px-msg[data-error],dialog.px .px-alert,dialog.px .px-how[data-error]{color:var(--warning)}
dialog.px{
  width:min(514px,calc(100% - 24px));padding:0;
  position:fixed;inset:0;margin:auto;max-height:calc(100vh - 26px);max-height:calc(100dvh - 26px);overflow:hidden;
  border:1px solid var(--border);background:var(--card);border-radius:18px;
  box-shadow:0 18px 80px #0005;z-index:30000;color-scheme:dark
}
dialog.px:not([open]){display:none}
html[data-osm-theme=light] dialog.px{color-scheme:light}
dialog.px::backdrop{background:rgba(4,8,15,.70)}
body:has(dialog.px[open]){overflow:hidden}
dialog.px .px-shell{
  display:flex;flex-direction:column;max-height:min(836px,calc(100vh - 30px));max-height:min(836px,calc(100dvh - 30px))
}
dialog.px :is(.px-head,.px-row) {display:flex;align-items:center;gap:8px;justify-content:space-between}
dialog.px .px-head{flex-shrink:0;padding:10px calc(var(--px-pad) - 5px) 10px var(--px-pad);border-bottom:1px solid var(--stroke)}
dialog.px h2 {min-width:0;padding:0;color:var(--text);letter-spacing:-.02em;
  font-size:clamp(18px,5vw,23px);line-height:1.16;flex:1;margin:0;font-weight:650;outline:none}
dialog.px button.px-icon {width:44px;padding:0;flex:none;background:var(--subtle);color:var(--muted);border-radius:50%}
dialog.px .px-main{padding:16px var(--px-pad);min-height:0;flex:1 1 auto;overflow:auto;overscroll-behavior:contain}
dialog.px .px-state{padding:5px 14px 12px;background:var(--subtle);border-radius:var(--px-radius)}
dialog.px .px-state .px-icon{color:var(--accent);background:none}
dialog.px .px-state button[data-px=off]{margin-bottom:-7px}
dialog.px .px-state strong{font-weight:600;display:flex;gap:9px;align-items:center;font-size:.98rem}
dialog.px .px-state strong:before{content:"";width:8px;height:8px;border-radius:50%;background:var(--muted);flex:none}
dialog.px [data-working] strong:before{background:var(--success)}
dialog.px [data-error] strong:before{background:var(--warning)}
dialog.px .px-state .px-alert{margin-top:5px}
dialog.px fieldset{margin:0;padding:0;min-inline-size:0;border:none}
dialog.px :is(legend,label){display:block;font-weight:550;margin:0;padding:0;color:var(--text);font-size:.96rem;line-height:1.35}
dialog.px fieldset:is(.px-method,.px-services),dialog.px div.px-managed,dialog.px .px-numbers{margin:18px 0 0}
dialog.px .px-options,dialog.px .px-numbers{display:flex;gap:7px;align-items:stretch}
dialog.px .px-options{margin:8px 0}
dialog.px :is(.px-options,.px-numbers) label{min-width:0;flex:1;position:relative}
dialog.px .px-options label{cursor:pointer;display:flex;align-items:stretch}
dialog.px .px-options input{position:absolute;inset:0;width:100%;height:100%;opacity:0;cursor:pointer}
dialog.px .px-options span{
  width:100%;border-radius:var(--px-radius);background:var(--subtle);
  min-height:44px;display:flex;align-items:center;justify-content:center;font-size:.92rem;
  color:var(--muted);box-shadow:inset 0 0 0 1px var(--stroke);padding:0 2px;text-align:center
}
dialog.px .px-options input:checked + span{background:var(--primary);color:var(--primary-ink);box-shadow:none}
dialog.px .px-services input:checked + span:before{
  content:"";width:9px;height:5px;border-bottom:2px solid;border-left:2px solid;transform:translateY(-1px) rotate(-45deg);margin-right:7px;flex:none
}
dialog.px input:is([type=text],[type=password]){
  width:100%;padding:11px 12px;line-height:1.34;font-size:16px;
  margin-top:7px;font-weight:400;color:var(--text);
  background:var(--subtle);border:1px solid var(--border);border-radius:var(--px-radius)
}
dialog.px #px-private{margin:7px 0 0}
dialog.px .px-wipe{display:flex;gap:10px;align-items:center;cursor:pointer;min-height:44px;
  margin:6px 0 0;color:var(--muted);font-size:.91rem;font-weight:400}
dialog.px .px-wipe input{width:20px;height:20px;flex:none;accent-color:var(--primary)}
dialog.px .px-foot{padding:12px var(--px-pad) 16px;border-top:1px solid var(--stroke);flex-shrink:0;max-height:40vh;max-height:40dvh;overflow:auto}
dialog.px .px-actions{display:flex;align-items:stretch;gap:8px}
dialog.px .px-actions button{background:var(--subtle);flex:1;padding:9px 7px;font-size:.92rem;font-weight:600}
dialog.px .px-actions .px-go{background:var(--primary);color:var(--primary-ink);flex-grow:1.55}
@media (max-width:385px){
  dialog.px .px-options{gap:4px}
  dialog.px .px-options span{font-size:.82rem}
  dialog.px .px-actions button{font-size:.875rem}
  dialog.px .px-services input:checked + span:before{margin-right:4px;width:7px;height:4px}
}
@media (max-width:350px){
  dialog.px .px-services input:checked + span:before{display:none}
}
@media (max-height:460px){
  dialog.px :is(.px-head,.px-foot){padding-block:5px}
  dialog.px {width:min(642px,calc(100% - 24px))}
  dialog.px .px-main{padding-block:10px}
  dialog.px .px-actions button{padding-block:4px}
}
@media (max-height:335px){
  dialog.px .px-shell{display:block;overflow:auto;overscroll-behavior:contain}
  dialog.px .px-main{overflow:visible}
  dialog.px .px-foot{max-height:none;overflow:visible}
}
@media(prefers-reduced-motion:no-preference) {
  dialog.px[open]{animation:px-arrive .18s cubic-bezier(.16,.84,.42,1)}
  @keyframes px-arrive {from{opacity:0;transform:translateY(7px)}}
}
</style>"##;
