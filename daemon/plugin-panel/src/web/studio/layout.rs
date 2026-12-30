//! Static, first-party templates. Only fixed strings are parsed as markup.
pub(super) const BODY: &str = r##"
<div class="pv-shell">
  <header class="pv-header">
    <div><h2 id="pv-title">Петрович</h2><p>Студия эмоций · Max</p></div>
    <button type="button" class="pv-close" data-pv="close" aria-label="Закрыть" autofocus>
      <svg width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" aria-hidden="true"><path d="M5 5l14 14m0-14L5 19"/></svg>
    </button>
  </header>
  <div class="pv-main">
    <section class="pv-preview" aria-label="Предпросмотр">
      <div class="pv-stage">
        <canvas width="25" height="16" class="pv-matrix" aria-hidden="true"></canvas>
      </div>
      <div class="pv-track">
        <b id="pv-name"></b>
        <button type="button" data-pv="replay" class="pv-replay" aria-label="Повторить анимацию">
          <svg width="17" height="17" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M3 11a9 9 0 1 1 2.5 7M3 4v7h7"/></svg>
          <span>Повторить</span>
        </button>
      </div>
    </section>
    <section class="pv-pick" aria-label="Эмоции">
      <div class="pv-grid" role="group" aria-label="Выберите эмоцию для просмотра"></div>
    </section>
    <section class="pv-settings" aria-label="Параметры">
      <label>Длительность<select id="pv-ms"></select></label>
      <label>В разговоре<select id="pv-auto"><option value="manual">Только вручную</option><option value="natural">Иногда</option><option value="expressive">Чаще</option></select></label>
    </section>
  </div>
  <footer class="pv-footer">
    <p role="status" aria-live="polite" aria-atomic="true"></p>
    <button class="pv-apply" type="button" data-pv="apply">Обновить</button>
  </footer>
</div>
"##;

