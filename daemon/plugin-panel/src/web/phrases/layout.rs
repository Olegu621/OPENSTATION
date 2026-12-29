//! Fixed markup. Phrases and station responses are set as text or values only.
pub const CARD: &str = r##"
<div class="pq-compact">
  <button class="pq-open" type="button" data-do="open" aria-haspopup="dialog">
    <svg aria-hidden="true" width="26" height="26" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" viewBox="0 0 24 24"><path d="M7 18H6a3 3 0 0 1-3-3V6a3 3 0 0 1 3-3h12a3 3 0 0 1 3 3v9a3 3 0 0 1-3 3h-5l-5 4v-4"/><path d="M7 10v1m3-4v7m4-6v5m3-3v1"/></svg>
    <span><strong>Быстрые фразы</strong><small class="pq-count"></small></span>
  </button>
  <button type="button" class="pq-switch" role="switch" aria-label="Быстрые фразы" data-do="power"><span></span></button>
</div>
<p class="pq-desc"></p>
<button type="button" class="pq-setup" data-do="open" aria-haspopup="dialog">Настроить фразы <svg aria-hidden="true" width="17" height="17" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" viewBox="0 0 24 24"><path d="m9 6 6 6-6 6"/></svg></button>
<div class="pq-message" role="status"></div>"##;

pub const DIALOG: &str = r##"
<div class="pq-shell">
<div class="pq-head">
    <button class="pq-icon" type="button" data-do="back" aria-label="К списку фраз" hidden><svg aria-hidden="true" width="24" height="24" viewBox="0 0 24 24"><path d="M19 12H5m6-6-6 6 6 6"/></svg></button>
    <h2 id="pq-title" tabindex="-1">Быстрые фразы</h2>
    <button class="pq-icon" data-do="close" type="button" aria-label="Закрыть"><svg aria-hidden="true" width="22" height="22" viewBox="0 0 24 24"><path d="m6 6 12 12M6 18 18 6"/></svg></button>
</div>
<div class="pq-main"></div>
<div class="pq-foot"><div class="pq-message" role="status"></div>
<button type="button" class="pq-reload" data-do="reload" hidden>Загрузить со станции</button>
<div class="pq-actions"></div>
</div></div>"##;

pub const LIST: &str = r##"
<div class="pq-master">
<div><strong>Без имени ассистента</strong><small class="pq-state"></small></div>
<button type="button" class="pq-switch" role="switch" aria-label="Быстрые фразы" data-do="power"><span></span></button>
</div>
<p class="pq-intro"></p>
<label class="pq-filter" hidden>
<svg aria-hidden="true" width="20" height="20" viewBox="0 0 24 24"><circle cx="10.5" cy="10.5" r="6.8"/><path d="m16 16 5 5"/></svg>
<input type="search" autocapitalize="off" autocomplete="off" aria-label="Найти фразу или действие" placeholder="Найти фразу или действие">
</label>
<div class="pq-rows"></div>
<p class="pq-empty" hidden></p>
<button class="pq-reset" data-do="reset" type="button">Вернуть стандартные фразы</button>"##;
pub const ADD: &str =
    r##"<button type="button" class="pq-fill" data-do="add">Добавить фразу</button>"##;
pub const ROW: &str = r##"
<button type="button" class="pq-label" data-do="edit">
<span class="pq-words"></span>
<small></small>
</button>
<button type="button" class="pq-switch" role="switch" data-do="toggle"><span></span></button>"##;
pub const EDIT: &str = r##"
<form class="pq-form" id="pq-form" novalidate>
<label for="pq-say">Что вы скажете</label>
<input id="pq-say" type="text" maxlength="96" placeholder="Например, приглуши звук" autocomplete="off" autocapitalize="sentences">
<small>Без имени ассистента. Используйте от двух до шести слов, числа пишите словами.</small>
<label for="pq-action">Что сделает станция</label>
<div class="pq-choice"><select id="pq-action"></select><svg aria-hidden="true" width="18" height="18" viewBox="0 0 18 18"><path d="m4 7 5 5 5-5"/></svg></div>
<div class="pq-argument" hidden>
<label for="pq-arg"></label>
<input id="pq-arg" type="text" inputmode="numeric" maxlength="3" autocomplete="off">
<small></small>
</div>
<label class="pq-check"><input type="checkbox" id="pq-playing">Только во время музыки</label>
<small class="pq-context"></small>
<label class="pq-check"><input type="checkbox" id="pq-enabled">Использовать эту фразу</label>
<small class="pq-muted" hidden>Чтобы фраза работала, включите «Быстрые фразы».</small>
</form>"##;

pub const SAVE: &str = r##"<button type="button" class="pq-delete" data-do="remove">Удалить</button>
<button type="submit" form="pq-form" class="pq-fill" data-do="save">Сохранить</button>"##;
pub const DECIDE: &str = r##"<button type="button" data-do="cancel" class="pq-alt">Отмена</button>
<button type="button" data-do="confirm" class="pq-fill"></button>"##;

