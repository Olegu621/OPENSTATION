pub(super) const HEADER: &str = r#"
<style>
.persona-studio .station-voice {
  padding:0;gap:0;display:block; background:none;border:0;min-width:0; margin-top:12px;
}
.station-voice .os-summary {
  display:flex; flex-wrap:wrap; align-items:center; justify-content:space-between;
  line-height:1.35; gap:8px 18px; padding:14px 16px; border-radius:14px;
  background:rgba(var(--accent-rgb),.095); color:var(--text); overflow-wrap:anywhere;
}
.station-voice .os-summary>div {min-width:0;display:grid;gap:3px}
.station-voice .os-character {font-weight:650;font-size:1.05rem}
.station-voice .os-voice {color:var(--muted);font-size:.84rem}
.station-voice .os-call {display:flex;align-items:center;gap:8px;font-size:.94rem;font-weight:550}
.station-voice .os-call svg {color:var(--accent);width:20px;height:20px;flex-shrink:0}
.station-voice .os-manner {display:block;padding:18px 2px 6px;min-width:0;color:var(--text)}
.station-voice .os-heading,.station-voice .os-confirm {
  display:flex;flex-wrap:wrap;gap:4px 12px;align-items:center;justify-content:space-between;
}
.station-voice .os-heading strong {font-weight:600;font-size:1rem}
.station-voice .os-confirm {min-height:1.55rem;font-size:.8rem;color:var(--muted);justify-content:flex-start}
.station-voice .os-confirm [hidden]{display:none!important}
.station-voice .os-clear,.station-voice .os-retry,.station-voice .os-discard {
  border:none;box-shadow:none;background:var(--raised);font-size:.86rem;
  color:var(--text);min-height:40px;padding:.4rem .8rem;border-radius:10px;
}
.station-voice button:focus-visible,.station-voice .os-track:focus-within {
  outline:2px solid var(--accent);outline-offset:3px;
}
.station-voice .os-levels {
  display:grid;grid-template-columns:repeat(auto-fit,minmax(min(204px,100%),1fr));
  gap:4px 26px; padding-top:12px;
}
.station-voice .os-level {display:grid;grid-template-columns:1fr auto;align-items:center;min-width:0;
  gap:0 6px;font-size:.9rem;line-height:1.32}
.station-voice .os-label {overflow-wrap:anywhere;}
.station-voice output {text-align:right;color:var(--muted);font-variant-numeric:tabular-nums;font-size:.84rem}
.station-voice .os-track {display:flex;align-items:center;min-height:44px;grid-column:1/-1;
  cursor:grab;border-radius:8px;touch-action:pan-y pinch-zoom}
