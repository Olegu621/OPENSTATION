(function () {
  'use strict';
  if (window.__osmEnhancementsActive) return;
  window.__osmEnhancementsActive = true;
  const mobile = window.__OPENSTATION_MOBILE__ = {
    version: '__OPENSTATION_MOBILE_VERSION__',
    platform: 'android',
    bluetoothBridge: true
  };
  const $ = id => document.getElementById(id);
  const nav = document.querySelector('.bottom-nav');
  document.addEventListener("click", event => {
    if (event.isTrusted && event.target.closest('#btnMusicPlayPause, #btnMusicWave, [data-mini="play"], #btnMusicSearch')) {
      window.OpenStationNative?.offerPlayerControls?.();
    }
  });
  const panel = document.querySelector('.content');
  if (!nav || !panel) return;

  // The same layout, theme and accessible buttons serve both the browser and app.
  window.__osmApplyStationProfile = meta => {
    if (!meta) return;
    mobile.stationPlatform = meta.platform;
    mobile.stationEdition = meta.edition;
    mobile.stationIsBeta = !!meta.isBeta;
    const label = document.querySelector('.station-label');
    const network = $('panelNetworkStatus');
    const help = $('dashboardWifi');
    if (label) {
      const status = $('dashDevice');
      if (status) {
        status.dataset.connection = meta.lan ? 'По сети' : 'Bluetooth';
        if (status.dataset.status === 'online') status.textContent = status.dataset.connection;
      }
      if (meta.edition) label.textContent = meta.edition;
    }
    if (network) network.textContent = meta.wifiConnected
        ? 'Станция подключена к Wi-Fi. Здесь можно выбрать другую сеть.'
        : 'Выберите сеть, к которой подключится станция.';
    if (help) help.hidden = !!(meta.wifiConnected || meta.lan || meta.platform === 'midi');
    const wizardWifi = $('wizWifiSetup');
    if (wizardWifi) wizardWifi.hidden = meta.platform === 'midi';
  };

  window.__osmCloseTopLayer = () => {
    if ($('osFirstRun')) return $('osFirstRun').dispatchEvent(new Event('openstation:setup-back'));
    const dialog = document.querySelector('dialog[open]');
    if (dialog) { dialog.close(); return true; }
    if ($('wizardModal')?.getClientRects().length) {
      const previous = $('btnWizPrev');
      const goBack = previous && !previous.hidden && previous.getClientRects().length > 0 &&
          getComputedStyle(previous).visibility !== 'hidden';
      (goBack ? previous : $('btnWizClose'))?.click();
      return true;
    }
    const menu = $('quickMenu');
    if (menu?.open) { menu.open = false; return true; }
    if (document.activeElement?.matches('input,textarea,[contenteditable=true]')) {
      document.activeElement.blur();
      return true;
    }
    return false;
  };
  window.__osmOpenTab = name => {
    const button = Array.from(nav.querySelectorAll('[data-tab]')).find(el => el.dataset.tab === name);
    if (!button) return false;
    button.click();
    return true;
  };
  window.__osmOpenSearch = () => { $('findSettings')?.click(); };

  // Swiping a blank area changes sections. Never steal the touchpad, sliders,
  // media scrubber, scrollable content, or Android's back gesture.
  let start;
  panel.addEventListener('touchstart', event => {
    start = null;
    if (event.touches.length !== 1 || event.target.closest(
      'button,a,label,input,select,textarea,summary,iframe,canvas,[contenteditable],.remote-console,.seg-group,.player,.mini-player,.eq-sliders-row'
    )) return;
    for (let node = event.target; node && node !== panel; node = node.parentElement) {
      if (node.scrollWidth > node.clientWidth + 2 && /scroll|auto/.test(getComputedStyle(node).overflowX)) return;
    }
    const touch = event.touches[0];
    if (touch.clientX < 28 || touch.clientX > innerWidth - 28) return;
    start = {x:touch.clientX, y:touch.clientY, time:Date.now()};
  }, {passive:true});
  panel.addEventListener('touchcancel', () => { start = null; }, {passive:true});
  panel.addEventListener('touchend', event => {
    const from = start;
    start = null;
    if (!from || !event.changedTouches.length || Date.now() - from.time > 700) return;
    const touch = event.changedTouches[0];
    const distance = touch.clientX - from.x;
    if (Math.abs(distance) < 85 || Math.abs(distance) < Math.abs(touch.clientY - from.y) * 2) return;
    const tabs = Array.from(nav.querySelectorAll('.tab'));
    const index = tabs.findIndex(t => t.classList.contains('active'));
    if (index >= 0) tabs[index + (distance < 0 ? 1 : -1)]?.click();
  }, {passive:true});
})();