pub const STYLE: &str = r##"<style>
#instantVoiceMount:empty {display:none}
:is(dialog.pq,.pq-card) [hidden]{display:none!important}
#instantVoiceMount .pq-card,dialog.pq{
  --pq-inset:clamp(14px,4vw,24px);
  --pq-round:16px;
  color:var(--text);font:inherit;text-align:left;overflow-wrap:anywhere;box-sizing:border-box
}
#instantVoiceMount .pq-card {display:block;min-width:0;margin:6px 0 16px;padding:13px 16px 9px;
  background:var(--subtle);border:1px solid var(--stroke);border-radius:var(--round)}
:is(.pq-card,dialog.pq) :is(button,input,select){font:inherit;min-width:0;box-sizing:border-box;margin:0}
:is(.pq-card,dialog.pq) button {
  display:inline-flex;align-items:center;justify-content:center;min-height:44px;
  cursor:pointer;text-align:center;line-height:1.26;
  border:none;box-shadow:none;background:none;color:inherit;padding:0 10px;
  -webkit-tap-highlight-color:transparent;touch-action:manipulation;white-space:normal
}
:is(.pq-card,dialog.pq) button:focus-visible {outline:2px solid var(--accent);outline-offset:-2px;border-radius:var(--round)}
:is(.pq-card,dialog.pq) button:disabled{opacity:.55;cursor:default}
:is(.pq-card,dialog.pq) small{display:block;color:var(--muted);font-size:.84rem;line-height:1.35;font-weight:400}
.pq-card .pq-compact,dialog.pq .pq-row {display:flex;align-items:center;gap:12px}
.pq-card button.pq-open {flex:1;display:flex;gap:12px;justify-content:start;padding:0;text-align:left}
.pq-card .pq-open svg {color:var(--accent);flex:none}
.pq-open strong{font-size:1.02rem;display:block;margin-bottom:3px}
.pq-card .pq-desc,dialog.pq .pq-intro,dialog.pq .pq-empty {
  font-size:.897rem;line-height:1.48;font-weight:400;margin:9px 0 0;color:var(--muted)
}
.pq-card .pq-setup,dialog.pq .pq-reset,dialog.pq .pq-reload {
  color:var(--accent);gap:5px;font-weight:600;font-size:.925rem;padding:0
}
:is(.pq-card,dialog.pq) button.pq-switch {flex:none;background:none;width:48px;height:46px;padding:0}
:is(.pq-card,dialog.pq) .pq-switch span{width:44px;height:25px;padding:3px;box-sizing:border-box;
  background:var(--border);border-radius:16px;box-shadow:inset 0 0 0 1px var(--stroke)}
