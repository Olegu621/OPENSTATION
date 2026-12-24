(function () {
  try {
    if (window.__osmEnhancementsActive) return;
    window.__osmEnhancementsActive = true;

    window.__OPENSTATION_MOBILE__ = {
      version: '__OPENSTATION_MOBILE_VERSION__',
      platform: 'android',
      bluetoothBridge: true,
      variant: 'mobile-1.1.0'
    };

    if (!document.getElementById('osm-mobile-style')) {
      var style = document.createElement('style');
      style.id = 'osm-mobile-style';
      style.textContent = `
        html,body{overscroll-behavior-y:contain;overflow-x:clip!important;max-width:100%}
        #musicLoginCard[hidden],#tmTimerFields[hidden]{display:none!important}
        .appbar{flex-wrap:nowrap!important;min-width:0}
        .glass-content--inline{min-width:0!important;width:100%!important}
        .player{min-width:0!important;max-width:100%!important;overflow:hidden!important}
        .player__thumb,.player__legend{min-width:0!important;max-width:100%!important}
        .player__thumb{flex:1 1 0!important;justify-content:flex-start!important;overflow:hidden!important}
        .player__legend{flex:1 1 0!important;overflow:hidden!important}
        .player__img{flex:0 0 auto}
        .player__controls{flex:0 0 auto!important}
        #playerTrackTitle,#playerTrackArtist,.mini-title,.mini-artist,.player__legend__title,.player__legend__sub-title,.dash-meta>strong,.dash-meta>span{display:block!important;width:auto!important;max-width:100%!important;min-width:0!important;white-space:nowrap!important;overflow-x:auto!important;overflow-y:hidden!important;text-overflow:clip!important;overflow-wrap:normal!important;word-break:normal!important;scrollbar-width:none;-ms-overflow-style:none;-webkit-overflow-scrolling:touch}
        #playerTrackTitle::-webkit-scrollbar,#playerTrackArtist::-webkit-scrollbar,.mini-title::-webkit-scrollbar,.mini-artist::-webkit-scrollbar,.player__legend__title::-webkit-scrollbar,.player__legend__sub-title::-webkit-scrollbar,.dash-meta>strong::-webkit-scrollbar,.dash-meta>span::-webkit-scrollbar{display:none}
        .quick-menu .badges{flex-wrap:wrap!important;overflow-x:visible!important;touch-action:auto!important;scroll-snap-type:none!important;padding-bottom:0!important}
        /* Plugins: every plugin card spans the full content width like cards on other tabs. */
        #tab-plugins{padding-inline:0!important;padding-left:0!important;padding-right:0!important;width:100%!important;max-width:100%!important;box-sizing:border-box!important}
        #tab-plugins .pl-root-mount,
        #tab-plugins .pl-grid,
        #plCustomGrid{display:flex!important;flex-direction:column!important;grid-template-columns:none!important;width:100%!important;max-width:none!important;align-items:stretch!important;gap:14px!important}
        #tab-plugins .pl-root-mount>.pl-card,
        #tab-plugins .pl-grid>.pl-card,
        #plCustomGrid>.pl-card,
        #plCustomGrid>.persona-studio{width:100%!important;max-width:none!important;min-width:0!important;box-sizing:border-box!important}
        #tab-plugins .pl-hero{width:100%!important;max-width:none!important;box-sizing:border-box!important}
        #tab-plugins .pl-card:not(.enabled)>:not(.pl-card-head):not(.pl-desc){display:none!important}
        #tab-plugins .pl-card:not(.enabled){gap:10px!important}
        .osm-quickbar{display:none}
        @media (max-width:760px){
          input,select,textarea{font-size:16px!important}
          .appbar{flex-wrap:wrap!important;row-gap:0!important;align-items:center;overflow:visible!important;will-change:transform}
          .appbar.osm-header-hidden{pointer-events:none!important}
          .appbar>.osm-quickbar{display:flex!important;order:10;flex:0 0 100%;width:100%;max-width:100%;box-sizing:border-box;flex-wrap:nowrap;gap:6px;overflow-x:auto;overflow-y:hidden;overscroll-behavior-x:contain;overscroll-behavior-y:none;touch-action:pan-x;-webkit-overflow-scrolling:touch;scrollbar-width:none;-ms-overflow-style:none;padding:1px 0 2px;scroll-snap-type:x proximity;max-height:44px;margin-top:8px;opacity:1;transform:translateY(0);transition:max-height .32s cubic-bezier(.22,1,.36,1),margin-top .32s cubic-bezier(.22,1,.36,1),padding-top .3s ease,padding-bottom .3s ease,opacity .2s ease,transform .32s cubic-bezier(.22,1,.36,1);will-change:max-height,transform,opacity}
          .appbar:not(.osm-quickbar-open)>.osm-quickbar{max-height:0!important;margin-top:0!important;padding-top:0!important;padding-bottom:0!important;opacity:0!important;transform:translateY(-100%)!important;pointer-events:none!important}
          .osm-quickbar::-webkit-scrollbar{display:none}
          .osm-quickbar button{flex:0 0 auto;display:inline-flex;align-items:center;justify-content:center;gap:6px;height:34px;padding:0 11px;border:1px solid rgba(255,255,255,.12);border-radius:999px;background:rgba(255,255,255,.07);color:var(--text);font:500 12.5px/1 var(--font);white-space:nowrap;cursor:pointer;scroll-snap-align:center;box-sizing:border-box}
          .osm-quickbar button svg{width:16px;height:16px;flex:none;display:block}
          .osm-quickbar button.active{color:var(--accent);background:var(--accent-soft);border-color:rgba(var(--accent-rgb),.45)}
          .osm-quickbar button:disabled{opacity:.45}
          nav.bottom-nav{
            display:block!important;position:fixed!important;left:0!important;right:0!important;bottom:0!important;
            width:100%!important;max-width:100%!important;height:calc(88px + env(safe-area-inset-bottom))!important;
            margin:0!important;padding:0!important;background:transparent!important;border:0!important;
            overflow:visible!important;z-index:35!important;box-sizing:border-box!important;
            touch-action:none;user-select:none;-webkit-user-select:none;
          }
          nav.bottom-nav .osm-dock-bg{position:absolute;inset:0;width:100%;height:100%;z-index:0;pointer-events:none;overflow:visible;display:block}
          nav.bottom-nav .tab{
            position:absolute!important;left:50%!important;top:auto!important;
            bottom:calc(8px + env(safe-area-inset-bottom))!important;
            width:76px!important;min-width:0!important;max-width:76px!important;height:auto!important;
            margin:0!important;padding:0!important;border:0!important;background:transparent!important;
            display:flex!important;flex-direction:column!important;align-items:center!important;justify-content:flex-end!important;
            gap:2px!important;flex:none!important;overflow:visible!important;clip-path:none!important;
            font:500 10px/1.15 var(--font)!important;color:var(--muted)!important;
            text-align:center!important;white-space:nowrap!important;pointer-events:auto;touch-action:none;
            will-change:transform,opacity;transform:translate3d(-50%,0,0);
          }
          nav.bottom-nav .tab>*{pointer-events:none}
          nav.bottom-nav .tab .pill{
            width:42px!important;height:42px!important;min-width:42px!important;min-height:42px!important;flex:0 0 42px!important;
            border-radius:50%!important;display:flex!important;align-items:center!important;justify-content:center!important;
            background:rgba(255,255,255,.07)!important;border:1px solid rgba(255,255,255,.10)!important;
            color:var(--muted)!important;overflow:visible!important;clip-path:none!important;contain:none!important;
            transform:scale(var(--osm-s,.92));transform-origin:50% 100%;will-change:transform;
          }
          nav.bottom-nav .tab .pill svg,nav.bottom-nav .tab .pill img,nav.bottom-nav .tab .pill .ico{
            width:22px!important;height:22px!important;max-width:22px!important;max-height:22px!important;
            display:block!important;object-fit:contain!important;overflow:visible!important;flex:none!important;
          }
          nav.bottom-nav .tab>span:last-child{
            display:block!important;max-width:74px!important;overflow:hidden!important;text-overflow:ellipsis!important;
            white-space:nowrap!important;font-size:10px!important;line-height:1.15!important;text-align:center!important;
            color:inherit!important;
          }
          nav.bottom-nav .tab.active{color:var(--text)!important;font-weight:700!important}
          nav.bottom-nav .tab.active .pill{
            color:var(--accent)!important;background:rgba(var(--accent-rgb,168,85,247),.24)!important;
            border-color:rgba(var(--accent-rgb,168,85,247),.52)!important;
            box-shadow:0 6px 22px rgba(var(--accent-rgb,168,85,247),.28),inset 0 0 0 1px rgba(255,255,255,.06)!important;
          }
          nav.bottom-nav #dashMore{display:none!important}
          .mini-bottom{max-width:calc(100vw - 20px);box-sizing:border-box;overflow:hidden;bottom:calc(100px + env(safe-area-inset-bottom))!important}
          .mini-bottom .mini-meta{min-width:0!important;flex:1 1 0!important;overflow:hidden!important}
          .mini-bottom .mini-ctrls{flex:0 0 auto!important}
          .player__legend{min-width:0!important;flex:1 1 0!important}
          .player__legend__title,.player__legend__sub-title{overflow-wrap:anywhere;word-break:break-word}
        }
        @media (max-width:420px){
          .player{gap:10px}
          .player__img{width:4.2rem;height:4.2rem}
          .player__legend__title{font-size:1rem}
          .player__legend__sub-title{font-size:.82rem}
          .player__controls{gap:8px}
          .player__controls__play{width:46px;height:46px}
          .player__btn{padding:8px}
          .mini-bottom{left:6px;right:6px;max-width:calc(100vw - 12px);padding:0 6px 0 8px;gap:8px}
          .mini-bottom .mini-cover{width:36px;height:36px}
          .mini-bottom .mini-ctrls .icon-btn{width:30px;height:30px}
          .mini-bottom .mini-play{width:36px;height:36px}
          .mini-bottom .mini-title{font-size:.8rem}
          .mini-bottom .mini-artist{font-size:.68rem}
        }
        @media (max-width:360px){
          .player{gap:8px}
          .player__thumb{gap:.6rem}
          .player__img{width:3.6rem;height:3.6rem}
          .player__legend__title{font-size:.95rem}
          .player__legend__sub-title{font-size:.78rem}
          .player__controls{gap:4px}
          .mini-bottom{left:4px;right:4px;max-width:calc(100vw - 8px);padding:0 5px 0 7px;gap:6px}
          .mini-bottom .mini-cover{width:32px;height:32px}
          .mini-bottom .mini-ctrls .icon-btn{width:28px;height:28px}
          .mini-bottom .mini-play{width:34px;height:34px}
          .mini-bottom .mini-title{font-size:.76rem}
          .mini-bottom .mini-artist{font-size:.64rem}
        }
        @media (max-width:640px){
          /* The station turns .player into a column here. Keep the
             thumb at its natural height and the controls fixed. */
          .player__thumb{flex:0 0 auto!important;width:100%!important;height:auto!important}
          .player__controls{flex:0 0 auto!important;width:100%!important}
          .player__legend{flex:1 1 0!important;min-width:0!important}
        }

        /* Light theme: all components inherit the station CSS variables;
           these overrides cover the few hard-coded dark colours. */
        html[data-osm-theme="light"]{
          color-scheme:light;
          --bg:#f4f6fb;
          --card:rgba(255,255,255,.82);
          --surface:rgba(255,255,255,.82);
          --surface-2:rgba(15,23,42,.045);
          --border:rgba(15,23,42,.12);
          --line:rgba(15,23,42,.10);
          --text:#0f172a;
          --muted:#475569;
          --faint:#64748b;
          --accent-ink:#ffffff;
          --accent-soft:rgba(var(--accent-rgb,168,85,247),.12);
          --lg-bg-color:rgba(255,255,255,.68);
          --lg-highlight:rgba(255,255,255,.90);
          --lg-text:#0f172a;
          --lg-hover-glow:rgba(var(--accent-rgb,168,85,247),.22);
        }
        html[data-osm-theme="light"] body{
          background:
            radial-gradient(ellipse 80% 55% at 10% 0%, rgba(var(--accent-rgb,168,85,247),.10) 0%, transparent 62%),
            radial-gradient(ellipse 70% 50% at 95% 100%, rgba(168,85,247,.08) 0%, transparent 62%),
            linear-gradient(165deg,#f8fafc 0%,#eef2f9 55%,#f5f7fc 100%)!important;
          color:var(--text)!important;
        }
        html[data-osm-theme="light"] .appbar{
          background:rgba(255,255,255,.82)!important;
          border-bottom-color:rgba(15,23,42,.10)!important;
          backdrop-filter:blur(22px)!important;-webkit-backdrop-filter:blur(22px)!important;
        }
        html[data-osm-theme="light"] .card,
        html[data-osm-theme="light"] .panel,
        html[data-osm-theme="light"] .device,
        html[data-osm-theme="light"] .sensor,
        html[data-osm-theme="light"] .pl-card,
        html[data-osm-theme="light"] .pl-hero,
        html[data-osm-theme="light"] .timer-item,
        html[data-osm-theme="light"] .mini-player,
        html[data-osm-theme="light"] .mini-bottom,
        html[data-osm-theme="light"] .dialog-box,
        html[data-osm-theme="light"] .app-tile,
        html[data-osm-theme="light"] .wizard-modal,
        html[data-osm-theme="light"] .quick-menu,
        html[data-osm-theme="light"] dialog,
        html[data-osm-theme="light"] .misc-rev-card{
          background:var(--card)!important;
          color:var(--text)!important;
          border-color:var(--border)!important;
        }
        html[data-osm-theme="light"] .mini-bottom,
        html[data-osm-theme="light"] .mini-player{
          box-shadow:0 10px 28px rgba(15,23,42,.14)!important;
        }
        html[data-osm-theme="light"] input,
        html[data-osm-theme="light"] select,
        html[data-osm-theme="light"] textarea{
          background:rgba(255,255,255,.78)!important;
          color:var(--text)!important;
          border-color:var(--border)!important;
        }
        html[data-osm-theme="light"] input::placeholder,
        html[data-osm-theme="light"] textarea::placeholder{color:#94a3b8!important}
        html[data-osm-theme="light"] .hint,
        html[data-osm-theme="light"] .sub,
        html[data-osm-theme="light"] .small-lbl,
        html[data-osm-theme="light"] .mini-artist,
        html[data-osm-theme="light"] .pl-meta,
        html[data-osm-theme="light"] .pl-desc{color:var(--muted)!important}
        html[data-osm-theme="light"] h1,
        html[data-osm-theme="light"] h2,
        html[data-osm-theme="light"] h3,
        html[data-osm-theme="light"] h4,
        html[data-osm-theme="light"] .page-title,
        html[data-osm-theme="light"] .pl-name,
        html[data-osm-theme="light"] .device .d-name{color:var(--text)!important}
        html[data-osm-theme="light"] .btn:not(.btn-accent):not(.btn-danger):not(.btn-primary),
        html[data-osm-theme="light"] .icon-btn,
        html[data-osm-theme="light"] .badge,
        html[data-osm-theme="light"] .seg{
          background:rgba(15,23,42,.045)!important;
          color:var(--text)!important;
          border-color:var(--border)!important;
        }
        html[data-osm-theme="light"] .seg button{color:var(--muted)!important}
        html[data-osm-theme="light"] .seg button.active{
          color:var(--accent)!important;
          background:rgba(var(--accent-rgb,168,85,247),.14)!important;
        }
        html[data-osm-theme="light"] .osm-quickbar button{
          background:rgba(15,23,42,.05)!important;
          border-color:rgba(15,23,42,.12)!important;
          color:#334155!important;
        }
        html[data-osm-theme="light"] .osm-quickbar button.active{
          color:var(--accent)!important;
          background:rgba(var(--accent-rgb,168,85,247),.12)!important;
          border-color:rgba(var(--accent-rgb,168,85,247),.40)!important;
        }
        html[data-osm-theme="light"] nav.bottom-nav .tab .pill{
          background:rgba(15,23,42,.055)!important;
          border-color:rgba(15,23,42,.10)!important;
          color:var(--muted)!important;
        }
        html[data-osm-theme="light"] nav.bottom-nav .tab.active .pill{
          color:var(--accent)!important;
          background:rgba(var(--accent-rgb,168,85,247),.16)!important;
          border-color:rgba(var(--accent-rgb,168,85,247),.46)!important;
          box-shadow:0 6px 22px rgba(var(--accent-rgb,168,85,247),.18),inset 0 0 0 1px rgba(255,255,255,.55)!important;
        }
        html[data-osm-theme="light"] .glass-overlay{background:rgba(255,255,255,.68)!important}
        html[data-osm-theme="light"] .pl-tag{background:rgba(15,23,42,.05)!important;border-color:var(--border)!important}
        html[data-osm-theme="light"] .toast{
          background:rgba(255,255,255,.94)!important;color:var(--text)!important;
          border-color:var(--border)!important;box-shadow:0 8px 26px rgba(15,23,42,.16)!important;
        }
      `;
      document.head.appendChild(style);
    }

    /* Variant B: top bar quick actions live in a horizontal strip. */
    var quickbarIcons = {
      volume: '<svg viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><path d="M3 9v6h4l5 4V5L7 9H3zm13.5 3A4.5 4.5 0 0 0 14 8v8a4.5 4.5 0 0 0 2.5-4z"/></svg>',
      mic: '<svg viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><path d="M12 14a3 3 0 0 0 3-3V5a3 3 0 0 0-6 0v6a3 3 0 0 0 3 3zm5-3a5 5 0 0 1-10 0H5a7 7 0 0 0 6 6.92V21h2v-3.08A7 7 0 0 0 19 11h-2z"/></svg>',
      alice: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M2 11v2m4-6v10m4-14v18m4-12v6m4-10v14m4-9v4"/></svg>',
      note: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M9 18V5l11-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="17" cy="16" r="3"/></svg>',
      search: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><circle cx="10.5" cy="10.5" r="7"/><path d="m16 16 5 5"/></svg>',
      theme: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><circle cx="12" cy="12" r="4"/><path d="M12 2v2M12 20v2M4.93 4.93l1.41 1.41M17.66 17.66l1.41 1.41M2 12h2M20 12h2M6.34 17.66l-1.41 1.41M19.07 4.93l-1.41 1.41"/></svg>'
    };

    var OSM_THEME_KEY = 'osm_theme';
    function osmCurrentTheme() {
      return document.documentElement.getAttribute('data-osm-theme') === 'light' ? 'light' : 'dark';
    }
    function osmStoredTheme() {
      try {
        var t = localStorage.getItem(OSM_THEME_KEY);
        if (t === 'light' || t === 'dark') return t;
      } catch (e) {}
      return 'dark';
    }
    function osmThemeButtons() {
      var btns = document.querySelectorAll('.osm-qbtn[data-osm-source="__theme__"]');
      var light = osmCurrentTheme() === 'light';
      for (var i = 0; i < btns.length; i++) {
        var b = btns[i];
        b.classList.toggle('active', light);
        b.setAttribute('aria-pressed', light ? 'true' : 'false');
        b.setAttribute('aria-label', light ? 'Включить тёмную тему' : 'Включить светлую тему');
        b.title = light ? 'Тёмная тема' : 'Светлая тема';
      }
    }
    function osmApplyTheme(theme, persist) {
      var t = theme === 'light' ? 'light' : 'dark';
      document.documentElement.setAttribute('data-osm-theme', t);
      try { document.documentElement.style.colorScheme = t; } catch (e) {}
      var meta = document.querySelector('meta[name="theme-color"]');
      if (!meta) {
        meta = document.createElement('meta');
        meta.setAttribute('name', 'theme-color');
        document.head.appendChild(meta);
      }
      meta.setAttribute('content', t === 'light' ? '#f4f6fb' : '#070b14');
      try {
        if (window.OpenStationNative && typeof window.OpenStationNative.setTheme === 'function') {
          window.OpenStationNative.setTheme(t);
        }
      } catch (e) {}
      if (persist !== false) {
        try { localStorage.setItem(OSM_THEME_KEY, t); } catch (e) {}
      }
      var nav = document.querySelector('.bottom-nav');
      if (nav && nav.__osmRing) {
        osmDrawDock(nav);
        osmRingApply(nav);
      }
      if (window.__OPENSTATION_MOBILE__) window.__OPENSTATION_MOBILE__.theme = t;
      osmThemeButtons();
      return t;
    }
    function osmToggleTheme() {
      return osmApplyTheme(osmCurrentTheme() === 'light' ? 'dark' : 'light', true);
    }
    window.__osmSetTheme = function (theme) { return osmApplyTheme(theme, true); };
    window.__osmToggleTheme = osmToggleTheme;

    function syncQuickbar() {
      var bar = document.getElementById('osm-quickbar');
      if (!bar) return;
      var buttons = bar.querySelectorAll('.osm-qbtn');
      for (var i = 0; i < buttons.length; i++) {
        var btn = buttons[i];
        var source = btn.getAttribute('data-osm-source');
        if (source === '__theme__') {
          btn.disabled = false;
          btn.classList.toggle('active', osmCurrentTheme() === 'light');
          continue;
        }
        var src = document.getElementById(source);
        if (!src) {
          btn.disabled = true;
          continue;
        }
        btn.disabled = !!src.disabled;
        var active = src.classList.contains('active') || src.getAttribute('aria-pressed') === 'true';
        btn.classList.toggle('active', active);
      }
      osmThemeButtons();
    }
    window.__osmSyncQuickbar = syncQuickbar;

    /* Dynamic top strip: hidden by default, revealed by scrolling the bottom
       ring dock, and tucked back under the header after 3 seconds. */
    var osmQuickbarHideTimer = 0;
    var osmQuickbarInteracting = false;
    function osmScheduleQuickbarHide() {
      if (osmQuickbarInteracting) return;
      if (osmQuickbarHideTimer) clearTimeout(osmQuickbarHideTimer);
      osmQuickbarHideTimer = setTimeout(osmHideQuickbar, 3000);
    }
    function osmHideQuickbar() {
      var appbar = document.querySelector('.appbar');
      if (appbar) appbar.classList.remove('osm-quickbar-open');
      if (osmQuickbarHideTimer) {
        clearTimeout(osmQuickbarHideTimer);
        osmQuickbarHideTimer = 0;
      }
      osmQuickbarInteracting = false;
    }
    function osmPageScrollY() {
      var y = window.scrollY || window.pageYOffset ||
        document.documentElement.scrollTop || document.body.scrollTop || 0;
      var content = document.querySelector('.content');
      if (content && content.scrollTop > y) y = content.scrollTop;
      return y;
    }
    function osmIsPageAtTop() {
      return osmPageScrollY() <= 0;
    }
    window.__osmRevealQuickbar = function () {
      if (window.innerWidth > 760) return;
      if (!osmIsPageAtTop()) return;
      var appbar = document.querySelector('.appbar');
      if (!appbar || appbar.classList.contains('osm-header-hidden')) return;
      appbar.classList.add('osm-quickbar-open');
      if (!osmQuickbarInteracting) osmScheduleQuickbarHide();
    };
    window.__osmHideQuickbar = osmHideQuickbar;
    function osmBindQuickbarInteraction(bar) {
      if (!bar || bar.__osmQbInteraction) return;
      bar.__osmQbInteraction = true;
      var startInteraction = function () {
        osmQuickbarInteracting = true;
        if (osmQuickbarHideTimer) {
          clearTimeout(osmQuickbarHideTimer);
          osmQuickbarHideTimer = 0;
        }
      };
      var endInteraction = function () {
        if (!osmQuickbarInteracting) return;
        osmQuickbarInteracting = false;
        var appbar = document.querySelector('.appbar');
        if (appbar && appbar.classList.contains('osm-quickbar-open')) {
          osmScheduleQuickbarHide();
        }
      };
      bar.addEventListener('pointerdown', startInteraction, {passive: true});
      bar.addEventListener('touchstart', startInteraction, {passive: true});
      window.addEventListener('pointerup', endInteraction, {passive: true});
      window.addEventListener('pointercancel', endInteraction, {passive: true});
      window.addEventListener('touchend', endInteraction, {passive: true});
      window.addEventListener('touchcancel', endInteraction, {passive: true});
      bar.addEventListener('scroll', function () {
        if (!osmQuickbarInteracting) osmScheduleQuickbarHide();
      }, {passive: true});
      bar.addEventListener('click', function () {
        if (!osmQuickbarInteracting) osmScheduleQuickbarHide();
      });
    }

    function ensureQuickbar() {
      var appbar = document.querySelector('.appbar');
      if (!appbar || document.getElementById('osm-quickbar')) return;
      var bar = document.createElement('div');
      bar.id = 'osm-quickbar';
      bar.className = 'osm-quickbar';
      bar.setAttribute('role', 'toolbar');
      bar.setAttribute('aria-label', 'Быстрые действия');
      var items = [
        { src: '__theme__', label: 'Тема', icon: quickbarIcons.theme },
        { src: 'badgeVol', label: 'Громкость', icon: quickbarIcons.volume },
        { src: 'btnQuickMute', label: 'Микрофон', icon: quickbarIcons.mic },
        { src: 'btnQuickAlice', label: 'Алиса', icon: quickbarIcons.alice },
        { src: 'btnQuickMusic', label: 'Моя волна', icon: quickbarIcons.note },
        { src: 'findSettings', label: 'Найти', icon: quickbarIcons.search }
      ];
      for (var i = 0; i < items.length; i++) {
        (function (item) {
          var b = document.createElement('button');
          b.type = 'button';
          b.className = 'osm-qbtn';
          b.setAttribute('data-osm-source', item.src);
          b.innerHTML = item.icon + '<span>' + item.label + '</span>';
          b.addEventListener('click', function () {
            if (item.src === '__theme__') {
              osmToggleTheme();
              syncQuickbar();
              return;
            }
            var src = document.getElementById(item.src);
            if (src && !src.disabled) src.click();
            syncQuickbar();
          });
          bar.appendChild(b);
        })(items[i]);
      }
      appbar.appendChild(bar);
      osmBindQuickbarInteraction(bar);
      osmThemeButtons();
      syncQuickbar();
    }

    /* Bottom ring dock: convex bar, circular scrolling logos and centre zoom. */
    var OSM_DOCK_NS = 'http://www.w3.org/2000/svg';

    function osmMod(v, m) {
      v = v % m;
      if (v < 0) v += m;
      return v;
    }

    function osmWrapped(v, half) {
      var x = osmMod(v, half * 2);
      if (x > half) x -= half * 2;
      return x;
    }

    function osmRingDelta(from, to, len) {
      var d = osmMod(to - from, len);
      if (d > len / 2) d -= len;
      return d;
    }

    function osmResetScrollX() {
      try {
        if (window.scrollX) window.scrollTo(0, window.scrollY);
      } catch (e) {}
    }

    function osmDockSvg(nav) {
      var svg = nav.querySelector('.osm-dock-bg');
      if (!svg) {
        svg = document.createElementNS(OSM_DOCK_NS, 'svg');
        svg.setAttribute('class', 'osm-dock-bg');
        svg.setAttribute('aria-hidden', 'true');
        nav.insertBefore(svg, nav.firstChild);
      }
      return svg;
    }

    function osmDrawDock(nav) {
      var svg = osmDockSvg(nav);
      if (!svg) return;
      var w = nav.clientWidth || window.innerWidth || 360;
      var h = nav.clientHeight || 78;
      var cx = w / 2;
      var top = 1;
      var base = Math.min(24, Math.max(18, h * 0.23));
      var half = Math.min(86, Math.max(64, w * 0.22));
      var c1 = half * 0.55;
      var c2 = half * 0.30;
      var p = 'M0 ' + base.toFixed(1) +
        ' L ' + (cx - half).toFixed(1) + ' ' + base.toFixed(1) +
        ' C ' + (cx - c1).toFixed(1) + ' ' + base.toFixed(1) + ', ' +
                (cx - c2).toFixed(1) + ' ' + top.toFixed(1) + ', ' + cx.toFixed(1) + ' ' + top.toFixed(1) +
        ' C ' + (cx + c2).toFixed(1) + ' ' + top.toFixed(1) + ', ' +
                (cx + c1).toFixed(1) + ' ' + base.toFixed(1) + ', ' + (cx + half).toFixed(1) + ' ' + base.toFixed(1) +
        ' L ' + w.toFixed(1) + ' ' + base.toFixed(1) +
        ' L ' + w.toFixed(1) + ' ' + h.toFixed(1) +
        ' L 0 ' + h.toFixed(1) + ' Z';
      var light = document.documentElement.getAttribute('data-osm-theme') === 'light';
      var fillTop = light ? '#ffffff' : '#0d1424';
      var fillBottom = light ? '#eef2f9' : '#070b14';
      var fillA = light ? '.96' : '.96';
      var fillB = light ? '.98' : '.98';
      var stroke = light ? 'rgba(15,23,42,.14)' : 'rgba(255,255,255,.10)';
      var html = '<defs><linearGradient id="osmDockFill" x1="0" y1="0" x2="0" y2="1">' +
        '<stop offset="0" stop-color="' + fillTop + '" stop-opacity="' + fillA + '"/>' +
        '<stop offset="1" stop-color="' + fillBottom + '" stop-opacity="' + fillB + '"/>' +
        '</linearGradient></defs>' +
        '<path d="' + p + '" fill="url(#osmDockFill)" stroke="' + stroke + '" stroke-width="1"/>';
      svg.setAttribute('viewBox', '0 0 ' + w.toFixed(1) + ' ' + h.toFixed(1));
      svg.innerHTML = html;
    }

    function osmRingTabs(nav) {
      var out = [];
      var nodes = nav.querySelectorAll('.tab');
      for (var i = 0; i < nodes.length; i++) {
        var n = nodes[i];
        if (n.id === 'dashMore') {
          n.style.display = 'none';
          continue;
        }
        out.push(n);
      }
      return out;
    }

    function osmRingApply(nav) {
      var st = nav.__osmRing;
      if (!st || !st.tabs.length) return;
      var tabs = st.tabs;
      var w = nav.clientWidth || window.innerWidth || 360;
      if (st.navW !== w) {
        st.navW = w;
        st.spacing = Math.max(66, (w + 160) / tabs.length);
        st.ring = st.spacing * tabs.length;
        osmDrawDock(nav);
      }
      var half = st.ring / 2;
      var viewHalf = w / 2;
      for (var i = 0; i < tabs.length; i++) {
        var tab = tabs[i];
        var raw = osmWrapped(i * st.spacing - st.offset, half);
        var abs = Math.abs(raw);
        if (abs > viewHalf + 84) {
          tab.style.visibility = 'hidden';
          tab.style.pointerEvents = 'none';
          continue;
        }
        tab.style.visibility = 'visible';
        tab.style.pointerEvents = 'auto';
        var p = Math.max(0, 1 - abs / (st.spacing * 1.32));
        p = p * p * (3 - 2 * p);
        var scale = 0.92 + 0.36 * p;
        var y = (1 - p) * 2.0;
        var edge = Math.min(1, abs / (viewHalf + 24));
        var opacity = Math.max(0.42, 1 - edge * 0.46);
        tab.style.transform = 'translate3d(calc(-50% + ' + raw.toFixed(2) + 'px), ' + y.toFixed(2) + 'px, 0)';
        tab.style.opacity = opacity.toFixed(3);
        tab.style.zIndex = String(10 + Math.round(p * 30));
        tab.style.setProperty('--osm-s', scale.toFixed(3));
      }
    }

    function osmRingActiveIndex(nav) {
      var st = nav.__osmRing;
      if (!st) return -1;
      for (var i = 0; i < st.tabs.length; i++) {
        if (st.tabs[i].classList.contains('active')) return i;
      }
      return -1;
    }

    function osmRingCancelAnim(nav) {
      var st = nav.__osmRing;
      if (st && st.anim) {
        try { cancelAnimationFrame(st.anim); } catch (e) {}
        st.anim = 0;
      }
    }

    function osmRingAnimateTo(nav, target, ms) {
      var st = nav.__osmRing;
      if (!st) return;
      osmRingCancelAnim(nav);
      var from = st.offset;
      var delta = osmRingDelta(from, target, st.ring);
      if (Math.abs(delta) < 0.5) {
        st.offset = target;
        osmRingApply(nav);
        return;
      }
      var t0 = 0;
      var dur = ms || 320;
      var step = function (ts) {
        if (!t0) t0 = ts;
        var k = Math.min(1, (ts - t0) / dur);
        var e = 1 - Math.pow(1 - k, 3);
        st.offset = from + delta * e;
        osmRingApply(nav);
        if (k < 1) {
          st.anim = requestAnimationFrame(step);
        } else {
          st.anim = 0;
          st.offset = from + delta;
          osmRingApply(nav);
        }
      };
      st.anim = requestAnimationFrame(step);
    }

    function osmRingFocusActive(nav, instant) {
      var st = nav.__osmRing;
      if (!st || st.dragging) return;
      var idx = osmRingActiveIndex(nav);
      if (idx < 0) return;
      var target = idx * st.spacing;
      if (instant || !st.navW) {
        osmRingCancelAnim(nav);
        st.offset = target;
        osmRingApply(nav);
        return;
      }
      osmRingAnimateTo(nav, target, 340);
    }

    function ensureNav() {
      var nav = document.querySelector('.bottom-nav');
      if (!nav) return;
      var st = nav.__osmRing;
      if (!st || !st.bound) {
        st = nav.__osmRing = {
          bound: true, tabs: osmRingTabs(nav), spacing: 66, ring: 66, navW: 0,
          offset: 0, anim: 0, dragging: false, pointerId: null,
          startX: 0, startOffset: 0, moved: false, suppressClick: false
        };
        nav.style.touchAction = 'none';

        nav.addEventListener('pointerdown', function (e) {
          if (e.isPrimary === false) return;
          if (e.pointerType === 'mouse' && e.button !== 0) return;
          osmRingCancelAnim(nav);
          st.pointerId = e.pointerId;
          st.startX = e.clientX;
          st.startOffset = st.offset;
          st.moved = false;
          st.dragging = false;
        }, { passive: true });

        window.addEventListener('pointermove', function (e) {
          if (st.pointerId === null || st.pointerId !== e.pointerId) return;
          var dx = e.clientX - st.startX;
          if (!st.moved && Math.abs(dx) > 6) {
            st.moved = true;
            st.dragging = true;
            if (window.__osmRevealQuickbar) window.__osmRevealQuickbar();
          }
          if (!st.dragging) return;
          try { e.preventDefault(); } catch (e2) {}
          st.offset = st.startOffset - dx;
          osmRingApply(nav);
          if (window.__osmRevealQuickbar) window.__osmRevealQuickbar();
        }, { passive: false });

        var finishDrag = function (e) {
          if (st.pointerId === null) return;
          if (e && e.pointerId !== undefined && st.pointerId !== e.pointerId) return;
          st.pointerId = null;
          var wasMoved = st.moved;
          st.dragging = false;
          st.moved = false;
          if (!wasMoved) return;
          try { e.preventDefault(); } catch (e2) {}
          st.suppressClick = true;
          var tabs = st.tabs;
          var n = Math.max(1, tabs.length);
          var idx = Math.round(st.offset / st.spacing) % n;
          if (idx < 0) idx += n;
          osmRingAnimateTo(nav, idx * st.spacing, 260);
          setTimeout(function () {
            st.suppressClick = false;
            if (tabs[idx] && !tabs[idx].classList.contains('active')) {
              try { tabs[idx].click(); } catch (e3) {}
            }
            osmResetScrollX();
          }, 60);
        };

        window.addEventListener('pointerup', finishDrag, { passive: false });
        window.addEventListener('pointercancel', finishDrag, { passive: false });
        nav.addEventListener('click', function (e) {
          if (st.suppressClick) {
            e.preventDefault();
            e.stopPropagation();
            return;
          }
          osmResetScrollX();
        }, true);

        try {
          new MutationObserver(function () {
            osmRingFocusActive(nav, false);
            osmResetScrollX();
          }).observe(nav, {
            subtree: true,
            attributes: true,
            attributeFilter: ['class']
          });
        } catch (e) {}

        window.addEventListener('resize', function () {
          if (nav.clientWidth !== st.navW) {
            st.navW = 0;
            osmRingApply(nav);
            osmRingFocusActive(nav, true);
          }
        });
      }

      var tabs = osmRingTabs(nav);
      if (tabs.length !== st.tabs.length || (tabs.length && tabs[0] !== st.tabs[0])) {
        st.tabs = tabs;
        st.navW = 0;
      }
      if (st.navW !== (nav.clientWidth || 0)) {
        st.navW = 0;
      }
      osmRingApply(nav);
      var idx = osmRingActiveIndex(nav);
      if (idx >= 0 && !st.dragging && !st.anim) {
        var raw = osmWrapped(idx * st.spacing - st.offset, st.ring / 2);
        if (!nav.__osmRingInit) {
          nav.__osmRingInit = true;
          osmRingFocusActive(nav, true);
        } else if (Math.abs(raw) > 2) {
          osmRingFocusActive(nav, false);
        }
      }
      osmResetScrollX();
    }

    function ensureMarquee() {
      if (window.__osmMarqueeBound) return;
      window.__osmMarqueeBound = true;
      var mqSelector = '#playerTrackTitle,#playerTrackArtist,.mini-title,.mini-artist,.player__legend__title,.player__legend__sub-title,.dash-meta>strong,.dash-meta>span';
      var setupMarquee = function (el) {
        if (!el || el.__osmMarquee) return;
        el.__osmMarquee = true;
        var dir = 1;
        var pos = 0;
        var pauseUntil = 0;
        var lastTs = 0;
        var speed = 28;
        var pauseMs = 1400;
        var hold = function () {
          pauseUntil = performance.now() + 3000;
        };
        el.addEventListener('touchstart', hold, { passive: true });
        el.addEventListener('pointerdown', hold, { passive: true });
        var tick = function (ts) {
          if (!document.documentElement.contains(el)) return;
          if (document.hidden) {
            lastTs = ts;
            requestAnimationFrame(tick);
            return;
          }
          var max = el.scrollWidth - el.clientWidth;
          if (max <= 1) {
            pos = 0;
            if (el.scrollLeft !== 0) el.scrollLeft = 0;
            lastTs = ts;
            requestAnimationFrame(tick);
            return;
          }
          var current = el.scrollLeft;
          if (Math.abs(current - pos) > 2) pos = current;
          if (!lastTs) lastTs = ts;
          var dt = Math.min(80, ts - lastTs);
          lastTs = ts;
          if (ts < pauseUntil) {
            requestAnimationFrame(tick);
            return;
          }
          pos = Math.min(max, Math.max(0, pos + dir * speed * dt / 1000));
          el.scrollLeft = pos;
          if (dir > 0 && pos >= max) {
            pos = max;
            el.scrollLeft = max;
            dir = -1;
            pauseUntil = ts + pauseMs;
          } else if (dir < 0 && pos <= 0) {
            pos = 0;
            el.scrollLeft = 0;
            dir = 1;
            pauseUntil = ts + pauseMs;
          }
          requestAnimationFrame(tick);
        };
        requestAnimationFrame(tick);
      };
      var setupAll = function () {
        var list = document.querySelectorAll(mqSelector);
        for (var i = 0; i < list.length; i++) setupMarquee(list[i]);
      };
      setupAll();
      setInterval(setupAll, 3000);
    }

    function ensureSwipe() {
      if (window.__osmSwipeBound) return;
      window.__osmSwipeBound = true;
      var swipeSkip = 'input,select,textarea,button,a,label,summary,[contenteditable],.eq-sliders-row,.badges,.appbar,.osm-quickbar,.tabs,.bottom-nav,.mini-bottom,.mini-player,.player__legend__title,.player__legend__sub-title,.mini-title,.mini-artist,.dash-meta>strong,.dash-meta>span,#playerTrackTitle,#playerTrackArtist';
      var switchTab = function (dir) {
        var nodes = document.querySelectorAll('.bottom-nav .tab');
        var tabs = [];
        for (var i = 0; i < nodes.length; i++) tabs.push(nodes[i]);
        if (!tabs.length) return;
        var idx = -1;
        for (var j = 0; j < tabs.length; j++) {
          if (tabs[j].classList.contains('active')) {
            idx = j;
            break;
          }
        }
        if (idx < 0) idx = 0;
        var next = (idx + dir + tabs.length) % tabs.length;
        tabs[next].click();
        var scroller = document.querySelector('.content');
        if (scroller) scroller.scrollTop = 0;
        try {
          window.scrollTo({ top: 0, behavior: 'smooth' });
        } catch (e) {
          try { window.scrollTo(0, 0); } catch (e2) {}
        }
      };
      var bindSwipe = function () {
        var surface = document.querySelector('.content') || document.querySelector('.main');
        if (!surface || surface.__osmSwipeBound) return;
        surface.__osmSwipeBound = true;
        var sx = 0;
        var sy = 0;
        var st = 0;
        var active = false;
        surface.addEventListener('touchstart', function (event) {
          active = false;
          if (!event.touches || event.touches.length !== 1) return;
          var target = event.target;
          if (target && target.closest && target.closest(swipeSkip)) return;
          var touch = event.touches[0];
          sx = touch.clientX;
          sy = touch.clientY;
          st = Date.now();
          active = true;
        }, { passive: true });
        surface.addEventListener('touchend', function (event) {
          if (!active) return;
          active = false;
          if (!event.changedTouches || !event.changedTouches.length) return;
          if (Date.now() - st > 900) return;
          var touch = event.changedTouches[0];
          var dx = touch.clientX - sx;
          var dy = touch.clientY - sy;
          if (Math.abs(dx) < 64) return;
          if (Math.abs(dx) < Math.abs(dy) * 1.4) return;
          switchTab(dx < 0 ? 1 : -1);
        }, { passive: true });
      };
      bindSwipe();
      setInterval(bindSwipe, 2500);
    }

    function ensureHeaderAutoHide() {
      if (window.__osmHeaderAutoHideBound) return;
      window.__osmHeaderAutoHideBound = true;
      var ticking = false;
      var headerWasScrolled = false;
      var update = function () {
        ticking = false;
        var appbar = document.querySelector('.appbar');
        if (!appbar) return;
        if (window.innerWidth > 760) {
          appbar.style.transform = '';
          appbar.style.pointerEvents = '';
          appbar.classList.remove('osm-header-hidden');
          headerWasScrolled = false;
          return;
        }
        var y = osmPageScrollY();
        var height = appbar.offsetHeight || 64;
        if (y > 0) {
          var shift = Math.min(y, height);
          appbar.style.transform = 'translate3d(0,' + (-shift).toFixed(2) + 'px,0)';
          if (!headerWasScrolled) {
            headerWasScrolled = true;
            osmHideQuickbar();
          }
          if (shift >= height - 0.5) {
            appbar.classList.add('osm-header-hidden');
            appbar.style.pointerEvents = 'none';
          } else {
            appbar.classList.remove('osm-header-hidden');
            appbar.style.pointerEvents = '';
          }
        } else {
          headerWasScrolled = false;
          appbar.style.transform = '';
          appbar.style.pointerEvents = '';
          appbar.classList.remove('osm-header-hidden');
        }
      };
      var onScroll = function () {
        if (ticking) return;
        ticking = true;
        requestAnimationFrame(update);
      };
      window.addEventListener('scroll', onScroll, {passive: true});
      document.addEventListener('scroll', function (event) {
        var target = event.target;
        if (target && target.classList && target.classList.contains('content')) onScroll();
      }, {passive: true, capture: true});
      window.addEventListener('resize', function () { requestAnimationFrame(update); });
      update();
    }

    /* Plugins: collapse disabled cards to header + description + enable switch. */
    var osmPluginDescById = null;
    var osmPluginDescByName = null;
    var osmPluginDescLoading = false;
    var osmPluginObserverBound = false;
    function osmProcessPluginCards() {
      var root = document.getElementById('tab-plugins');
      if (!root) return;
      var cards = root.querySelectorAll('.pl-card');
      for (var i = 0; i < cards.length; i++) {
        var card = cards[i];
        if (card.querySelector('.pl-desc')) continue;
        var desc = '';
        var id = card.getAttribute('data-plugin-id') || '';
        if (id && osmPluginDescById && osmPluginDescById[id]) desc = osmPluginDescById[id];
        if (!desc && osmPluginDescByName) {
          var nameEl = card.querySelector('.pl-name');
          if (nameEl) {
            desc = osmPluginDescByName[String(nameEl.textContent || '').trim().toLowerCase()] || '';
          }
        }
        if (desc) {
          var p = document.createElement('p');
          p.className = 'pl-desc';
          p.textContent = desc;
          var head = card.querySelector('.pl-card-head');
          if (head && head.parentNode === card) head.insertAdjacentElement('afterend', p);
          else card.insertBefore(p, card.firstChild);
        }
      }
      if (!osmPluginObserverBound) {
        osmPluginObserverBound = true;
        try {
          new MutationObserver(function () { osmProcessPluginCards(); }).observe(root, {
            childList: true,
            subtree: true
          });
        } catch (e) {}
      }
    }
    function osmLoadPluginDescriptions() {
      if (osmPluginDescById || osmPluginDescLoading) return;
      osmPluginDescLoading = true;
      try {
        fetch('/api/plugins').then(function (r) {
          return r.ok ? r.json() : null;
        }).then(function (j) {
          if (!j) {
            osmPluginDescLoading = false;
            return;
          }
          var byId = {};
          var byName = {};
          var list = Array.isArray(j.plugins) ? j.plugins : (Array.isArray(j) ? j : []);
          for (var i = 0; i < list.length; i++) {
            var p = list[i];
            if (!p) continue;
            if (p.id) byId[p.id] = p.description || '';
            if (p.name) byName[String(p.name).trim().toLowerCase()] = p.description || '';
          }
          osmPluginDescById = byId;
          osmPluginDescByName = byName;
          osmProcessPluginCards();
        }).catch(function () {
          osmPluginDescLoading = false;
        });
      } catch (e) {
        osmPluginDescLoading = false;
      }
    }

    window.__osmCloseTopLayer = function () {
      var dialog = document.querySelector('dialog[open]');
      if (dialog) {
        try { dialog.close(); } catch (e) { dialog.removeAttribute('open'); }
        return true;
      }
      var quick = document.querySelector('#quickMenu[open]');
      if (quick) {
        quick.open = false;
        return true;
      }
      return document.activeElement && document.activeElement.blur && document.activeElement !== document.body
        ? (document.activeElement.blur(), false)
        : false;
    };

    window.__osmOpenTab = function (name) {
      var safe = String(name || '').replace(/[^a-z0-9_-]/gi, '');
      if (!safe) return false;
      var btn = document.querySelector('#tabNav [data-tab="' + safe + '"]') ||
        document.querySelector('.bottom-nav [data-tab="' + safe + '"]');
      if (!btn) return false;
      btn.click();
      return true;
    };

    window.__osmOpenSearch = function () {
      var btn = document.getElementById('findSettings');
      if (!btn) return false;
      btn.click();
      return true;
    };

    osmApplyTheme(osmStoredTheme(), false);
    ensureQuickbar();
    ensureNav();
    ensureMarquee();
    ensureSwipe();
    ensureHeaderAutoHide();
    osmLoadPluginDescriptions();
    osmProcessPluginCards();
    syncQuickbar();
    setInterval(function () {
      ensureQuickbar();
      ensureNav();
      syncQuickbar();
      ensureHeaderAutoHide();
      osmLoadPluginDescriptions();
      osmProcessPluginCards();
      }, 1500);
  } catch (e) {}
})();