pub(super) const CSS: &str = r##"
dialog#pv-studio{
  width:min(940px,calc(100vw - 32px)); max-width:none; height:fit-content; max-height:94vh; max-height:94dvh;
  background:var(--bg,#11141d); border:1px solid var(--stroke,#ffffff21); border-radius:20px;
  margin:auto; padding:0; color:var(--text,#fff); font:inherit; overflow:hidden;
  box-shadow:0 20px 70px #0007; text-align:left; color-scheme:inherit
}
#pv-studio::backdrop{background:rgba(4,7,14,.68)}
#pv-studio *,#pv-studio *::before,#pv-studio *::after{box-sizing:border-box}
#pv-studio .pv-shell{display:flex;flex-direction:column;max-height:calc(94vh - 2px);max-height:calc(94dvh - 2px)}
#pv-studio :is(button,select){margin:0;font:inherit;box-shadow:none;text-transform:none;cursor:pointer;min-height:42px;width:auto;letter-spacing:normal;color:inherit;line-height:1.2}
#pv-studio :is(button,select):focus-visible{outline:3px solid var(--accent,#90d1ff);outline-offset:2px}
#pv-studio button{padding:0;display:inline-flex;justify-content:center;align-items:center;gap:7px;background:transparent;border:0;border-radius:12px;min-width:0}
#pv-studio :is(button,select):disabled{cursor:default;opacity:.56}
#pv-studio :is(h2,p){margin:0;line-height:1.35;letter-spacing:normal;text-align:left}
#pv-studio h2{color:inherit;font-size:23px;font-weight:650}
#pv-studio p{font-size:14px;color:var(--muted,#c1c7d2);text-wrap:pretty}
#pv-studio .pv-header,#pv-studio .pv-footer,#pv-studio .pv-track{
  display:flex;align-items:center;justify-content:space-between;gap:12px;flex-shrink:0
}
#pv-studio .pv-header{padding:20px 24px 15px}
#pv-studio .pv-close{width:42px;border-radius:50%;background:var(--raised,#2a3244);color:var(--text)}
#pv-studio .pv-main{
  display:grid;grid-template-columns:minmax(0, .8fr) minmax(0, 1.2fr);grid-template-rows:auto 1fr;
  align-items:start;gap:16px 24px;min-height:0;overflow:auto;overscroll-behavior:contain;
  padding:6px 24px 20px;scroll-padding:8px;scrollbar-width:thin
}
#pv-studio .pv-preview{min-width:0}
#pv-studio canvas{display:block;max-width:100%;margin:0;image-rendering:pixelated;aspect-ratio:25/16}
#pv-studio .pv-stage{
  display:grid;place-items:center;min-height:0;aspect-ratio:1.35;background:radial-gradient(ellipse at 50% 40%,#1d2434 0%,#080b12 75%);
  border-radius:16px;box-shadow:inset 0 0 0 1px #ffffff18
}
#pv-studio .pv-stage canvas{
  width:82%;height:auto;
  -webkit-mask:radial-gradient(closest-side,#000 63%,transparent 100%) 0 0/4% 6.25%;
  mask:radial-gradient(closest-side,#000 63%,transparent 100%) 0 0/4% 6.25%
}
#pv-studio .pv-track{margin-top:8px;gap:4px}
#pv-studio .pv-track b{font-size:17px;font-weight:600;overflow-wrap:anywhere}
#pv-studio .pv-replay{font-size:14px;color:var(--accent);padding:0 6px}
#pv-studio .pv-pick{grid-row:1/3;grid-column:2;min-width:0}
#pv-studio .pv-grid{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:7px}
#pv-studio .pv-tile{
  background:var(--card,#1b2030);color:var(--muted);padding:8px 2px;min-width:0;
  display:flex;flex-direction:column;justify-content:center;gap:5px;font-weight:500;
  border:1px solid var(--stroke,#ffffff1a);font-size:clamp(11px,1.3vw,13px);
  text-align:center;overflow-wrap:anywhere;line-height:1.25
}
#pv-studio .pv-tile canvas{width:56px;height:auto}
html[data-osm-theme="light"]:not(.os-new-year) #pv-studio .pv-tile canvas{filter:brightness(.13)}
#pv-studio .pv-tile[aria-pressed=true]{color:var(--accent);border-color:currentColor;background:var(--accent-soft,#90d1ff1a);box-shadow:inset 0 0 0 1px currentColor}
#pv-studio .pv-settings{display:grid;grid-template-columns:1fr 1.25fr;gap:10px;align-self:end}
#pv-studio label{display:grid;gap:7px;min-width:0;margin:0;font-size:13px;font-weight:500;color:var(--muted)}
#pv-studio select{padding:0 22px 0 10px;width:100%;min-width:0;max-width:100%;color:var(--text);border:1px solid var(--border,#454e62);border-radius:10px;background-color:var(--field,#101521);font-size:14px;text-overflow:ellipsis}
#pv-studio .pv-footer{padding:15px 24px 19px;border-top:1px solid var(--stroke,#ffffff1a)}
#pv-studio .pv-footer p{max-width:58%;overflow-wrap:anywhere}
#pv-studio .pv-footer p[data-error]{color:var(--negative,#ff968a)}
#pv-studio .pv-apply{padding:0 20px;min-height:46px;flex-shrink:0;background:var(--primary,#fff);color:var(--primary-ink,#11141d);font-size:15px;font-weight:650}
@media (hover:hover){#pv-studio :is(.pv-tile:not([aria-pressed=true]),.pv-close):hover{background:var(--raised,#2a3244);color:var(--text)}#pv-studio :is(.pv-replay,.pv-apply):hover{opacity:.86}}
@media (prefers-reduced-motion:no-preference){
  #pv-studio[open]{animation:pv-in .18s ease-out}
  #pv-studio button{transition:background-color .15s, color .15s, border-color .15s, opacity .15s}
  @keyframes pv-in {from{opacity:0;transform:translateY(7px)}}
}
@media(max-width:850px) and (min-width:721px){
  #pv-studio .pv-main{gap:12px;padding-inline:16px}
  #pv-studio .pv-settings{grid-template-columns:1fr}
  #pv-studio .pv-tile{font-size:11px}
}
@media(max-width:720px){
  dialog#pv-studio{width:calc(100vw - 16px);max-height:97vh;max-height:97dvh;border-radius:16px}
  #pv-studio .pv-shell{max-height:calc(97vh - 2px);max-height:calc(97dvh - 2px)}
  #pv-studio .pv-header{padding:12px 14px 0}
  #pv-studio h2{font-size:20px}
  #pv-studio p{font-size:13px}
  #pv-studio .pv-main{display:flex;flex-direction:column;align-items:stretch;gap:10px;padding:0 12px 12px;scroll-padding-top:146px}
  #pv-studio .pv-preview{display:flex;align-items:center;gap:12px;padding:10px 0;position:sticky;top:0;background:var(--bg,#11141d);z-index:1}
  #pv-studio .pv-stage{width:46%;max-width:183px;flex-shrink:0;aspect-ratio:1.5;border-radius:12px}
  #pv-studio .pv-track{display:block;margin:0;flex:1}
  #pv-studio .pv-track b{font-size:16px;display:block}
  #pv-studio .pv-replay{padding:0}
  #pv-studio .pv-settings{order:0;align-self:stretch}
  #pv-studio .pv-pick{order:1}
  #pv-studio .pv-grid{grid-template-columns:repeat(3,minmax(0,1fr));gap:6px}
  #pv-studio .pv-tile{font-size:clamp(11px,3vw,13px);padding:7px 1px}
  #pv-studio .pv-footer{flex-direction:column;align-items:stretch;padding:10px 12px max(12px,env(safe-area-inset-bottom));gap:8px}
  #pv-studio .pv-footer p{max-width:none;min-height:34px}
  #pv-studio .pv-apply{width:100%;min-height:44px}
}
@media(max-width:360px){#pv-studio .pv-grid{grid-template-columns:repeat(2,minmax(0,1fr))}}
@media(max-height:500px){
  #pv-studio .pv-header p{display:none}
  #pv-studio .pv-header{padding-block:3px}
  #pv-studio .pv-footer{padding-block:6px}
  #pv-studio .pv-stage{max-width:132px}
  #pv-studio .pv-preview{position:static}
  #pv-studio .pv-main{scroll-padding-top:8px}
}
@media(min-width:540px) and (max-height:500px){
  #pv-studio .pv-main{display:grid;grid-template-columns:174px minmax(0,1fr);grid-template-rows:auto 1fr;gap:6px 16px}
  #pv-studio .pv-preview{position:sticky;top:0;display:block;padding:2px 0}
  #pv-studio .pv-stage{max-width:none;width:100%;height:78px;aspect-ratio:auto}
  #pv-studio .pv-stage canvas{width:110px}
  #pv-studio .pv-track{display:flex;gap:0}
  #pv-studio .pv-replay span{display:none}
  #pv-studio .pv-replay{min-width:40px}
  #pv-studio .pv-settings{position:sticky;top:128px;grid-template-columns:1fr;align-self:start;gap:6px}
  #pv-studio .pv-settings select{min-height:34px}
  #pv-studio .pv-settings label{gap:2px}
  #pv-studio .pv-pick{grid-column:2;grid-row:1/3}
  #pv-studio .pv-grid{grid-template-columns:repeat(auto-fit,minmax(98px,1fr))}
  #pv-studio .pv-tile{font-size:11px}
  #pv-studio .pv-footer{flex-direction:row;align-items:center}
  #pv-studio .pv-apply{width:auto}
  #pv-studio .pv-footer p{min-height:0;font-size:12px}
}
@media(min-width:540px) and (max-height:380px){
  #pv-studio .pv-pick{grid-row:1}
  #pv-studio .pv-settings{grid-column:1/3;grid-template-columns:1fr 1fr;position:static}
}
"##;