.station-voice .os-track:active{cursor:grabbing}
.persona-studio .station-voice .os-track input[type=range] {
  --volume-thumb:20px; min-width:0;max-width:none;appearance:none;-webkit-appearance:none;
  width:100%;height:28px;min-height:0;padding:0; margin:0;outline:none;border:none;box-shadow:none;
  background:linear-gradient(to right,var(--accent) var(--level),transparent var(--level)) center / calc(100% - var(--volume-thumb)) 5px no-repeat,
             linear-gradient(rgba(145,156,177,.35),rgba(145,156,177,.35)) center / calc(100% - var(--volume-thumb)) 5px no-repeat;
}
.station-voice .os-track input[type=range]::-webkit-slider-thumb{
  -webkit-appearance:none;height:20px;width:20px;border-radius:50%;background:var(--text);
  box-shadow:0 1px 5px rgba(0,0,0,.18);transform:none;
}
.station-voice .os-track input[type=range]::-moz-range-thumb{
  height:20px;width:20px;border:0;border-radius:50%;background:var(--text);
}
.persona-studio .persona-pause {flex-wrap:wrap}
.persona-studio .persona-pause .seg{min-width:42px;min-height:40px}
@media (max-width:540px){
  .station-voice .os-summary {padding:12px;gap:10px}
  .station-voice .os-call{width:100%;font-size:.89rem}
  .station-voice .os-manner{padding-top:12px}
  .persona-studio .persona-pause>span{width:100%}
}
.os-studio {container-type:inline-size}
.os-studio .pl-card-head {flex-wrap:nowrap;align-items:center;gap:8px}
.os-studio .pl-card-id {align-items:center;gap:10px;overflow-wrap:anywhere}
.os-studio .pl-card-head .pl-ico {
  color:var(--accent);border:0;background:rgba(var(--accent-rgb),.1);
  box-shadow:none;flex:none;width:40px;height:40px;display:grid;place-items:center
}
.os-studio .pl-card-head svg {width:27px;height:27px}
.os-studio .pl-switch:focus-within {outline:2px solid var(--accent);outline-offset:3px;border-radius:20px}
.os-studio .os-summary {
  display:grid;grid-template-columns: minmax(0,1fr) auto;gap:8px 18px;font-size:1rem;
}
.os-studio .os-summary .persona-toggle {
  grid-column:1/-1;min-height:40px;cursor:pointer;border-top:1px solid var(--border);
  padding-top:8px;line-height:1.32
}
.os-studio .persona-toggle input[type=checkbox]{width:18px;height:18px;margin:0 3px 0 0;flex-shrink:0;accent-color:var(--accent)}
.os-studio .persona-grid {
  display:grid;grid-template-columns:repeat(auto-fit,minmax(min(224px,100%),1fr));
  gap:10px;margin:8px 0;
}
.os-studio .persona-chip {
  display:grid;grid-template-columns:48px minmax(0,1fr);grid-template-rows:auto auto 1fr auto;
  gap:2px 10px;align-items:center;overflow-wrap:anywhere;min-width:0;
  background:var(--field);border-color:transparent;padding:12px;
}
.os-studio .persona-chip.active {
  border-color:var(--accent);box-shadow:none;background:rgba(var(--accent-rgb),.07)
}
.os-studio .persona-chip .persona-ico{
  width:48px;height:48px;grid-row:1/4;display:grid;place-items:center;
  overflow:hidden;margin:0;line-height:1;background:transparent;font-size:26px;
  border-radius:0;text-align:center
}
.os-studio .persona-ico svg{width:48px;height:48px;display:block}
.os-studio .persona-name{font-size:.96rem;line-height:1.25}
.os-studio .persona-sub{min-height:0;font-size:.81rem}
.os-studio .persona-meta{font-size:.75rem;align-self:start;color:var(--muted)}
.os-studio .persona-actions {
  grid-column:1/-1;margin-top:8px;display:flex;flex-wrap:wrap;gap:6px;min-width:0;
}
.os-studio .persona-actions button {
  display:grid;place-items:center;min-height:40px;min-width:40px;border-radius:10px;
  background:var(--raised);border:0;padding:0 7px;color:var(--text);font-size:.85rem
}
.os-studio .persona-actions button svg{width:19px;height:19px}
.os-studio .persona-actions button.js-p-select {flex:1 0 auto;white-space:nowrap;overflow-wrap:normal}
.os-studio .persona-actions:has(.js-p-del) button:not(.js-p-select){flex:1 1 40px}
.os-studio .persona-actions button.js-p-select:disabled {
  color:var(--accent);opacity:1;background:rgba(var(--accent-rgb),.09);
}
.os-studio .persona-toolbar .hint {margin:0}
.os-studio .persona-toggles {
  min-width:0;border:0;background:var(--field);padding:12px 14px;gap:8px 22px;
}
.os-studio .persona-toggle {font-size:.88rem;min-height:36px;color:var(--text)}
.os-studio .persona-pause {width:100%;margin:0;gap:6px;font-size:.9rem}
.os-studio .persona-pause .seg{flex:1;padding:2px 7px;font-size:.84rem;text-align:center}
.os-studio .persona-pause>span{width:100%;margin-bottom:4px}
.os-studio .os-levels{grid-template-columns:minmax(0,1fr);gap:8px 22px}
@container (min-width:424px) {
  .os-studio .os-levels{grid-template-columns:repeat(2,minmax(0,1fr))}
  .os-studio .os-level:last-child {grid-column:span 2}
}
@container (min-width:614px) {
  .os-studio .os-levels{grid-template-columns:repeat(6,minmax(0,1fr))}
  .os-studio .os-level:nth-child(n){grid-column:span 2}
  .os-studio .os-level:nth-child(n+4){grid-column:span 3}
  .os-studio .persona-pause>span{width:auto;margin:0 14px 0 0}
  .os-studio .persona-pause .seg{flex:0 1 74px}
}
@container (min-width:935px) {
  .os-studio .os-levels{grid-template-columns:repeat(5,minmax(0,1fr))}
  .os-studio .os-level:nth-child(n){grid-column:span 1}
}
@container (max-width:525px) {
  .os-studio .os-summary {grid-template-columns:minmax(0,1fr);gap:8px}
  .os-studio .persona-toolbar button,.os-studio .persona-toolbar .hint {width:100%}
  .os-studio .persona-toggles{padding:10px 12px}
  .os-studio .persona-toggle {width:100%}
  .os-studio .persona-toolbar .hint {text-align:center}
  .os-studio .persona-chip button{min-height:44px;min-width:44px}
}
@container (max-width:270px) {
  .os-studio .pl-card-head .pl-ico{display:none}
  .os-studio .persona-pause .seg {min-width:55px}
}
@media (max-width:650px) {
  .os-studio .os-summary{display:flex;flex-wrap:wrap}
  .os-studio .os-summary .persona-toggle{width:100%}
}
.os-studio .os-wake-result,.os-studio .os-pref-result{display:block;color:var(--muted);font-size:.84rem;margin-top:8px;line-height:1.35}
.os-studio :is(.os-wake-result,.os-pref-result):empty{display:none}
.os-studio .persona-grid .js-p-new {
  display:flex;align-items:center;justify-content:center;flex-direction:column;gap:6px;min-height:110px;
  padding:12px;background:none;border:1px dashed var(--border);border-radius:14px;color:var(--accent);
}
.os-studio .persona-grid .js-p-new:before{content:"+";font-size:1.85rem;line-height:1;margin:0;font-weight:400}
.os-studio .persona-grid .js-p-new:hover{border-color:var(--accent)}
.os-studio .persona-grid .js-p-new:focus-visible {outline:2px solid var(--accent)}
.os-studio .persona-toolbar{justify-content:space-between}
.os-studio .os-confirm:has(.os-retry:not([hidden])){padding:8px 0}
.os-studio .os-confirm .os-retry {background:var(--accent);color:var(--bg)}
@container (max-width:525px) {
  .os-studio .persona-grid .js-p-new{min-height:52px;flex-direction:row;gap:12px}
}
</style>
<div class="os-summary">
  <div><strong class="os-character"></strong><span class="os-voice"></span></div>
  <span class="os-call">
    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.25" stroke-linecap="round" aria-hidden="true">
      <path d="M3 10v4m4.5-8v12M12 3v18m4.5-13v8M21 10v4"/>
    </svg>
    <span class="os-trigger"></span>
  </span>
</div>
<div class="os-wake-result" role="status"></div>"#;

pub(super) const DIALS: &str = r#"
<div class="os-heading">
  <strong>Характер Макса</strong>
  <button type="button" class="os-clear" aria-label="Сбросить характер Макса">Сбросить</button>
</div>
<div class="os-levels"></div>
<div class="os-confirm">
  <span class="os-feedback" role="status" aria-live="polite">Изменения применятся в следующем диалоге</span>
  <button type="button" class="os-retry" hidden>Повторить</button>
  <button type="button" class="os-discard" hidden>Сверить со станцией</button>
</div>"#;

pub(super) const ROW: &str = r#"
<span class="os-label"></span><output aria-hidden="true"></output>
<div class="os-track"><input type="range" min="0" max="100" step="1"></div>"#;