:is(.pq-card,dialog.pq) .pq-switch span:before{display:block;content:"";background:white;border-radius:50%;
  height:19px;width:19px;box-shadow:0 1px 3px #0005}
:is(.pq-card,dialog.pq) .pq-switch[aria-checked=true] span{background:#138354}
:is(.pq-card,dialog.pq) .pq-switch[aria-checked=true] span:before{transform:translateX(19px)}
:is(.pq-card,dialog.pq) .pq-message{margin:0 0 8px;line-height:1.38;color:var(--success);font-size:.9rem}
:is(.pq-card,dialog.pq) .pq-message:empty {display:none}
:is(.pq-card,dialog.pq) .pq-message[data-error],dialog.pq [data-blocked] small {color:var(--warning)}
dialog.pq{
  width:min(520px,calc(100% - 24px));padding:0;
  position:fixed;inset:0;margin:auto;max-height:calc(100vh - 28px);overflow:hidden;
  max-height:calc(100dvh - 28px);
  border:1px solid var(--border);background:var(--card);border-radius:var(--pq-round);
  box-shadow:0 18px 80px #0005;z-index:30000;color-scheme:dark
}
dialog.pq:not([open]){display:none}
html[data-osm-theme=light] dialog.pq{color-scheme:light}
dialog.pq::backdrop{background:rgba(4,8,15,.70)}
body:has(dialog.pq[open]){overflow:hidden}
dialog.pq .pq-shell{display:flex;flex-direction:column;max-height:min(730px,calc(100vh - 32px));max-height:min(730px,calc(100dvh - 32px))}
dialog.pq .pq-head {display:flex;align-items:center;gap:8px;flex-shrink:0;
  padding:12px calc(var(--pq-inset) - 8px) 10px var(--pq-inset);border-bottom:1px solid var(--stroke)}
dialog.pq h2 {min-width:0;padding:0;color:var(--text);letter-spacing:-.02em;
  font-size:clamp(18px,5.25vw,23px);line-height:1.16;flex:1;margin:0;font-weight:650;outline:none}
dialog.pq .pq-icon{border-radius:50%;width:44px;height:44px;background:var(--subtle);color:var(--muted);padding:0;flex:none}
dialog.pq svg{flex:none;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round;stroke:currentColor;fill:none}
dialog.pq .pq-icon[data-do=back]{margin-left:-9px;color:var(--text);background:none}
dialog.pq .pq-main {min-height:0;flex:1 1 auto;padding:16px var(--pq-inset);overflow:auto;overscroll-behavior:contain}
dialog.pq .pq-intro{margin:0 0 14px}
dialog.pq .pq-master{display:flex;align-items:center;justify-content:space-between;gap:12px;margin:0 0 13px;padding:8px 12px;border-radius:var(--round);background:var(--subtle)}
dialog.pq .pq-master strong{display:block;font-weight:600;line-height:1.28;margin-bottom:3px}
dialog.pq .pq-master small{font-size:.84rem}
dialog.pq .pq-choice{position:relative}
dialog.pq .pq-choice select{appearance:none;-webkit-appearance:none;padding-right:36px;text-overflow:ellipsis}
dialog.pq .pq-choice svg{position:absolute;right:13px;top:50%;transform:translateY(-50%);pointer-events:none;color:var(--muted)}
dialog.pq .pq-question{margin:0;line-height:1.5}
dialog.pq .pq-check input:disabled {cursor:default}
dialog.pq .pq-filter {display:flex;position:relative;align-items:center;color:var(--muted);margin:0 0 7px}
dialog.pq .pq-filter svg{position:absolute;left:12px}
dialog.pq :is(input:not([type=checkbox]),select) {
  display:block;width:100%;padding:11px 12px;line-height:1.32;min-height:46px;
  background:var(--field);color:var(--text);border:1px solid var(--border);
  border-radius:var(--round);box-shadow:none;font-size:max(16px,1rem)
}
dialog.pq .pq-filter input[type=search] {padding-left:40px}
dialog.pq input::placeholder {color:var(--faint)}
dialog.pq :is(input,select):focus-visible{outline:2px solid var(--accent);outline-offset:-2px}
dialog.pq .pq-row {min-height:68px;border-bottom:1px solid var(--stroke);gap:9px}
dialog.pq .pq-row .pq-label{display:block;text-align:left;flex:1;padding:13px 4px 13px 0}
dialog.pq .pq-row small{margin-top:5px}
dialog.pq .pq-words{font-size:1.02rem;line-height:1.22;font-weight:580;display:block}
dialog.pq .pq-words:first-letter{text-transform:uppercase}
dialog.pq [data-muted] .pq-words{color:var(--muted)}
dialog.pq .pq-reset{color:var(--muted);font-weight:500;min-height:46px;margin:6px 0 -7px}
dialog.pq .pq-empty{margin:20px 0}
dialog.pq .pq-form label{display:block;margin:20px 0 7px;font-size:.95rem;font-weight:550;line-height:1.3}
dialog.pq .pq-form>label:first-child{margin-top:2px}
dialog.pq .pq-form .pq-check{display:flex;align-items:center;gap:12px;margin:0;padding:5px 0;min-height:45px}
dialog.pq .pq-check input{flex:none;width:21px;height:21px;accent-color:var(--accent);cursor:pointer}
dialog.pq .pq-form small{margin:7px 0 13px}
dialog.pq .pq-form .pq-check + small{margin:0 0 6px}
dialog.pq .pq-check:first-of-type,dialog.pq .pq-argument + .pq-check{margin-top:16px;border-top:1px solid var(--stroke);padding-top:10px}
dialog.pq .pq-foot{flex-shrink:0;padding:14px var(--pq-inset) 17px;border-top:1px solid var(--stroke)}
dialog.pq .pq-actions{display:flex;gap:10px}
dialog.pq .pq-actions button {border-radius:var(--round);padding:10px 14px;font-weight:600;min-height:46px}
dialog.pq .pq-actions .pq-fill{flex:1;background:var(--primary);color:var(--primary-ink)}
dialog.pq .pq-actions .pq-alt{flex:1;background:var(--raised)}
dialog.pq .pq-actions .pq-delete{color:var(--negative)}
@media(hover:hover) {
  dialog.pq .pq-label:hover .pq-words,.pq-card .pq-open:hover strong {color:var(--accent)}
  dialog.pq .pq-actions button:hover,.pq-card .pq-setup:hover,dialog.pq .pq-icon:hover {opacity:.85}
}
@media(max-width:365px) {
  dialog.pq .pq-actions button{font-size:.93rem;padding:9px}
  dialog.pq .pq-head{gap:4px;padding-block:8px}
  #instantVoiceMount .pq-card {padding:10px 12px 7px}
  .pq-card .pq-compact,.pq-card button.pq-open {gap:7px}
  .pq-card .pq-open svg {display:none}
}
@media(max-height:520px) {
  dialog.pq .pq-head {padding-block:3px}
  dialog.pq .pq-foot {padding-block:7px}
  dialog.pq .pq-main {padding-block:10px}
  dialog.pq .pq-message{max-height:23vh;overflow:auto;margin-bottom:3px}
}
@media(prefers-reduced-motion:no-preference) {
  :is(.pq-card,dialog.pq) .pq-switch span {transition:background .16s}
  :is(.pq-card,dialog.pq) .pq-switch span:before {transition:transform .19s cubic-bezier(.2,.8,.25,1)}
  dialog.pq[open] {animation:pq-in .18s ease-out}
  @keyframes pq-in {from {opacity:0;transform:translateY(8px)}}
}
</style>"##;
