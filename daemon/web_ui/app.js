(function () {
  const $ = (id) => document.getElementById(id);
  const safeMediaUrl = (u) => {
    if (typeof u !== "string") return "";
    const t = u.trim();
    return /^(https?:\/\/|\/)/i.test(t) ? t : "";
  };
  const isPostOtaValid = (d) => {
    if (!d || d.settingsReadFailed || !d.postOtaWizardPending) return false;
    const pv = String(d.postOtaWizardVersion || "").replace(/^v/i, "").trim();
    const fv = String(d.firmwareVersion || "").replace(/^v/i, "").trim();
    return Boolean(pv && fv && pv === fv);
  };
  let state = null;
  let activeTab = "";
  let startupComplete = false;
  let ws = null;
  let wsReconnectTimer = null;
  let httpPollTimer = null;
  let wsWatchdogTimer = null;
  let lastWsMsgAt = 0;
  let saveTimer = null;
  let configPushInFlight = 0;
  const dirtySections = new Set();
  let volTimer = null;
  let volumeSending = false;
  let desiredVolume = null;
  let appliedVolume = null;
  let lastAudible = 10;
  try {
    const saved = Number(localStorage.getItem("os_last_audible"));
    if (Number.isInteger(saved) && saved > 0 && saved <= 100) lastAudible = saved;
  } catch {}
  let ampVolTimer = null;
  const ampVolTimers = {};
  let ampVolPendingUntil = 0;
  let toastTimer = null;
  let lastHistSig = "";
  let wizStep = 1;
  let replacingRemote = false;
  let jumpedToReview = false;
  let wizReturnFocus = null;
  let loginInWizard = false;
  let wizPopulatedOnce = false;
  let wizAnimRaf = null;
  let otaPendingRestart = false;
  let otaRequest = false;
  let bootanimBusy = false;
  let wifiAdbBusy = false;
  let isMidi = false;
  let isOne = false;

  function editionName() {
    if (state?.edition) return state.edition;
    return isMidi ? "OpenStation Midi" : (isOne ? "OpenStation One" : "OpenStation Max");
  }
  function editionFilePrefix() {
    if (state?.editionPrefix) return state.editionPrefix;
    return isMidi ? "OpenStation-Midi" : (isOne ? "OpenStation-One" : "OpenStation-Max");
  }
  function defaultHostLabel() {
    if (state?.defaultHostname) return state.defaultHostname;
    return isMidi ? "station-midi" : (isOne ? "station-one" : "station-max");
  }
  function ruStationLabel() {
    if (state?.ruStationName) return state.ruStationName;
    return isMidi ? "Яндекс Станцию Миди" : (isOne ? "Яндекс Станцию 1" : "Яндекс Станцию Макс");
  }

  // Station Midi (Yandex Station Midi / cucumber) has no Android runtime and no stock
  // Yandex cloud. Prune Android/Yandex-only DOM surfaces and lock the music tab to the
  // local radio + plugin providers once /api/status reports platform="midi".
  function applyMidiUi() {
    if (isMidi) return;
    isMidi = true;
    window.__OPENSTATION_EDITION__ = "OpenStation Midi";
    window.__OPENSTATION_PLATFORM__ = "midi";
    window.__OPENSTATION_IS_BETA__ = true;
    document.body.classList.add("platform-midi");
    document.title = "OpenStation Midi (Beta) — Панель управления";
    const brand = document.querySelector(".brand span");
    if (brand) brand.innerHTML = "OpenStation <strong>Midi</strong> <small class=\"badge warn\" style=\"margin-left:6px;font-size:0.65rem;vertical-align:middle;\">BETA</small>";
    if ($("logDownload")) $("logDownload").download = "OpenStation-Midi.log";
    if ($("devHost") && $("devHost").value === "station-max") $("devHost").value = "station-midi";
    const hide = (id) => { const el = $(id); if (el) el.classList.add("midi-hide"); };
    const hideClosest = (id, sel) => {
      const el = $(id);
      if (el) { const t = el.closest(sel); if (t) t.classList.add("midi-hide"); }
    };
    // Header / overview / navigation (keep badgeOtaUpdate & otaCard visible for Midi OTA channel!)
    hide("btnQuickBt");
    hide("btnOpenWizard");
    hide("btnSmartOpenWizard");
    hideClosest("astAnnounceMusic", ".form-row");
    // Music: drop the hardcoded Yandex provider buttons immediately; syncMusicProvider()
    // will then fill the real filtered service list from /api/music/provider.
    const group = $("musicProvider");
    if (group) {
      group.replaceChildren();
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "seg active";
      btn.dataset.provider = "radio";
      btn.textContent = "Интернет-радио";
      btn.setAttribute("aria-pressed", "true");
      group.append(btn);
    }
    hide("musicYandexLogin");
    hide("fkPanel");
    hide("musicLoginCard");
    hide("mediaReceivers");
    hide("musicSpotify");
    hide("musicSoundCloud");
    hide("musicQobuz");
    hide("musicTidal");
    hide("musicMain");
    hide("btnRadioTv");
    // Sound tab: Max-only routing, channel trims and 25x16 screen studio
    hideClosest("audioRoutes", ".form-row");
    const thinTrim = [...document.querySelectorAll("details.adv-details > summary")]
      .find((s) => s.textContent.includes("Тонкий баланс громкости"));
    if (thinTrim) thinTrim.closest("details")?.classList.add("midi-hide");
    const screenCard = [...document.querySelectorAll("#tab-sound .card > h2")]
      .find((h) => h.textContent.trim() === "Экран станции");
    if (screenCard) screenCard.closest(".card")?.classList.add("midi-hide");
    // Remote tab: keep only the Midi-tailored remote (assistant/media/volume).
    document.querySelectorAll("#tab-remote .tv-tools, #tab-remote .grid-2").forEach((n) => n.classList.add("midi-hide"));
    // Home tab: Android / Home Assistant / Yandex IoT blocks
    hide("haLocalCard");
    hide("haSetupCard");
    hide("haScenesCard");
    hide("yandexIotCard");
    // System tab: bootanimation/customBg/HDMI/IME/startup show/Wi-Fi ADB/Private DNS/Pulsar (keep otaCard!)
    hide("bootanimCard");
    hide("customBgCard");
    hide("hdmiDisplayCard");
    hideClosest("rotaryInvert", ".form-row");
    hideClosest("rotaryStep", ".form-row");
    hide("btnActivateIme");
    hide("btnStartupShow");
    hide("btnRestartWifiAdb");
    hide("wifiAdbStatusBanner");
    hide("wifiAdbCmdRow");
    hideClosest("wifiAdbBadge", ".row-between");
    hideClosest("wifiAdbEnabled", ".form-row");
    hideClosest("wyoUseLocalKws", ".form-row");
    hideClosest("wyoQuickMusic", ".form-row");
    hideClosest("wyoPulsarNearest", ".form-row");
    const dnsLabel = [...document.querySelectorAll("#tab-system label")]
      .find((l) => l.textContent.trim() === "Защищённый DNS");
    if (dnsLabel) dnsLabel.closest(".form-row")?.classList.add("midi-hide");
    $("sysDnsChoice")?.closest(".settings-fold")?.classList.add("midi-hide");
    hide("sensorDisplay");
    // Leave the stock Midi wake switch available. Hide only Max-specific engines.
    hide("astWakePhraseRow");
    hideClosest("astWakeGuard", ".form-row");
    hideClosest("astGigaEzhEn", ".form-row");
    hide("astGigaEzhThrRow");
    hideClosest("astGigaAmAsrEn", ".form-row");
    hideClosest("captureMode", ".form-row");
    hideClosest("pdmGain", ".grid-2-tight");
    const remoteTab = $("tab-remote");
    if (remoteTab) {
      remoteTab.querySelectorAll(":scope > .tv-tools, :scope > .grid-2").forEach((n) => n.classList.add("midi-hide"));
    }
    currentMusicProvider = "radio";
    voiceMusicProvider = "radio";
    renderVoiceMusicConfig("radio", Boolean(voiceMusicLocked));
    renderMusicProvider("radio");
    try {
      window.dispatchEvent(new CustomEvent("openstation:platform", {
        detail: { platform: "midi", edition: "OpenStation Midi", isBeta: true }
      }));
    } catch {}
  }

  function applyOneUi() {
    if (isOne) return;
    isOne = true;
    window.__OPENSTATION_EDITION__ = "OpenStation One";
    window.__OPENSTATION_PLATFORM__ = "one";
    window.__OPENSTATION_IS_BETA__ = true;
    document.body.classList.add("platform-one");
    document.title = "OpenStation One (Beta) — Панель управления";
    const brand = document.querySelector(".brand span");
    if (brand) brand.innerHTML = "OpenStation <strong>One</strong> <small class=\"badge warn\" style=\"margin-left:6px;font-size:0.65rem;vertical-align:middle;\">BETA</small>";
    if ($("logDownload")) $("logDownload").download = "OpenStation-One.log";
    if ($("devHost") && $("devHost").value === "station-max") $("devHost").value = "station-one";
    const hide = id => $(id)?.classList.add("one-hide");
    // Android 6 supports in-process route selection but no system Private DNS.
    hide("sysDnsChoice");
    hide("sysDnsHost");
    $("btnApplyDns")?.closest(".btn-row")?.classList.add("one-hide");
    const dnsLabel = document.querySelector('label[for="sysAutoDns"]');
    if (dnsLabel) dnsLabel.textContent = "Подбирать соединение для Gemini";
    if ($("dnsSchedule")) $("dnsSchedule").textContent =
      "Станция проверяет соединение каждые 15 минут и после ошибки региона. Во время диалога проверка ждёт. DNS Android остаётся прежним.";
    $("scrMode")?.closest(".card")?.classList.add("one-hide");
    document.querySelectorAll('#audioRoutes [data-route="headphones"], #audioRoutes [data-route="both"]')
      .forEach(b => b.classList.add("one-hide"));
    const wizardRoutes = $("wizAudioRoute");
    if (wizardRoutes) {
      wizardRoutes.querySelectorAll('[value="headphones"],[value="both"]').forEach(o => o.remove());
      wizardRoutes.querySelector('[value="speakers"]').textContent = "Динамики станции";
      wizardRoutes.querySelector('[value="auto"]').textContent = "Авто · телевизор или станция";
    }
    hide("btnWizFindBle");
    const thinTrim = [...document.querySelectorAll("details.adv-details > summary")]
      .find((s) => s.textContent.includes("Тонкий баланс громкости"));
    if (thinTrim) { const d = thinTrim.closest("details"); if (d) d.style.display = "none"; }
    hide("zigbeeCard");
    hide("sensorDisplay");
    if ($("houseEmpty")) $("houseEmpty").textContent = "Показания появятся после синхронизации с Home Assistant.";
    if ($("btnPairBleRemote")) {
      const group = $("btnPairBleRemote").closest(".settings-fold");
      if (group) {
        group.querySelector("summary").textContent = "Bluetooth";
        const heading = group.querySelector("h3");
        if (heading) heading.textContent = "Bluetooth";
      }
    }
    hide("btnWizForgetBle");
    hide("btnWizPairBle");
    hide("bootanimCard");
    hide("btnPairBleRemote");
    hide("btnForgetBleRemote");
    hide("btnFindBleRemote");
    const capSel = $("captureMode");
    if (capSel) {
      const optVqe = capSel.querySelector('option[value="stock_vqe"]');
      if (optVqe) optVqe.textContent = "Заводская Yandex VQE — Станция 1 (libyandex_evil.so, 7 мик + 3 реф)";
      const optAuto = capSel.querySelector('option[value="aaudio"]');
      if (optAuto) optAuto.textContent = "ALSA 10ch + WebRTC AEC3/NS2 (по умолчанию)";
      const optPcm1 = capSel.querySelector('option[value="alsa_pcm1"]');
      if (optPcm1) optPcm1.hidden = true;
    }
    try {
      window.dispatchEvent(new CustomEvent("openstation:platform", {
        detail: { platform: "one", edition: "OpenStation One", isBeta: true }
      }));
    } catch {}
  }

  const COMPONENT_RU = {
    daemon: "Система",
    midi_alice_wake: "Голосовой споттер",
    launcher: "ТВ-экран",
    ime: "Клавиатура",
    bootanimation: "Заставка",
    yst1_ampd: "Драйвер усилителя",
    libyst1route: "Аудиомаршрут 32-bit"
  };

  const ISO_FREQS = [31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000];
  const ISO_LABELS = ["31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"];
  const EQ_PRESETS = {
    balanced: [2.0, 1.5, 0.5, 0.0, 0.0, 0.5, 1.0, 1.5, 1.5, 1.0],
    flat: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0],
    bass_boost: [7.5, 6.0, 4.0, 1.5, 0.0, 0.0, 0.5, 1.5, 2.0, 1.5],
    vocal: [-3.0, -2.0, 0.0, 1.5, 3.0, 4.5, 4.0, 2.0, 0.5, -1.0],
    night: [-6.0, -4.5, -1.5, 0.5, 1.5, 2.0, 1.5, 0.5, -1.0, -2.0],
    rock: [4.5, 3.5, 1.5, -1.0, -1.5, 0.5, 2.5, 3.5, 4.0, 3.5],
    electronic: [5.5, 4.5, 2.0, 0.0, -1.0, 1.0, 2.5, 4.0, 5.0, 4.5],
    custom: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
  };
  let currentEqBands = [2.0, 1.5, 0.5, 0.0, 0.0, 0.5, 1.0, 1.5, 1.5, 1.0];
  let currentMemoryNotes = [];
  let switchingListener = false;
  let stationClockMeta = { offsetMs: 0, utcOffsetSec: null, tz: "", autoTimeZone: true, synced: false, source: "" };
  let browserClockFallbackSent = false;

  function normalizeUiTimezone(tz) {
    const z = String(tz || "").trim();
    if (z === "Asia/Almaty" || z === "Asia/Qostanay") return "Etc/GMT-5";
    if (z === "Europe/Kyiv") return "Europe/Kiev";
    return z;
  }

  function applyStationTimeMeta(t) {
    if (!t || typeof t.epochMs !== "number") return;
    stationClockMeta.offsetMs = t.epochMs - Date.now();
    stationClockMeta.utcOffsetSec = (typeof t.utcOffsetSec === "number") ? t.utcOffsetSec : null;
    stationClockMeta.tz = t.tz || "";
    if (typeof t.autoTimeZone === "boolean") stationClockMeta.autoTimeZone = t.autoTimeZone;
    stationClockMeta.synced = !!t.synced;
    stationClockMeta.source = t.source || "system";
    renderStationTimeWidget();
    syncTimezoneControls();
  }

  function syncTimezoneControls() {
    const normTz = normalizeUiTimezone(stationClockMeta.tz);
    const desired = stationClockMeta.autoTimeZone ? "auto" : (normTz || "auto");
    ["wizTimezone", "sysTimezone"].forEach((id) => {
      const sel = $(id);
      if (!sel || document.activeElement === sel) return;
      if (desired !== "auto" && ![...sel.options].some((o) => o.value === desired)) {
        const opt = document.createElement("option");
        opt.value = desired;
        opt.textContent = desired;
        sel.appendChild(opt);
      }
      if ([...sel.options].some((o) => o.value === desired)) {
        sel.value = desired;
      }
    });
    const wizHint = $("wizTzHint");
    if (wizHint && stationClockMeta.tz) {
      const hhmm = formatStationHMS(false);
      const modeTxt = stationClockMeta.autoTimeZone ? "авто по IP" : "выбран вручную";
      wizHint.textContent = `Сейчас на станции: ${hhmm} · ${stationClockMeta.tz} (${modeTxt})`;
    }
  }

  function formatStationHMS(withSec = true, baseMs = Date.now()) {
    const ms = baseMs + (stationClockMeta.offsetMs || 0);
    let d;
    let useUtc = false;
    if (typeof stationClockMeta.utcOffsetSec === "number" && Number.isFinite(stationClockMeta.utcOffsetSec)) {
      d = new Date(ms + stationClockMeta.utcOffsetSec * 1000);
      useUtc = true;
    } else {
      d = new Date(ms);
    }
    const p2 = (n) => String(n).padStart(2, "0");
    const h = p2(useUtc ? d.getUTCHours() : d.getHours());
    const m = p2(useUtc ? d.getUTCMinutes() : d.getMinutes());
    const s = p2(useUtc ? d.getUTCSeconds() : d.getSeconds());
    return withSec ? `${h}:${m}:${s}` : `${h}:${m}`;
  }

  function renderStationTimeWidget() {
    const badge = $("stationTimeBadge");
    const banner = $("stationTimeBanner");
    if (!badge && !banner) return;
    const hms = formatStationHMS(true);
    const ms = Date.now() + (stationClockMeta.offsetMs || 0);
    const useUtc = typeof stationClockMeta.utcOffsetSec === "number" && Number.isFinite(stationClockMeta.utcOffsetSec);
    const d = useUtc ? new Date(ms + stationClockMeta.utcOffsetSec * 1000) : new Date(ms);
    const p2 = (n) => String(n).padStart(2, "0");
    const dStr = `${useUtc ? d.getUTCFullYear() : d.getFullYear()}-${p2((useUtc ? d.getUTCMonth() : d.getMonth()) + 1)}-${p2(useUtc ? d.getUTCDate() : d.getDate())}`;
    const srcLabel = ({ sntp: "SNTP", http: "HTTP", browser: "Браузер", system: "Системные" })[stationClockMeta.source] || "Локальные";
    if (badge) {
      badge.textContent = formatStationHMS(false);
      badge.className = "badge " + (stationClockMeta.synced ? "ok" : "warn");
    }
    if (banner) {
      const tzTxt = stationClockMeta.tz || "часовой пояс не задан";
      banner.textContent = `${dStr} ${hms} · ${tzTxt} · ${srcLabel}`;
      banner.className = "status-banner " + (stationClockMeta.synced ? "ok" : "warn");
    }
    const wizHint = $("wizTzHint");
    if (wizHint && stationClockMeta.tz) {
      const modeTxt = stationClockMeta.autoTimeZone ? "авто по IP" : "выбран вручную";
      wizHint.textContent = `Сейчас на станции: ${formatStationHMS(false)} · ${stationClockMeta.tz} (${modeTxt})`;
    }
  }
  // A mode and a route are a single choice. Old configs may retain a Gemini
  // route after switching to OpenAI. Only Gemini consults this field.
  function assistantChoice(config) {
    if (["openai", "wyoming", "off"].includes(config?.mode)) return config.mode;
    return ["pc", "cloud", "chatgpt_oauth"].includes(config?.routing) ? config.routing : "gemini";
  }
  function assistantSelection(value = $("astMode")?.value || assistantChoice(state?.config?.assistant)) {
    if (["pc", "cloud", "chatgpt_oauth"].includes(value)) return { mode:"gemini", routing:value };
    return { mode:value, routing:"live" };
  }
  function updateSpeechBackendFieldVisibility() {
    const mode = $("astMode")?.value;
    const isCloud = mode === "cloud";
    if ($("astCustomSpeechFields")) $("astCustomSpeechFields").hidden = !isCloud;
    if ($("astSttCustomFields")) $("astSttCustomFields").hidden = !isCloud || $("astSttBackend")?.value !== "custom";
    const ttsSel = $("astTtsBackend")?.value;
    if ($("astTtsCustomFields")) $("astTtsCustomFields").hidden = !isCloud || !ttsSel || ttsSel === "stock";
    syncTtsProviderHint();
  }
  function showRouting() {
    const mode = $("astMode").value;
    $("astPcFields").hidden = mode !== "pc";
    $("astCloudFields").hidden = mode !== "cloud";
    if ($("astCustomSpeechFields")) $("astCustomSpeechFields").hidden = mode !== "cloud";
    if ($("astChatGptOAuthFields")) $("astChatGptOAuthFields").hidden = mode !== "chatgpt_oauth";
    $("astRouteHint").textContent = ({
      pc: "Для ответов используется компьютер в домашней сети. Голос распознаёт Gemini.",
      cloud: "Ниже выберите модель API, адрес и ключ. STT и TTS можно выбрать ниже (стандартные или свои сервисы).",
      chatgpt_oauth: "Для входа нужен аккаунт ChatGPT. Ключ API не требуется.",
      openai: "Для голосового диалога через OpenAI Realtime нужен ключ API. Подписка ChatGPT оплачивается отдельно.",
      gemini: "Gemini Live · Только функции Free Tier. При отказе Google локальные команды останутся доступны.",
      wyoming: "Запросы обрабатывает Home Assistant.",
      off: "Ассистент отключён. Сохранённые ключи останутся на станции."
    })[mode] || "";
    updateSpeechBackendFieldVisibility();
  }
  function assistantSaveStatus(phase, message) {
    const el = $("astSaveStatus");
    el.dataset.phase = phase;
    el.textContent = message;
    $("btnRetryAssistant").hidden = phase !== "failed";
  }
  function verifyAssistantSave(next, patch) {
    if (!patch) return;
    const saved = next?.config?.assistant;
    if (patch.mode && (saved?.mode !== patch.mode || (saved.routing || "live") !== patch.routing)) {
      throw new Error("Станция не подтвердила выбранный режим");
    }
    if ((patch.openaiApiKey && !saved?.openaiApiKeySet) ||
        (patch.geminiApiKey && !saved?.geminiApiKeySet)) {
      throw new Error("Станция не подтвердила сохранение ключа");
    }
    globalThis.osCheckChatGptSave?.(patch, saved);
    if (patch.voiceBargeInMode && saved?.voiceBargeInMode !== patch.voiceBargeInMode) {
      throw new Error("Станция не подтвердила режим перебивания");
    }
    if (patch.openaiDelivery && saved?.openaiDelivery !== patch.openaiDelivery) {
      throw new Error("Станция не подтвердила интонацию");
    }
  }
  async function refreshStatus(populateInputs = false) {
    const s = await api("/api/status");
    applyTelemetry(s, populateInputs);
    return s;
  }
  let cgOauthPollTimer = null;
  let cgOauthPollSeq = 0;
  let cgOauthPollInFlight = false;
  function stopCgOauthPoll() {
    cgOauthPollSeq++;
    if (cgOauthPollTimer) { clearInterval(cgOauthPollTimer); cgOauthPollTimer = null; }
  }
  function renderChatGptOAuth(o) {
    const st = $("cgOauthStatus");
    const box = $("cgOauthDeviceBox");
    const btnIn = $("btnCgOauthLogin");
    const btnOut = $("btnCgOauthLogout");
    if (!st) return;
    const info = o || {};
    const logged = !!info.loggedIn;
    const pending = !!info.pending;
    if (pending) {
      st.textContent = logged
        ? "Переподключение ChatGPT — подтвердите вход в браузере…"
        : "Ожидание подтверждения входа в браузере…";
      st.className = "status-banner live";
    } else if (logged) {
      const who = [info.email, info.plan ? String(info.plan).toUpperCase() : ""].filter(Boolean).join(" · ");
      const rtSuffix = info.realtimeState === "ready"
        ? " · Голос Realtime" + (info.realtimeHint ? " · " + info.realtimeHint : "")
        : (info.realtimeState === "fallback" ? " · Режим: Codex + TTS" : "");
      const errSuffix = info.error ? ` · Ошибка: ${info.error}` : "";
      st.textContent = `Вход выполнен${who ? ": " + who : ""}${rtSuffix}${errSuffix}`;
      st.className = info.error || info.realtimeHint ? "status-banner warn" : "status-banner ok";
    } else if (info.error) {
      st.textContent = `Ошибка входа: ${info.error}`;
      st.className = "status-banner err";
    } else {
      st.textContent = "Аккаунт ChatGPT не подключён";
      st.className = "status-banner";
    }
    if (box) box.hidden = !pending;
    if (pending && info.userCode && $("cgOauthCode")) {
      $("cgOauthCode").textContent = info.userCode;
    }
    if (info.verificationUrl && $("cgOauthLink")) {
      const vUrl = String(info.verificationUrl).trim();
      if (/^https?:\/\//i.test(vUrl)) {
        $("cgOauthLink").href = vUrl;
        $("cgOauthLink").textContent = vUrl;
      } else {
        $("cgOauthLink").removeAttribute("href");
        $("cgOauthLink").textContent = "";
      }
    }
    if (btnIn) {
      btnIn.textContent = logged ? "Переподключить ChatGPT" : "Войти через ChatGPT";
      btnIn.disabled = pending;
    }
    if (btnOut) btnOut.hidden = !logged;
    if (pending && !cgOauthPollTimer) {
      const pollSeq = ++cgOauthPollSeq;
      cgOauthPollTimer = setInterval(async () => {
        if (document.hidden || cgOauthPollInFlight) return;
        cgOauthPollInFlight = true;
        try {
          const cur = await api("/api/assistant/chatgpt_oauth/status");
          if (pollSeq !== cgOauthPollSeq) return;
          renderChatGptOAuth(cur);
          if (!cur?.pending) {
            stopCgOauthPoll();
            if (cur?.loggedIn && !cur?.error) {
              showToast("Вход в ChatGPT выполнен!");
              refreshStatus().catch(() => {});
            } else if (cur?.error) {
              showToast("Ошибка входа ChatGPT: " + cur.error, true);
              refreshStatus().catch(() => {});
            }
          }
        } catch {} finally {
          cgOauthPollInFlight = false;
        }
      }, 3000);
    } else if (!pending) {
      stopCgOauthPoll();
    }
  }
  let cloudEditing = false;
  const deepSeekDefaultModel = "deepseek-flash";
  const CLOUD_PRESETS_META = {
    openai: { label: "OpenAI", baseUrl: "https://api.openai.com/v1", modelHint: "gpt-4o" },
    openrouter: { label: "OpenRouter", baseUrl: "https://openrouter.ai/api/v1", modelHint: "openai/gpt-4o-mini" },
    groq: { label: "Groq", baseUrl: "https://api.groq.com/openai/v1", modelHint: "llama-3.3-70b-versatile" },
    gemini_openai: { label: "Google Gemini", baseUrl: "https://generativelanguage.googleapis.com/v1beta/openai", modelHint: "gemini-3.6-flash" },
    deepseek: { label: "DeepSeek", baseUrl: "https://api.deepseek.com", modelHint: deepSeekDefaultModel },
    glm: { label: "GLM (Z.ai)", baseUrl: "https://api.z.ai/api/paas/v4", modelHint: "glm-4.5-air" },
    kimi: { label: "Kimi (Moonshot)", baseUrl: "https://api.moonshot.ai/v1", modelHint: "kimi-k3.2-flash" },
    qwen: { label: "Qwen", baseUrl: "", modelHint: "qwen-plus" },
    ollama: { label: "Ollama", baseUrl: "http://192.168.1.20:11434/v1", modelHint: "qwen2.5:7b", keyless: true },
    lmstudio: { label: "LM Studio", baseUrl: "http://192.168.1.20:1234/v1", modelHint: "local-model", keyless: true },
    custom: { label: "Своё", baseUrl: "", modelHint: "gpt-4o", keyless: true }
  };
  function customPresetsList(c) {
    return Array.isArray(c?.cloudCustomPresets) ? c.cloudCustomPresets : [];
  }
  function findCustomPreset(c, provider) {
    return customPresetsList(c).find((p) => p && p.id === provider) || null;
  }
  function defaultCloudBaseUrl(provider, workspace, c) {
    const cp = findCustomPreset(c, provider);
    if (cp && cp.baseUrl) return cp.baseUrl;
    if (provider === "qwen") {
      const ws = (workspace || "").trim();
      return ws ? `https://${ws}.maas.aliyuncs.com/compatible-mode/v1` : "";
    }
    return CLOUD_PRESETS_META[provider]?.baseUrl || "";
  }
  function hasSavedKeyForProvider(c, provider, workspace, customBase) {
    const savedList = Array.isArray(c?.cloudSavedKeyProviders) ? c.cloudSavedKeyProviders : [];
    const sameActive = (c?.cloudProvider || "deepseek") === provider &&
      (provider !== "qwen" || (workspace || "") === (c?.cloudWorkspace || "")) &&
      (customBase || "") === (c?.cloudBaseUrl || "");
    if (sameActive && c?.cloudKeySet) return true;
    if ((c?.cloudProvider || "") !== provider && savedList.includes(provider)) return true;
    return false;
  }
  function isKeylessCloudProvider(provider, effBaseUrl) {
    if (CLOUD_PRESETS_META[provider]?.keyless) {
      if (provider === "ollama" || provider === "lmstudio") return true;
    }
    if (/^http:\/\//i.test(effBaseUrl || "")) return true;
    if ((provider === "custom" || String(provider).startsWith("custom_")) && effBaseUrl) return true;
    return false;
  }
  function ensureCloudSelectOption(provider, label) {
    const sel = $("astCloudProvider");
    if (!sel || typeof document === "undefined" || !Array.isArray(sel.options || null) && !sel.options) return;
    const opts = Array.from(sel.options || []);
    if (!opts.some((o) => o.value === provider)) {
      const opt = document.createElement("option");
      opt.value = provider;
      opt.textContent = label || provider;
      sel.appendChild(opt);
    }
  }
  function renderCloudPresetControls(c, activeProvider) {
    if (typeof document === "undefined") return;
    const savedKeys = new Set(Array.isArray(c?.cloudSavedKeyProviders) ? c.cloudSavedKeyProviders : []);
    if (c?.cloudKeySet && c?.cloudProvider) savedKeys.add(c.cloudProvider);
    const grid = $("astCloudPresetGrid");
    if (grid && typeof grid.querySelectorAll === "function") {
      grid.querySelectorAll("[data-cprov]").forEach((btn) => {
        const pid = btn.dataset.cprov;
        btn.classList.toggle("active", pid === activeProvider);
        btn.classList.toggle("has-key", savedKeys.has(pid));
      });
    }
    const tabs = $("astCloudCustomTabs");
    if (tabs && typeof tabs.replaceChildren === "function") {
      tabs.replaceChildren();
      const presets = customPresetsList(c);
      presets.forEach((p) => {
        if (!p || !p.id) return;
        ensureCloudSelectOption(p.id, p.label || p.id);
        const pill = document.createElement("button");
        pill.type = "button";
        pill.className = "cloud-tab-pill" + (p.id === activeProvider ? " active" : "");
        const titleSpan = document.createElement("span");
        titleSpan.textContent = p.label || p.id;
        pill.appendChild(titleSpan);
        const delSpan = document.createElement("span");
        delSpan.className = "cloud-tab-del";
        delSpan.textContent = "×";
        delSpan.title = "Удалить пресет";
        delSpan.onclick = (ev) => {
          ev.stopPropagation();
          deleteCustomCloudPreset(p.id, p.label || p.id);
        };
        pill.appendChild(delSpan);
        pill.onclick = () => selectCloudProviderUI(p.id);
        tabs.appendChild(pill);
      });
    }
  }
  function deepSeekStatus(c) {
    if (c?.mode !== "gemini" || c.routing !== "cloud" || c.cloudProvider !== "deepseek") return null;
    if (!c.cloudKeySet) return { text: "Укажите ключ DeepSeek.", target: "astCloudKey" };
    if (!c.deepseekVoice && !c.geminiApiKeySet)
      return { text: "Чат DeepSeek настроен. Для голоса включите распознавание речи DeepSeek или добавьте ключ Gemini.", target: "astDeepSeekVoice" };
    return { text: c.deepseekVoice ? "Распознавание речи и ответы через DeepSeek" : "Ответы через DeepSeek, распознавание речи через Gemini" };
  }
  function showCloudProvider() {
    const current = state?.config?.assistant || {};
    const provider = $("astCloudProvider").value || "deepseek";
    const qwen = provider === "qwen";
    const wsVal = $("astWorkspaceRow") ? ($("astCloudWorkspace")?.value || "").trim() : "";
    const defBase = defaultCloudBaseUrl(provider, wsVal, current);
    const rawBase = ($("astCloudBaseUrl")?.value || "").trim();
    const customBase = (rawBase && rawBase !== defBase) ? rawBase : "";
    $("astDeepSeekVoiceRow").hidden = !(provider === "deepseek" && !customBase);
    $("astCloudModel").placeholder = provider === "deepseek"
      ? deepSeekDefaultModel
      : (CLOUD_PRESETS_META[provider]?.modelHint || "Из кабинета провайдера");
    if ($("astCloudBaseUrl")) {
      $("astCloudBaseUrl").placeholder = defBase || "https://api.example.com/v1";
    }
    $("astWorkspaceRow").hidden = !qwen;
    if ($("astCloudOAuthTip")) $("astCloudOAuthTip").hidden = provider !== "openai";
    const keySaved = hasSavedKeyForProvider(current, provider, wsVal, customBase);
    $("astCloudKey").placeholder = keySaved ? "Ключ сохранён (пусто — оставить)" : "не задан";
    $("astCloudClear").disabled = !keySaved;
    renderCloudPresetControls(current, provider);
  }
  function fillCloudProvider(c, provider) {
    const same = provider === (c.cloudProvider || "deepseek");
    const cp = findCustomPreset(c, provider);
    $("astCloudModel").value = (same && c.cloudModel)
      || (cp && cp.model)
      || (provider === "deepseek" ? deepSeekDefaultModel : "");
    $("astDeepSeekVoice").checked = same && provider === "deepseek" && !!c.deepseekVoice;
    if ($("astCloudBaseUrl")) {
      const ws = same ? (c.cloudWorkspace || "") : ($("astCloudWorkspace")?.value || "");
      $("astCloudBaseUrl").value = (same && c.cloudBaseUrl)
        || (cp && cp.baseUrl)
        || defaultCloudBaseUrl(provider, ws, c);
    }
    if ($("astCloudModelsBox")) $("astCloudModelsBox").hidden = true;
  }
  function selectCloudProviderUI(provider) {
    if (!provider || !$("astCloudProvider")) return;
    const c = state?.config?.assistant || {};
    const cp = findCustomPreset(c, provider);
    ensureCloudSelectOption(provider, cp?.label || CLOUD_PRESETS_META[provider]?.label || provider);
    cloudEditing = true;
    $("astCloudProvider").value = provider;
    if ($("astCloudKey")) $("astCloudKey").value = "";
    fillCloudProvider(c, provider);
    showCloudProvider();
  }
  function syncCloud(c) {
    if (cloudEditing) return;
    const prov = c.cloudProvider || "deepseek";
    const cp = findCustomPreset(c, prov);
    ensureCloudSelectOption(prov, cp?.label || CLOUD_PRESETS_META[prov]?.label || prov);
    $("astCloudProvider").value = prov;
    $("astCloudWorkspace").value = c.cloudWorkspace || "";
    fillCloudProvider(c, $("astCloudProvider").value);
    showCloudProvider();
  }
  async function fetchSpeechModelsList(kind, silent = false) {
    const prefix = kind === "stt" ? "Stt" : "Tts";
    const btn = $("btnAst" + prefix + "Models");
    const box = $("ast" + prefix + "ModelsBox");
    const dl = $("ast" + prefix + "ModelDatalist");
    const hint = $("ast" + prefix + "ModelsHint");
    const input = $("ast" + prefix + "Model");
    const url = ($("ast" + prefix + "Url")?.value || "").trim();
    const apiKey = ($("ast" + prefix + "ApiKey")?.value || "").trim();
    if (!url) {
      if (!silent) showToast("Укажите адрес " + (kind === "stt" ? "STT" : "TTS"), true);
      return;
    }
    if (btn) { btn.disabled = true; btn.textContent = "Загрузка…"; }
    try {
      const reqBody = { url, apiKey };
      if (kind === "tts") reqBody.ttsProvider = selectedTtsProvider();
      const r = await api("/api/assistant/" + kind + "_models", "POST", reqBody);
      const models = Array.isArray(r?.models) ? r.models : [];
      if (!models.length) {
        if (!silent) showToast("Сервер не вернул список моделей — введите ID вручную", true);
        return;
      }
      if (dl) {
        dl.replaceChildren(...models.map((m) => {
          const o = document.createElement("option");
          o.value = m;
          return o;
        }));
      }
      if (box) {
        const curModel = (input?.value || "").trim();
        box.replaceChildren(...models.map((m) => {
          const b = document.createElement("button");
          b.type = "button";
          b.className = "cloud-model-item" + (m === curModel ? " active" : "");
          b.textContent = m;
          b.onclick = () => {
            if (input) input.value = m;
            box.querySelectorAll(".cloud-model-item").forEach((el) => el.classList.toggle("active", el === b));
          };
          return b;
        }));
        box.hidden = false;
      }
      let voiceNote = "";
      if (kind === "tts") {
        const voiceInput = $("astTtsVoice");
        const voices = Array.isArray(r?.voices) ? r.voices : [];
        if (voiceInput && voices.length && typeof document !== "undefined") {
          let vdl = $("astTtsVoiceDatalist");
          if (!vdl) {
            vdl = document.createElement("datalist");
            vdl.id = "astTtsVoiceDatalist";
            (voiceInput.parentNode || document.body).appendChild(vdl);
          }
          voiceInput.setAttribute("list", vdl.id);
          vdl.replaceChildren(...voices.map((v) => {
            const id = typeof v === "string" ? v : (v?.id || "");
            const nm = typeof v === "string" ? v : (v?.name || id);
            const o = document.createElement("option");
            o.value = id;
            o.label = nm;
            o.textContent = nm;
            return o;
          }));
          voiceNote = ` Подсказки ${voices.length} голосов добавлены в поле «Голос TTS» — кликните в него.`;
        }
      }
      if (hint) hint.textContent = `Найдено моделей: ${models.length}. Нажмите на модель выше или введите ID вручную.` + voiceNote;
      if (!silent) showToast(`Загружено моделей: ${models.length}`);
    } catch (e) {
      if (!silent) showToast(e.message || "Не удалось получить список моделей", true);
    } finally {
      if (btn) { btn.disabled = false; btn.textContent = "Список"; }
    }
  }
  async function checkSpeechEndpoint(kind) {
    const prefix = kind === "stt" ? "Stt" : "Tts";
    const btn = $("btnAst" + prefix + "Check");
    const status = $("ast" + prefix + "CheckStatus");
    const body = {
      url: ($("ast" + prefix + "Url")?.value || "").trim(),
      model: ($("ast" + prefix + "Model")?.value || "").trim(),
      voice: ($("ast" + prefix + "Voice")?.value || "").trim(),
      apiKey: ($("ast" + prefix + "ApiKey")?.value || "").trim()
    };
    if (kind === "tts") body.ttsProvider = selectedTtsProvider();
    if (!body.url) { showToast("Сначала укажите адрес " + (kind === "stt" ? "STT" : "TTS"), true); return; }
    if (btn) { btn.disabled = true; btn.textContent = "Проверка…"; }
    if (status) status.textContent = "Проверка эндпоинта…";
    try {
      const r = await api("/api/assistant/" + kind + "_check", "POST", body);
      if (status) status.textContent = "✓ " + (r?.message || "Проверка пройдена");
      showToast("Проверка " + (kind === "stt" ? "STT" : "TTS") + " пройдена");
    } catch (e) {
      const msg = e.message || "Ошибка проверки эндпоинта";
      if (status) status.textContent = msg;
      showToast(msg, true);
    } finally {
      if (btn) { btn.disabled = false; btn.textContent = "Check"; }
    }
  }
  async function previewCustomTts() {
    const btn = $("btnAstTtsPreview");
    const status = $("astTtsCheckStatus");
    const body = {
      url: ($("astTtsUrl")?.value || "").trim(),
      model: ($("astTtsModel")?.value || "").trim(),
      voice: ($("astTtsVoice")?.value || "").trim(),
      apiKey: ($("astTtsApiKey")?.value || "").trim(),
      ttsProvider: selectedTtsProvider()
    };
    if (!body.url) { showToast("Сначала укажите адрес TTS", true); return; }
    if (btn) { btn.disabled = true; btn.textContent = "Синтез…"; }
    if (status) status.textContent = "Синтез и воспроизведение на колонке…";
    try {
      await api("/api/assistant/tts_preview", "POST", body);
      if (status) status.textContent = "✓ Фраза произнесена на колонке";
    } catch (e) {
      const msg = e.message || "Предпрослушка не удалась";
      if (status) status.textContent = msg;
      showToast(msg, true);
    } finally {
      if (btn) { btn.disabled = false; btn.textContent = "Прослушать"; }
    }
  }
  async function fetchCloudModelsList() {
    const btn = $("btnAstCloudModels");
    const box = $("astCloudModelsBox");
    const dl = $("astCloudModelDatalist");
    const hint = $("astCloudModelsHint");
    const current = state?.config?.assistant || {};
    const provider = $("astCloudProvider")?.value || "deepseek";
    const workspace = provider === "qwen" ? ($("astCloudWorkspace")?.value || "").trim() : "";
    const defBase = defaultCloudBaseUrl(provider, workspace, current);
    const rawBase = ($("astCloudBaseUrl")?.value || "").trim();
    const baseUrl = (rawBase && rawBase !== defBase) ? rawBase : (cpBaseOverride(current, provider) || "");
    const apiKey = ($("astCloudKey")?.value || "").trim();
    if (btn) { btn.disabled = true; btn.textContent = "Загрузка…"; }
    try {
      const r = await api("/api/assistant/cloud_models", "POST", { provider, workspace, baseUrl, apiKey });
      const models = Array.isArray(r?.models) ? r.models : [];
      if (!models.length) {
        showToast("Сервер не вернул список моделей — введите ID вручную", true);
        return;
      }
      if (dl && typeof document !== "undefined") {
        dl.replaceChildren(...models.map((m) => {
          const o = document.createElement("option");
          o.value = m;
          return o;
        }));
      }
      if (box && typeof document !== "undefined") {
        const curModel = ($("astCloudModel")?.value || "").trim();
        box.replaceChildren(...models.map((m) => {
          const b = document.createElement("button");
          b.type = "button";
          b.className = "cloud-model-item" + (m === curModel ? " active" : "");
          b.textContent = m;
          b.onclick = () => {
            cloudEditing = true;
            if ($("astCloudModel")) $("astCloudModel").value = m;
            box.querySelectorAll(".cloud-model-item").forEach((el) => el.classList.toggle("active", el === b));
          };
          return b;
        }));
        box.hidden = false;
      }
      if ($("astCloudModel") && !$("astCloudModel").value.trim()) {
        $("astCloudModel").value = models[0];
      }
      if (hint) hint.textContent = `Найдено моделей: ${models.length}. Нажмите на нужную модель выше или введите свою.`;
      showToast(`Загружено моделей: ${models.length}`);
    } catch (e) {
      showToast(e.message || "Не удалось получить список моделей", true);
    } finally {
      if (btn) { btn.disabled = false; btn.textContent = "Список"; }
    }
  }
  function cpBaseOverride(c, provider) {
    const cp = findCustomPreset(c, provider);
    return cp?.baseUrl || "";
  }
  async function addCustomCloudPreset() {
    if (typeof prompt !== "function") return;
    const current = state?.config?.assistant || {};
    const list = customPresetsList(current).slice();
    if (list.length >= 12) return showToast("Максимум 12 пользовательских пресетов", true);
    const labelRaw = prompt("Название вашего провайдера (например: Groq, Proxy, vLLM):", "");
    if (!labelRaw || !labelRaw.trim()) return;
    const label = labelRaw.trim().slice(0, 32);
    const id = "custom_" + Date.now().toString(36).slice(-7);
    const baseUrl = ($("astCloudBaseUrl")?.value || "").trim() || "https://api.openai.com/v1";
    const model = ($("astCloudModel")?.value || "").trim();
    list.push({ id, label, baseUrl, model });
    try {
      const next = await api("/api/config", "POST", { assistant: { cloudCustomPresets: list } });
      cloudEditing = false;
      applyTelemetry(next, false);
      selectCloudProviderUI(id);
      showToast(`Добавлен пресет «${label}»`);
    } catch (e) {
      showToast(e.message || "Не удалось сохранить пресет", true);
    }
  }
  async function deleteCustomCloudPreset(id, label) {
    if (typeof confirm === "function" && !confirm(`Удалить пресет «${label}»?`)) return;
    const current = state?.config?.assistant || {};
    const list = customPresetsList(current).filter((p) => p && p.id !== id);
    const patch = { cloudCustomPresets: list };
    if (current.cloudProvider === id) {
      patch.cloudProvider = "openai";
      patch.cloudBaseUrl = "";
    }
    try {
      const next = await api("/api/config", "POST", { assistant: patch });
      cloudEditing = false;
      applyTelemetry(next, false);
      showToast(`Пресет «${label}» удалён`);
    } catch (e) {
      showToast(e.message || "Ошибка удаления пресета", true);
    }
  }
  async function saveCloud(clear) {
    if (configPushInFlight || saveTimer || dirtySections.size) return showToast("Дождитесь сохранения настроек",true);
    const current = state?.config?.assistant || {};
    const provider = $("astCloudProvider").value || "deepseek";
    const model = $("astCloudModel").value.trim() || (provider === "deepseek" ? deepSeekDefaultModel : "");
    const workspace = provider === "qwen" ? $("astCloudWorkspace").value.trim() : "";
    const defBase = defaultCloudBaseUrl(provider, workspace, current);
    const rawBase = ($("astCloudBaseUrl")?.value || "").trim();
    const cp = findCustomPreset(current, provider);
    const customBase = cp
      ? (rawBase || cp.baseUrl || "")
      : ((rawBase && rawBase !== defBase) ? rawBase : (provider === "ollama" || provider === "lmstudio" ? (rawBase || defBase) : ""));
    const effBase = customBase || defBase;
    const key = $("astCloudKey").value.trim();
    const needKey = !isKeylessCloudProvider(provider, effBase);
    const patch = {};
    if (clear) {
      if (typeof confirm === "function" && !confirm("Удалить сохранённый ключ выбранного провайдера?")) return;
      patch.cloudProvider = provider;
      patch.clearCloudKey = true;
    } else {
      if (!model) return showToast("Введите ID модели (или нажмите «Список»)",true);
      if (provider === "qwen" && !customBase &&
          !/^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.(?:ap-southeast-1|cn-beijing|cn-hongkong|us-east-1|ap-northeast-1)$/.test(workspace))
        return showToast("Проверьте ID пространства и регион Qwen (или укажите полный Адрес API)",true);
      if (!effBase) return showToast("Укажите Адрес API (http:// или https://)",true);
      if (customBase && !/^https?:\/\/[^\s/$.?#].[^\s]*$/i.test(customBase))
        return showToast("Проверьте Адрес API (должен начинаться с https:// или http://)",true);
      const alreadyHasKey = hasSavedKeyForProvider(current, provider, workspace, customBase);
      if (needKey && !key && !alreadyHasKey)
        return showToast("Введите ключ выбранного провайдера",true);
      if (key && !/^[!-~]+$/.test(key.replace(/^Bearer\s+/i, "")))
        return showToast("Проверьте ключ API",true);
      Object.assign(patch, {
        mode: "gemini",
        routing: "cloud",
        cloudProvider: provider,
        cloudWorkspace: workspace,
        cloudBaseUrl: customBase,
        cloudModel: model,
        deepseekVoice: provider === "deepseek" && !customBase && $("astDeepSeekVoice").checked
      });
      if (cp && (cp.baseUrl !== customBase || cp.model !== model)) {
        patch.cloudCustomPresets = customPresetsList(current).map((item) =>
          item && item.id === cp.id ? { ...item, baseUrl: customBase, model } : item
        );
      }
      if (key) patch.cloudApiKey = key;
    }
    $("astCloudSave").disabled = $("astCloudClear").disabled = true;
    try {
      const next = await api("/api/config","POST",{assistant:patch});
      const saved = next.config.assistant;
      if (clear && saved.cloudKeySet) throw Error("Не удалось удалить ключ");
      if (!clear && needKey && !saved.cloudKeySet) throw Error("Проверьте реквизиты модели и ключ API");
      if (!clear && (saved.mode !== patch.mode || saved.routing !== patch.routing || saved.cloudProvider !== provider ||
          !!saved.deepseekVoice !== patch.deepseekVoice)) throw Error("Станция не подтвердила выбор модели или распознавания речи.");
      $("astCloudKey").value = "";
      cloudEditing = false;
      applyTelemetry(next,false);
      showToast(clear ? "Ключ удалён" : deepSeekStatus(saved)?.text || "Настройки модели сохранены");
    } catch (e) { showToast(e.message,true); }
    finally { $("astCloudSave").disabled = false; showCloudProvider(); }
  }
  function syncProfiles(cfg) {
    const pick = $("listenerPick");
    const current = cfg.listener || "Общий";
    const names = cfg.listeners || [current];
    const signature = JSON.stringify([current,names]);
    if (pick.dataset.signature !== signature) {
      if (pick.value !== current || !pick.dataset.signature) {
        $("newMemoryNote").value = "";
        $("aliceTextPrompt").value = "";
        if (cfg.mode !== "openai" && cfg.routing !== "chatgpt_oauth") $("astVoice").value = cfg.voiceName || "Aoede";
      }
      pick.dataset.signature = signature;
      pick.replaceChildren(...names.map(name => new Option(name,name)));
      pick.value = current;
      $("listenerAdd").disabled = names.length >= 6;
      $("listenerDelete").replaceChildren();
      for (const name of names.filter(n => n !== current && n !== "Общий")) {
        const button = document.createElement("button");
        button.className = "btn btn-sm";
        button.type = "button";
        button.textContent = "Удалить профиль «" + name + "»";
        button.onclick = () => {
          if (confirm("Удалить профиль «" + name + "» и его заметки?")) changeListener("delete",name);
        };
        $("listenerDelete").appendChild(button);
      }
    }
    const notes = cfg.memoryNotes || [];
    if (JSON.stringify(notes) !== JSON.stringify(currentMemoryNotes)) {
      currentMemoryNotes = notes.slice();
      renderMemoryNotes();
    }
  }
  async function changeListener(action,name) {
    const current = state?.config?.assistant?.listener || "Общий";
    $("listenerPick").value = current;
    if (!name || switchingListener) return;
    if (dirtySections.size || saveTimer || configPushInFlight) return showToast("Дождитесь сохранения настроек",true);
    switchingListener = true;
    $("assistantRoute").inert = true;
    try {
      const next = await api("/api/assistant/listener","POST",{action,name,current});
      applyTelemetry(next,true);
    } catch (e) { showToast(e.message,true); }
    finally { switchingListener = false; $("assistantRoute").inert = false; }
  }
  let eqPushTimer = null;
  let eqPending = null;
  let eqSending = false;

  const INPUT_ACTION_OPTIONS = [
    ["assistant", "Запустить / остановить Алису"],
    ["wyoming", "Home Assistant (Wyoming)"],
    ["play_pause", "Пауза / Воспроизведение"],
    ["next", "Следующий трек"],
    ["prev", "Предыдущий трек"],
    ["mic_mute", "Микрофон вкл / выкл"],
    ["stop_alarm", "Стоп таймера / будильника"],
    ["led_cycle", "Сменить режим подсветки"],
    ["bt_toggle", "Bluetooth колонка вкл / выкл"],
    ["vol_up", "Громче"],
    ["vol_down", "Тише"],
    ["launcher", "Домой (ТВ-экран)"],
    ["setup_wizard", "Мастер установки"],
    ["none", "Ничего"]
  ];
  document.querySelectorAll(".js-input-act").forEach((sel) => {
    const allowPtt = sel.dataset.allowPtt === "1";
    const list = INPUT_ACTION_OPTIONS.slice();
    if (allowPtt) list.splice(list.length - 1, 0, ["push_to_talk", "Рация — говорить, пока держат"]);
    sel.innerHTML = "";
    list.forEach(([val, lbl]) => {
      const opt = document.createElement("option");
      opt.value = val;
      opt.textContent = lbl;
      sel.appendChild(opt);
    });
  });

  function createSpriteImg(name, cls = "sp-ico") {
    const img = document.createElement("img");
    img.className = cls;
    img.alt = "";
    img.setAttribute("aria-hidden", "true");
    img.src = (typeof name === "string" && name.startsWith("/")) ? name : `/sprites/${name}.svg`;
    return img;
  }
  function setSpriteText(el, spriteName, text, cls = "sp-ico") {
    if (!el) return;
    const nodes = [];
    if (spriteName) {
      nodes.push(createSpriteImg(spriteName, cls));
      if (text) nodes.push(document.createTextNode(" " + text));
    } else if (text) {
      nodes.push(document.createTextNode(text));
    }
    el.replaceChildren(...nodes);
  }
  window.osCreateSpriteImg = createSpriteImg;
  window.osSetSpriteText = setSpriteText;

  window.showToast = showToast;
  function showToast(msg, isErr = false, spriteName = "") {
    const t = $("toast");
    if (!t) return;
    if (spriteName) setSpriteText(t, spriteName, msg);
    else t.textContent = msg;
    t.className = "toast show" + (isErr ? " err" : "");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { t.classList.remove("show"); }, isErr ? 5200 : 2600);
  }

  // Build 24 SVG LED circles in a ring
  const svg = $("ringSvg");
  const dots = [];
  if (svg) {
    for (let i = 0; i < 24; i++) {
      const ang = ((i / 24) * Math.PI * 2) - Math.PI / 2;
      const cx = 110 + 88 * Math.cos(ang);
      const cy = 110 + 88 * Math.sin(ang);
      const c = document.createElementNS("http://www.w3.org/2000/svg", "circle");
      c.setAttribute("cx", cx.toFixed(1));
      c.setAttribute("cy", cy.toFixed(1));
      c.setAttribute("r", "7");
      c.setAttribute("fill", "#161b22");
      svg.appendChild(c);
      dots.push(c);
    }
  }

  function switchTab(tabName) {
    // A saved desktop tab may be reopened in a narrow window.
    if (tabName === "timers" && !desktop.matches) tabName = "music";
    if (!$("tab-" + tabName)) tabName = "music";
    document.querySelectorAll(".tab").forEach((b) => {
      b.classList.toggle("active", b.dataset.tab === tabName);
      if (b.dataset.tab === tabName) b.setAttribute("aria-current", "page");
      else b.removeAttribute("aria-current");
    });
    document.querySelectorAll(".panel").forEach((p) => {
      p.classList.toggle("active", p.id === "tab-" + tabName);
    });
    const src = document.querySelector('.tab[data-tab="' + tabName + '"]');
    if ($("pageTitle") && src) {
      $("pageTitle").textContent = tabName === "alice"
        ? (state?.config?.assistant?.name?.trim() || "Алиса")
        : (src.dataset.title || "");
    }
    [...document.body.classList].filter((c) => c.startsWith("tab-")).forEach((c) => document.body.classList.remove(c));
    document.body.classList.add("tab-" + tabName);
    try { localStorage.setItem("os_tab", tabName); } catch {}
    panel.tab(tabName);
    window.scrollTo(0,0);
    house.tab(tabName);
    activeTab = tabName;
    if (tabName === "alice") window.osRefreshChatGpt?.();
    if (startupComplete) loadTabData(tabName);
    setSpotifyFrameVisibility();
  }

  function loadTabData(tabName) {
    if (tabName === "home") loadHome();
    if (tabName === "system") {
      refreshHealth();
      loadHdmiDisplayModes();
    }
    if (tabName === "plugins" && window.osPlugins) window.osPlugins.refresh(false);
    if (tabName === "music") {
      if (!isMidi) refreshMediaReceivers();
      syncMusicProvider();
    }
  }

  document.querySelectorAll(".tab").forEach((btn) => {
    btn.addEventListener("click", () => switchTab(btn.dataset.tab));
  });

  async function api(path, method = "GET", body = null, signal = null) {
    const opts = { method, headers: {} };
    if (signal) opts.signal = signal;
    if (body !== null) {
      opts.headers["Content-Type"] = "application/json";
      opts.body = JSON.stringify(body);
    }
    let res;
    try {
      res = await fetch(path, opts);
    } catch (e) {
      // fetch() only throws when no HTTP answer came back at all ("Failed to fetch"): the phone
      // is not on the station's network (VPN, mobile data) or the connection dropped.
      if (signal?.aborted) throw e;
      throw Object.assign(new Error("Станция не ответила. Проверьте подключение к её сети."), {reason: "network"});
    }
    let data = null;
    try { data = await res.json(); } catch {}
    if (res.status === 503 && (data?.reason === "daemon_unavailable" ||
        /^Служба станции запускается/i.test(data?.error || ""))) {
      // Old Bluetooth bridges returned the same startup message for every local connection failure.
      const error = Object.assign(new Error("Bluetooth подключён. Служба OpenStation не отвечает."), {
        status: 503, reason: "daemon_unavailable"
      });
      if (path !== "/api/status") setConn(false, error);
      throw error;
    }
    const playerCommand = method === "POST" && /^\/api\/music\/(control|(?:[a-z]+\/)?command)$/.test(path);
    if (playerCommand && (!res.ok || !data || data.ok === false)) {
      const problem = {
        no_active_player: "Воспроизведение остановлено. Запустите трек в самом плеере.",
        media_session_failed: "Не удалось связаться с плеером. Откройте его на станции.",
        media_dispatch_failed: "Android отклонил команду. Откройте плеер на станции.",
        player_state_unknown: "Станция пока не видит плеер. Проверьте, запущен ли он."
      }[data?.code];
      const detail = problem || data?.message || data?.error;
      const fallback = res.ok ? "Плеер не подтвердил команду. Откройте его на станции и повторите."
        : "Станция отклонила команду (HTTP " + res.status + ").";
      throw new Error(detail || fallback);
    }
    if (!res.ok) {
      if (path === "/api/ha/states" || path === "/api/ha/service") {
        if (data?.error === "unauthorized") throw new Error("Сервер отклонил токен. Проверьте адрес и введите новый токен.");
        if (data?.error === "network") throw new Error("Нет связи с Home Assistant. Проверьте адрес и дождитесь запуска сервера.");
      }
      const error = new Error((data && (data.message || data.error)) || `HTTP ${res.status}`);
      error.reason = data?.reason;
      error.status = res.status;
      if (path === "/api/intercom/send") error.failed = data?.failed;
      throw error;
    }
    if (path === "/api/config" && method === "POST" && (!data?.config || data.ok === false))
      throw new Error("Станция не подтвердила сохранение настроек.");
    if (["/api/intercom/config", "/api/intercom/status", "/api/intercom/scan"].includes(path) &&
        (data?.ok !== true || !Array.isArray(data.peers))) {
      throw new Error(data?.error || "Станция не подтвердила состояние интеркома.");
    }
    if (path.startsWith("/api/zigbee/") && (!data || data.ok === false ||
        (path.endsWith("/interview") ? data.ok !== true : typeof data.hardwarePresent !== "boolean"))) {
      throw new Error(data?.error || "Нет подтверждения от модуля.");
    }
    return data || {};
  }

  function saveJson(prefix, data, directUrl) {
    const filePrefix = editionFilePrefix() + "-";
    if (typeof window !== "undefined" && window.__OPENSTATION_MOBILE__ && directUrl) {
      const a = document.createElement("a");
      a.href = directUrl + (directUrl.includes("?") ? "&" : "?") + "download=1";
      a.download = filePrefix + prefix + "-" + new Date().toISOString().slice(0, 10) + ".json";
      document.body.appendChild(a);
      a.click();
      a.remove();
      return;
    }
    const url = URL.createObjectURL(new Blob([JSON.stringify(data, null, 2)], {type: "application/json"}));
    const a = document.createElement("a");
    a.href = url;
    a.download = filePrefix + prefix + "-" + new Date().toISOString().slice(0, 10) + ".json";
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 10000);
  }

  function renderHealth(report) {
    const names = {amplifiers: "Усилители", microphone: "Микрофон", zigbee: "Zigbee",
      bluetooth: "Bluetooth", light: "Датчик света", screen: "Матрица", ring: "Кольцо",
      launcher: "Служба ТВ", ota: "Обновление"};
    if (report.checks.settings) names.settings = "Файл настроек";
    const labels = {ok: "В норме", malformed: "Файл повреждён", read_error: "Не удалось прочитать",
      conflict: "Профиль не совпадает с платой", no_card: "Нет аппаратной звуковой карты",
      ti_controls: "Нет части регуляторов TI", partial: "Не все усилители доступны", unknown: "Нет подтверждения", muted: "Выключен", idle: "Захват не нужен",
      no_frames: "Нет аудиокадров", off: "Отключено", waiting: "Нет ответа", starting: "Запуск",
      missing: "Не обнаружено", trial: "Ждём проверки загрузки", ota_error: "Ошибка последнего обновления"};
    const board = report.revision > 0 ? "Ревизия " + report.revision : editionName();
    $("healthBoard").textContent = [board, report.family === "unknown" ? "Усилитель не определён" :
      report.family === "conflict" ? "Проверьте ревизию" : report.family, "v" + report.firmware].join(" · ");
    const rows = $("healthRows");
    rows.textContent = "";
    let warnings = 0, healthy = 0;
    for (const [key, name] of Object.entries(names)) {
      const code = report.checks[key] || "unknown";
      const neutral = ["muted", "off", "idle", "starting", "trial"].includes(code);
      const line = document.createElement("div");
      line.className = "health-line";
      if (code === "ok") ++healthy;
      else if (neutral) line.classList.add("idle");
      else { ++warnings; line.classList.add("warn"); }
      for (const text of [name, labels[code] || labels.unknown]) {
        const part = document.createElement("span");
        part.textContent = text;
        line.appendChild(part);
      }
      rows.appendChild(line);
    }
    const ti = report.ti;
    if (ti) {
      const details = document.createElement("div");
      details.className = "hint";
      const names = ["НЧ аналог", "ВЧ аналог", "НЧ цифра", "ВЧ цифра", "НЧ DSP", "ВЧ DSP", "наушники"];
      const missing = names.filter((_, i) => !(ti.alsaMask & (1 << i)));
      const chips = ti.detected ? "Драйверы TAS5825M " + ti.bound + " из " + ti.detected : "TAS5825M не обнаружены на I²C";
      details.textContent = [chips, ti.card ? "ALSA доступна" : "Нет звуковой карты AML",
        ti.profile ? "Выбран профиль TI" : "Профиль TI не подтверждён",
        ti.card && missing.length ? "Нет доступа к регуляторам — " + missing.join(", ") : "",
        !ti.card ? "Проверьте ревизию платы и совместимость образа с ранним Максом." : ""].filter(Boolean).join(" · ");
      rows.appendChild(details);
    }
    const summary = $("healthSummary");
    summary.classList.toggle("warn", warnings > 0);
    summary.textContent = warnings ? "Требуют внимания · " + warnings : "Без замечаний · в норме " + healthy;
    if (warnings) $("healthDetails").open = true;
    const r = report.retries;
    $("healthRetries").textContent = "Восстановления за сеанс · микрофон " + r.microphone +
      " · служба ТВ " + r.launcher + " · матрица " + r.screen;
  }

  async function refreshHealth(download = false) {
    if (!$("healthCard")) return;
    $("healthRefresh").disabled = $("healthDownload").disabled = true;
    try {
      const report = await api("/api/system/health");
      if (report.format !== "openstation-max-health-v1") throw new Error("Нет данных диагностики");
      renderHealth(report);
      if (download) saveJson("report", report, "/api/system/health");
    } catch (e) {
      $("healthSummary").textContent = "Проверка не удалась. Повторите позже.";
      $("healthSummary").classList.add("warn");
      $("healthBoard").textContent = e.message;
      $("healthRows").textContent = $("healthRetries").textContent = "";
    } finally {
      $("healthRefresh").disabled = $("healthDownload").disabled = false;
    }
  }

  let undoSettings = null;
  let settingsBusy = false;
  function syncSettingsRecovery(d) {
    const failed = !!d?.settingsReadFailed;
    const damaged = failed && d.settingsMalformed === true;
    if ($("settingsReadWarning")) $("settingsReadWarning").hidden = !failed;
    if (failed) {
      if ($("settingsReadTitle")) $("settingsReadTitle").textContent = damaged
        ? "Файл настроек повреждён" : "Настройки пока недоступны";
      if ($("settingsReadDetail")) $("settingsReadDetail").textContent = damaged
        ? "Можно повторить чтение или восстановить настройки из копии."
        : "Сохранение приостановлено. Повторите чтение после запуска станции.";
    }
    if ($("settingsRecover")) $("settingsRecover").hidden = !damaged;
    for (const id of ["settingsReload", "settingsRecover", "settingsChoose", "settingsDownload", "settingsUndoBtn"]) {
      const el = $(id);
      if (!el) continue;
      const allowed = id === "settingsReload" || (damaged && (id === "settingsRecover" || id === "settingsChoose"));
      el.disabled = settingsBusy || (failed && !allowed);
    }
  }
  async function settingsAction(action, file) {
    if (settingsBusy) return;
    const recover = action === "restore" && state?.settingsReadFailed && state.settingsMalformed === true;
    if (state?.settingsReadFailed && action !== "reload" && !recover)
      return showToast("Сначала прочитайте настройки станции", true);
    if (configPushInFlight || saveTimer || (dirtySections.size && !state?.settingsReadFailed)) {
      showToast("Дождитесь сохранения текущих изменений", true);
      return;
    }
    settingsBusy = true;
    syncSettingsRecovery(state);
    try {
      if (action === "reload") {
        const status = await api("/api/settings/reload", "POST", {});
        if (!status?.config || status.settingsReadFailed) throw new Error("Станция пока не прочитала настройки.");
        applyTelemetry(status, true);
        showToast("Настройки станции загружены");
        return;
      }
      if (action === "download") {
        const current = await api("/api/settings/backup");
        if (current.format !== "openstation-max-settings-v1") throw new Error("Копия недоступна");
        saveJson("settings", current, "/api/settings/backup");
        return;
      }
      let data = undoSettings;
      if (action === "restore") {
        if (!file || file.size > 131072) throw new Error("Выберите копию настроек до 128 КБ");
        try { data = JSON.parse(await file.text()); } catch { throw new Error("Не удалось прочитать файл"); }
      }
      const expectedDevice = state?.otaDevice || (isMidi ? "cucumber" : (isOne ? "tulip-d1" : "yandexstation_2"));
      if (data?.format !== "openstation-max-settings-v1" || data.device !== expectedDevice || !data.settings) {
        throw new Error("Нужна копия настроек " + editionName());
      }
      if (!confirm(recover
          ? "Сохранить повреждённый файл на станции и восстановить параметры из копии? Город, сеть и аккаунты придётся настроить заново. Микрофон останется выключенным."
          : action === "restore"
          ? "Заменить настройки звука, экрана, подсветки, кнопок, голоса и будильники из файла?"
          : "Вернуть настройки, которые были до восстановления?")) return;
      const previous = action === "restore" && !recover ? await api("/api/settings/backup") : null;
      const result = await api("/api/settings/restore" + (recover ? "?preserveDamaged=1" : ""), "POST", data);
      if (!result?.config || result.settingsReadFailed) throw new Error("Станция не подтвердила восстановление.");
      undoSettings = previous;
      $("settingsUndo").hidden = !undoSettings;
      applyTelemetry(result, true);
      showToast(recover ? "Параметры восстановлены. Микрофон выключен." :
        previous ? "Настройки восстановлены" : "Прежние настройки возвращены");
    } catch (e) {
      if (action === "reload" || recover) {
        try { await refreshStatus(); } catch {}
      }
      showToast(e.message, true);
    } finally {
      settingsBusy = false;
      syncSettingsRecovery(state);
    }
  }
  $("settingsReload")?.addEventListener("click", () => settingsAction("reload"));
  $("settingsRecover")?.addEventListener("click", () => $("settingsFile").click());
  $("healthRefresh")?.addEventListener("click", () => refreshHealth());
  $("healthDownload")?.addEventListener("click", () => refreshHealth(true));
  $("settingsDownload")?.addEventListener("click", () => settingsAction("download"));
  $("settingsChoose")?.addEventListener("click", () => $("settingsFile").click());
  $("settingsFile")?.addEventListener("change", e => {
    const file = e.target.files[0];
    e.target.value = "";
    if (file) settingsAction("restore", file);
  });
  $("settingsUndoBtn")?.addEventListener("click", () => settingsAction("undo"));

  const PULSAR_NAME = /^[a-z0-9_-]{1,31}$/;
  const PULSAR_STATUS = {
    off: ["Выбор станции выключен", ""],
    waiting_ha: ["Ожидание подключения Home Assistant", "warn"],
    starting: ["Запуск локального распознавания…", ""],
    ready: ["Готово. Скажите «Алиса».", "ok"],
    voting: ["Станции сравнивают уровень голоса…", "live"],
    network_error: ["Ошибка сети. Проверьте доступность UDP 6054.", "err"],
    kws_error: ["Не удалось запустить локальное распознавание «Алисы».", "err"],
    wake_disabled: ["В настройках ассистента включите отклик на имя и выберите слово «Алиса».", "warn"],
    inactive: ["Выберите режим Home Assistant (Wyoming) и включите голосовой сателлит.", "warn"],
    muted: ["Микрофон выключен", "warn"]
  };

  function pulsarOffsetDb(value) {
    const n = Number(value);
    return Number.isFinite(n) ? Math.min(24, Math.max(-24, Math.trunc(n))) : 0;
  }

  function syncPulsarMode() {
    const nearest = !!$("wyoPulsarNearest")?.checked;
    if ($("wyoPulsarOptions")) $("wyoPulsarOptions").hidden = !nearest;
    if ($("wyoAlways")) {
      if (nearest) $("wyoAlways").checked = false;
      $("wyoAlways").disabled = nearest;
    }
    if ($("wyoUseLocalKws")) {
      if (nearest) $("wyoUseLocalKws").checked = false;
      $("wyoUseLocalKws").disabled = nearest;
    }
    if ($("wyoQuickMusic")) $("wyoQuickMusic").disabled = !$("wyoUseLocalKws")?.checked || !!$("wyoAlways")?.checked;
    if ($("wyoVad")) {
      if (nearest) $("wyoVad").value = "0";
      $("wyoVad").disabled = nearest;
    }
  }

  function loadWyomingControls(cfg) {
    if ($("wyoEn")) $("wyoEn").checked = !!cfg.enabled;
    if ($("wyoName")) $("wyoName").value = cfg.deviceName || "Station Max";
    if ($("wyoVad")) $("wyoVad").value = cfg.vadThreshold ?? 450;
    if ($("wyoAlways")) $("wyoAlways").checked = !!cfg.alwaysStream;
    if ($("wyoUseLocalKws")) $("wyoUseLocalKws").checked = !!cfg.useLocalKws;
    if ($("wyoQuickMusic")) $("wyoQuickMusic").checked = cfg.quickMusicCommands === true;
    if ($("wyoPulsarNearest")) $("wyoPulsarNearest").checked = cfg.pulsarNearest === true;
    const name = $("wyoPulsarName");
    if (name) {
      name.value = PULSAR_NAME.test(cfg.pulsarName || "") ? cfg.pulsarName : "station-max";
      name.defaultValue = name.value;
    }
    if ($("wyoPulsarOffsetDb")) $("wyoPulsarOffsetDb").value = pulsarOffsetDb(cfg.pulsarOffsetDb);
    syncPulsarMode();
  }

  function readWyomingControls() {
    const nearest = !!$("wyoPulsarNearest")?.checked;
    const vad = parseInt($("wyoVad")?.value ?? "450", 10);
    const name = $("wyoPulsarName");
    const value = name?.value.trim() || "";
    return {
      enabled: $("wyoEn").checked,
      deviceName: $("wyoName")?.value.trim() || "Station Max",
      vadThreshold: nearest ? 0 : Number.isFinite(vad) ? Math.max(0, Math.min(32767, vad)) : 450,
      alwaysStream: !nearest && !!$("wyoAlways")?.checked,
      useLocalKws: !nearest && !!$("wyoUseLocalKws")?.checked,
      quickMusicCommands: $("wyoQuickMusic")?.checked,
      pulsarNearest: nearest,
      pulsarName: PULSAR_NAME.test(value) ? value : name?.defaultValue || "station-max",
      pulsarOffsetDb: pulsarOffsetDb($("wyoPulsarOffsetDb")?.value)
    };
  }

  function showPulsarStatus(report) {
    const status = $("wyoPulsarStatus");
    const stats = $("wyoPulsarStats");
    if (!status || !stats) return;
    const [label, tone] = Object.prototype.hasOwnProperty.call(PULSAR_STATUS, report?.state)
      ? PULSAR_STATUS[report.state] : ["Ожидание состояния Pulsar…", ""];
    if ($("wyoPulsarWakeRow")) $("wyoPulsarWakeRow").hidden = report?.state !== "wake_disabled";
    if (status.textContent !== label) status.textContent = label;
    status.className = "status-banner " + tone;
    const { wins, losses, lastWinner, lastLevelDb, lastWinnerDb } = report || {};
    const decided = report?.state !== "off" && typeof lastWinner === "string" && lastWinner.trim()
      && Number.isSafeInteger(wins) && wins >= 0 && Number.isSafeInteger(losses) && losses >= 0
      && wins + losses > 0;
    const parts = [];
    if (decided) {
      parts.push("Последний выбор — " + lastWinner);
      if (Number.isFinite(lastLevelDb) && Number.isFinite(lastWinnerDb)) {
        parts.push(`Макс ${lastLevelDb} дБ, выбранная станция ${lastWinnerDb} дБ`);
      }
      parts.push(`Всего выборов Макс ${wins}, других станций ${losses}`);
    }
    stats.hidden = !decided;
    stats.textContent = parts.join(" · ");
  }

  // The built-in assistant may not enumerate wake models in Wyoming mode.
  // Only enable local detection on an explicit request, without changing persona or provider.
  $("wyoPulsarWake")?.addEventListener("click", async () => {
    if (saveTimer || configPushInFlight || dirtySections.size) {
      showToast("Дождитесь сохранения настроек", true);
      return;
    }
    const button = $("wyoPulsarWake");
    button.disabled = true;
    try {
      const next = await pushPartialConfig({ assistant: { wakeWordEnabled: true, wakePhrase: "alisa" } });
      if (!next || dirtySections.has("assistant")) return;
      const cfg = next.config?.assistant;
      if (cfg?.wakeWordEnabled && cfg.wakePhrase === "alisa") {
        if ($("astWakeEn")) $("astWakeEn").checked = true;
        syncWakePhraseUI("alisa");
      } else {
        showToast("Станция не подтвердила отклик на «Алиса».", true);
      }
    } finally {
      button.disabled = false;
    }
  });

  ["wyoEn", "wyoName", "wyoVad", "wyoAlways", "wyoUseLocalKws", "wyoQuickMusic", "wyoPulsarNearest", "wyoPulsarName", "wyoPulsarOffsetDb"].forEach(id => {
    const field = $(id);
    field?.addEventListener("change", () => {
      if (id === "wyoPulsarName") {
        const name = field.value.trim();
        if (!PULSAR_NAME.test(name)) {
          field.value = field.defaultValue;
          showToast("Имя Pulsar не сохранено. Используйте 1–31 символ из a–z, 0–9, «-» и «_».", true);
          return;
        }
        field.defaultValue = field.value = name;
      }
      if (id === "wyoPulsarOffsetDb") field.value = pulsarOffsetDb(field.value);
      syncPulsarMode();
      scheduleConfigPush("wyoming");
    });
  });

  // An empty draft explicitly selects automatic location. Null means no edit.
  let pendingCity = null;
  let detectingCity = false;

  function scheduleConfigPush(section = null) {
    if (section) dirtySections.add(section);
    clearTimeout(saveTimer);
    saveTimer = setTimeout(() => pushConfig(false), 120);
  }

  let configPushPending = false;
  let configPushPendingNotify = false;
  let configPushPendingExplicit = false;

  async function pushConfig(notify = false, explicitAssistant = false) {
    if (saveTimer) {
      clearTimeout(saveTimer);
      saveTimer = null;
    }
    if (!dirtySections.size) return;
    if (configPushInFlight > 0) {
      configPushPending = true;
      configPushPendingNotify = configPushPendingNotify || notify;
      configPushPendingExplicit = configPushPendingExplicit || explicitAssistant === true;
      return;
    }
    // A named save action must not submit hidden controls from other panels.
    const activeDirty = new Set(dirtySections);
    const want = (sec) => activeDirty.has(sec);
    const sentSections = Array.from(activeDirty);
    dirtySections.clear();
    const payload = {};
    let sentAssistantKey = "";
    let sentAssistantProvider = "";
    let sentTtsPreset = "", sentTtsPresetRev = 0, sentSttRev = -1;
    if (want("device") && $("devHost")) payload.deviceHostname = $("devHost").value.trim() || defaultHostLabel();

    if (want("ledRing") && $("ringColor")) {
      const pctToRaw = (val, defPct) => {
        const n = parseInt(val, 10);
        const pct = Number.isFinite(n) ? Math.max(0, Math.min(100, n)) : defPct;
        return Math.max(0, Math.min(255, Math.round((pct * 255) / 100)));
      };
      const lr = {
        mode: document.querySelector("#ringModes .seg.active")?.dataset.mode || "rainbow",
        color: $("ringColor").value,
        secondaryColor: $("ringSecColor")?.value || "#7c3aed",
        brightness: pctToRaw($("ringBrightness")?.value ?? "63", 63),
        autoBrightness: $("ringAutoBrightness") ? $("ringAutoBrightness").checked : true,
        sleepOff: $("ringSleepOff") ? $("ringSleepOff").checked : false
      };
      if ($("ringMinAuto")) lr.minAutoBrightness = pctToRaw($("ringMinAuto").value, 7);
      if ($("ringMaxAuto")) lr.maxAutoBrightness = pctToRaw($("ringMaxAuto").value, 100);
      if ($("ringSpeed")) lr.speed = parseInt($("ringSpeed").value, 10);
      payload.ledRing = lr;
    }
    if (want("ringSleep")) {
      payload.ledRing = {...payload.ledRing, sleepOff:$("ringSleepOff").checked};
    }

    if (want("ledScreen") && $("scrMode")) {
      const ls = {
        mode: $("scrMode").value,
        faceStyle: $("scrFace").value,
        faceBackground: $("scrBackground").checked,
        faceGlitches: $("scrGlitches").checked,
        faceEmotions: $("scrEmotions").checked,
        faceEffects: $("scrEffects").checked,
        text: $("scrText")?.value || "",
        color: "#ffffff",
        brightness: parseInt($("scrBri")?.value ?? "100", 10),
        clockStyle: $("clockStyle")?.value || "classic",
        visualizerStyle: $("visualizerStyle")?.value || "pulse_bars",
        autoMusicVisualizer: $("autoMusicVisualizer") ? $("autoMusicVisualizer").checked : true,
        sleepShowClock: $("scrSleepClock") ? $("scrSleepClock").checked : true,
        timerCountdown: $("scrTimerCountdown") ? $("scrTimerCountdown").checked : true,
        disableReplyMarquee: $("scrDisableReplyMarquee") ? $("scrDisableReplyMarquee").checked : false
      };
      if ($("scrAutoBri")) ls.autoBrightness = $("scrAutoBri").checked;
      if ($("scrAutoBriSens")) ls.autoBrightnessSensitivity = Math.max(25, Math.min(300, parseInt($("scrAutoBriSens").value, 10) || 100));
      if ($("scrSpeed")) ls.scrollSpeed = parseInt($("scrSpeed").value, 10);
      payload.ledScreen = ls;
    }

    if (want("audio") && $("eqPreset")) {
      payload.audio = {
        outputRoute: document.querySelector("#audioRoutes .seg.active")?.dataset.route || "speakers",
        eqPreset: $("eqPreset").value,
        bassBoost: parseInt($("bassBoost")?.value || "20", 10),
        eqBands: currentEqBands,
        micSensitivity: parseInt($("micSensitivity")?.value || "85", 10),
        captureMode: $("captureMode")?.value || state?.config?.audio?.captureMode || "aaudio",
        nativeVqeEnabled: ($("captureMode")?.value || state?.config?.audio?.captureMode) === "stock_vqe",
        aecEnable: $("aecEnable") ? $("aecEnable").checked : true,
        nsEnable: $("nsEnable") ? $("nsEnable").checked : true,
        pdmGain: (() => { const v = parseInt($("pdmGain")?.value ?? "3", 10); return Number.isFinite(v) ? Math.max(0, Math.min(6, v)) : 3; })(),
        pdmFilter: (() => { const v = parseInt($("pdmFilter")?.value ?? "1", 10); return Number.isFinite(v) ? Math.max(0, Math.min(4, v)) : 1; })(),
        startupVolume: Math.max(0, Math.min(100, parseInt($("startupVolume")?.value ?? "2", 10) || 0)),
        startupMaxVolume: Math.max(1, Math.min(100, parseInt($("startupMaxVolume")?.value ?? "30", 10) || 30)),
        alarmVolume: Math.max(0, Math.min(100, parseInt($("alarmVolume")?.value ?? "0", 10) || 0)),
        timerVolume: Math.max(0, Math.min(100, parseInt($("timerVolume")?.value ?? "0", 10) || 0)),
        assistantVolume: Math.max(0, Math.min(100, parseInt($("assistantVolume")?.value ?? "0", 10) || 0)),
        assistantMinVolume: Math.max(0, Math.min(100, parseInt($("assistantMinVolume")?.value ?? "0", 10) || 0)),
        assistantVolumeOffset: Math.max(-20, Math.min(30, parseInt($("assistantVolumeOffset")?.value ?? "0", 10) || 0)),
        uiVolumeStep: Math.max(1, Math.min(20, parseInt($("uiVolumeStep")?.value ?? "5", 10) || 5))
      };
    }

    if (want("location") && pendingCity !== null) {
      payload.location = { city: pendingCity, autoDetect: !pendingCity };
    }

    if (want("night") && $("nightEnabled")) {
      const parseHHMM = (val, fallback) => {
        const m = /^(\d{1,2}):(\d{2})$/.exec((val || "").trim());
        if (!m) return fallback;
        const hh = Math.max(0, Math.min(23, parseInt(m[1], 10)));
        const mm = Math.max(0, Math.min(59, parseInt(m[2], 10)));
        return hh * 60 + mm;
      };
      const start = parseHHMM($("nightStart")?.value, 23 * 60);
      const end = parseHHMM($("nightEnd")?.value, 6 * 60);
      const lightVal = parseInt($("nightLight")?.value ?? "0", 10);
      const volVal = parseInt($("nightVolume")?.value ?? "25", 10);
      payload.night = {
        enabled: $("nightEnabled").checked,
        start,
        end: (end === start) ? ((start + 60) % 1440) : end,
        light: Number.isFinite(lightVal) ? Math.max(0, Math.min(100, lightVal)) : 0,
        volume: Number.isFinite(volVal) ? Math.max(1, Math.min(100, volVal)) : 25
      };
    }

    if (want("input") && ($("actShort") || $("rotaryInvert"))) {
      const inp = {};
      if ($("rotaryInvert")) inp.rotaryInvert = $("rotaryInvert").checked;
      if ($("rotaryStep")) inp.rotaryStep = parseInt($("rotaryStep").value, 10) || 1;
      ["actShort", "actLong", "remoteShort", "remoteLong", "remoteDouble",
       "remoteLeftLong", "remoteRightLong", "remoteBackLong", "remotePlayDouble"].forEach((id) => {
        if ($(id)) {
          const cfgKey = id === "actShort" ? "actionShort" : (id === "actLong" ? "actionLong" : id);
          inp[cfgKey] = $(id).value;
        }
      });
      payload.input = inp;
    }

    if (want("assistant") && $("astEnabled")) {
      // Backend-dependent keys: the voice/model/key/proxy fields belong to the
      // active provider only (voiceName for Gemini, openaiVoice for OpenAI, ...).
      const mode = uiProviderMode();
      const pid = providerOf({ mode });
      const isOpenAi = pid === "openai";
      const prov = providerEntry(pid);
      const ast = {
        enabled: $("astEnabled").checked,
        name: ($("astName")?.value.trim()) || "Алиса",
        wakePhrase: getWakePhrase(),
        systemPrompt: $("astPrompt")?.value || "",
        kwsIdleGuard: $("astWakeGuard") ? $("astWakeGuard").checked : true,
        gigaEzhEnabled: $("astGigaEzhEn") ? $("astGigaEzhEn").checked : false,
        gigaEzhThreshold: parseFloat($("astGigaEzhThr")?.value ?? "0.518") || 0.518,
        gigaAmAsrEnabled: $("astGigaAmAsrEn") ? $("astGigaAmAsrEn").checked : true,
        wakeWordEnabled: $("astWakeEn") ? $("astWakeEn").checked : true,
        quickMusicCommands: $("astQuickMusic")?.checked ?? true,
        voiceVolumeStep: Math.max(1, Math.min(30, parseInt($("astVoiceVolStep")?.value ?? "10", 10) || 10)),
        chimeEnabled: $("astChime") ? $("astChime").checked : true
      };
      Object.assign(ast, assistantSelection());
      ast.pcAddress = $("astPcAddress").value.trim();
      ast.pcModel = $("astPcModel").value.trim();
      // Custom speech edits stay DOM drafts until explicit assistant save; stock backends omit inactive details.
      if (ast.routing === "cloud" && explicitAssistant === true) {
        ast.sttBackend = $("astSttBackend")?.value === "custom" ? "custom" : "stock";
        ast.ttsBackend = $("astTtsBackend")?.value === "stock" ? "stock" : "custom";
        if (ast.sttBackend === "custom") {
          ast.sttUrl = $("astSttUrl")?.value.trim() || "";
          ast.sttModel = $("astSttModel")?.value.trim() || "whisper-1";
          if ($("astSttApiKeyClear")?.checked) ast.sttApiKey = null;
          else if ($("astSttApiKey")?.value.trim()) ast.sttApiKey = $("astSttApiKey").value.trim();
        }
        if (ast.ttsBackend === "custom") {
          ast.ttsProvider = selectedTtsProvider();
          ast.ttsUrl = $("astTtsUrl")?.value.trim() || "";
          const ttsKind = $("astTtsBackend")?.value || "";
          const isFishEl = ttsKind === "fish" || ttsKind === "elevenlabs";
          ast.ttsVoice = $("astTtsVoice")?.value.trim() || (isFishEl ? "" : "alloy");
          ast.ttsModel = $("astTtsModel")?.value.trim() || (ttsKind === "fish" ? "s3-pro" : ttsKind === "elevenlabs" ? "eleven_multilingual_v2" : "tts-1");
          if ($("astTtsApiKeyClear")?.checked) ast.ttsApiKey = null;
          else if ($("astTtsApiKey")?.value.trim()) ast.ttsApiKey = $("astTtsApiKey").value.trim();
        }
        sentTtsPreset = $("astTtsBackend")?.value || "";
        sentTtsPresetRev = ttsDraftRev[sentTtsPreset] || 0;
        sentSttRev = sttDraftRev;
      }
      const savedAst = state?.config?.assistant || {};
      const validVoiceFor = (v, vpid) => !!v && voicesForProvider(vpid).some((x) => x.id === v);
      const pickedMainVoice = $("astVoice")?.value || "";
      const pickedOauthVoice = $("astOauthVoice")?.value || "";
      if ($("astOauthRealtimeModel")) ast.openaiOauthRealtimeModel = $("astOauthRealtimeModel").value;
      if ($("astOauthVoice") && ast.routing !== "chatgpt_oauth") {
        ast.openaiOauthVoice = validVoiceFor(pickedOauthVoice, "openai")
          ? pickedOauthVoice
          : (savedAst.openaiOauthVoice || "marin");
      }
      if ($("astOauthModel")) ast.openaiOauthModel = $("astOauthModel").value;
      if ($("astOauthProxy")) ast.openaiOauthProxy = $("astOauthProxy").value.trim() || "smart-auto";
      ast.listener = $("listenerPick").value || "Общий";
      const newKey = $("astKeyRow").hidden ? "" : $("astApiKey")?.value.trim() || "";
      if (newKey) { sentAssistantKey = newKey; sentAssistantProvider = pid; }
      if (isOpenAi) {
        if (newKey) ast.openaiApiKey = newKey;
        ast.openaiModel = ($("astModel")?.value.trim()) || $("astOpenAiModel")?.value || prov.defaultModel || "gpt-realtime-2.1-mini";
        ast.openaiVoice = validVoiceFor(pickedMainVoice, "openai")
          ? pickedMainVoice
          : (savedAst.openaiVoice || prov.defaultVoice || "marin");
        if ($("astOpenAiProxyHost") && prov.routeSupported === true) ast.openaiProxyHost = $("astOpenAiProxyHost").value.trim();
        if ($("astOpenAiTranscription")) ast.openaiTranscription = $("astOpenAiTranscription").checked;
      } else {
        if (ast.routing === "chatgpt_oauth") {
          const oaCandidate = (document.activeElement === $("astVoice") && validVoiceFor(pickedMainVoice, "openai"))
            ? pickedMainVoice
            : (validVoiceFor(pickedOauthVoice, "openai") ? pickedOauthVoice
              : (validVoiceFor(pickedMainVoice, "openai") ? pickedMainVoice : ""));
          ast.openaiOauthVoice = oaCandidate || savedAst.openaiOauthVoice || "marin";
        } else {
          ast.voiceName = validVoiceFor(pickedMainVoice, "gemini")
            ? pickedMainVoice
            : (savedAst.voiceName || "Aoede");
        }
        if (newKey) ast.geminiApiKey = newKey;
        ast.geminiModel = $("astFreeLive").value || GEMINI_MODEL;
        if ($("astProxyHost")) ast.geminiProxyHost = $("astProxyHost").value.trim();
        if ($("astGeminiThinking")) ast.geminiThinkingLevel = $("astGeminiThinking").value || "minimal";
        if ($("astGeminiAffective")) ast.geminiAffectiveDialog = $("astGeminiAffective").checked;
        if ($("astGeminiProactive")) ast.geminiProactiveAudio = $("astGeminiProactive").checked;
        ast.googleSearch = ast.geminiUrlContext = ast.geminiCodeExecution = false;
      }
      if ($("astMaxSess")) ast.maxSessionSec = parseInt($("astMaxSess").value, 10) || 120;
      if ($("astEchoGuard")) ast.echoGuard = $("astEchoGuard").checked;
      if ($("astQuietWhisper")) ast.quietWhisperReply = $("astQuietWhisper").checked;
      if ($("astSpeakerRecognition")) ast.speakerRecognition = $("astSpeakerRecognition").checked;
      if ($("astAgentMode")) ast.agentMode = $("astAgentMode").checked;
      if ($("astAgentOrchestrator")) ast.agentOrchestrator = $("astAgentOrchestrator").checked;
      if (!$("astFreeAgent").hidden) ast.agentModel = $("astFreeAgent").value;
      else if ($("astAgentModel").value.trim()) ast.agentModel = $("astAgentModel").value.trim();
      ast.memoryNotes = currentMemoryNotes;
      // Only the voice picker owns this override. A background settings save
      // may still have the previous persona's voice in the dropdown.
      if (!want("assistantVoice")) {
        delete ast.openaiVoice;
        delete ast.openaiOauthVoice;
        delete ast.voiceName;
      }
      payload.assistant = ast;
    }
    if (want("assistantMode") || want("assistantKey")) {
      payload.assistant = {...payload.assistant, ...assistantSelection()};
      if (want("assistantKey") && !$("astKeyRow").hidden) {
        const key = $("astApiKey").value.trim();
        if (key) {
          sentAssistantKey = key;
          sentAssistantProvider = providerOf(payload.assistant);
          payload.assistant[sentAssistantProvider === "openai" ? "openaiApiKey" : "geminiApiKey"] = key;
        }
      }
    }
    if (want("assistantDelivery")) {
      payload.assistant = {...payload.assistant, openaiDelivery: $("astDelivery").value};
    }

    if (want("voiceBarge") && $("astVoiceBargeIn")) {
      payload.assistant = { ...payload.assistant, voiceBargeInMode: $("astVoiceBargeIn").value };
    }

    if (want("followUp") && $("astFollowUp")) {
      const seconds = Number($("astFollowUp").value);
      if ($("astFollowUp").value !== "" && Number.isInteger(seconds) && seconds >= 0 && seconds <= 30) {
        payload.assistant = { ...payload.assistant, followUpSec: seconds };
      }
    }

    if (want("wyoming") && $("wyoEn")) payload.wyoming = readWyomingControls();

    if (want("mqtt") && $("mqttEn")) {
      payload.mqtt = {
        enabled: $("mqttEn").checked,
        zigbeeMirror: !!$("mqttZbMirror")?.checked,
        zigbeePairing: !!$("mqttZbPairing")?.checked,
        host: $("mqttHost")?.value.trim() || "",
        port: parseInt($("mqttPort")?.value ?? "1883", 10) || 1883,
        username: $("mqttUser")?.value || "",
        baseTopic: $("mqttTopic")?.value.trim() || "openstation/" + defaultHostLabel().replace(/-/g, "_")
      };
      const newMqttPassword = $("mqttPass")?.value || "";
      if (newMqttPassword) payload.mqtt.password = newMqttPassword;
    }

    if (want("ota") && ($("otaAutoCheck") || $("otaSyncBootanim"))) {
      const ota = {};
      if ($("otaAutoCheck")) ota.autoCheck = $("otaAutoCheck").checked;
      if ($("otaSyncBootanim")) ota.syncBootanimation = $("otaSyncBootanim").checked;
      if ($("otaRepo")) ota.repo = $("otaRepo").value.trim() || "Olegu621/OPENSTATION";
      if ($("otaBranch")) ota.branch = $("otaBranch").value.trim() || "main";
      payload.ota = ota;
    }

    if (want("network") && ($("wifiAdbEnabled") || $("sysAutoDns"))) {
      const nw = {};
      if ($("wifiAdbEnabled")) nw.wifiAdbEnabled = $("wifiAdbEnabled").checked;
      if ($("sysAutoDns")) nw.autoDns = $("sysAutoDns").checked;
      payload.network = nw;
    }

    if (!Object.keys(payload).length) return;

    try {
      if (payload.assistant?.mode) assistantSaveStatus("busy", "Сохраняем…");
      configPushInFlight++;
      const next = await api("/api/config", "POST", payload);
      verifyAssistantSave(next, payload.assistant);
      if (payload.location && !dirtySections.has("location")) {
        const saved = next.config?.location;
        if (saved?.city !== payload.location.city || saved.autoDetect !== payload.location.autoDetect)
          throw new Error("Станция не подтвердила настройку города");
        pendingCity = null;
        if ($("locCity").value.trim() === saved.city) showCityMode(saved);
      }
      if (want("ringSleep") && next.config?.ledRing?.sleepOff !== payload.ledRing.sleepOff) {
        throw new Error("Станция не подтвердила состояние кольца");
      }
      if (want("voiceBarge") && !dirtySections.has("voiceBarge")) {
        updateVoiceBargeInHint("Сохранено.");
      }
      if (want("followUp") && !dirtySections.has("followUp")) {
        const saved = effectiveAssistantConfig(next).followUpSec;
        if (saved !== payload.assistant?.followUpSec) throw new Error("Станция не подтвердила паузу после ответа");
        showFollowUpStatus("Пауза сохранена");
      }
      // Only clear the submitted preset/STT at an unchanged revision; keep other unsaved drafts and PC edits.
      if (sentTtsPreset) {
        if ((ttsDraftRev[sentTtsPreset] || 0) === sentTtsPresetRev) ttsDraftDirty[sentTtsPreset] = false;
        if (sttDraftRev === sentSttRev) sttDraftDirty = false;
      }
      applyTelemetry(next, false);
      if (want("assistantDelivery") && !dirtySections.has("assistantDelivery")) {
        $("astDeliveryStatus").textContent = "Сохранено для следующего разговора";
        $("btnRetryDelivery").hidden = true;
      }
      if (sentAssistantKey && $("astApiKey")?.value.trim() === sentAssistantKey &&
          providerOf({ mode: uiProviderMode() }) === sentAssistantProvider) {
        $("astApiKey").value = "";
        $("astApiKey").placeholder = KEY_SAVED_PLACEHOLDER;
        $("btnSaveAssistantKey").hidden = true;
      }
      if (payload.assistant?.mode && !dirtySections.has("assistantMode")) {
        const msg = sentAssistantKey ? "Ключ сохранён" : want("assistantMode")
          ? "Сохранено · " + $("astMode").selectedOptions[0].textContent : "Настройки ассистента сохранены";
        assistantSaveStatus("saved", msg);
        if (notify || want("assistantMode")) showToast(msg);
      } else if (notify && !payload.assistant?.mode) showToast("Настройки сохранены");
    } catch (e) {
      sentSections.forEach(s => { if (s !== "ringSleep" && s !== "location" && s !== "voiceBarge") dirtySections.add(s); });
      if (payload.location && pendingCity !== null && !dirtySections.has("location")) {
        cityHint("Город не сохранён. Проверьте связь со станцией.", true);
      }
      if (want("ringSleep") && !dirtySections.has("ringSleep")) {
        $("ringSleepOff").checked = !!state?.config?.ledRing?.sleepOff;
      }
      if (want("voiceBarge") && !dirtySections.has("voiceBarge")) {
        $("astVoiceBargeIn").value = voiceBargeMode(effectiveAssistantConfig(state));
        updateVoiceBargeInHint("Изменение не сохранено.");
      }
      if (want("followUp")) showFollowUpStatus("Не удалось сохранить. Выберите паузу ещё раз.", true);
      if (payload.assistant?.mode) assistantSaveStatus("failed", "Не сохранено. " + e.message);
      if (want("assistantDelivery")) {
        $("astDeliveryStatus").textContent = "Интонация не сохранена";
        $("btnRetryDelivery").hidden = false;
      }
      showToast("Ошибка сохранения: " + e.message, true);
    } finally {
      configPushInFlight--;
      if (configPushInFlight === 0 && typeof configPushPending !== "undefined" && configPushPending && typeof pushConfig === "function") {
        const nextNotify = typeof configPushPendingNotify !== "undefined" && configPushPendingNotify;
        const nextExplicit = typeof configPushPendingExplicit !== "undefined" && configPushPendingExplicit;
        configPushPending = false;
        if (typeof configPushPendingNotify !== "undefined") configPushPendingNotify = false;
        if (typeof configPushPendingExplicit !== "undefined") configPushPendingExplicit = false;
        pushConfig(nextNotify, nextExplicit);
      }
    }
  }

  const ALICE_STATE_RU = {
    idle: "Спит",
    connecting: "Подключение...",
    listening: "Слушает",
    thinking: "Думает...",
    speaking: "Говорит",
    error: "Ошибка"
  };

  function updateAliceLiveBox(liveU, liveM) {
    const box = $("aliceLiveBox");
    if (!box) return;
    if (liveU || liveM) {
      box.style.display = "block";
      if ($("aliceLiveUser")) $("aliceLiveUser").textContent = liveU ? ("Вы: " + liveU) : "";
      if ($("aliceLiveModel")) $("aliceLiveModel").textContent = liveM ? ("Алиса: " + liveM) : "";
    } else {
      box.style.display = "none";
      if ($("aliceLiveUser")) $("aliceLiveUser").textContent = "";
      if ($("aliceLiveModel")) $("aliceLiveModel").textContent = "";
    }
  }

  function dialogSpeaker(role, status = state) {
    if (role === "user") return "Вы";
    if (role === "tool") return "Действие";
    const profile = status?.assistant?.profileOverride;
    return (profile?.active && profile.name?.trim()) || status?.config?.assistant?.name?.trim() || "Алиса";
  }

  function renderAliceHistory(hist, status = state) {
    const box = $("aliceHistory");
    if (!box) return;
    const sig = JSON.stringify([dialogSpeaker("model", status), hist || []]);
    if (sig === lastHistSig) return;
    lastHistSig = sig;
    box.innerHTML = "";
    if (!hist || !hist.length) {
      const h = document.createElement("div");
      h.id = "aliceEmptyHint";
      h.className = "hint";
      h.textContent = "Здесь появятся ваши сообщения и ответы.";
      box.appendChild(h);
      return;
    }
    hist.forEach((item) => {
      const div = document.createElement("div");
      div.className = "dialog-item " + (item.role || "model");
      const meta = document.createElement("div");
      meta.className = "dialog-meta";
      const rSpan = document.createElement("span");
      rSpan.textContent = dialogSpeaker(item.role, status);
      const tSpan = document.createElement("span");
      tSpan.textContent = item.ts || "";
      meta.appendChild(rSpan);
      meta.appendChild(tSpan);
      const body = document.createElement("div");
      body.textContent = item.text || "";
      div.appendChild(meta);
      div.appendChild(body);
      box.appendChild(div);
    });
    box.scrollTop = box.scrollHeight;
  }

  function appendAliceHistoryItem(role, text) {
    const box = $("aliceHistory");
    if (!box || !text) return;
    if (box.querySelector(".hint")) box.innerHTML = "";
    const ts = formatStationHMS(true);
    const div = document.createElement("div");
    div.className = "dialog-item " + (role || "model");
    const meta = document.createElement("div");
    meta.className = "dialog-meta";
    const rSpan = document.createElement("span");
    rSpan.textContent = dialogSpeaker(role);
    const tSpan = document.createElement("span");
    tSpan.textContent = ts;
    meta.appendChild(rSpan);
    meta.appendChild(tSpan);
    const body = document.createElement("div");
    body.textContent = text;
    div.appendChild(meta);
    div.appendChild(body);
    box.appendChild(div);
    box.scrollTop = box.scrollHeight;
  }

  function applyMusicState(m) {
    m = m || {};
    const defaultProv = (typeof isMidi !== "undefined" && isMidi) ? "radio" : "yandex";
    const voicePref = typeof voiceMusicProvider !== "undefined" ? voiceMusicProvider : defaultProv;
    const servicesList = (typeof musicServices !== "undefined" && Array.isArray(musicServices)) ? musicServices : [];
    const pref = m.preferredProvider || voicePref || defaultProv;
    const prefLabel = (id) => {
      const svc = servicesList.find((s) => s.id === id);
      if (svc && svc.name) return svc.name;
      if (id === "spotify") return "Spotify";
      if (id === "soundcloud") return "SoundCloud";
      if (id === "qobuz") return "Qobuz";
      if (id === "tidal") return "Tidal";
      if (id === "navidrome") return "Navidrome";
      if (id === "radio") return "Интернет-радио";
      return (typeof isMidi !== "undefined" && isMidi) ? "Интернет-радио" : "Яндекс Музыка";
    };
    const prefTitle = (id) => {
      if (id === "spotify") return "Spotify";
      if (id === "soundcloud") return "SoundCloud";
      if (id === "qobuz") return "Qobuz";
      if (id === "tidal") return "Tidal";
      if (id === "navidrome") return "Navidrome";
      if (id === "radio") return "Интернет-радио";
      if (id === "yandex") return "Моя волна";
      return prefLabel(id);
    };
    const src = m.sourceType || "idle";
    const isRadio = src === "radio";
    const isSpotify = src === "spotify";
    const isSoundCloud = src === "soundcloud";
    const isQobuz = src === "qobuz";
    const isTidal = src === "tidal";
    const isNavidrome = src === "navidrome";
    const isDirectStream = isQobuz || isTidal || isNavidrome;
    const isExternal = src === "external";
    const hasActive = Boolean(m.playing || m.paused || m.buffering || m.title);
    const qb = $("btnQuickMusic");
    if (qb) {
      if (isRadio && (m.playing || m.buffering)) {
        const lbl = m.sourceLabel || m.title || "Радио";
        const shortT = lbl.length > 22 ? lbl.slice(0, 21) + "…" : lbl;
        setSpriteText(qb, "antenna", shortT);
        qb.classList.add("btn-accent");
      } else if (isRadio && m.paused) {
        const lbl = m.sourceLabel || "Радио";
        const shortT = lbl.length > 20 ? lbl.slice(0, 19) + "…" : lbl;
        setSpriteText(qb, "pause", shortT);
        qb.classList.remove("btn-accent");
      } else if (m.playing && (m.title || m.sourceLabel)) {
        const rawT = m.title || m.sourceLabel;
        const shortT = rawT.length > 22 ? rawT.slice(0, 21) + "…" : rawT;
        setSpriteText(qb, "note", shortT);
        qb.classList.add("btn-accent");
      } else if (m.paused && (m.title || m.sourceLabel)) {
        const rawT = m.title || m.sourceLabel;
        const shortT = rawT.length > 20 ? rawT.slice(0, 19) + "…" : rawT;
        setSpriteText(qb, "pause", shortT);
        qb.classList.remove("btn-accent");
      } else {
        setSpriteText(qb, pref === "radio" ? "antenna" : "wave", prefTitle(pref));
        qb.classList.remove("btn-accent");
      }
    }
    const ban = $("musicStatusBanner");
    if (ban) {
      const errRaw = m.error || "";
      const errClean = errRaw.replace(/^AUTH_REQUIRED:\s*/i, "");
      const otherPlayer = isRadio || isSoundCloud || isDirectStream || isSpotify || isExternal;
      const acctStr = isMidi ? "эфир" : otherPlayer ? (isExternal ? (m.sourceLabel || "Приложение") : prefLabel(src))
        : (m.hasAuth ? (m.userLogin ? `@${m.userLogin}` : "Яндекс Музыка") + (m.hasPlus ? " · Плюс" : "") : "без входа");
      const trackStr = m.title ? `${m.artist || "?"} — ${m.title}` : "Нет активного трека";
      if (errClean) {
        setSpriteText(ban, "warn", `${errClean} (${acctStr})`);
        ban.className = "status-banner warn";
      } else if (m.buffering) {
        setSpriteText(ban, "hourglass", `Загрузка: ${trackStr}`);
        ban.className = "status-banner warn";
      } else if (m.playing) {
        const unlinkedSpotifyConnect = isSpotify && m.spotifyLinked === false &&
          !(typeof m.trackId === "string" && (m.trackId.startsWith("spotify_tv:") || m.trackId.startsWith("spotify_app:")));
        const rightMeta = unlinkedSpotifyConnect
          ? `${m.title || "Играет"} · для переключения подключите Spotify во вкладке Spotify`
          : (otherPlayer ? (m.title || "Играет") : acctStr);
        setSpriteText(ban, "play", `${m.sourceLabel || (isMidi ? "Интернет-радио" : "Моя волна")} · ${rightMeta}`);
        ban.className = "status-banner ok optional-playing-info";
      } else if (m.paused && m.title) {
        setSpriteText(ban, "pause", `Пауза: ${trackStr} · ${otherPlayer ? (m.sourceLabel || acctStr) : acctStr}`);
        ban.className = "status-banner";
      } else {
        ban.textContent = isMidi || isRadio
          ? "Выберите радиостанцию или скажите: «включи радио»"
          : otherPlayer ? `${acctStr} · Выберите трек или плейлист`
          : `Готово (${acctStr}) · Нажмите «Моя волна» или введите запрос`;
        ban.className = "status-banner " + (!otherPlayer && m.hasAuth ? "ok" : "");
      }
    }
    const tt = $("playerTrackTitle");
    if (tt) tt.textContent = (m.codecLabel === "F_ckCensor" && m.title && !m.title.startsWith("★ ") ? "★ " : "") + (m.title || (isMidi ? "Интернет-радио" : "Моя волна"));
    const ta = $("playerTrackArtist");
    if (ta) ta.textContent = m.artist || (m.sourceLabel || (isMidi ? "Радио" : "Яндекс Музыка"));
    if (tt) tt.title = tt.textContent;
    if (ta) ta.title = ta.textContent;
    const cov = $("playerCoverImg");
    const safeCov = safeMediaUrl(m.coverUrl) || ((isRadio || (!hasActive && pref === "radio")) ? "/sprites/antenna.svg" : "/sprites/vinyl.png");
    if (cov && cov.getAttribute("src") !== safeCov) cov.src = safeCov;
    const playPath = m.playing ? "M6.5 5h4v14h-4zM13.5 5h4v14h-4z" : "M8 5.14v13.72L19 12z";
    const pi = $("playerPlayIcon");
    if (pi) {
      pi.innerHTML = `<path d="${playPath}"/>`;
    }
    const noLike = isExternal;
    const lk = $("btnMusicLike");
    if (lk) {
      lk.disabled = noLike;
      lk.classList.toggle("liked", !noLike && !!m.liked);
    }
    const noShuffle = isRadio || isSoundCloud || isDirectStream || isSpotify || isExternal || (!hasActive && pref !== "yandex");
    const shOn = !noShuffle && !!m.shuffle;
    const shuf = $("btnMusicShuffle");
    if (shuf) {
      shuf.disabled = noShuffle;
      shuf.classList.toggle("active", shOn);
      shuf.setAttribute("aria-pressed", shOn ? "true" : "false");
    }
    document.querySelectorAll('[data-mini="shuffle"]').forEach((e) => {
      e.disabled = noShuffle;
      e.classList.toggle("active", shOn);
      e.setAttribute("aria-pressed", shOn ? "true" : "false");
    });
    const ashChk = $("chkAlwaysShuffle");
    if (ashChk && typeof m.alwaysShuffle === "boolean" && document.activeElement !== ashChk) {
      ashChk.checked = m.alwaysShuffle;
    }
    const noRepeat = isRadio || isSoundCloud || isSpotify || isExternal || (!hasActive && pref !== "yandex" && pref !== "qobuz" && pref !== "tidal" && pref !== "navidrome");
    const repMode = noRepeat ? "off" : (m.repeatMode === "track" || m.repeatMode === "all" ? m.repeatMode : "off");
    const repLabel = repMode === "track" ? "Повтор: один трек" : repMode === "all" ? "Повтор: очередь" : "Повтор: выкл";
    const repBtn = $("btnMusicRepeat");
    if (repBtn) {
      repBtn.disabled = noRepeat;
      repBtn.dataset.repeatMode = repMode;
      repBtn.classList.toggle("active", repMode !== "off");
      repBtn.title = repLabel;
      repBtn.setAttribute("aria-label", repLabel);
      repBtn.setAttribute("aria-pressed", repMode !== "off" ? "true" : "false");
    }
    document.querySelectorAll('[data-mini="like"]').forEach((e) => {
      e.disabled = noLike;
      e.classList.toggle("liked", !noLike && !!m.liked);
    });

    const miniTitle = hasActive
      ? (m.title || m.sourceLabel || prefTitle(pref))
      : prefTitle(pref);
    const miniArtist = hasActive
      ? (m.artist || m.sourceLabel || prefLabel(pref))
      : prefLabel(pref);
    document.querySelectorAll('[data-mini="title"]').forEach((e) => {
      if (e.textContent !== miniTitle) e.textContent = miniTitle;
    });
    document.querySelectorAll('[data-mini="artist"]').forEach((e) => {
      if (e.textContent !== miniArtist) e.textContent = miniArtist;
    });
    document.querySelectorAll('[data-mini="cover"]').forEach((e) => {
      if (e.getAttribute("src") !== safeCov) e.src = safeCov;
    });
    document.querySelectorAll('[data-mini="play"] path').forEach((e) => {
      if (e.getAttribute("d") !== playPath) e.setAttribute("d", playPath);
    });
    const fmtMs = (ms) => {
      const sec = Math.max(0, Math.floor((Number(ms) || 0) / 1000));
      const m = Math.floor(sec / 60);
      const s = sec % 60;
      return `${m}:${String(s).padStart(2, "0")}`;
    };
    const posMs = Math.max(0, Number(m.positionMs) || 0);
    const durMs = Math.max(0, Number(m.durationMs) || 0);
    const canSeek = !isRadio && !isExternal && durMs > 0;
    const pct = isRadio ? (m.playing ? 100 : 0) : (durMs > 0 ? Math.min(100, (100 * posMs) / durMs) : 0);
    document.querySelectorAll('[data-mini="progress"]').forEach((e) => { e.style.width = pct.toFixed(1) + "%"; });
    const posText = isRadio ? "LIVE" : fmtMs(posMs);
    const durText = isRadio ? "Радио" : (durMs > 0 ? fmtMs(durMs) : (isSpotify ? "—" : "0:00"));
    document.querySelectorAll('[data-mini="pos"]').forEach((e) => { if (e.textContent !== posText) e.textContent = posText; });
    document.querySelectorAll('[data-mini="dur"]').forEach((e) => { if (e.textContent !== durText) e.textContent = durText; });
    document.querySelectorAll('[data-mini="seek"]').forEach((e) => {
      e.disabled = !canSeek;
      const holdUntil = Number(e.dataset.seekHoldUntil || 0);
      // Focus stays on the slider after release. Only an actual drag should lock it.
      if (!canSeek || (e.dataset.dragging !== "1" && Date.now() >= holdUntil)) {
        const value = Math.round(pct * 10);
        if (e.valueAsNumber !== value) e.valueAsNumber = value;
      }
      if (e.dataset.durationMs !== String(durMs)) e.dataset.durationMs = String(durMs);
      e.style.setProperty("--played", (e.valueAsNumber / 10) + "%");
    });
    document.body.classList.toggle("no-track", !m.title && !(isRadio && m.playing) && !((isSpotify || isExternal) && (m.playing || m.paused)));

    const isYandex = !(typeof isMidi !== "undefined" && isMidi) && !isRadio && !isSoundCloud && !isDirectStream && !isSpotify && !isExternal;
    if (isYandex && "hasAuth" in m) {
      if (m.hasAuth && $("musicWebOAuthBox")?.hidden === false) musicLogin.cancel();
      if ($("musicLoginCard")) $("musicLoginCard").hidden = !!m.hasAuth;
      if ($("musicMain")) $("musicMain").hidden = !m.hasAuth;
      positionMusicVolume();
      if (m.hasAuth && typeof ensureYmLibraryLoaded === "function") {
        ensureYmLibraryLoaded();
      }
    }
    if (typeof applyRadioPlaybackState === "function") {
      applyRadioPlaybackState(m);
    }
  }

  // Keep the same guarded range element and its listeners across player changes.
  // Embedded players own their iframe, so their station control stays by the picker.
  function positionMusicVolume() {
    const bar = $("musicVolumeBar");
    if (!bar) return;
    if (currentMusicProvider === "radio" && $("radioStatusBanner")) {
      const banner = $("radioStatusBanner");
      if (banner.previousElementSibling !== bar) banner.before(bar);
      return;
    }
    const player = currentMusicProvider === "yandex" && !$("musicMain")?.hidden
      ? $("musicMain")?.querySelector(".player") : null;
    const target = player || $("musicUnifiedBar");
    if (target && bar.parentElement !== target) target.append(bar);
  }

  function applyBootanimState(ba) {
    if (isMidi) return;
    ba = ba || {};
    const mode = ba.mode || "missing";
    const modeBadge = $("bootanimModeBadge");
    if (modeBadge) {
      const labels = {
        openstation: ["OpenStation Max", "badge ok"],
        stock: ["Оригинал Яндекс", "badge"],
        custom: ["Своя заставка", "badge warn"],
        missing: ["Не установлена", "badge warn"]
      };
      const [txt, cls] = labels[mode] || ["Неизвестно", "badge"];
      modeBadge.textContent = txt;
      modeBadge.className = cls;
    }

    const ban = $("bootanimStatusBanner");
    if (ban) {
      const mb = typeof ba.size === "number" && ba.size > 0
        ? ` · ${(ba.size / (1024 * 1024)).toFixed(1)} МБ`
        : "";
      const syncNote = ba.syncWithOta
        ? " · обновляется вместе с OTA"
        : " · защищена от перезаписи при OTA";
      if (mode === "openstation") {
        ban.textContent = `Активна фирменная заставка OpenStation Max${mb}${syncNote}`;
        ban.className = "status-banner ok";
      } else if (mode === "stock") {
        ban.textContent = `Активна оригинальная заставка Яндекс${mb}${syncNote}`;
        ban.className = "status-banner";
      } else if (mode === "custom") {
        ban.textContent = `Установлена ваша заставка${mb}${syncNote}`;
        ban.className = "status-banner";
      } else {
        ban.textContent = "Файл заставки отсутствует на устройстве";
        ban.className = "status-banner warn";
      }
    }

    if ($("otaSyncBootanim") && document.activeElement !== $("otaSyncBootanim") &&
        !saveTimer && !configPushInFlight && !dirtySections.has("ota") &&
        typeof ba.syncWithOta === "boolean") {
      $("otaSyncBootanim").checked = ba.syncWithOta;
    }

    const dis = bootanimBusy;
    if ($("btnBootanimOta")) $("btnBootanimOta").disabled = dis;
    if ($("btnBootanimUpload")) $("btnBootanimUpload").disabled = dis;
    if ($("btnBootanimRestore")) {
      $("btnBootanimRestore").disabled = dis || (!ba.hasStockBackup && mode !== "stock");
    }
    if ($("btnBootanimPreview")) $("btnBootanimPreview").disabled = dis || mode === "missing";
  }

  function applyWifiAdbState(wa, d) {
    if (isMidi) return;
    wa = wa || {};
    const netCfg = d?.config?.network || {};
    const enabled = (wa.enabled !== undefined) ? !!wa.enabled : (netCfg.wifiAdbEnabled !== false);
    const port = wa.port || netCfg.wifiAdbPort || 5555;
    const listening = !!wa.listening;
    const busy = !!(wifiAdbBusy || wa.busy);
    const ipStr = d?.ip && d.ip !== "127.0.0.1" ? d.ip : "";
    const hostStr = d?.hostname || "station-max";
    const cmd = wa.connectCommand || (ipStr ? `adb connect ${ipStr}:${port}` : (wa.mdnsCommand || `adb connect ${hostStr}.local:${port}`));

    const bdg = $("wifiAdbBadge");
    if (bdg) {
      if (busy) {
        bdg.textContent = "Обновление...";
        bdg.className = "badge warn";
      } else if (!enabled) {
        bdg.textContent = "Выключен (USB)";
        bdg.className = "badge";
      } else if (listening) {
        bdg.textContent = `Активен :${port}`;
        bdg.className = "badge ok";
      } else {
        bdg.textContent = "Перезапуск...";
        bdg.className = "badge warn";
      }
    }

    const ban = $("wifiAdbStatusBanner");
    if (ban) {
      if (busy) {
        setSpriteText(ban, "hourglass", "Выполняется настройка службы Wi-Fi ADB...");
        ban.className = "status-banner warn";
      } else if (!enabled) {
        ban.textContent = "Wi-Fi ADB выключен (отладка работает только по USB)";
        ban.className = "status-banner";
      } else if (listening) {
        const pwNote = wa.wifiPowerSaveState === "off"
          ? " · Wi-Fi энергосбережение: выкл"
          : (wa.wifiPowerSaveState === "on" ? " · Wi-Fi энергосбережение: вкл" : "");
        setSpriteText(ban, "check", `Готов: ${cmd}${pwNote}`);
        ban.className = "status-banner ok";
      } else {
        const r = wa.lastRepairReason ? ` (${wa.lastRepairReason})` : "";
        setSpriteText(ban, "hourglass", `Запуск порта :${port}${r}...`);
        ban.className = "status-banner warn";
      }
    }

    if ($("wifiAdbCmd") && document.activeElement !== $("wifiAdbCmd")) {
      $("wifiAdbCmd").value = cmd;
    }
    if ($("wifiAdbCmdRow")) {
      $("wifiAdbCmdRow").style.display = enabled ? "" : "none";
    }
    if ($("wifiAdbEnabled")) {
      if (!busy && document.activeElement !== $("wifiAdbEnabled")) {
        $("wifiAdbEnabled").checked = enabled;
      }
      $("wifiAdbEnabled").disabled = busy;
    }
    if ($("btnRestartWifiAdb")) $("btnRestartWifiAdb").disabled = busy;
  }

  function sameOtaVersion(ota, fwVer) {
    const version = (value) => String(value || "").trim().replace(/^v/i, "");
    const current = version(ota?.installedVersion || fwVer);
    return !!current && current === version(ota?.latestVersion);
  }

  function otaControls(ota) {
    // channel/isBeta describe the station model, not the firmware selected by its owner.
    const track = ["stable", "beta"].includes(ota.releaseTrack) ? ota.releaseTrack : "";
    const busy = !!(ota.busy || ["checking", "downloading", "verifying", "installing", "restarting"].includes(ota.state));
    const locked = busy || otaRequest || otaPendingRestart || !!ota.awaitingBoot;
    const canInstall = !ota.olderBuild && !ota.betaUnavailable && (!track || (ota.latestVersion && ota.state !== "error"));
    return {track, busy, locked, available: !!(canInstall && ota.updateAvailable && ota.latestVersion),
      reinstall: !!(canInstall && !ota.updateAvailable)};
  }

  function applyOtaState(ota, fwVer) {
    ota = ota || {};
    const instVer = ota.installedVersion || fwVer || "—";
    const replacement = sameOtaVersion(ota, fwVer);
    const {track, busy, locked, available, reinstall} = otaControls(ota);
    const chTag = !track && ota.channel ? ` · канал ${ota.channel}` : "";
    const beta = track === "beta";
    if ($("otaTrackRow")) {
      $("otaTrackRow").hidden = !track;
      $("otaTrackChoices").setAttribute("aria-busy", String(busy || otaRequest));
      for (const button of $("otaTrackChoices").querySelectorAll("[data-track]")) {
        const selected = button.dataset.track === track;
        button.classList.toggle("active", selected);
        button.setAttribute("aria-pressed", String(selected));
        button.disabled = locked;
      }
    }
    if ($("otaVersionBadge")) {
      const installedBeta = track ? ota.installedTrack === "beta" : ota.isBeta;
      $("otaVersionBadge").textContent = `v${instVer}${installedBeta ? " · бета" : ""}`;
    }
    const hdrBtn = $("badgeOtaUpdate");
    if (hdrBtn) {
      if (available && !locked) {
        hdrBtn.style.display = "inline-flex";
        hdrBtn.title = replacement ? "Другая сборка той же версии" : "Доступно обновление";
        hdrBtn.setAttribute("aria-label", hdrBtn.title);
        setSpriteText(hdrBtn, "download", beta ? `Бета v${ota.latestVersion}` : replacement ? "Сборка" : `v${ota.latestVersion}`);
      } else {
        hdrBtn.style.display = "none";
      }
    }
    const ban = $("otaStatusBanner");
    if (ban) {
      const st = ota.state || "idle";
      const changedRu = Array.isArray(ota.changedComponents)
        ? ota.changedComponents.map((c) => COMPONENT_RU[c] || c)
        : [];
      const changedList = changedRu.length ? ` (${changedRu.join(", ")})` : "";
      if (st === "checking") {
        setSpriteText(ban, "hourglass", ota.progressText || "Проверка обновлений...");
        ban.className = "status-banner warn";
      } else if (st === "downloading" || st === "verifying" || st === "installing" || st === "restarting") {
        setSpriteText(ban, "download", ota.progressText || "Обновление прошивки...");
        ban.className = "status-banner live";
      } else if (st === "error") {
        setSpriteText(ban, "cross", ota.error || ota.lastError || ota.progressText || "Ошибка обновления");
        ban.className = "status-banner err";
      } else if (ota.awaitingBoot) {
        ban.textContent = "Предыдущая версия сохранена до проверки после перезагрузки.";
        ban.className = "status-banner live";
      } else if (ota.betaUnavailable || ota.olderBuild) {
        ban.textContent = ota.betaUnavailable
          ? "Бета-версий для вашей станции пока нет. Установленная прошивка сохранена."
          : "В этом канале версия старее установленной. Дождитесь следующего обновления.";
        ban.className = "status-banner";
      } else if (available) {
        ban.textContent = beta
          ? `Доступна бета-версия v${ota.latestVersion}${changedList}`
          : replacement
          ? `Доступна другая сборка v${instVer}${changedList}. Установка заменит изменённые компоненты.`
          : `Доступно обновление v${ota.latestVersion || "?"}${changedList}`;
        ban.className = "status-banner warn";
      } else if (st === "up_to_date") {
        setSpriteText(ban, "check", (ota.progressText || ("Установлена последняя версия v" + instVer)) + chTag);
        ban.className = "status-banner ok";
      } else {
        ban.textContent = `Установлена версия v${instVer}${chTag}`;
        ban.className = "status-banner";
      }
    }
    const pw = $("otaProgressWrap");
    const pf = $("otaProgressFill");
    const pl = $("otaProgressLabel");
    if (pw) {
      pw.style.display = busy ? "block" : "none";
      if (pf) pf.style.width = `${Math.max(4, Math.min(100, ota.progressPct || 0))}%`;
      if (pl) pl.textContent = `${ota.progressPct || 0}% · ${ota.progressText || ""}`;
    }
    const cl = $("otaChangelogBox");
    if (cl) {
      if (ota.changelog && !ota.olderBuild && !ota.betaUnavailable && !busy) {
        cl.style.display = "block";
        cl.textContent = `${replacement ? "Описание сборки" : "Что нового"} (v${ota.latestVersion || instVer}) · ${ota.changelog}`;
      } else {
        cl.style.display = "none";
      }
    }
    const wizard = $("wizOtaLiveText");
    if (wizard && ban) {
      wizard.className = ban.className;
      wizard.textContent = ban.textContent + (busy ? ` (${ota.progressPct || 0}%)` :
        available && ota.changelog ? " · " + ota.changelog : "");
    }
    for (const id of ["btnOtaCheck", "btnWizOtaCheck"]) {
      if ($(id)) $(id).disabled = locked;
    }
    for (const id of ["btnOtaInstall", "btnWizOtaInstall"]) {
      if (!$(id)) continue;
      $(id).disabled = locked || !available;
      $(id).style.display = available && !busy ? "inline-flex" : "none";
      if (available) setSpriteText($(id), "download", replacement ? "Заменить сборку" : `Установить v${ota.latestVersion}`);
    }
    if ($("btnOtaReinstall")) {
      $("btnOtaReinstall").disabled = locked || !reinstall;
      $("btnOtaReinstall").style.display = reinstall && !busy ? "inline-flex" : "none";
    }
  }

  let lastWakeWordStatus = {};

  function getWakePhrase() {
    const active = document.querySelector("#astWakePhrasePresets .seg.active")
      || document.querySelector("#wizWakePhrasePresets .seg.active");
    return (active && active.dataset.wphrase === "yandex") ? "yandex" : "alisa";
  }

  function syncWakePhraseUI(phrase) {
    const p = phrase === "yandex" ? "yandex" : "alisa";
    document.querySelectorAll("#astWakePhrasePresets .seg, #wizWakePhrasePresets .seg").forEach((b) => {
      b.classList.toggle("active", (b.dataset.wphrase || "alisa") === p);
    });
  }

  function syncWakePhraseVisibility(showRow) {
    const show = showRow ? "" : "none";
    if ($("astWakePhraseRow")) $("astWakePhraseRow").style.display = show;
    if ($("wizWakePhraseRow")) $("wizWakePhraseRow").style.display = show;
  }

  function syncAssistantNameLabels(name, ww, wakeName) {
    const clean = (name || "").trim() || "Алиса";
    const wwState = ww || lastWakeWordStatus || {};
    const avail = Array.isArray(wwState.availablePhrases) ? wwState.availablePhrases : [];
    const hasStock = avail.length > 0;
    const stockActive = wwState.engine === "stock";
    const stockFallback = !!wwState.stockFallback;
    const phraseName = wakeName || ((stockActive && getWakePhrase() === "yandex") ? "Яндекс" : clean);
    syncWakePhraseVisibility(hasStock);
    document.querySelectorAll(".js-ast-name").forEach((el) => { el.textContent = clean; });
    if ($("sideTabAlice")) $("sideTabAlice").dataset.title = clean;
    if ($("mobTabAlice")) $("mobTabAlice").dataset.title = clean;
    if ($("aliceCardTitle")) $("aliceCardTitle").textContent = "Диалог";
    if ($("astSettingsTitle")) $("astSettingsTitle").textContent = "Голос и обращение";
    if ($("btnAliceTrigger")) $("btnAliceTrigger").textContent = "Начать диалог";
    if ($("btnWizTestSay")) setSpriteText($("btnWizTestSay"), "mic", `Разбудить (${clean})`);
    if ($("aliceTextPrompt")) $("aliceTextPrompt").placeholder = "Сообщение";
    if ($("aliceEmptyHint")) $("aliceEmptyHint").textContent = "Здесь появятся ваши сообщения и ответы.";
    if ($("wizWakeLabel")) $("wizWakeLabel").textContent = `Откликаться на «${phraseName}»`;
    if ($("tmVoiceName")) $("tmVoiceName").textContent = phraseName;
    if ($("haVoiceHint")) $("haVoiceHint").textContent = `Устройства синхронизируются с Home Assistant. Можно сказать: «${phraseName}, выключи свет в гостиной».`;
    if ($("astNameHint")) {
      let engNote;
      if (isMidi) {
        engNote = wwState.ready
          ? "Используется штатный Yandex-споттер («Алиса»)."
          : (wwState.lastError
            ? `Штатный споттер не готов: ${wwState.lastError}`
            : (wwState.status === "disabled"
              ? "Отклик на имя «Алиса» выключен в настройках."
              : "Используется штатный Yandex-споттер («Алиса», запускается…)."));
      } else {
        engNote = stockActive
          ? `Используется штатный Yandex-споттер («${phraseName}»).`
          : (stockFallback
            ? "Штатный споттер недоступен — включён резервный OpenStation KWS."
            : "Используется OpenStation KWS.");
      }
      $("astNameHint").textContent = `Слово активации «${phraseName}». ${engNote}`;
    }
    document.querySelectorAll("#astNamePresets .seg, #wizNamePresets .seg").forEach((b) => {
      b.classList.toggle("active", (b.dataset.aname || "").toLowerCase() === clean.toLowerCase());
    });
    if ($("pageTitle") && document.body.classList.contains("tab-alice")) {
      $("pageTitle").textContent = clean;
    }
  }

  function micInputLabel(engine) {
    const backend = engine?.backend || "";
    if (backend === "paused_muted") return "Микрофон выключен";
    if (backend === "paused_for_app") return "Захват приостановлен";
    if (backend === "alsa_unavailable" || backend === "unavailable") return "Микрофон недоступен";
    if (!(engine?.channels > 0)) return "Ожидание аудиовхода";
    const rate = engine.sampleRate ? " · " + (engine.sampleRate / 1000) + " кГц" : "";
    if (backend === "stock_yandex_vqe_7mic_hwref")
      return "Заводская Yandex VQE · 7 микрофонов · обратная связь динамиков" + rate;
    const parts = [];
    if (backend.endsWith("_vqe")) parts.push("Yandex VQE");
    if (engine.aecEngine === "WebRTC AEC3") {
      const ref = engine.aecReference === "playback"
        ? (engine.aecAligned ? "звук станции, синхронизирован" : "звук станции")
        : "loopback";
      parts.push("AEC3 (" + (engine.aecActive === false ? "ожидание" : ref) + ")");
    }
    if (!parts.length) parts.push(backend.startsWith("alsa") ? "ALSA" : "AAudio");
    if (engine.nsEngine === "WebRTC NS2") parts.push(engine.nsLevel === "adaptive" ? "WebRTC NS2 (адаптивный)" : "WebRTC NS2");
    const erle = engine.aecActive && engine.erleDb >= 1 ? " · ERLE " + engine.erleDb.toFixed(1) + " дБ" : "";
    const delay = engine.aecActive && engine.aecDelayMs > 0 ? " · " + engine.aecDelayMs + " мс" : "";
    const errors = engine.apmErrors > 0 ? " · Ошибок обработки " + engine.apmErrors : "";
    return parts.join(" + ") + erle + delay + rate + errors;
  }

  // ===================== Бэкенд ассистента: Gemini Live / ChatGPT (OpenAI) =====================
  const FALLBACK_PROVIDERS = {
    gemini: {
      id: "gemini", label: "Gemini Live",
      models: ["gemini-4-live", "gemini-3.8-live", "gemini-2.5-flash-native-audio-preview-12-2025"], defaultModel: "gemini-4-live", defaultVoice: "Aoede",
      keyLabel: "Gemini API Key", keyPlaceholder: "AIza... или AQ.Ab8...", keySet: false,
      routeLabel: "Соединение с Gemini", routeSupported: true, routeHint: "", warning: "",
      voices: [
        { id: "Aoede", label: "Aoede (женский, мягкий)", gender: "female", default: true },
        { id: "Kore", label: "Kore (женский, яркий)", gender: "female" },
        { id: "Leda", label: "Leda (женский, живой)", gender: "female" },
        { id: "Zephyr", label: "Zephyr (лёгкий)", gender: "female" },
        { id: "Puck", label: "Puck (мужской, бодрый)", gender: "male" },
        { id: "Charon", label: "Charon (мужской, глубокий)", gender: "male" },
        { id: "Fenrir", label: "Fenrir (мужской, энергичный)", gender: "male" },
        { id: "Orus", label: "Orus (мужской, ровный)", gender: "male" }
      ]
    },
    openai: {
      id: "openai", label: "ChatGPT (OpenAI Realtime)",
      models: ["gpt-realtime-2.1-mini", "gpt-realtime-2.1", "gpt-realtime-1.5", "gpt-realtime-2"], defaultModel: "gpt-realtime-2.1-mini", defaultVoice: "marin",
      keyLabel: "OpenAI API Key", keyPlaceholder: "sk-proj-...", keySet: false,
      routeLabel: "Соединение с OpenAI (свой SNI-прокси)", routeSupported: false, routeHint: "",
      warning: "Доступ к OpenAI через VPN формально нарушает его условия — в августе 2026 массово блокировали аккаунты. Продолжайте на свой риск.",
      voices: [
        { id: "alloy", label: "Alloy (мужской, нейтральный)", gender: "male" },
        { id: "ash", label: "Ash (мужской, сбалансированный)", gender: "male" },
        { id: "ballad", label: "Ballad (мужской, эмоциональный)", gender: "male" },
        { id: "coral", label: "Coral (женский, яркий)", gender: "female" },
        { id: "echo", label: "Echo (мужской, спокойный)", gender: "male" },
        { id: "sage", label: "Sage (женский, мудрый)", gender: "female" },
        { id: "shimmer", label: "Shimmer (женский, мягкий)", gender: "female" },
        { id: "verse", label: "Verse (мужской, харизматичный)", gender: "male" },
        { id: "marin", label: "Marin (женский, плавный)", gender: "female", default: true },
        { id: "cedar", label: "Cedar (мужской, тёплый)", gender: "male" }
      ]
    }
  };
  const VOICE_GENDER_PREFERENCE = {
    gemini: ["Charon", "Fenrir", "Puck", "Orus", "Aoede", "Kore", "Leda", "Zephyr"],
    openai: ["marin", "cedar", "coral", "sage", "shimmer", "ash", "echo", "verse", "ballad", "alloy"]
  };
  const KEY_SAVED_PLACEHOLDER = "Ключ сохранён";
  const GEMINI_MODEL = "gemini-4-live";
  let appliedProvider = "";
  let astVoiceListSig = "";
  let wizVoiceListSig = "";
  let providersSig = "";
  let wizBannerSig = "";
  let wizProxyEdited = false;

  function providerOf(cfgAst) {
    return cfgAst?.mode === "openai" ? "openai" : "gemini";
  }
  function effectiveAssistantConfig(d) {
    const c = { ...(d?.config?.assistant || {}) };
    const p = d?.assistant?.profileOverride;
    if (p?.active) {
      // This field is the activation name, which a persona may intentionally keep.
      c.followUpSec = p.followUpSec ?? c.followUpSec;
      const key = c.mode === "openai" ? "openaiVoice" : c.routing === "chatgpt_oauth" ? "openaiOauthVoice" : "voiceName";
      c[key] = p.effectiveVoiceName || c[key];
    }
    return c;
  }
  function providersFromStatus() {
    const list = state?.assistant?.providers;
    if (Array.isArray(list)) {
      const clean = list.filter((p) => p && typeof p.id === "string");
      if (clean.length) return clean;
    }
    return [FALLBACK_PROVIDERS.gemini];
  }
  function providerEntry(pid) {
    const id = pid === "openai" ? "openai" : "gemini";
    return providersFromStatus().find((p) => p.id === id) || FALLBACK_PROVIDERS[id];
  }
  function activeProvider() {
    return providerEntry(providerOf(state?.config?.assistant));
  }
  function uiProviderMode() {
    return assistantSelection().mode;
  }
  function isChatGptOAuthActive(rawMode, rawRouting) {
    const m = rawMode === undefined ? uiProviderMode() : rawMode;
    const r = rawRouting === undefined ? assistantSelection().routing : rawRouting;
    return m === "gemini" && r === "chatgpt_oauth";
  }
  function voicesForProvider(pid) {
    const id = pid === "openai" ? "openai" : "gemini";
    const a = state?.assistant || {};
    const clean = (list) => (Array.isArray(list) ? list.filter((v) => v && typeof v.id === "string") : []);
    const voiceProv = a.voiceProvider || a.provider;
    if (voiceProv === id && clean(a.voices).length) return clean(a.voices);
    const own = clean(providerEntry(id).voices);
    return own.length ? own : FALLBACK_PROVIDERS[id].voices;
  }
  function requiresVoiceKey(pid, cfgAst) {
    return pid === "openai" || (cfgAst?.routing || "live") === "live";
  }
  function providerKeySet(pid, cfgAst) {
    const c = cfgAst || {};
    const fromCfg = pid === "openai" ? !!c.openaiApiKeySet : !!(c.geminiApiKeySet || c.geminiApiKey);
    return providerEntry(pid).keySet === true || fromCfg;
  }
  function voiceGender(pid, voiceId) {
    const v = voicesForProvider(pid).find((x) => x.id === voiceId);
    if (v && (v.gender === "male" || v.gender === "female")) return v.gender;
    if (MALE_VOICES.has(voiceId)) return "male";
    if (FEMALE_VOICES.has(voiceId)) return "female";
    return "";
  }
  function isMaleVoice(voiceId, pid) {
    return voiceGender(pid || activeProvider().id, voiceId) === "male";
  }
  function isFemaleVoice(voiceId, pid) {
    return voiceGender(pid || activeProvider().id, voiceId) === "female";
  }
  function defaultVoiceFor(pid, gender) {
    const id = pid === "openai" ? "openai" : "gemini";
    const ofGender = voicesForProvider(id).filter((v) => v.gender === gender);
    if (!ofGender.length) return gender === "male" ? "Charon" : "Aoede";
    for (const want of (VOICE_GENDER_PREFERENCE[id] || [])) {
      if (ofGender.some((v) => v.id === want)) return want;
    }
    return (ofGender.find((v) => v.default) || ofGender[0]).id;
  }
  function setBlockVisible(el, show) {
    if (el) el.style.display = show ? "" : "none";
  }
  function fillModelSelect(sel, models, current) {
    if (window.osRealtimeOptions?.(sel, models, current)) return;
    if (!sel) return;
    const list = Array.isArray(models) ? models.filter((m) => typeof m === "string" && m) : [];
    const cur = (current || "").trim();
    const opts = list.slice();
    if (cur && !opts.includes(cur)) opts.unshift(cur);
    const sig = opts.join("\n");
    if (sel.dataset.sig !== sig) {
      sel.innerHTML = "";
      opts.forEach((m) => {
        const o = document.createElement("option");
        o.value = m;
        o.textContent = list.includes(m) ? m : `${m} (своя)`;
        sel.appendChild(o);
      });
      sel.dataset.sig = sig;
    }
    if (cur && sel.value !== cur) sel.value = cur;
  }
  function rebuildVoiceSelect(sel, voices, preferred) {
    if (!sel) return;
    const prev = sel.value;
    sel.innerHTML = "";
    voices.forEach((v) => {
      const o = document.createElement("option");
      o.value = v.id;
      o.textContent = v.label || v.id;
      sel.appendChild(o);
    });
    const ids = voices.map((v) => v.id);
    const def = (voices.find((v) => v.default) || voices[0] || {}).id || "";
    sel.value = (preferred && ids.includes(preferred)) ? preferred
      : (prev && ids.includes(prev)) ? prev : def;
  }
  function syncProviderOptions() {
    const list = providersFromStatus();
    const sig = list.map((p) => p.id).join(",");
    if (sig === providersSig) return;
    providersSig = sig;
    const allow = list.some((p) => p.id === "openai");
    ["astMode", "wizProvider"].forEach((id) => {
      const sel = $(id);
      const opt = sel ? Array.from(sel.options).find((x) => x.value === "openai") : null;
      if (!opt) return;
      const hide = !allow && sel.value !== "openai";
      opt.hidden = hide;
      opt.disabled = hide;
    });
  }
  function applyProviderFields(rawMode, opts) {
    const o = opts || {};
    const pid = providerOf({ mode: rawMode === undefined ? uiProviderMode() : rawMode });
    const prov = providerEntry(pid);
    const isOpenAi = pid === "openai";
    const cfgAst = effectiveAssistantConfig(state);
    const changed = appliedProvider !== pid;
    if (changed && appliedProvider) {
      if ($("astApiKey")) $("astApiKey").value = "";
      if ($("wizApiKey")) $("wizApiKey").value = "";
    }
    appliedProvider = pid;
    const choice = $("astMode").value;
    $("astDeliveryRow").hidden = !["openai","chatgpt_oauth"].includes(choice) || !cfgAst.openaiDelivery;
    if (cfgAst.openaiDelivery && !configPushInFlight && !dirtySections.has("assistantDelivery") &&
        $("astDelivery").value !== cfgAst.openaiDelivery) {
      $("astDelivery").value = cfgAst.openaiDelivery;
      $("astDeliveryStatus").textContent = "";
    }
    describeDelivery();
    const hideKey = ["chatgpt_oauth", "off", "wyoming"].includes(choice);
    $("astKeyRow").hidden = hideKey;
    $("wizApiKey").closest(".form-row").hidden = hideKey;
    $("btnWizTestGemini").hidden = ["off", "wyoming"].includes(choice);
    if (hideKey || changed) {
      $("astApiKey").value = "";
      $("wizApiKey").value = "";
      $("btnSaveAssistantKey").hidden = true;
      $("astApiKey").type = $("wizApiKey").type = "password";
      $("btnToggleKeyVis").textContent = $("btnWizToggleKey").textContent = "Показать";
    }
    document.querySelectorAll("#tab-alice [data-provider], #wizStep4 [data-provider]").forEach((el) => {
      setBlockVisible(el, !hideKey && el.dataset.provider === pid);
    });

    const keyLabel = prov.keyLabel || (isOpenAi ? "OpenAI API Key" : "Gemini API Key");
    const keyPlaceholder = providerKeySet(pid, cfgAst) ? KEY_SAVED_PLACEHOLDER
      : (isOpenAi ? (prov.keyPlaceholder || "sk-proj-...") : "Вставьте Gemini API key");
    if ($("astApiKeyLabel")) $("astApiKeyLabel").textContent = keyLabel;
    if ($("astApiKey")) $("astApiKey").placeholder = keyPlaceholder;
    if ($("wizApiKeyLabel")) $("wizApiKeyLabel").textContent = keyLabel;
    if ($("wizApiKey")) $("wizApiKey").placeholder = keyPlaceholder;

    const routeOn = isOpenAi && prov.routeSupported === true;
    setBlockVisible($("astOpenAiProxyRow"), routeOn);
    if ($("astOpenAiProxyLabel") && prov.routeLabel) $("astOpenAiProxyLabel").textContent = prov.routeLabel;
    if ($("astOpenAiProxyHint")) $("astOpenAiProxyHint").textContent = prov.routeHint || "";

    const warning = isOpenAi ? (prov.warning || "") : "";
    ["astOpenAiWarning", "wizOpenAiWarning"].forEach((id) => {
      const el = $(id);
      if (!el) return;
      el.textContent = warning;
      el.hidden = !warning;
    });
    $("astModel").closest(".form-row").hidden = hideKey;
    const isWyoming = (rawMode ?? uiProviderMode()) === "wyoming";
    if ($("goToWyoming")) $("goToWyoming").hidden = !isWyoming;
    if ($("wyoPulsarMode")) $("wyoPulsarMode").hidden = isWyoming;
    if ($("wizProviderHint")) $("wizProviderHint").hidden = !isOpenAi;

    if ($("astModelLabel")) {
      $("astModelLabel").htmlFor = isOpenAi ? "astModel" : "astFreeLive";
      $("astModelLabel").textContent = isOpenAi ? "Модель OpenAI Realtime" : "Модель Gemini Live";
    }
    if ($("astModelHint")) {
      $("astModelHint").textContent = isOpenAi
        ? "Выберите модель из списка или введите название вручную."
        : "В списке только модели с бесплатным тарифом. Поиск работает через RSS без Google Search.";
    }
    const modelNow = isOpenAi ? (cfgAst.openaiModel || prov.defaultModel || "") : (cfgAst.geminiModel || GEMINI_MODEL);
    if ($("astModel") && (changed || (o.populate && !saveTimer)) && document.activeElement !== $("astModel")) {
      $("astModel").value = modelNow;
    }
    if (isOpenAi) fillModelSelect($("astOpenAiModel"), prov.models, $("astModel")?.value.trim() || modelNow);
    $("astModel").hidden = !isOpenAi;
    $("astFreeLive").hidden = isOpenAi;
    const freeAgent = !isOpenAi && !hideKey;
    $("astAgentModel").hidden = freeAgent;
    $("astFreeAgent").hidden = !freeAgent;
    $("astAgentModelLabel").htmlFor = freeAgent ? "astFreeAgent" : "astAgentModel";
    if (changed || (o.populate && !saveTimer && !dirtySections.has("assistant"))) {
      if (!isOpenAi && document.activeElement !== $("astFreeLive")) {
        $("astFreeLive").value = String(modelNow).replace(/^models\//, "")
          .replace(/^gemini-2\.5-flash-native-audio-preview$/, "gemini-2.5-flash-native-audio-preview-12-2025");
        if (!$("astFreeLive").value) $("astFreeLive").value = GEMINI_MODEL;
      }
      if (freeAgent && document.activeElement !== $("astFreeAgent")) {
        $("astFreeAgent").value = cfgAst.agentModel || "";
        if (!$("astFreeAgent").value) $("astFreeAgent").value = "gemini-3.6-flash";
      }
    }

    const oauthActive = isChatGptOAuthActive(rawMode === undefined ? uiProviderMode() : rawMode);
    const astVoicePid = (isOpenAi || oauthActive) ? "openai" : "gemini";
    const astVoices = voicesForProvider(astVoicePid);
    const astSig = astVoicePid + ":" + astVoices.map((v) => v.id).join(",");
    if (astSig !== astVoiceListSig) {
      astVoiceListSig = astSig;
      const astPreferred = oauthActive
        ? ($("astOauthVoice")?.value || cfgAst.openaiOauthVoice || "marin")
        : (isOpenAi ? (cfgAst.openaiVoice || prov.defaultVoice) : (cfgAst.voiceName || prov.defaultVoice));
      rebuildVoiceSelect($("astVoice"), astVoices, astPreferred);
    }

    const wizVoices = astVoices;
    const wizSig = astSig;
    if (wizSig !== wizVoiceListSig) {
      wizVoiceListSig = wizSig;
      const wizPreferred = oauthActive ? (cfgAst.openaiOauthVoice || "marin")
        : isOpenAi ? (cfgAst.openaiVoice || prov.defaultVoice) : (cfgAst.voiceName || prov.defaultVoice);
      rebuildVoiceSelect($("wizVoice"), wizVoices, wizPreferred);
    }

    syncProviderOptions();
  }

  function wakeAvailability(ast, cfgAst) {
    // The model stays loaded when the microphone is muted. A live conversation
    // can pause detection temporarily without muting the microphone.
    const ww = ast?.wakeWord || {};
    const muted = !!ast?.micMuted || ww.status === "paused_muted";
    const off = cfgAst?.wakeWordEnabled === false || ww.enabled === false || ww.status === "disabled";
    const ready = !!ww.ready && !muted && !off && !ww.paused && ww.status !== "error";
    return { muted, off, ready };
  }
  function applyAliceBanner(astState, ast, cfgAst) {
    const cleanName = (ast?.profileOverride?.name || cfgAst?.name || "").trim() || "Алиса";
    const ww = ast?.wakeWord || {};
    lastWakeWordStatus = ww;
    syncWakePhraseUI(cfgAst?.wakePhrase || "alisa");
    syncAssistantNameLabels(cleanName, ww, ast?.profileOverride?.effectiveWakeName);
    const stockActive = ww.engine === "stock";
    const phraseName = ast?.profileOverride?.effectiveWakeName || ((stockActive && (ww.phrase === "яндекс" || getWakePhrase() === "yandex")) ? "Яндекс" : cleanName);
    const stRu = ALICE_STATE_RU[astState] || astState;
    const qb = $("btnQuickAlice");
    if (qb) {
      qb.textContent = `${cleanName}: ${stRu}`;
      qb.classList.toggle("active", !!(ast?.active));
    }
    const avail = Array.isArray(ww.availablePhrases) ? ww.availablePhrases : null;
    document.querySelectorAll("#astWakePhrasePresets .seg, #wizWakePhrasePresets .seg").forEach((b) => {
      const key = (b.dataset.wphrase === "yandex") ? "яндекс" : "алиса";
      const ok = !avail || avail.includes(key);
      b.disabled = !ok;
      b.style.opacity = ok ? "" : "0.45";
      b.title = ok ? "" : "Модель этого слова не установлена";
    });
    const wakeStats = $("astWakeStats");
    if (wakeStats) {
      if (ww.lastError && !ww.ready) {
        wakeStats.textContent = `Ошибка отклика: ${ww.lastError}`;
      } else {
        wakeStats.textContent = ww.ready && ww.idleGuard
          ? `С запуска отфильтровано упоминаний — ${ww.ignoredMentions || 0}, шумов — ${ww.ignoredNoise || 0}, повторов из динамика — ${ww.ignoredPlayback || 0}.`
          : "";
      }
    }
    const ezhStats = $("astGigaEzhStats");
    if (ezhStats && ww.gigaEzh) {
      const gz = ww.gigaEzh;
      if (!gz.installed) {
        ezhStats.textContent = "Модель или библиотека TFLite не установлена (/data/local/openstation/models/gigaedge/).";
      } else if (gz.loaded) {
        const ms = Number(gz.avgInvokeMs || 0).toFixed(1);
        const sc = Number(gz.lastScore || 0).toFixed(3);
        const mx = Number(gz.maxScore || 0).toFixed(3);
        ezhStats.textContent = `Активна · ${ms} мс/шаг · score ${sc} (пик ${mx}) · срабатываний: ${gz.detections || 0}`;
      } else if (gz.lastError) {
        ezhStats.textContent = `Ошибка: ${gz.lastError}`;
      } else {
        ezhStats.textContent = "Установлена (выключена).";
      }
    }
    const bww = $("badgeWakeWord");
    const { muted: micMuted, off: wwCfgOff, ready: wakeReady } = wakeAvailability(ast, cfgAst);
    if (bww) {
      if (wakeReady) {
        bww.textContent = ww.stockFallback ? "Резервный отклик" : "Отклик на имя включён";
        bww.className = "badge " + (ww.stockFallback ? "warn" : "ok");
        bww.title = "";
      } else if (micMuted) {
        bww.textContent = "Микрофон выключен";
        bww.className = "badge warn";
        bww.title = "Включите микрофон, чтобы говорить с ассистентом";
      } else if (wwCfgOff) {
        bww.textContent = "Отклик на имя выключен";
        bww.className = "badge warn";
        bww.title = `Включите отклик на имя «${phraseName}» в настройках ассистента`;
      } else if (ww.paused) {
        bww.textContent = "Отклик на паузе";
        bww.className = "badge";
        bww.title = "";
      } else if (ww.status === "error" || ww.lastError) {
        bww.textContent = "Отклик недоступен";
        bww.className = "badge err";
        bww.title = ww.lastError || "Помощник отклика не запустился";
      } else if (ww.status === "stock_waiting") {
        bww.textContent = "Запуск отклика…";
        bww.className = "badge warn";
        bww.title = "Инициализация штатного споттера «Алиса»";
      } else {
        bww.textContent = "Отклик на имя выключен";
        bww.className = "badge warn";
        bww.title = ww.lastError || "";
      }
    }
    const agentOn = (ast && typeof ast.agentMode === "boolean") ? ast.agentMode : !!cfgAst?.agentMode;
    const bag = $("badgeAgentMode");
    if (bag) {
      bag.textContent = agentOn ? "Агент ADB: ВКЛ" : "Агент ADB: выкл";
      bag.className = "badge " + (agentOn ? "live" : "");
    }
    const bsp = $("badgeSpeakerProfile");
    if (bsp) {
      const sp = ast?.speakerProfile || {};
      if (sp.enabled === false) {
        bsp.textContent = "Собеседник: выкл";
        bsp.className = "badge";
      } else if (sp.category === "male") {
        bsp.textContent = `Собеседник: Мужчина (${sp.pitchHz || "--"} Гц)`;
        bsp.className = "badge ok";
      } else if (sp.category === "female") {
        bsp.textContent = `Собеседник: Женщина (${sp.pitchHz || "--"} Гц)`;
        bsp.className = "badge ok";
      } else if (sp.category === "child") {
        bsp.textContent = `Собеседник: Ребёнок (${sp.pitchHz || "--"} Гц)`;
        bsp.className = "badge live";
      } else {
        bsp.textContent = "Собеседник: --";
        bsp.className = "badge";
      }
    }
    const ban = $("aliceStatusBanner");
    if (ban) {
      const pid = providerOf(cfgAst);
      const prov = providerEntry(pid);
      const isVoiceMode = !!cfgAst && (cfgAst.mode === "gemini" || cfgAst.mode === "openai");
      const isOauthRoute = !!cfgAst && cfgAst.mode === "gemini" && cfgAst.routing === "chatgpt_oauth";
      const oauthLogged = !!ast?.chatgptOAuth?.loggedIn;
      const needsOauth = isOauthRoute && !oauthLogged;
      const deepSeek = deepSeekStatus(cfgAst);
      const needsDeepSeek = !!deepSeek?.target;
      const needsKey = !isOauthRoute && isVoiceMode && requiresVoiceKey(pid, cfgAst) && !providerKeySet(pid, cfgAst);
      const goBtn = $("goToVoiceKey");
      if (goBtn) {
        goBtn.hidden = !(needsKey || needsOauth || needsDeepSeek);
        goBtn.textContent = needsOauth ? "Войти в ChatGPT" : needsDeepSeek ? "Настроить DeepSeek" : "Ввести ключ";
        goBtn.dataset.target = needsOauth ? "btnCgOauthLogin" : deepSeek?.target || "astApiKey";
      }
      $("btnAliceTrigger").classList.toggle("btn-accent", !needsKey && !needsOauth && !needsDeepSeek);
      $("btnAliceTrigger").disabled = micMuted;
      $("btnAliceStop").classList.toggle("inactive", !ast?.active);
      if (ast?.lastError) {
        ban.textContent = `Ошибка: ${ast.lastError}`;
        ban.className = "status-banner err";
      } else if (needsOauth) {
        ban.textContent = "Для режима ChatGPT (OAuth) выполните вход в блоке «Модель и способ подключения».";
        ban.className = "status-banner warn";
      } else if (needsDeepSeek) {
        ban.textContent = deepSeek.text;
        ban.className = "status-banner warn";
      } else if (needsKey) {
        ban.textContent = `Для голосового диалога нужен ${prov.keyLabel || "ключ API"}.`;
        ban.className = "status-banner warn";
      } else if (ast?.active) {
        ban.textContent = `${cleanName}: ${stRu}`;
        ban.className = "status-banner live";
      } else if (micMuted) {
        ban.textContent = "Отправьте вопрос текстом или включите микрофон для разговора.";
        ban.className = "status-banner warn";
      } else {
        ban.textContent = wakeReady
          ? `Скажите «${phraseName}» или нажмите «Начать диалог».`
          : "Чтобы поговорить, нажмите «Начать диалог».";
        ban.className = "status-banner " + (wakeReady ? "ok" : "");
      }
    }
  }

  function formatTrimLabel(trimSteps) {
    const t = Number.isFinite(trimSteps) ? trimSteps : 0;
    const db = (t * 0.5).toFixed(1);
    const sign = t >= 0 ? "+" : "";
    return `${sign}${db} дБ`;
  }

  const ttsDraftDirty = {}, ttsDraftRev = {}; // unsaved non-secret state per preset; secrets are never cached
  let sttDraftDirty = false, sttDraftRev = 0;
  function cacheTtsDraft(p) {
    if (!TTS_PROVIDER_IDS.includes(p)) return;
    ttsDraftByProvider[p] = { url: $("astTtsUrl")?.value || "", model: $("astTtsModel")?.value || "", voice: $("astTtsVoice")?.value || "" };
  }
  function noteSpeechEdit(id) {
    if (id.startsWith("astStt")) { sttDraftDirty = true; sttDraftRev++; }
    else if (id !== "astTtsBackend" && TTS_PROVIDER_IDS.includes(ttsUiProvider)) {
      ttsDraftDirty[ttsUiProvider] = true; ttsDraftRev[ttsUiProvider] = (ttsDraftRev[ttsUiProvider] || 0) + 1;
    }
  }
  function syncSpeechFields(cfgAst, populateInputs = false) {
    const ttsOpt = ttsOptionFromConfig(cfgAst);
    const customOpt = ttsCustomProviderFromConfig(cfgAst);
    const hasDirtyTts = Object.keys(ttsDraftDirty).some((k) => ttsDraftDirty[k]);
    // Refresh clean cached presets from server without touching unsaved preset drafts.
    for (const k of Object.keys(ttsDraftByProvider)) if (!ttsDraftDirty[k]) delete ttsDraftByProvider[k];
    if (!ttsDraftDirty[customOpt] && (cfgAst.ttsBackend === "custom" || String(cfgAst.ttsUrl || "").trim())) ttsDraftByProvider[customOpt] = {
      url: cfgAst.ttsUrl || "", model: cfgAst.ttsModel || TTS_PRESETS[customOpt].model, voice: cfgAst.ttsVoice || TTS_PRESETS[customOpt].voice
    };
    // Any unsent speech draft keeps current DOM drafts (and typed keys) safe from telemetry/autosave.
    if (!populateInputs && (sttDraftDirty || hasDirtyTts)) return;
    if ($("astSttBackend")) $("astSttBackend").value = cfgAst.sttBackend === "custom" ? "custom" : "stock";
    if ($("astTtsBackend")) $("astTtsBackend").value = ttsOpt;
    ttsUiProvider = ttsOpt;
    ttsLegacyInferred = !TTS_PROVIDER_IDS.includes(cfgAst?.ttsProvider);
    if ($("astSttUrl")) $("astSttUrl").value = cfgAst.sttUrl || "";
    if ($("astSttModel")) $("astSttModel").value = cfgAst.sttModel || "whisper-1";
    const src = ttsDraftByProvider[ttsOpt === "stock" ? customOpt : ttsOpt];
    if ($("astTtsUrl")) $("astTtsUrl").value = src?.url || "";
    if ($("astTtsVoice")) $("astTtsVoice").value = src?.voice ?? TTS_PRESETS[ttsOpt]?.voice ?? "alloy";
    if ($("astTtsModel")) $("astTtsModel").value = src?.model || TTS_PRESETS[ttsOpt]?.model || "tts-1";
    updateSpeechBackendFieldVisibility();
    for (const [inpId, clrId, isSet] of [["astSttApiKey", "astSttApiKeyClear", cfgAst.sttApiKeySet], ["astTtsApiKey", "astTtsApiKeyClear", cfgAst.ttsApiKeySet]]) {
      const inp = $(inpId);
      if (inp) {
        inp.value = "";
        inp.placeholder = isSet ? "Ключ сохранён — оставьте пустым" : "Ключ не задан";
      }
      if ($(clrId)) $(clrId).checked = false;
    }
  }

  const TTS_PROVIDER_IDS = ["fish", "elevenlabs", "audiocpp", "openai"];
  const TTS_PRESETS = {
    fish: { url: "https://api.fish.audio/v1/tts", model: "s3-pro", voice: "", voicePh: "reference_id голоса Fish Audio (не alloy)",
      hint: "Fish Audio: голос — reference_id из Fish (не alloy). HTTP: POST origin + /v1/tts (предпочтительно HTTPS); Check/Preview: WS /v1/tts/live." },
    elevenlabs: { url: "https://api.elevenlabs.io", model: "eleven_multilingual_v2", voice: "", voicePh: "voice_id голоса ElevenLabs",
      hint: "ElevenLabs: укажите свой voice_id в поле «Голос TTS» (подсказки — кнопка «Список»). Модель eleven_multilingual_v2 или другая из списка." },
    audiocpp: { url: "", model: "tts-1", voice: "alloy", urlPh: "http://192.168.1.20:8000/v1", voicePh: "alloy или голос сервера",
      hint: "audio.cpp (self-hosted): введите адрес своего локального сервера (поле редактируемое, пример — http://192.168.1.20:8000/v1). Запрос идёт на POST {адрес}/v1/audio/speech. Адрес чужого ПК не подставляется; ключи других сервисов не переносятся." },
    openai: { url: "https://api.openai.com/v1", model: "tts-1", voice: "alloy", voicePh: "alloy",
      hint: "OpenAI Compatible: POST {ttsUrl}/v1/audio/speech (PCM 24 кГц). Подставлены стандартные адрес, tts-1 и alloy — всё редактируется." }
  };
  let ttsUiProvider = "";
  let ttsLegacyInferred = false; // true while dropdown shows URL-inferred provider with saved ttsProvider === ''
  const ttsDraftByProvider = {}; // session-only {url, model, voice} per provider so stock round-trips keep settings
  function selectedTtsProvider() {
    const v = $("astTtsBackend")?.value || "";
    if (!TTS_PROVIDER_IDS.includes(v) || ttsLegacyInferred) return ""; // '' = legacy URL auto-detect
    return v;
  }
  function ttsOptionFromConfig(cfgAst) {
    return cfgAst?.ttsBackend === "custom" ? ttsCustomProviderFromConfig(cfgAst) : "stock";
  }
  function ttsCustomProviderFromConfig(cfgAst) {
    if (TTS_PROVIDER_IDS.includes(cfgAst?.ttsProvider)) return cfgAst.ttsProvider;
    // Mirror daemon validate_http_base: lowercase host, strip trailing '/', strip one trailing '/v1', EL before Fish.
    const raw = String(cfgAst.ttsUrl || "").trim();
    const schemeEnd = raw.indexOf("://");
    const rest = schemeEnd >= 0 ? raw.slice(schemeEnd + 3) : raw;
    const slash = rest.indexOf("/");
    const authority = (slash < 0 ? rest : rest.slice(0, slash)).toLowerCase();
    let host = authority;
    if (host.startsWith("[")) host = host.slice(1, host.indexOf("]") > 0 ? host.indexOf("]") : undefined);
    else host = host.split(":")[0];
    let path = slash < 0 ? "" : rest.slice(slash);
    while (path.endsWith("/")) path = path.slice(0, -1);
    if (path.endsWith("/v1")) {
      path = path.slice(0, -3);
      while (path.endsWith("/")) path = path.slice(0, -1);
    }
    const el = host === "api.elevenlabs.io" || (host.length > 14 && host.endsWith(".elevenlabs.io")) || path.includes("/text-to-speech");
    const fish = !el && (host === "api.fish.audio" || path.endsWith("/v1/tts"));
    if (el) return "elevenlabs";
    if (fish) return "fish";
    return "openai";
  }
  function syncTtsProviderHint() {
    const v = $("astTtsBackend")?.value || "", p = TTS_PRESETS[v];
    if ($("astTtsUrl")) $("astTtsUrl").placeholder = p?.urlPh || p?.url || "https://api.fish.audio/v1/tts или http://host:port/v1";
    if ($("astTtsVoice")) $("astTtsVoice").placeholder = p?.voicePh || "alloy, reference_id или voice_id";
    if ($("astTtsProviderHint")) $("astTtsProviderHint").textContent = p ? p.hint : "";
  }
  function onTtsBackendSelect() {
    const next = $("astTtsBackend")?.value || "";
    if (next !== ttsUiProvider) {
      cacheTtsDraft(ttsUiProvider);
      if ($("astTtsApiKey")) $("astTtsApiKey").value = ""; if ($("astTtsApiKeyClear")) $("astTtsApiKeyClear").checked = false; // never carry keys or pending deletion across providers
      const src = ttsDraftByProvider[next] || TTS_PRESETS[next];
      if (src) {
        if ($("astTtsUrl")) $("astTtsUrl").value = src.url;
        if ($("astTtsModel")) $("astTtsModel").value = src.model;
        if ($("astTtsVoice")) $("astTtsVoice").value = src.voice;
      }
      ttsUiProvider = next;
      ttsDraftDirty[next] = true; // explicit preset/stock choice stays selected until saved
      ttsDraftRev[next] = (ttsDraftRev[next] || 0) + 1;
    }
    ttsLegacyInferred = false; // user explicitly picked this provider
    updateSpeechBackendFieldVisibility();
  }

  function applyTelemetry(d, populateInputs) {
    if (!d) return;
    state = d;
    syncSettingsRecovery(d);
    if (d.setupSchema === 1 && !d.settingsReadFailed &&
        (d.config?.setupCompleted === false || d.setupManual || $("osFirstRun"))) {
      if (!$("osFirstRun")) enterStationSetup(false);
      return;
    }
    if (!isMidi && (d.platform === "midi" || d.hasAndroid === false)) applyMidiUi();
    if (!isOne && d.platform === "one") applyOneUi();
    window.osMusicPreference?.(d.config?.assistant?.announceMusic, d.settingsReadFailed);
    const hw = d.hardware || {};
    const cfg = d.config || {};
    const au = d.audio || {};
    const ast = d.assistant || {};
    const wyo = d.wyoming || {};
    const mq = d.mqtt || {};

    if ($("sysSubtitle")) {
      const ip = d.ip && !/^(?:local|localhost|0\.0\.0\.0|127\..*|::1)$/i.test(d.ip) ? d.ip : "";
      $("sysSubtitle").textContent = [ip || "Адрес в сети пока не получен", (d.hostname || defaultHostLabel()) + ".local"].join(" · ");
    }
    if (typeof au.volumePercent === "number" && desiredVolume === null && !volumeSending) {
      confirmVolume(au.volumePercent);
    }

    if ($("ringBrightnessVal")) {
      const actual = Number.isFinite(hw.effectiveBrightness);
      const raw = actual ? hw.effectiveBrightness : cfg.ledRing?.brightness;
      $("ringBrightnessVal").textContent = Number.isFinite(raw)
        ? Math.round(Math.max(0, Math.min(255, raw)) * 100 / 255) + "%" : "—";
      $("ringBrightnessVal").nextElementSibling.textContent = actual ? "яркость" :
        Number.isFinite(raw) ? "задано" : "нет данных";
    }

    if ($("fb5StatusBanner")) {
      const rec = typeof hw.fb5Recoveries === "number" ? hw.fb5Recoveries : 0;
      if (hw.fb5Present) {
        $("fb5StatusBanner").textContent = rec > 0
          ? `Экранчик часов активен · автовосстановлений: ${rec}`
          : "Экранчик часов активен";
        $("fb5StatusBanner").className = "status-banner ok";
      } else {
        $("fb5StatusBanner").textContent = rec > 0
          ? `Передний экранчик восстанавливается (${rec})...`
          : "Передний экранчик отключён";
        $("fb5StatusBanner").className = "status-banner warn";
      }
    }

    const muted = au.micHardwareMuted || cfg.audio?.micMuted;
    if ($("btnQuickMute")) {
      $("btnQuickMute").textContent = au.micHardwareMuted ? "Микрофон выключен кнопкой" :
        muted ? "Включить микрофон" : "Выключить микрофон";
      $("btnQuickMute").className = "btn btn-sm btn-danger" + (muted ? " active" : "");
    }

    const bt = d.bluetooth || {};
    if ($("btnQuickBt")) {
      const btOn = !!(bt.enabled);
      const btDisc = !!(bt.discoverable);
      if (btDisc) {
        const rem = bt.discoverableRemainingSec ?? 0;
        setSpriteText($("btnQuickBt"), "bluetooth", rem > 0 ? `Виден по Bluetooth · ${rem} с` : "Виден по Bluetooth");
        $("btnQuickBt").className = "btn btn-sm btn-accent active";
      } else if (btOn) {
        setSpriteText($("btnQuickBt"), "bluetooth", "Выключить Bluetooth");
        $("btnQuickBt").className = "btn btn-sm btn-accent";
      } else {
        setSpriteText($("btnQuickBt"), "bluetooth", "Включить Bluetooth");
        $("btnQuickBt").className = "btn btn-sm";
      }
    }
    if ($("btnRemoteBtToggle")) {
      const btOn = !!(bt.enabled);
      const btDisc = !!(bt.discoverable);
      setSpriteText($("btnRemoteBtToggle"), "bluetooth", btDisc
        ? "BT-колонка: Видна"
        : (btOn ? "BT-колонка: ВКЛ" : "BT-колонка: ВЫКЛ"));
      $("btnRemoteBtToggle").className = "btn btn-sm" + (btOn ? " btn-accent" : "");
    }

    // Mic & VQE DSP monitor
    const eng = au.engine || {};
    const monoRms = typeof eng.monoRms === "number" ? eng.monoRms : 0;
    const noiseFloor = typeof eng.noiseFloor === "number" ? eng.noiseFloor : 0;
    const vadActive = !!(ast.wakeWord?.vadSpeech);

    if ($("badgeMicDsp")) {
      $("badgeMicDsp").textContent = micInputLabel(eng);
    }
    if ($("metricMonoRms")) {
      $("metricMonoRms").textContent = `${Math.round(monoRms)} RMS`;
    }
    if ($("metricNoiseFloor")) {
      $("metricNoiseFloor").textContent = `${Math.round(noiseFloor)} RMS`;
    }
    if ($("metricVad")) {
      if (vadActive) setSpriteText($("metricVad"), "mic", "Слышу голос");
      else $("metricVad").textContent = "Тишина";
      $("metricVad").style.color = vadActive ? "var(--success)" : "var(--muted)";
    }
    if ($("vuMeterFill")) {
      let pct = 0;
      if (monoRms > 0) {
        pct = Math.min(100, Math.max(2, Math.round((Math.log10(monoRms + 1) / Math.log10(30000)) * 100)));
      }
      $("vuMeterFill").style.width = `${pct}%`;
      if ($("vuMeterPeak")) {
        $("vuMeterPeak").style.left = `${pct}%`;
      }
    }
    if ($("micDiagHint")) {
      const mixer = au.mixer || {};
      const diag = au.diag || {};
      const capErr = eng.captureError || "";
      const playErr = eng.playbackError || "";
      const capDetail = eng.captureErrorDetail || eng.aaudioCaptureError || "";
      const playDetail = eng.playbackErrorDetail || eng.aaudioPlaybackError || "";
      const cardsSummary = diag.cardsSummary || mixer.cardsSummary || eng.cardsSummary || "";
      const hwMissing =
        mixer.hwCardPresent === false ||
        mixer.cardReady === false ||
        eng.pcmCardPresent === false ||
        capErr === "no_pcm_device" ||
        playErr === "no_pcm_device";
      const onlyLoopback =
        hwMissing &&
        /loopback/i.test(cardsSummary) &&
        !/augesound|meson/i.test(cardsSummary);
      let diagMsg = "";
      if (onlyLoopback) {
        const dtLoaded = diag.loadedDtId && diag.loadedDtId !== diag.dtId ? ` (загружен ${diag.loadedDtId})` : "";
        const dtNow = (diag.dtId || "неизвестно") + dtLoaded;
        const revNow = diag.hwRevision || "?";
        const i2cNow = diag.i2cAudio || "кодеки не обнаружены";
        const noDrv = i2cNow.includes("(no-drv)");
        const jtagSyHint = /2-002a:sy6045s\(no-drv\)/i.test(i2cNow) && /2-002b:sy6045s(?!\(no-drv\))/i.test(i2cNow);
        diagMsg = `Звуковая карта AML-AUGESOUND не найдена — в ALSA активна только заглушка Loopback (${cardsSummary}). ` +
          (jtagSyHint
            ? `Усилитель SY6045S 2-002a не получил reset GPIO (I2C: ${i2cNow}; DTB: ${dtNow}, rev=${revNow}) — возможен конфликт драйвера JTAG (gpio-503) или неисправность шлейфа/питания платы звука; перезагрузите станцию.`
            : (noDrv
                ? `Кодеки текущего DTB не привязались на шине I2C (I2C: ${i2cNow}; DTB: ${dtNow}, rev=${revNow}) — возможен конфликт JTAG, несовпадение DTB или отсутствие питания платы звука.`
                : `Проверьте DTB (сейчас: ${dtNow}, rev=${revNow}; I2C: ${i2cNow}) или шлейф/питание платы звука.`));
        if (playDetail || capDetail) diagMsg += ` [${capDetail || playDetail}]`;
      } else if (hwMissing) {
        const dtNow = diag.dtId ? ` · DTB: ${diag.dtId}` : "";
        const cs = cardsSummary ? ` · карты ALSA: ${cardsSummary}` : "";
        const i2cNow = diag.i2cAudio ? ` · I2C: ${diag.i2cAudio}` : "";
        diagMsg = `Нет звуковой карты AML-AUGESOUND (/dev/snd/pcmC* отсутствует${dtNow}${cs}${i2cNow}): проверьте шлейф или питание платы микрофонов и усилителей.`;
      } else {
        const parts = [];
        const curCaptureMode = cfg.audio?.captureMode || $("captureMode")?.value || "aaudio";
        if (eng.backend === "alsa_unavailable" && capErr) {
          if (capErr === "device_busy") {
            const holder = eng.captureBusyHolder ? `, устройство держит ${eng.captureBusyHolder}` : "";
            if (eng.halRecoveryExhausted || eng.halRecoveryGaveUp) {
              const maxAtt = eng.halRecoveryMaxAttempts || 3;
              const actionHint = curCaptureMode === "aaudio"
                ? "Нажмите «Перезапустить аудиослужбу Android» или переключитесь на прямой ALSA."
                : "Нажмите «Перезапустить аудиослужбу Android» или перезагрузите станцию, если служба не освобождает устройство.";
              const retryNote = eng.halRecoveryGaveUp
                ? "Автоматические попытки исчерпаны — дальше только вручную."
                : `Быстрый автоперезапуск (${maxAtt}/${maxAtt}) не освободил устройство — повтор через 10 мин.`;
              parts.push(
                `Микрофон занят зависшей аудиослужбой Android (EBUSY)${holder}. ${retryNote} ${actionHint}`
              );
            } else {
              parts.push(
                `Микрофон занят зависшей аудиослужбой Android (EBUSY)${holder}. Выполняется автовосстановление audio-hal/audioserver...`
              );
            }
          } else if (capErr === "permission_denied") {
            parts.push(`Нет прав на захват микрофона (${capErr}): ${capDetail || "проверьте SELinux/доступ к /dev/snd"}`);
          } else {
            parts.push(`Ошибка микрофона (${capErr}): ${capDetail || "AAudio и резервный ALSA-вход недоступны."}`);
          }
        }
        if (playErr) {
          parts.push(`Ошибка аудиовыхода (${playErr}): ${playDetail || "AAudio и резервный ALSA-выход недоступны."}`);
        }
        diagMsg = parts.join(" | ");
      }
      $("micDiagHint").textContent = diagMsg;
      $("micDiagHint").style.display = diagMsg ? "" : "none";
      if ($("micDiagActions")) {
        const showActions = !!diagMsg && (
          (eng.backend === "alsa_unavailable" && capErr && capErr !== "permission_denied") ||
          !!eng.halRecoveryExhausted || !!eng.halRecoveryGaveUp
        );
        $("micDiagActions").style.display = showActions ? "flex" : "none";
        if ($("btnSwitchDirectAlsa")) {
          const curMode = cfg.audio?.captureMode || $("captureMode")?.value || "aaudio";
          $("btnSwitchDirectAlsa").style.display = (curMode === "aaudio") ? "" : "none";
        }
      }
    }

    // Update 24 SVG LEDs
    const px = hw.ringPixels || [];
    for (let i = 0; i < dots.length && i < px.length; i++) {
      const [r, g, b] = px[i];
      dots[i].setAttribute("fill", `rgb(${r},${g},${b})`);
    }

    if ($("wyoStatusBanner")) {
      $("wyoStatusBanner").textContent = wyo.clientConnected
        ? `Home Assistant подключён (${wyo.peerIp})${wyo.streaming ? " · идёт речь" : ""}`
        : "Ожидание подключения Home Assistant";
      $("wyoStatusBanner").className = "status-banner " + (wyo.clientConnected ? "ok" : "warn");
    }
    showPulsarStatus(wyo.pulsar);
    if (cfg.wyoming && !saveTimer && !configPushInFlight && !dirtySections.has("wyoming")
        && !document.activeElement?.id?.startsWith("wyo")) {
      loadWyomingControls(cfg.wyoming);
    }

    if ($("mqttStatusBanner")) {
      $("mqttStatusBanner").textContent = mq.enabled
        ? (mq.connected ? `Подключено к ${mq.host}:${mq.port}` : `Подключение к ${mq.host}:${mq.port}...`)
        : "MQTT отключён";
      $("mqttStatusBanner").className = "status-banner " + (mq.connected ? "ok" : "");
    }

    applyAliceBanner(ast.state || "idle", ast, cfg.assistant);
    if (!holidaySaving) renderHoliday(d.newYear, d.newYearMode ?? hw.newYearMode);
    const companion = $("tvCompanion");
    const companionMode = cfg.ledScreen?.tvCompanion || "always";
    if (companion && !companion.disabled && document.activeElement !== companion && companion.value !== companionMode) {
      companion.value = companionMode;
    }
    if (cfg.assistant) {
      const c = effectiveAssistantConfig(d);
      if (populateInputs || (!saveTimer && !configPushInFlight && !dirtySections.size && !switchingListener)) {
        syncProfiles(c);
        syncCloud(c);
        updateSpeechBackendFieldVisibility();
        if (populateInputs || !["astPcAddress", "astPcModel", "astOauthProxy"].includes(document.activeElement?.id)) {
          if (canSyncAssistantChoice()) syncAssistantChoice(c);
          $("astPcAddress").value = c.pcAddress || "";
          $("astPcModel").value = c.pcModel || "";
          if (window.osChatGptOptions) {
            window.osChatGptOptions(ast.chatgptOAuth, c, voicesForProvider("openai"), isChatGptOAuthActive());
          } else {
            if ($("astOauthRealtimeModel")) $("astOauthRealtimeModel").value = c.openaiOauthRealtimeModel || "gpt-realtime-1.5";
            if ($("astOauthVoice") && document.activeElement !== $("astOauthVoice"))
              $("astOauthVoice").value = c.openaiOauthVoice || "marin";
            if ($("astOauthModel")) {
              const m = c.openaiOauthModel || "gpt-6.2-sol";
              if (!Array.from($("astOauthModel").options || []).some((o) => o.value === m)) {
                const opt = document.createElement("option");
                opt.value = m;
                opt.textContent = m;
                $("astOauthModel").appendChild(opt);
              }
              $("astOauthModel").value = m;
            }
          }
          if ($("astOauthProxy")) $("astOauthProxy").value = c.openaiOauthProxy || "smart-auto";
          showRouting();
          // A persona can change without changing the provider's list of voices.
          // Keep the current selection in sync even for partial status refreshes.
          if (canSyncAssistantChoice() && !dirtySections.has("assistantVoice")) {
            const voice = c.mode === "openai" ? c.openaiVoice :
              c.routing === "chatgpt_oauth" ? c.openaiOauthVoice : c.voiceName;
            for (const picker of [$("astVoice"), $("wizVoice")]) {
              if (voice && picker && picker !== document.activeElement && picker.value !== voice &&
                  Array.from(picker.options).some(o => o.value === voice)) picker.value = voice;
            }
          }
        }
      }
      renderChatGptOAuth(ast.chatgptOAuth);
      const last = ({
        local:"станция",
        pc:"домашний ПК",
        cloud:"облачная модель",
        chatgpt_oauth_realtime:"ChatGPT Realtime (OAuth)",
        chatgpt_oauth_codex:"ChatGPT Codex + TTS (OAuth)",
        gemini_text:"текст в Gemini",
        live:(c.mode === "openai" ? "OpenAI Realtime" : "Gemini Live")
      })[ast.lastRoute];
      const info = [];
      if (c.mode === "openai") {
        if (!c.openaiApiKeySet) info.push("Нужен ключ OpenAI");
        else info.push("OpenAI Realtime");
      } else if (c.mode && c.mode !== "gemini") {
        info.push("Встроенный ассистент отключён");
      } else if (c.routing === "chatgpt_oauth") {
        const oa = ast.chatgptOAuth || {};
        if (!oa.loggedIn) info.push("Выполните вход в ChatGPT");
        else info.push("ChatGPT · выбрана " + (c.openaiOauthRealtimeModel || "gpt-realtime-1.5"));
      } else if (c.routing !== "live") {
        const deepSeek = deepSeekStatus(c);
        if (deepSeek) info.push(deepSeek.text);
        else if (!c.geminiApiKeySet) info.push("Добавьте ключ Gemini для распознавания голоса");
        if (c.routing === "cloud") info.push(c.cloudKeySet && c.cloudModel ? "Сохранена модель " + c.cloudModel : "Укажите модель и ключ API");
        if (c.routing === "pc" && !ast.pcConfigured) info.push("Укажите частный IPv4, порт и модель");
      } else if (!c.geminiApiKeySet) {
        info.push("Нужен ключ Gemini");
      }
      if (last) info.push("Последний запрос — " + last);
      const connection = geminiConnectionNote(ast, c);
      if (connection) info.push(connection);
      $("astRouteStatus").textContent = info.join(" · ");
    }
    applyMusicState(d.music || {});
    if (typeof handleRadioRevision === "function") handleRadioRevision(d.radioRevision);
    renderTimers(d);
    if (!isMidi) {
      applyBootanimState(d.bootanim || {});
      applyWifiAdbState(d.wifiAdb || {}, d);
    }

    if (otaPendingRestart && d.ota && !otaControls(d.ota).busy) {
      otaPendingRestart = false;
      if (d.ota?.state === "error") {
        showToast("Откат OTA: " + (d.ota.error || d.ota.lastError || "ошибка обновления"), true);
      } else {
        showToast(editionName() + (d.firmwareVersion ? " v" + d.firmwareVersion : "") + " готова к работе");
        if (!isMidi && isPostOtaValid(d) && $("wizardModal")?.style.display !== "flex") {
          openWizard(1);
        }
      }
    }
    applyOtaState(d.ota || {}, d.firmwareVersion);
    updateAliceLiveBox(ast.liveUserText || "", ast.liveModelText || "");
    if (Array.isArray(ast.history)) {
      renderAliceHistory(ast.history, d);
    }
    if (!isMidi) syncWizardTelemetry(d, populateInputs);

    if (populateInputs) {
      if (cfg.ledRing) {
        document.querySelectorAll("#ringModes .seg").forEach((b) => {
          b.classList.toggle("active", b.dataset.mode === cfg.ledRing.mode);
        });
        const rawToPct = (raw, defRaw) => {
          const n = Number(raw);
          const r = Number.isFinite(n) ? Math.max(0, Math.min(255, n)) : defRaw;
          return Math.max(0, Math.min(100, Math.round((r * 100) / 255)));
        };
        if ($("ringColor")) $("ringColor").value = cfg.ledRing.color || "#00d4ff";
        if ($("ringSecColor")) $("ringSecColor").value = cfg.ledRing.secondaryColor || "#7c3aed";
        if ($("ringBrightness")) {
          const pct = rawToPct(cfg.ledRing.brightness, 160);
          $("ringBrightness").value = String(pct);
          if ($("lblBrightness")) $("lblBrightness").textContent = `${pct}%`;
        }
        if ($("ringAutoBrightness")) $("ringAutoBrightness").checked = !!cfg.ledRing.autoBrightness;
        if ($("ringSleepOff")) $("ringSleepOff").checked = !!cfg.ledRing.sleepOff;
        if ($("ringMinAuto")) {
          const pct = rawToPct(cfg.ledRing.minAutoBrightness, 18);
          $("ringMinAuto").value = String(pct);
          if ($("lblMinAuto")) $("lblMinAuto").textContent = `${pct}%`;
        }
        if ($("ringMaxAuto")) {
          const pct = rawToPct(cfg.ledRing.maxAutoBrightness, 255);
          $("ringMaxAuto").value = String(pct);
          if ($("lblMaxAuto")) $("lblMaxAuto").textContent = `${pct}%`;
        }
        if ($("ringSpeed")) {
          $("ringSpeed").value = cfg.ledRing.speed ?? 55;
          if ($("lblSpeed")) $("lblSpeed").textContent = $("ringSpeed").value;
        }
      }

      if ($("scrMode")) $("scrMode").value = cfg.ledScreen?.mode || "clock";
      if ($("scrText")) $("scrText").value = cfg.ledScreen?.text || "OPEN STATION MAX";
      if ($("scrColor")) $("scrColor").value = "#ffffff";
      if ($("clockStyle") && cfg.ledScreen?.clockStyle) $("clockStyle").value = cfg.ledScreen.clockStyle;
      if ($("visualizerStyle")) {
        const vs = cfg.ledScreen?.visualizerStyle || "pulse_bars";
        const sel = $("visualizerStyle");
        sel.value = Array.from(sel.options).some((o) => o.value === vs) ? vs : "pulse_bars";
      }
      if ($("autoMusicVisualizer")) $("autoMusicVisualizer").checked = cfg.ledScreen?.autoMusicVisualizer !== false;
      if ($("scrSleepClock")) $("scrSleepClock").checked = cfg.ledScreen?.sleepShowClock !== false;
      if ($("scrTimerCountdown")) $("scrTimerCountdown").checked = cfg.ledScreen?.timerCountdown !== false;
      if ($("scrDisableReplyMarquee")) $("scrDisableReplyMarquee").checked = !!cfg.ledScreen?.disableReplyMarquee;
      if (cfg.night && $("nightEnabled")) {
        const fmtMin = (m) => `${String(Math.floor((m || 0) / 60)).padStart(2, "0")}:${String((m || 0) % 60).padStart(2, "0")}`;
        $("nightEnabled").checked = cfg.night.enabled === true;
        if ($("nightStart")) $("nightStart").value = fmtMin(cfg.night.start ?? 23 * 60);
        if ($("nightEnd")) $("nightEnd").value = fmtMin(cfg.night.end ?? 6 * 60);
        if ($("nightLight")) $("nightLight").value = String(cfg.night.light ?? 0);
        if ($("nightVolume")) $("nightVolume").value = String(cfg.night.volume ?? 25);
      }
      if ($("scrBri")) {
        $("scrBri").value = cfg.ledScreen?.brightness ?? 100;
        if ($("lblScrBri")) $("lblScrBri").textContent = $("scrBri").value;
      }
      if ($("scrAutoBri")) $("scrAutoBri").checked = !!cfg.ledScreen?.autoBrightness;
      if ($("scrAutoBriSens")) {
        const sv = Math.max(25, Math.min(300, Number(cfg.ledScreen?.autoBrightnessSensitivity ?? 100) || 100));
        $("scrAutoBriSens").value = String(sv);
        if ($("lblScrAutoBriSens")) $("lblScrAutoBriSens").textContent = `${sv}%`;
      }
      if ($("scrSpeed")) {
        $("scrSpeed").value = cfg.ledScreen?.scrollSpeed ?? 45;
        if ($("lblScrSpeed")) $("lblScrSpeed").textContent = $("scrSpeed").value;
      }

      document.querySelectorAll("#audioRoutes .seg").forEach((b) => {
        b.classList.toggle("active", b.dataset.route === cfg.audio?.outputRoute);
      });
      const wTrim = cfg.audio?.wooferTrim ?? 0;
      const tTrim = cfg.audio?.tweetersTrim ?? 0;
      const hTrim = cfg.audio?.headphoneTrim ?? 0;
      if ($("wooferVol")) $("wooferVol").value = wTrim;
      if ($("lblWooferVol")) $("lblWooferVol").textContent = formatTrimLabel(wTrim);
      if ($("tweetersVol")) $("tweetersVol").value = tTrim;
      if ($("lblTweetersVol")) $("lblTweetersVol").textContent = formatTrimLabel(tTrim);
      if ($("hpVol")) $("hpVol").value = hTrim;
      if ($("lblHpVol")) $("lblHpVol").textContent = formatTrimLabel(hTrim);
      if (!eqPending && !eqSending) {
        if ($("eqPreset")) $("eqPreset").value = cfg.audio?.eqPreset || "balanced";
        setEqBass(cfg.audio?.bassBoost ?? 20);
        if (Array.isArray(cfg.audio?.eqBands) && cfg.audio.eqBands.length >= 10) {
          currentEqBands = cfg.audio.eqBands.slice(0, 10);
          updateEqSliders();
          renderEqCurve();
        }
      }
      if ($("micSensitivity")) {
        $("micSensitivity").value = cfg.audio?.micSensitivity ?? 85;
        if ($("lblMicSens")) $("lblMicSens").textContent = $("micSensitivity").value + "%";
      }
      if ($("soundMicSensitivity")) {
        $("soundMicSensitivity").value = cfg.audio?.micSensitivity ?? 85;
        if ($("lblSoundMicSens")) $("lblSoundMicSens").textContent = $("soundMicSensitivity").value + "%";
      }
      if ($("captureMode")) $("captureMode").value = cfg.audio?.captureMode || "aaudio";
      if ($("aecEnable")) $("aecEnable").checked = cfg.audio?.aecEnable !== false;
      if ($("soundAecEnable")) $("soundAecEnable").checked = cfg.audio?.aecEnable !== false;
      if ($("nsEnable")) $("nsEnable").checked = cfg.audio?.nsEnable !== false;
      if ($("soundNsEnable")) $("soundNsEnable").checked = cfg.audio?.nsEnable !== false;
      if ($("nsEnable")) $("nsEnable").checked = cfg.audio?.nsEnable !== false;
      if ($("pdmGain")) $("pdmGain").value = String(cfg.audio?.pdmGain ?? 3);
      if ($("pdmFilter")) $("pdmFilter").value = String(cfg.audio?.pdmFilter ?? 1);
      if ($("startupVolume")) $("startupVolume").value = cfg.audio?.startupVolume ?? 2;
      if ($("startupMaxVolume")) $("startupMaxVolume").value = cfg.audio?.startupMaxVolume ?? 30;
      if ($("alarmVolume")) {
        const av = Math.max(0, Math.min(100, Number(cfg.audio?.alarmVolume ?? 0) || 0));
        $("alarmVolume").value = String(av);
        if ($("lblAlarmVolume")) $("lblAlarmVolume").textContent = av > 0 ? `${av}%` : "Общая";
      }
      if ($("timerVolume")) {
        const tv = Math.max(0, Math.min(100, Number(cfg.audio?.timerVolume ?? 0) || 0));
        $("timerVolume").value = String(tv);
        if ($("lblTimerVolume")) $("lblTimerVolume").textContent = tv > 0 ? `${tv}%` : "Общая";
      }
      if ($("assistantVolume")) {
        const asv = Math.max(0, Math.min(100, Number(cfg.audio?.assistantVolume ?? 0) || 0));
        $("assistantVolume").value = String(asv);
        if ($("lblAssistantVolume")) $("lblAssistantVolume").textContent = asv > 0 ? `${asv}%` : "Общая";
      }
      if ($("assistantMinVolume")) {
        const amv = Math.max(0, Math.min(100, Number(cfg.audio?.assistantMinVolume ?? 0) || 0));
        $("assistantMinVolume").value = String(amv);
        if ($("lblAssistantMinVolume")) $("lblAssistantMinVolume").textContent = amv > 0 ? `${amv}%` : "Выкл";
      }
      if ($("assistantVolumeOffset")) {
        const avo = Math.max(-20, Math.min(30, Number(cfg.audio?.assistantVolumeOffset ?? 0) || 0));
        $("assistantVolumeOffset").value = String(avo);
        if ($("lblAssistantVolumeOffset")) $("lblAssistantVolumeOffset").textContent = avo > 0 ? `+${avo}%` : `${avo}%`;
      }
      if ($("uiVolumeStep")) {
        const uvs = Math.max(1, Math.min(20, Number(cfg.audio?.uiVolumeStep ?? 5) || 5));
        $("uiVolumeStep").value = String(uvs);
        applyUiVolumeStep(uvs);
      }
      if ($("locCity") && typeof cfg.location?.city === "string" && pendingCity === null &&
          !detectingCity && document.activeElement !== $("locCity")) {
        $("locCity").value = cfg.location.city;
        showCityMode(cfg.location);
      }

      if ($("actShort")) $("actShort").value = cfg.input?.actionShort || "assistant";
      if ($("actLong")) $("actLong").value = cfg.input?.actionLong || "setup_wizard";
      if ($("remoteShort")) $("remoteShort").value = cfg.input?.remoteShort || "assistant";
      if ($("remoteLong")) $("remoteLong").value = cfg.input?.remoteLong || "setup_wizard";
      if ($("remoteDouble")) $("remoteDouble").value = cfg.input?.remoteDouble || "play_pause";
      if ($("remoteLeftLong")) $("remoteLeftLong").value = cfg.input?.remoteLeftLong || "prev";
      if ($("remoteRightLong")) $("remoteRightLong").value = cfg.input?.remoteRightLong || "next";
      if ($("remoteBackLong")) $("remoteBackLong").value = cfg.input?.remoteBackLong || "stop_alarm";
      if ($("remotePlayDouble")) $("remotePlayDouble").value = cfg.input?.remotePlayDouble || "next";
      if ($("rotaryInvert")) $("rotaryInvert").checked = !!cfg.input?.rotaryInvert;
      if ($("rotaryStep")) $("rotaryStep").value = cfg.input?.rotaryStep ?? 1;
      if ($("devHost")) $("devHost").value = cfg.deviceHostname || defaultHostLabel();

      if (cfg.assistant) {
        const cfgAst = effectiveAssistantConfig(d);
        if (canSyncAssistantChoice()) syncAssistantChoice(cfgAst);
        const pid = providerOf({ mode: uiProviderMode() });
        const isOpenAi = pid === "openai";
        const oauthActive = isChatGptOAuthActive();
        const prov = providerEntry(pid);
        applyProviderFields(undefined, { populate: true });
        if ($("astEnabled")) $("astEnabled").checked = !!cfgAst.enabled;
        if ($("astName") && document.activeElement !== $("astName")) {
          $("astName").value = cfgAst.name || "Алиса";
        }
        if (canSyncAssistantChoice() && !$("astApiKey").value.trim()) $("btnSaveAssistantKey").hidden = true;
        if ($("astProxyHost")) {
          $("astProxyHost").value =
            cfgAst.geminiProxyHost !== undefined ? cfgAst.geminiProxyHost : "smart-auto";
        }
        if ($("astOpenAiProxyHost")) $("astOpenAiProxyHost").value = cfgAst.openaiProxyHost || "";
        if ($("astOpenAiTranscription")) $("astOpenAiTranscription").checked = cfgAst.openaiTranscription !== false;
        if ($("astVoice")) {
          $("astVoice").value = oauthActive
            ? (cfgAst.openaiOauthVoice || "marin")
            : (isOpenAi ? (cfgAst.openaiVoice || prov.defaultVoice || "marin") : (cfgAst.voiceName || "Aoede"));
        }
        if ($("astPrompt")) $("astPrompt").value = cfgAst.systemPrompt || "";
        syncPromptPresetButtons(cfgAst.systemPrompt || "");
        if ($("astWakeGuard")) $("astWakeGuard").checked = cfgAst.kwsIdleGuard !== false;
        if ($("astGigaEzhEn")) $("astGigaEzhEn").checked = !!cfgAst.gigaEzhEnabled;
        if ($("astGigaAmAsrEn")) $("astGigaAmAsrEn").checked = cfgAst.gigaAmAsrEnabled !== false;
        if ($("astGigaEzhThr")) {
          const thr = Number(cfgAst.gigaEzhThreshold ?? 0.518);
          $("astGigaEzhThr").value = String(Number.isFinite(thr) ? thr.toFixed(2) : "0.52");
          if ($("lblAstGigaEzhThr")) $("lblAstGigaEzhThr").textContent = $("astGigaEzhThr").value;
        }
        if ($("astGigaEzhThrRow")) $("astGigaEzhThrRow").style.display = cfgAst.gigaEzhEnabled ? "" : "none";
        if ($("astWakeEn")) $("astWakeEn").checked = cfgAst.wakeWordEnabled !== false;
        if ($("astQuickMusic")) $("astQuickMusic").checked = cfgAst.quickMusicCommands !== false;
        if ($("astVoiceVolStep")) {
          const vs = Math.max(1, Math.min(30, Number(cfgAst.voiceVolumeStep ?? 10) || 10));
          $("astVoiceVolStep").value = String(vs);
          if ($("lblAstVoiceVolStep")) $("lblAstVoiceVolStep").textContent = `${vs}%`;
        }
        syncWakePhraseUI(cfgAst.wakePhrase || "alisa");
        if ($("astChime")) $("astChime").checked = cfgAst.chimeEnabled !== false;
        if ($("astGeminiThinking")) $("astGeminiThinking").value = ["minimal", "low", "medium", "high"].includes(cfgAst.geminiThinkingLevel) ? cfgAst.geminiThinkingLevel : "minimal";
        if ($("astGeminiAffective")) $("astGeminiAffective").checked = cfgAst.geminiAffectiveDialog === true;
        if ($("astGeminiProactive")) $("astGeminiProactive").checked = cfgAst.geminiProactiveAudio !== false;
        if ($("astEchoGuard")) $("astEchoGuard").checked = cfgAst.echoGuard !== false;
        if ($("astVoiceBargeIn") && !dirtySections.has("voiceBarge")) {
          $("astVoiceBargeIn").value = voiceBargeMode(cfgAst);
          updateVoiceBargeInHint();
        }
        if ($("astQuietWhisper")) $("astQuietWhisper").checked = cfgAst.quietWhisperReply === true;
        if ($("astSpeakerRecognition")) $("astSpeakerRecognition").checked = cfgAst.speakerRecognition !== false;
        if ($("astAgentMode")) $("astAgentMode").checked = cfgAst.agentMode !== false;
        if ($("astAgentOrchestrator")) $("astAgentOrchestrator").checked = cfgAst.agentOrchestrator !== false;
        if ($("astAgentModel") && document.activeElement !== $("astAgentModel")) {
          $("astAgentModel").value = cfgAst.agentModel || "gemini-3.6-flash";
        }
        const fbCount = Number(cfgAst.geminiFallbackKeyCount || 0);
        $("btnClearGeminiFallbackKeys").hidden = fbCount <= 0;
        $("geminiKeyPoolHint").textContent = fbCount > 0
          ? `Используется только основной ключ. Резервные ключи сохранены (${fbCount}) и отключены.`
          : "Для Gemini используется только основной ключ.";
        if ($("astFollowUp") && document.activeElement !== $("astFollowUp") && !dirtySections.has("followUp")) {
          displayFollowUp(cfgAst.followUpSec ?? 4);
        }
        syncSpeechFields(cfgAst, populateInputs);
        if ($("astMaxSess")) $("astMaxSess").value = cfgAst.maxSessionSec ?? 120;
        if (Array.isArray(cfgAst.memoryNotes)) {
          currentMemoryNotes = cfgAst.memoryNotes.slice();
          renderMemoryNotes();
        }
      }

      if (cfg.homeAssistant) syncHaServices(cfg.homeAssistant);
      if (cfg.homeAssistant && !haDraft) {
        if ($("haUrl") && document.activeElement !== $("haUrl")) {
          $("haUrl").value = cfg.homeAssistant.url || "";
        }
        if ($("haToken")) {
          $("haToken").value = "";
          $("haToken").placeholder = cfg.homeAssistant.tokenSet
            ? "Токен сохранён. Оставьте поле пустым, чтобы использовать его снова"
            : "eyJ…";
        }
      }

      if ($("mqttEn")) $("mqttEn").checked = !!cfg.mqtt?.enabled;
      if ($("mqttZbMirror")) $("mqttZbMirror").checked = !!cfg.mqtt?.zigbeeMirror;
      if ($("mqttZbPairing")) $("mqttZbPairing").checked = !!cfg.mqtt?.zigbeePairing;
      if ($("mqttHost")) $("mqttHost").value = cfg.mqtt?.host || "";
      if ($("mqttPort")) $("mqttPort").value = cfg.mqtt?.port ?? 1883;
      if ($("mqttUser")) $("mqttUser").value = cfg.mqtt?.username || "";
      if ($("mqttPass")) {
        $("mqttPass").value = "";
        $("mqttPass").placeholder = cfg.mqtt?.passwordConfigured ? "Пароль сохранён; пустое поле оставляет его без изменений" : "Пароль MQTT";
      }
      if ($("mqttTopic")) $("mqttTopic").value = cfg.mqtt?.baseTopic || "openstation/" + defaultHostLabel().replace(/-/g, "_");
      if ($("otaRepo")) $("otaRepo").value = cfg.ota?.repo || "Olegu621/OPENSTATION";
      if ($("otaBranch")) $("otaBranch").value = cfg.ota?.branch || "main";
      if ($("otaAutoCheck")) $("otaAutoCheck").checked = cfg.ota?.autoCheck !== false;
      if ($("otaSyncBootanim")) $("otaSyncBootanim").checked = cfg.ota?.syncBootanimation !== false;
    } else if (!saveTimer && !configPushInFlight && !dirtySections.size) {
      if (cfg.ledRing?.mode) {
        document.querySelectorAll("#ringModes .seg").forEach((b) => {
          b.classList.toggle("active", b.dataset.mode === cfg.ledRing.mode);
        });
      }
      if (cfg.audio?.outputRoute) {
        document.querySelectorAll("#audioRoutes .seg").forEach((b) => {
          b.classList.toggle("active", b.dataset.route === cfg.audio.outputRoute);
        });
      }
      if (!eqPending && !eqSending && cfg.audio?.eqPreset && $("eqPreset") && document.activeElement !== $("eqPreset")) {
        $("eqPreset").value = cfg.audio.eqPreset;
      }
      const wTrim = cfg.audio?.wooferTrim ?? 0;
      if (Date.now() > ampVolPendingUntil && $("wooferVol") && document.activeElement !== $("wooferVol")) {
        $("wooferVol").value = wTrim;
        if ($("lblWooferVol")) $("lblWooferVol").textContent = formatTrimLabel(wTrim);
      }
      const tTrim = cfg.audio?.tweetersTrim ?? 0;
      if (Date.now() > ampVolPendingUntil && $("tweetersVol") && document.activeElement !== $("tweetersVol")) {
        $("tweetersVol").value = tTrim;
        if ($("lblTweetersVol")) $("lblTweetersVol").textContent = formatTrimLabel(tTrim);
      }
      const hTrim = cfg.audio?.headphoneTrim ?? 0;
      if (Date.now() > ampVolPendingUntil && $("hpVol") && document.activeElement !== $("hpVol")) {
        $("hpVol").value = hTrim;
        if ($("lblHpVol")) $("lblHpVol").textContent = formatTrimLabel(hTrim);
      }
    }
    panel.sync(d,populateInputs);
    if (!startupComplete && isStationStatus(d)) finishStartup(d);
    if (d && d.time && typeof d.time.epochMs === "number") {
      applyStationTimeMeta(d.time);
      // If station clock was not synced yet (>5 min drift or pre-2025) and browser has valid time,
      // push browser time + TZ once automatically as fallback.
      if (!browserClockFallbackSent && Date.now() > 1735689600000 &&
          (!d.time.synced || Math.abs(stationClockMeta.offsetMs) > 300000)) {
        browserClockFallbackSent = true;
        let tz = "";
        if (d.time.autoTimeZone !== false) {
          try { tz = Intl.DateTimeFormat().resolvedOptions().timeZone || ""; } catch {}
        }
        api("/api/system/time/sync", "POST", { epochMs: Date.now(), timeZone: tz, useBrowser: !d.time.synced })
          .then((res) => { if (res && res.time) applyStationTimeMeta(res.time); })
          .catch(() => {});
      }
    }
    if (d?.audio && $("routeNow")) {
      const current = {speakers:"колонка", headphones:"джек 3,5 мм", hdmi:"телевизор по HDMI", both:"вместе"};
      const label = current[d.audio.effectiveRoute];
      $("routeNow").textContent = d.audio.hdmiRouteState === "error" ? "Не удалось переключить HDMI" :
        d.audio.hdmiRouteState === "pending" ? "Переключение звука…" : label ? "Сейчас играет " + label : "";
    }
    if (d && d.zigbee) applyZigbeeState(d.zigbee);
  }

  function sectionForControlId(id) {
    if (id === "ringSleepOff") return "ringSleep";
    if (id.startsWith("ring")) return "ledRing";
    if (id.startsWith("scr") || id === "clockStyle" || id === "visualizerStyle" || id === "autoMusicVisualizer") return "ledScreen";
    if (id.startsWith("night")) return "night";
    if (id === "eqPreset" || id === "bassBoost" || id === "micSensitivity" || id === "captureMode" || id === "aecEnable" || id === "nsEnable" || id === "pdmGain" || id === "pdmFilter" || id === "startupVolume" || id === "startupMaxVolume" || id === "alarmVolume" || id === "timerVolume" || id === "assistantVolume" || id === "assistantMinVolume" || id === "assistantVolumeOffset" || id === "uiVolumeStep") return "audio";
    if (id.startsWith("act") || id.startsWith("remote") || id.startsWith("rotary")) return "input";
    if (id.startsWith("ast")) return "assistant";
    if (id.startsWith("wyo")) return "wyoming";
    if (id.startsWith("ota")) return "ota";
    return null;
  }

  // Bind ring mode & route buttons
  document.querySelectorAll("#ringModes .seg").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll("#ringModes .seg").forEach((x) => x.classList.remove("active"));
      b.classList.add("active");
      scheduleConfigPush("ledRing");
    });
  });
  document.querySelectorAll("#audioRoutes .seg").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll("#audioRoutes .seg").forEach((x) => x.classList.remove("active"));
      b.classList.add("active");
      scheduleConfigPush("audio");
    });
  });

  // Live slider labels + immediate config sync
  [
    ["ringBrightness", "lblBrightness", "%"],
    ["ringMinAuto", "lblMinAuto", "%"],
    ["ringMaxAuto", "lblMaxAuto", "%"],
    ["ringSpeed", "lblSpeed", ""],
    ["scrBri", "lblScrBri", ""],
    ["scrSpeed", "lblScrSpeed", ""]
  ].forEach(([id, lbl, suffix]) => {
    const el = $(id);
    if (!el) return;
    el.addEventListener("input", () => {
      if ($(lbl)) $(lbl).textContent = el.value + (suffix || "");
      scheduleConfigPush(sectionForControlId(id));
    });
  });

  let ampVolSeq = 0;
  function pushAmpVolumePatch(field, value) {
    const seq = ++ampVolSeq;
    ampVolPendingUntil = Date.now() + 800;
    clearTimeout(ampVolTimers[field]);
    ampVolTimers[field] = setTimeout(async () => {
      delete ampVolTimers[field];
      try {
        const next = await api("/api/config", "POST", { audio: { [field]: value } });
        if (seq === ampVolSeq) ampVolPendingUntil = 0;
        applyTelemetry(next, false);
      } catch (e) {
        if (seq === ampVolSeq) ampVolPendingUntil = 0;
        showToast("Ошибка баланса: " + e.message, true);
      }
    }, 90);
  }
  [
    ["wooferVol", "lblWooferVol", "wooferTrim"],
    ["tweetersVol", "lblTweetersVol", "tweetersTrim"],
    ["hpVol", "lblHpVol", "headphoneTrim"]
  ].forEach(([id, lbl, field]) => {
    const el = $(id);
    if (!el) return;
    el.addEventListener("input", () => {
      const val = parseInt(el.value, 10) || 0;
      if ($(lbl)) $(lbl).textContent = formatTrimLabel(val);
      pushAmpVolumePatch(field, val);
    });
  });

  function renderVolume(pct) {
    const muted = pct === 0;
    const label = pct + "%";
    for (const id of ["sysVol","dashVol","musicVol","volQuick"]) {
      if (+$(id).value !== pct) $(id).value = pct;
    }
    for (const id of ["lblSysVol","dashPercent","musicPercent","volReadout"]) $(id).textContent = label;
    $("badgeVol").textContent = "Громкость: " + label;
    const remoteVolume = $("remoteVolume");
    if (remoteVolume) {
      remoteVolume.textContent = label;
      remoteVolume.parentElement?.setAttribute?.("aria-pressed", String(muted));
      remoteVolume.parentElement?.setAttribute?.("aria-label", muted ? "Вернуть звук" : "Выключить звук, громкость " + label);
    }
    $("badgeVol").disabled = false;
    $("badgeVol").classList.toggle("btn-danger",muted);
    for (const prefix of ["dash","music"]) {
      const pctButton = $(prefix + "Percent");
      const slider = $(prefix + "Vol");
      const mute = $(prefix + "Mute");
      pctButton.disabled = slider.disabled = mute.disabled = false;
      pctButton.classList.toggle("is-muted",muted);
      pctButton.setAttribute("aria-label","Изменить громкость, " + label);
      slider.setAttribute("aria-valuetext",label);
      slider.parentElement.style.setProperty("--volume",label);
      mute.setAttribute("aria-pressed",String(muted));
      mute.setAttribute("aria-label",muted ? "Вернуть звук на " + lastAudible + "%" : "Выключить звук");
    }
    $("musicQuieter").disabled = muted;
    $("musicLouder").disabled = pct >= 100;
    $("dashMuteLabel").textContent = muted ? "Вернуть звук" : "Без звука";
    $("volQuick").setAttribute("aria-valuetext",label);
    $("volQuick").parentElement.style.setProperty("--level",pct / 100);
    $("volLess").disabled = pct <= 0;
    $("volMore").disabled = pct >= 100;
    $("volSilence").classList.toggle("btn-danger",muted);
    $("volSilence").setAttribute("aria-pressed",String(muted));
    $("volSilence").textContent = muted ? "Вернуть звук · " + lastAudible + "%" : "Без звука";
  }

  function rememberAudible(pct) {
    if (pct > 0 && pct !== lastAudible) {
      lastAudible = pct;
      try { localStorage.setItem("os_last_audible",String(pct)); } catch {}
    }
  }
  function confirmVolume(pct) {
    appliedVolume = Math.max(0,Math.min(100,Math.round(pct)));
    rememberAudible(appliedVolume);
    renderVolume(appliedVolume);
  }

  // Keep only the newest unsent value. Older replies must not move any slider.
  async function sendVolume() {
    volTimer = null;
    if (volumeSending || desiredVolume === null) return;
    const target = desiredVolume;
    desiredVolume = null;
    volumeSending = true;
    try {
      const result = await api("/api/audio/volume","POST",{percent:target});
      if (desiredVolume === null) {
        confirmVolume(Number.isFinite(result.volumePercent) ? result.volumePercent : target);
        $("volError").hidden = true;
      }
    } catch (e) {
      if (desiredVolume === null) {
        if (appliedVolume !== null) renderVolume(appliedVolume);
        if ($("volumeDialog").open) {
          $("volError").textContent = "Не удалось изменить громкость. Повторите попытку.";
          $("volError").hidden = false;
        } else showToast("Ошибка громкости: " + e.message,true);
      }
    } finally {
      volumeSending = false;
      if (desiredVolume !== null && !volTimer) sendVolume();
    }
  }
  function pushSystemVolume(pct, immediate = false) {
    if (!Number.isFinite(pct)) return;
    desiredVolume = Math.max(0,Math.min(100,Math.round(pct)));
    renderVolume(desiredVolume);
    clearTimeout(volTimer);
    volTimer = null;
    if (immediate) sendVolume();
    else volTimer = setTimeout(sendVolume,80);
  }
  const volDialog = $("volumeDialog");
  function openVolume() {
    $("volError").hidden = true;
    if (volDialog.showModal) volDialog.showModal();
    else volDialog.setAttribute("open","");
    $("volQuick").focus({preventScroll:true});
  }
  function closeVolume() {
    if (volDialog.close) volDialog.close();
    else volDialog.removeAttribute("open");
  }
  $("badgeVol").onclick = $("dashPercent").onclick = $("musicPercent").onclick = openVolume;
  $("volClose").onclick = closeVolume;
  volDialog.addEventListener("click",e => { if (e.target === volDialog) closeVolume(); });
  $("volQuick").oninput = e => pushSystemVolume(+e.target.value);
  $("volLess").onclick = () => pushSystemVolume(+$("volQuick").value - getUiVolumeStep(), true);
  $("volMore").onclick = () => pushSystemVolume(+$("volQuick").value + getUiVolumeStep(), true);
  $("volSilence").onclick = () => {
    const current = +$("volQuick").value;
    rememberAudible(current);
    pushSystemVolume(current > 0 ? 0 : lastAudible,true);
  };
  function getUiVolumeStep() {
    const raw = parseInt($("uiVolumeStep")?.value ?? String(state?.config?.audio?.uiVolumeStep ?? 5), 10);
    return Number.isFinite(raw) ? Math.max(1, Math.min(20, raw)) : 5;
  }
  function applyUiVolumeStep(step) {
    const s = Math.max(1, Math.min(20, Number(step) || 5));
    $("volLess").setAttribute("aria-label", "Уменьшить громкость на " + s + "%");
    $("volMore").setAttribute("aria-label", "Увеличить громкость на " + s + "%");
    if ($("lblUiVolumeStep")) $("lblUiVolumeStep").textContent = `${s}%`;
    if ($("btnVolDown")) $("btnVolDown").textContent = `−${s}%`;
    if ($("btnVolUp")) $("btnVolUp").textContent = `+${s}%`;
    document.querySelectorAll(".dash-fader [data-step]").forEach((b) => {
      const sign = Number(b.dataset.step) < 0 ? -1 : 1;
      b.dataset.step = String(sign * s);
      b.setAttribute("aria-label", (sign < 0 ? "Уменьшить громкость на " : "Увеличить громкость на ") + s + "%");
    });
  }
  if ($("sysVol")) $("sysVol").addEventListener("input", () => pushSystemVolume(parseInt($("sysVol").value, 10) || 0));
  if ($("btnVolDown")) $("btnVolDown").addEventListener("click", () => pushSystemVolume((parseInt($("sysVol")?.value ?? "50", 10) || 0) - getUiVolumeStep()));
  if ($("btnVolUp")) $("btnVolUp").addEventListener("click", () => pushSystemVolume((parseInt($("sysVol")?.value ?? "50", 10) || 0) + getUiVolumeStep()));

  function setEqBass(value) {
    if ($("bassBoost")) $("bassBoost").value = String(value);
    if ($("lblBassBoost")) $("lblBassBoost").textContent = value + "%";
  }

  // Keep only the latest full edit while the previous write is in flight.
  // A preset response must never replace a newer drag during its debounce.
  async function flushEq() {
    if (eqSending || eqPushTimer || !eqPending) return;
    const body = eqPending;
    eqPending = null;
    eqSending = true;
    try {
      const res = await api("/api/audio/eq", "POST", body);
      if (eqPending) return;
      if (Array.isArray(res?.eqBands) && res.eqBands.length >= 10) {
        currentEqBands = res.eqBands.slice(0, 10);
        updateEqSliders();
        renderEqCurve();
      }
      if (typeof res?.bassBoost === "number") setEqBass(res.bassBoost);
      if (body.preset === "flat" && !body.bands) showToast("Эквалайзер сброшен в 0 дБ");
    } catch (e) {
      showToast("Ошибка эквалайзера: " + e.message, true);
    } finally {
      eqSending = false;
      if (eqPending) flushEq();
    }
  }

  function pushEqDebounced(preset = null, bassEdited = false) {
    clearTimeout(eqPushTimer);
    if (preset) {
      eqPushTimer = null;
      eqPending = {preset};
      if (EQ_PRESETS[preset]) {
        currentEqBands = EQ_PRESETS[preset].slice();
        updateEqSliders();
        renderEqCurve();
      }
      if (preset === "flat") setEqBass(0);
      flushEq();
      return;
    }
    // Let the station keep the preset's bass value if the user moved only a
    // band before that preset's response arrived.
    const sendBass = bassEdited || eqPending?.bassBoost != null;
    eqPending = {
      preset: $("eqPreset")?.value || "custom",
      bands: currentEqBands.slice()
    };
    if (sendBass) eqPending.bassBoost = Number($("bassBoost").value);
    eqPushTimer = setTimeout(() => {
      eqPushTimer = null;
      flushEq();
    }, 120);
  }

  function renderEqCurve() {
    const svg = $("eqCurveSvg");
    if (!svg) return;
    svg.innerHTML = "";

    const zeroLine = document.createElementNS("http://www.w3.org/2000/svg", "line");
    zeroLine.setAttribute("x1", "10");
    zeroLine.setAttribute("y1", "45");
    zeroLine.setAttribute("x2", "310");
    zeroLine.setAttribute("y2", "45");
    zeroLine.setAttribute("stroke", "var(--border)");
    zeroLine.setAttribute("stroke-dasharray", "3 3");
    svg.appendChild(zeroLine);

    const pts = [];
    const n = currentEqBands.length;
    for (let i = 0; i < n; i++) {
      const x = 20 + i * (280 / (n - 1));
      const gain = Math.max(-12, Math.min(12, currentEqBands[i] || 0));
      const y = 45 - (gain / 12) * 36;
      pts.push({ x, y });
    }

    if (pts.length === 0) return;

    let d = `M ${pts[0].x} ${pts[0].y}`;
    for (let i = 0; i < pts.length - 1; i++) {
      const p0 = pts[i];
      const p1 = pts[i + 1];
      const mx = (p0.x + p1.x) / 2;
      d += ` C ${mx} ${p0.y}, ${mx} ${p1.y}, ${p1.x} ${p1.y}`;
    }

    const areaD = `${d} L ${pts[pts.length - 1].x} 90 L ${pts[0].x} 90 Z`;
    const areaPath = document.createElementNS("http://www.w3.org/2000/svg", "path");
    areaPath.setAttribute("d", areaD);
    areaPath.setAttribute("fill", "var(--accent-soft)");
    svg.appendChild(areaPath);

    const linePath = document.createElementNS("http://www.w3.org/2000/svg", "path");
    linePath.setAttribute("d", d);
    linePath.setAttribute("fill", "none");
    linePath.setAttribute("stroke", "var(--accent)");
    linePath.setAttribute("stroke-width", "2.2");
    linePath.setAttribute("stroke-linecap", "round");
    svg.appendChild(linePath);

    for (let i = 0; i < pts.length; i++) {
      const dot = document.createElementNS("http://www.w3.org/2000/svg", "circle");
      dot.setAttribute("cx", pts[i].x.toFixed(1));
      dot.setAttribute("cy", pts[i].y.toFixed(1));
      dot.setAttribute("r", "3.5");
      dot.setAttribute("fill", "var(--accent)");
      svg.appendChild(dot);
    }
  }

  function updateEqSliders() {
    for (let i = 0; i < 10; i++) {
      const slider = $(`eqSlider_${i}`);
      const lbl = $(`lblEqVal_${i}`);
      const val = (currentEqBands[i] !== undefined ? currentEqBands[i] : 0).toFixed(1);
      if (slider && document.activeElement !== slider) slider.value = val;
      if (lbl) lbl.textContent = (val > 0 ? `+${val}` : val) + " dB";
    }
  }

  function init10BandEq() {
    const row = $("eqSlidersRow");
    if (!row) return;
    row.innerHTML = "";
    for (let i = 0; i < 10; i++) {
      const col = document.createElement("div");
      col.className = "eq-col";

      const val = (currentEqBands[i] || 0).toFixed(1);
      const valSpan = document.createElement("span");
      valSpan.className = "eq-val";
      valSpan.id = `lblEqVal_${i}`;
      valSpan.textContent = (val > 0 ? `+${val}` : val) + " dB";

      const input = document.createElement("input");
      input.type = "range";
      input.id = `eqSlider_${i}`;
      input.setAttribute("aria-label", `Эквалайзер · ${ISO_LABELS[i].replace("k", "000")} Гц`);
      input.min = "-12";
      input.max = "12";
      input.step = "0.5";
      input.value = val;

      input.addEventListener("input", () => {
        const num = parseFloat(input.value) || 0;
        currentEqBands[i] = num;
        valSpan.textContent = (num > 0 ? `+${num.toFixed(1)}` : num.toFixed(1)) + " dB";
        if ($("eqPreset")) $("eqPreset").value = "custom";
        renderEqCurve();
        pushEqDebounced();
      });

      const wrap = document.createElement("div");
      wrap.className = "eq-slider-wrap";
      wrap.appendChild(input);
      globalThis.bindVolumeSlider?.(input);

      const lblSpan = document.createElement("span");
      lblSpan.className = "eq-lbl";
      lblSpan.textContent = ISO_LABELS[i];

      col.appendChild(valSpan);
      col.appendChild(wrap);
      col.appendChild(lblSpan);
      row.appendChild(col);
    }
    renderEqCurve();

    if ($("eqPreset")) {
      $("eqPreset").addEventListener("change", () => {
        const p = $("eqPreset").value;
        pushEqDebounced(p === "custom" ? null : p);
      });
    }

    if ($("bassBoost")) {
      $("bassBoost").addEventListener("input", () => {
        const b = parseInt($("bassBoost").value, 10) || 0;
        if ($("lblBassBoost")) $("lblBassBoost").textContent = `${b}%`;
        pushEqDebounced(null, true);
      });
    }

    if ($("btnResetEq")) {
      $("btnResetEq").addEventListener("click", () => {
        if ($("eqPreset")) $("eqPreset").value = "flat";
        pushEqDebounced("flat");
      });
    }
  }

  function renderMemoryNotes() {
    const box = $("aliceMemoryBox");
    if (!box) return;
    box.innerHTML = "";
    if (!currentMemoryNotes || currentMemoryNotes.length === 0) {
      box.innerHTML = '<div class="hint">Заметок пока нет. Добавьте ниже или скажите Алисе голосом «Запомни...»</div>';
      return;
    }
    currentMemoryNotes.forEach((note, idx) => {
      const item = document.createElement("div");
      item.className = "memory-note-item";
      const text = document.createElement("span");
      text.className = "memory-note-text";
      text.textContent = note;
      const btnDel = document.createElement("button");
      btnDel.className = "memory-note-del";
      btnDel.setAttribute("aria-label", "Удалить");
      btnDel.replaceChildren(createSpriteImg("close", "sp-ico sp-ico-btn"));
      btnDel.title = "Удалить";
      btnDel.addEventListener("click", () => {
        currentMemoryNotes.splice(idx, 1);
        renderMemoryNotes();
        scheduleConfigPush("assistant");
      });
      item.appendChild(text);
      item.appendChild(btnDel);
      box.appendChild(item);
    });
  }

  function cityHint(message, retry = false) {
    if ($("locCityMode")) $("locCityMode").textContent = message;
    if ($("btnRetryCity")) $("btnRetryCity").hidden = !retry;
  }

  function showCityMode(loc) {
    $("locCity").placeholder = "Введите город";
    if (loc.city) cityHint("Город выбран вручную. Для автоматического определения нажмите «По IP».");
    else if (loc.autoDetect === false) cityHint(loc.lat || loc.lon ? "Погода по заданным координатам." : "Автоопределение выключено.");
    else cityHint(loc.resolvedCity ? `По IP · ${loc.resolvedCity}` : "Город определяется по IP.");
  }

  function initAliceMemoryAndLocation() {
    if ($("btnAddMemoryNote")) {
      $("btnAddMemoryNote").addEventListener("click", () => {
        const inp = $("newMemoryNote");
        if (!inp) return;
        const val = inp.value.trim();
        if (!val) return;
        if (currentMemoryNotes.length >= 25) return showToast("В профиле уже 25 заметок",true);
        if (new TextEncoder().encode(val).length > 240) return showToast("Сократите заметку до 240 байт",true);
        if (currentMemoryNotes.includes(val)) return showToast("Эта заметка уже есть");
        currentMemoryNotes.push(val);
        inp.value = "";
        renderMemoryNotes();
        scheduleConfigPush("assistant");
        showToast("Заметка добавлена");
      });
    }

    const cityInput = $("locCity");
    const detectButton = $("btnDetectLocation");
    if (cityInput && detectButton) {
      const saveCity = () => {
        pendingCity = cityInput.value.trim();
        cityHint(pendingCity ? "Сохраняем город…" : "Включаем определение по IP…");
        if (!detectingCity) scheduleConfigPush("location");
      };
      cityInput.addEventListener("change", saveCity);
      cityInput.addEventListener("input", () => {
        $("weatherTestResult").textContent = "";
      });
      $("btnRetryCity")?.addEventListener("click", saveCity);
      detectButton.addEventListener("click", async () => {
        if (detectingCity) return;
        if (pendingCity !== null || saveTimer || configPushInFlight || dirtySections.size)
          return showToast("Сначала сохраните изменения", true);
        const previous = cityInput.value;
        detectingCity = detectButton.disabled = true;
        try {
          showToast("Определение местоположения по IP...");
          const res = await api("/api/location/detect", "POST", {});
          if (pendingCity !== null || cityInput.value !== previous) return;
          if (!res?.ok || !res.city?.trim()) throw new Error("Город не удалось определить");
          cityInput.value = "";
          $("weatherTestResult").textContent = "";
          showCityMode({ autoDetect: true, resolvedCity: res.city });
          showToast(`Определено: ${res.city}`);
        } catch (e) {
          showToast("Ошибка геолокации: " + e.message, true);
        } finally {
          detectingCity = detectButton.disabled = false;
          // A manual edit made during detection must be the last write.
          if (pendingCity !== null) scheduleConfigPush("location");
        }
      });
    }

    if ($("btnTestWeather")) {
      $("btnTestWeather").addEventListener("click", async () => {
        const city = cityInput?.value.trim() || "";
        if (!city && (pendingCity !== null || detectingCity))
          return showToast("Дождитесь определения города");
        const el = $("weatherTestResult");
        try {
          const res = await api(city ? "/api/weather?city=" + encodeURIComponent(city) : "/api/weather");
          if (city !== (cityInput?.value.trim() || "")) return;
          if (res && res.ok) {
            const cur = res.current || {};
            const desc = `${cur.tempC ?? cur.tempNum ?? "?"}°C, ${cur.condition || "Ясно"} (${res.city || ""})`;
            if (el) setSpriteText(el, "thermometer", desc);
            showToast(desc, false, "thermometer");
          } else {
            if (el) el.textContent = "Погода недоступна";
            showToast("Погода недоступна", true);
          }
        } catch (e) {
          showToast("Ошибка погоды: " + e.message, true);
        }
      });
    }

    if ($("micSensitivity")) {
      $("micSensitivity").addEventListener("input", () => {
        const val = parseInt($("micSensitivity").value, 10) || 85;
        if ($("lblMicSens")) $("lblMicSens").textContent = `${val}%`;
        if ($("soundMicSensitivity")) $("soundMicSensitivity").value = String(val);
        if ($("lblSoundMicSens")) $("lblSoundMicSens").textContent = `${val}%`;
        scheduleConfigPush("audio");
      });
    }
    if ($("soundMicSensitivity")) {
      $("soundMicSensitivity").addEventListener("input", () => {
        const val = parseInt($("soundMicSensitivity").value, 10) || 85;
        if ($("lblSoundMicSens")) $("lblSoundMicSens").textContent = `${val}%`;
        if ($("micSensitivity")) $("micSensitivity").value = String(val);
        if ($("lblMicSens")) $("lblMicSens").textContent = `${val}%`;
        scheduleConfigPush("audio");
      });
    }
    if ($("nsEnable") && $("soundNsEnable")) {
      $("nsEnable").addEventListener("change", () => { $("soundNsEnable").checked = $("nsEnable").checked; });
      $("soundNsEnable").addEventListener("change", () => {
        $("nsEnable").checked = $("soundNsEnable").checked;
        scheduleConfigPush("audio");
      });
    }
    if ($("aecEnable") && $("soundAecEnable")) {
      $("aecEnable").addEventListener("change", () => { $("soundAecEnable").checked = $("aecEnable").checked; });
      $("soundAecEnable").addEventListener("change", () => {
        $("aecEnable").checked = $("soundAecEnable").checked;
        scheduleConfigPush("audio");
      });
    }
    if ($("btnGoMicSettings")) {
      $("btnGoMicSettings").addEventListener("click", () => {
        if (typeof window.revealSetting === "function") window.revealSetting("micSensitivity");
      });
    }
    if ($("alarmVolume")) {
      $("alarmVolume").addEventListener("input", () => {
        const val = Math.max(0, Math.min(100, parseInt($("alarmVolume").value, 10) || 0));
        if ($("lblAlarmVolume")) $("lblAlarmVolume").textContent = val > 0 ? `${val}%` : "Общая";
        scheduleConfigPush("audio");
      });
    }
    if ($("timerVolume")) {
      $("timerVolume").addEventListener("input", () => {
        const val = Math.max(0, Math.min(100, parseInt($("timerVolume").value, 10) || 0));
        if ($("lblTimerVolume")) $("lblTimerVolume").textContent = val > 0 ? `${val}%` : "Общая";
        scheduleConfigPush("audio");
      });
    }
    if ($("assistantVolume")) {
      $("assistantVolume").addEventListener("input", () => {
        const val = Math.max(0, Math.min(100, parseInt($("assistantVolume").value, 10) || 0));
        if ($("lblAssistantVolume")) $("lblAssistantVolume").textContent = val > 0 ? `${val}%` : "Общая";
        scheduleConfigPush("audio");
      });
    }
    if ($("assistantMinVolume")) {
      $("assistantMinVolume").addEventListener("input", () => {
        const val = Math.max(0, Math.min(100, parseInt($("assistantMinVolume").value, 10) || 0));
        if ($("lblAssistantMinVolume")) $("lblAssistantMinVolume").textContent = val > 0 ? `${val}%` : "Выкл";
        scheduleConfigPush("audio");
      });
    }
    if ($("assistantVolumeOffset")) {
      $("assistantVolumeOffset").addEventListener("input", () => {
        const val = Math.max(-20, Math.min(30, parseInt($("assistantVolumeOffset").value, 10) || 0));
        if ($("lblAssistantVolumeOffset")) $("lblAssistantVolumeOffset").textContent = val > 0 ? `+${val}%` : `${val}%`;
        scheduleConfigPush("audio");
      });
    }
    if ($("uiVolumeStep")) {
      $("uiVolumeStep").addEventListener("input", () => {
        const val = Math.max(1, Math.min(20, parseInt($("uiVolumeStep").value, 10) || 5));
        applyUiVolumeStep(val);
        scheduleConfigPush("audio");
      });
    }
    if ($("scrAutoBriSens")) {
      $("scrAutoBriSens").addEventListener("input", () => {
        const val = Math.max(25, Math.min(300, parseInt($("scrAutoBriSens").value, 10) || 100));
        if ($("lblScrAutoBriSens")) $("lblScrAutoBriSens").textContent = `${val}%`;
        scheduleConfigPush("ledScreen");
      });
    }
    if ($("astVoiceVolStep")) {
      $("astVoiceVolStep").addEventListener("input", () => {
        const val = Math.max(1, Math.min(30, parseInt($("astVoiceVolStep").value, 10) || 10));
        if ($("lblAstVoiceVolStep")) $("lblAstVoiceVolStep").textContent = `${val}%`;
        scheduleConfigPush("assistant");
      });
    }
  }

  [
    "ringColor", "ringSecColor", "ringAutoBrightness", "ringSleepOff",
    "scrFace", "scrBackground", "scrGlitches", "scrEmotions", "scrEffects",
    "scrMode", "scrText", "scrColor", "scrAutoBri", "scrAutoBriSens", "scrSleepClock", "scrTimerCountdown", "scrDisableReplyMarquee", "clockStyle", "visualizerStyle", "autoMusicVisualizer",
    "nightEnabled", "nightStart", "nightEnd", "nightLight", "nightVolume",
    "captureMode", "aecEnable", "nsEnable", "pdmGain", "pdmFilter", "startupVolume", "startupMaxVolume", "alarmVolume", "timerVolume", "assistantVolume", "assistantMinVolume", "assistantVolumeOffset", "uiVolumeStep", "actShort", "actLong", "remoteShort", "remoteLong", "remoteDouble",
    "remoteLeftLong", "remoteRightLong", "remoteBackLong", "remotePlayDouble",
    "rotaryInvert", "rotaryStep",
    "astEnabled", "astPcAddress", "astPcModel", "astOauthRealtimeModel", "astOauthVoice", "astOauthModel", "astOauthProxy", "astVoice", "astModel", "astAgentOrchestrator", "astAgentModel", "astFreeLive", "astFreeAgent", "astGeminiThinking", "astGeminiAffective", "astGeminiProactive",
    "astProxyHost", "astOpenAiModel", "astOpenAiTranscription", "astOpenAiProxyHost",
    "astPrompt", "astWakeEn", "astQuickMusic", "astVoiceVolStep", "astWakeGuard", "astGigaEzhEn", "astGigaEzhThr", "astGigaAmAsrEn", "astChime", "astEchoGuard", "astQuietWhisper", "astSpeakerRecognition",
    "astMaxSess", "otaAutoCheck", "otaSyncBootanim", "otaRepo", "otaBranch"
  ].forEach((id) => {
    if ($(id)) $(id).addEventListener("change", () => scheduleConfigPush(sectionForControlId(id)));
  });
  function showFollowUpStatus(message, failed = false) {
    const status = $("followUpStatus");
    if (!status) return;
    status.textContent = message;
    status.classList.toggle("error", failed);
  }
  function displayFollowUp(seconds) {
    $("astFollowUp").value = seconds;
    $("followUpChoices")?.querySelectorAll("[data-seconds]").forEach(b => {
      const current = Number(b.dataset.seconds) === seconds;
      b.classList.toggle("active", current);
      b.setAttribute("aria-pressed", String(current));
    });
    if ($("followUpHint")) $("followUpHint").textContent = seconds === 0
      ? "После ответа диалог завершится. Чтобы задать новый вопрос, снова позовите ассистента."
      : "После ответа можно продолжить без обращения по имени. Пауза не ограничивает длину первой фразы.";
  }
  function setFollowUp(value) {
    const seconds = Number(value);
    if (!state?.config?.assistant || value === "" || !Number.isInteger(seconds) || seconds < 0 || seconds > 30) {
      displayFollowUp(effectiveAssistantConfig(state).followUpSec ?? 4);
      showFollowUpStatus(!state?.config?.assistant ? "Дождитесь подключения к станции." : "Введите целое число от 0 до 30.", true);
      return;
    }
    displayFollowUp(seconds);
    showFollowUpStatus("Сохраняем…");
    scheduleConfigPush("followUp");
  }
  $("astFollowUp")?.addEventListener("change", e => setFollowUp(e.target.value));
  $("followUpChoices")?.addEventListener("click", e => {
    const button = e.target.closest("[data-seconds]");
    if (button) setFollowUp(button.dataset.seconds);
  });
  if ($("astGigaEzhThr")) {
    $("astGigaEzhThr").addEventListener("input", () => {
      if ($("lblAstGigaEzhThr")) $("lblAstGigaEzhThr").textContent = Number($("astGigaEzhThr").value || 0.52).toFixed(2);
    });
  }
  if ($("astGigaEzhEn")) {
    $("astGigaEzhEn").addEventListener("change", () => {
      if ($("astGigaEzhThrRow")) $("astGigaEzhThrRow").style.display = $("astGigaEzhEn").checked ? "" : "none";
    });
  }
  let gigaAmPollTimer = 0;
  async function refreshGigaAmAsrStatus() {
    if (isMidi) return;
    const stEl = $("astGigaAmAsrStats");
    const btn = $("btnDownloadGigaAmAsr");
    if (!stEl) return;
    try {
      const r = await api("/api/assistant/gigaedge/status");
      const a = r?.asr || {};
      if (a.downloading) {
        stEl.textContent = a.downloadText || `Загрузка модели… ${Number(a.downloadPct || 0)}%`;
        if (btn) { btn.hidden = true; btn.disabled = true; }
        clearTimeout(gigaAmPollTimer);
        gigaAmPollTimer = setTimeout(refreshGigaAmAsrStatus, 1500);
        return;
      }
      if (a.available) {
        if (btn) btn.hidden = true;
        if (a.loaded) {
          stEl.textContent = `Активна · ${Number(a.lastMs || 0).toFixed(0)} мс · RTF ${Number(a.lastRtf || 0).toFixed(2)} · вызовов: ${a.calls || 0}`;
        } else {
          stEl.textContent = "Модель установлена (загружается автоматически при первом голосовом запросе).";
        }
      } else {
        stEl.textContent = a.downloadError
          ? `Ошибка загрузки: ${a.downloadError} (пока работает резервный облачный STT)`
          : "Модель не скачана — пока работает резервный облачный STT.";
        if (btn) { btn.hidden = false; btn.disabled = false; }
      }
    } catch {}
  }
  if ($("btnDownloadGigaAmAsr")) {
    $("btnDownloadGigaAmAsr").addEventListener("click", async () => {
      const btn = $("btnDownloadGigaAmAsr");
      btn.disabled = true;
      try {
        await api("/api/assistant/gigaedge/asr/download", "POST", {});
        showToast("Загрузка GigaAM v4 запущена (~237 МБ)");
        refreshGigaAmAsrStatus();
      } catch (e) {
        btn.disabled = false;
        showToast("GigaAM v4: " + e.message, true);
      }
    });
  }

  function voiceBargeMode(config) {
    const mode = config.voiceBargeInMode;
    return ["full", "commands", "off"].includes(mode) ? mode :
      (config.voiceBargeIn === false ? "off" : "commands");
  }
  function updateVoiceBargeInHint(status = "") {
    const hints = {
      full: "Начните говорить, чтобы задать новый вопрос. Ответ может прерваться из-за разговора рядом или эха.",
      commands: "Назовите ассистента по имени или скажите «стоп», «замолчи» или «хватит». Остальная речь не прервёт ответ.",
      off: "Во время ответа ассистент не реагирует на голос. Это не отключает команды для музыки и будильников."
    };
    if ($("astVoiceBargeInHint")) {
      const description = hints[$("astVoiceBargeIn")?.value] || hints.commands;
      $("astVoiceBargeInHint").textContent = status ? status + " " + description : description;
    }
  }
  if ($("astVoiceBargeIn")) {
    $("astVoiceBargeIn").addEventListener("change", () => {
      updateVoiceBargeInHint("Сохраняем…");
      scheduleConfigPush("voiceBarge");
    });
    updateVoiceBargeInHint();
  }

  function describeDelivery() {
    const hint = ({
      natural: "Подстраивается под темп и настроение собеседника.",
      calm: "Ровный темп, мягкий голос и чуть больше пауз.",
      expressive: "Больше эмоций в беседе, короткие ответы на команды.",
      custom: "Стиль речи задают ваши инструкции и выбранный персонаж."
    })[$("astDelivery").value];
    $("astDeliveryHint").textContent = hint + " Для голосовых диалогов в Realtime.";
  }
  $("astDelivery").addEventListener("change", () => {
    describeDelivery();
    $("astDeliveryStatus").textContent = "Сохраняем…";
    $("btnRetryDelivery").hidden = true;
    scheduleConfigPush("assistantDelivery");
  });
  $("btnRetryDelivery").addEventListener("click", () => pushConfig());

  function canSyncAssistantChoice() {
    return !saveTimer && !configPushInFlight && !wizardSaves.pending() &&
      !["assistant", "assistantMode", "assistantKey"].some(s => dirtySections.has(s));
  }
  function syncAssistantChoice(cfg) {
    const choice = assistantChoice(cfg);
    if ($("astMode").value !== choice) {
      $("astMode").value = choice;
      assistantSaveStatus("", "");
      showRouting();
    }
    if ($("wizProvider").value !== choice) $("wizProvider").value = choice;
  }
  $("astMode").addEventListener("change", () => {
    scheduleConfigPush("assistantMode");
    assistantSaveStatus("busy", "Сохраняем…");
    $("wizProvider").value = $("astMode").value;
    wizBannerSig = "";
    showRouting();
    applyProviderFields();
    if (state) syncWizardTelemetry(state, false);
  });
  $("btnRetryAssistant").addEventListener("click", () => pushConfig(true));
  $("astApiKey").addEventListener("input", () => {
    $("btnSaveAssistantKey").hidden = !$("astApiKey").value.trim();
  });
  $("btnSaveAssistantKey").addEventListener("click", () => saveSettings("assistantKey"));
  if ($("astOpenAiModel")) {
    $("astOpenAiModel").addEventListener("change", () => {
      if ($("astModel") && $("astOpenAiModel").value) $("astModel").value = $("astOpenAiModel").value;
    });
  }
  if ($("astModel")) {
    $("astModel").addEventListener("change", () => {
      if (providerOf({ mode: uiProviderMode() }) !== "openai") return;
      fillModelSelect($("astOpenAiModel"), providerEntry("openai").models, $("astModel").value.trim());
    });
  }

  init10BandEq();
  initAliceMemoryAndLocation();
  setInterval(renderStationTimeWidget, 1000);
  async function applyTimezoneSelection(choice, selectEl) {
    if (!choice) return;
    if (selectEl) selectEl.disabled = true;
    try {
      const payload = choice === "auto"
        ? { autoTimeZone: true }
        : { timeZone: choice, manual: true };
      const res = await api("/api/system/time/sync", "POST", payload);
      if (res?.time) applyStationTimeMeta(res.time);
      if (res?.ok === false) throw new Error(res.error || "Не удалось применить часовой пояс");
      if (choice === "auto") {
        const tzLabel = res?.time?.tz ? ` (${res.time.tz})` : "";
        showToast(`Часовой пояс: авто по IP${tzLabel}`);
      } else {
        const label = selectEl?.selectedOptions?.[0]?.textContent || res?.time?.tz || choice;
        showToast(`Часовой пояс: ${label}`);
      }
    } catch (e) {
      showToast("Ошибка часового пояса: " + e.message, true);
      syncTimezoneControls();
    } finally {
      if (selectEl) selectEl.disabled = false;
    }
  }
  async function syncBrowserTimezone(btn) {
    if (btn) btn.disabled = true;
    try {
      let tz = "";
      try { tz = Intl.DateTimeFormat().resolvedOptions().timeZone || ""; } catch {}
      const res = await api("/api/system/time/sync", "POST", { epochMs: Date.now(), timeZone: tz, useBrowser: true, manual: true });
      if (res?.time) applyStationTimeMeta(res.time);
      if (res?.ok === false) throw new Error(res.error || "Не удалось синхронизировать время и часовой пояс");
      const tzOut = res?.time?.tz || tz;
      showToast(tzOut ? `Время и пояс взяты с устройства (${tzOut})` : "Время и часовой пояс взяты с вашего устройства");
    } catch (e) {
      showToast("Ошибка времени: " + e.message, true);
    } finally {
      if (btn) btn.disabled = false;
    }
  }
  if ($("btnSyncTimeNtp")) {
    $("btnSyncTimeNtp").addEventListener("click", () => {
      api("/api/system/time/sync", "POST", { ntp: true })
        .then((res) => {
          if (res?.time) applyStationTimeMeta(res.time);
          const ok = res?.ok !== false && !!res?.time?.synced;
          showToast(ok ? `Время синхронизировано (${res.time.localTime})` : (res?.error || "Не удалось связаться с NTP"), !ok);
        })
        .catch((e) => showToast("Ошибка времени: " + e.message, true));
    });
  }
  if ($("btnSyncTimeBrowser")) {
    $("btnSyncTimeBrowser").addEventListener("click", () => syncBrowserTimezone($("btnSyncTimeBrowser")));
  }
  if ($("btnWizTzBrowser")) {
    $("btnWizTzBrowser").addEventListener("click", () => syncBrowserTimezone($("btnWizTzBrowser")));
  }
  ["wizTimezone", "sysTimezone"].forEach((id) => {
    const el = $(id);
    if (el) el.addEventListener("change", () => applyTimezoneSelection(el.value, el));
  });
  if ($("astVoice")) {
    $("astVoice").addEventListener("change", () => {
      dirtySections.add("assistantVoice");
      if (isChatGptOAuthActive() && $("astOauthVoice") && $("astVoice").value) {
        $("astOauthVoice").value = $("astVoice").value;
      }
    });
  }
  if ($("astOauthVoice")) {
    $("astOauthVoice").addEventListener("change", () => {
      dirtySections.add("assistantVoice");
      if (isChatGptOAuthActive() && $("astVoice") && $("astOauthVoice").value) {
        $("astVoice").value = $("astOauthVoice").value;
      }
    });
  }
  for (const id of ["astCloudProvider","astCloudWorkspace","astCloudBaseUrl","astCloudModel","astCloudKey","astDeepSeekVoice"]) {
    const el = $(id);
    if (!el) continue;
    el.addEventListener("input", () => {
      cloudEditing = true;
      if (id === "astCloudProvider" || id === "astCloudWorkspace") $("astCloudKey").value = "";
      if (id === "astCloudProvider") fillCloudProvider(state?.config?.assistant || {}, $("astCloudProvider").value);
      showCloudProvider();
    });
  }
  document.querySelectorAll("#astCloudPresetGrid [data-cprov]").forEach((btn) => {
    btn.addEventListener("click", () => selectCloudProviderUI(btn.dataset.cprov));
  });
  if ($("btnAstCloudModels")) $("btnAstCloudModels").onclick = () => fetchCloudModelsList();
  // Speech edits are drafts: never autosave or refetch models on blur (e.g. before Check/Preview).
  for (const id of ["astSttBackend", "astTtsBackend", "astSttUrl", "astSttModel", "astTtsUrl", "astTtsVoice", "astTtsModel", "astSttApiKey", "astTtsApiKey", "astSttApiKeyClear", "astTtsApiKeyClear"]) {
    const el = $(id);
    if (!el) continue;
    el.addEventListener("input", () => noteSpeechEdit(id));
    el.addEventListener("change", () => { noteSpeechEdit(id); updateSpeechBackendFieldVisibility(); });
  }
  if ($("astTtsBackend")) $("astTtsBackend").addEventListener("change", onTtsBackendSelect);
  if ($("btnAstSttModels")) $("btnAstSttModels").onclick = () => fetchSpeechModelsList("stt");
  if ($("btnAstTtsModels")) $("btnAstTtsModels").onclick = () => fetchSpeechModelsList("tts");
  if ($("btnAstSttCheck")) $("btnAstSttCheck").onclick = () => checkSpeechEndpoint("stt");
  if ($("btnAstTtsCheck")) $("btnAstTtsCheck").onclick = () => checkSpeechEndpoint("tts");
  if ($("btnAstTtsPreview")) $("btnAstTtsPreview").onclick = () => previewCustomTts();
  if ($("btnAstCloudAddPreset")) $("btnAstCloudAddPreset").onclick = () => addCustomCloudPreset();
  $("astCloudSave").onclick = () => saveCloud(false);
  $("astCloudClear").onclick = () => saveCloud(true);
  function switchToChatGptOAuthFromHint() {
    $("astMode").value = "chatgpt_oauth";
    $("astMode").dispatchEvent(new Event("change"));
    const target = $("astChatGptOAuthFields") || $("assistantRoute");
    let fold = target?.closest?.("details");
    while (fold) {
      fold.open = true;
      fold = fold.parentElement?.closest?.("details");
    }
    if (target && typeof target.scrollIntoView === "function") {
      target.scrollIntoView({ behavior: "smooth", block: "center" });
    }
    showToast("Включён режим ChatGPT по подписке (OAuth) — нажмите «Войти через ChatGPT»");
  }
  if ($("btnCloudToChatGptOAuth")) $("btnCloudToChatGptOAuth").onclick = switchToChatGptOAuthFromHint;
  if ($("btnCgOauthLogin")) {
    $("btnCgOauthLogin").onclick = async () => {
      const btn = $("btnCgOauthLogin");
      btn.disabled = true;
      stopCgOauthPoll();
      try {
        const proxy = $("astOauthProxy")?.value.trim() || "smart-auto";
        const res = await api("/api/assistant/chatgpt_oauth/start", "POST", { proxy });
        renderChatGptOAuth({
          loggedIn: !!state?.assistant?.chatgptOAuth?.loggedIn,
          pending: true,
          userCode: res.userCode || "",
          verificationUrl: res.verificationUrl || "https://auth.openai.com/codex/device",
          error: ""
        });
        showToast("Откройте ссылку и введите код " + (res.userCode || ""));
      } catch (e) {
        btn.disabled = false;
        showToast("Ошибка запуска входа ChatGPT: " + e.message, true);
      }
    };
  }
  if ($("btnCgOauthCopy")) {
    $("btnCgOauthCopy").onclick = async () => {
      const code = $("cgOauthCode")?.textContent?.trim() || "";
      if (!code) return;
      const copied = await copyTextSafe(code);
      showToast(copied ? ("Код скопирован: " + code) : ("Скопируйте код вручную: " + code), !copied);
    };
  }
  if ($("btnCgOauthCancel")) {
    $("btnCgOauthCancel").onclick = async () => {
      stopCgOauthPoll();
      try {
        const cur = await api("/api/assistant/chatgpt_oauth/cancel", "POST", {});
        renderChatGptOAuth(cur);
        showToast("Авторизация ChatGPT отменена");
      } catch (e) {
        showToast("Ошибка отмены: " + e.message, true);
      }
    };
  }
  if ($("btnCgOauthLogout")) {
    $("btnCgOauthLogout").onclick = async () => {
      if (!confirm("Выйти из аккаунта ChatGPT на станции?")) return;
      stopCgOauthPoll();
      try {
        const cur = await api("/api/assistant/chatgpt_oauth/logout", "POST", {});
        renderChatGptOAuth(cur);
        showToast("Выход из ChatGPT выполнен");
        refreshStatus().catch(() => {});
      } catch (e) {
        showToast("Ошибка выхода: " + e.message, true);
      }
    };
  }
  $("listenerPick").onchange = e => changeListener("select",e.target.value);
  $("listenerAdd").onclick = () => changeListener("create",prompt("Имя нового профиля")?.trim());
  $("clearMemoryNotes").onclick = () => {
    if (!currentMemoryNotes.length || !confirm("Удалить все заметки текущего профиля?")) return;
    currentMemoryNotes = [];
    renderMemoryNotes();
    scheduleConfigPush("assistant");
  };

  function saveSettings(...sections) {
    if (!state?.config) return showToast("Дождитесь подключения к станции", true);
    for (const section of sections) dirtySections.add(section);
    return pushConfig(true, sections.includes("assistant"));
  }
  $("btnSaveAll")?.addEventListener("click", () => saveSettings("device"));
  $("btnSaveAlice")?.addEventListener("click", () => saveSettings("assistant"));
  const agentTeams = [
    ["SYSTEM", "Система", "Настройки, приложения и диагностика"],
    ["SEARCH", "Поиск", "Сайты, новости, планы и календарь"],
    ["MEDIA", "Медиа", "Видео, музыка и прямой эфир"],
    ["ARTIST", "Художник", "Рисунки на ТВ и экранчике станции"],
    ["HOME", "Дом", "Устройства, таймеры и будильники"]
  ];
  const agentTitles = new Map();
  const agentPanels = new Map();

  function renderAgentProfiles(st) {
    const box = $("agentProfilesList");
    if (!box || !Array.isArray(st?.profiles)) return;
    // Older stations return only the profile ID. Explicit roles always take precedence.
    const fallback = new Map((box.dataset.legacyRoles || "").split(/\s+/).map(item => item.split("=")));
    const groups = new Map(agentTeams.map(([role]) => [role, []]));
    const stats = st.stats?.byAgent || {};
    agentTitles.clear();
    for (const p of st.profiles) {
      if (!p?.id || agentTitles.has(p.id)) continue;
      const role = p.role || fallback.get(p.id);
      (groups.get(role) || groups.get("SYSTEM")).push(p);
      agentTitles.set(p.id, p.title || "Помощник");
    }
    const count = $("agentProfilesCount");
    if (count) count.textContent = agentTitles.size || "";
    const hint = $("agentProfilesHint");
    if (hint) {
      hint.hidden = agentTitles.size > 0;
      hint.textContent = "На станции пока нет помощников.";
    }
    function element(tag, className, value) {
      const node = document.createElement(tag);
      node.className = className;
      if (value) node.textContent = value;
      return node;
    }
    for (const [role, title, about] of agentTeams) {
      const group = groups.get(role);
      let panel = agentPanels.get(role);
      if (!panel) {
        const root = element("details", "agent-team");
        root.dataset.role = role;
        const summary = element("summary", "agent-team-heading");
        const copy = element("span", "agent-team-title");
        copy.append(element("strong", "", title), element("small", "", about));
        const total = element("span", "agent-team-count");
        const list = element("div", "agent-team-members");
        summary.append(copy, total);
        root.append(summary, list);
        panel = {root, total, list, stamp:null};
        agentPanels.set(role, panel);
        box.appendChild(root);
      }
      // Never replace a disclosure or its summary. Open state and keyboard focus survive WS updates.
      panel.root.hidden = group.length === 0;
      const stamp = JSON.stringify(group.map(p => [p.id, p.title, p.description, p.available,
        p.vision, p.requiresAgentMode, p.maxSteps, stats[p.id]]));
      if (stamp === panel.stamp) continue;
      panel.stamp = stamp;
      panel.total.textContent = String(group.length);
      const members = group.map(p => {
        const row = element("div", "agent-member");
        row.append(element("strong", "", agentTitles.get(p.id)));
        if (p.description) row.append(element("div", "agent-description", p.description));
        const info = stats[p.id];
        const facts = [];
        if (p.available === false) facts.push(p.requiresAgentMode ? "Нужен режим агента" : "Недоступен");
        else if (p.requiresAgentMode) facts.push("ADB включён");
        if (p.vision) facts.push("Видит экран");
        if (p.maxSteps > 0) facts.push("До " + p.maxSteps + " шагов");
        row.append(element("div", "agent-facts", facts.join(" · ")));
        const result = info?.runs > 0
          ? "Успешно " + (info.ok || 0) + " из " + info.runs + " · в среднем " + Math.round(info.avgElapsedMs || 0) + " мс"
          : "Запусков пока нет";
        row.append(element("div", "agent-stats", result));
        return row;
      });
      panel.list.replaceChildren(...members);
    }
  }

  function refreshAgentProfiles() {
    api("/api/assistant/agents").then(renderAgentProfiles).catch(() => {
      const hint = $("agentProfilesHint");
      if (hint && !agentTitles.size) hint.textContent = "Не удалось получить список. Откройте раздел ещё раз.";
    });
  }
  $("agentProfilesDetails")?.addEventListener("toggle", () => {
    if ($("agentProfilesDetails").open) refreshAgentProfiles();
  });

  function renderAgentBanner(agent, text, step, maxSteps, model, running) {
    const box = $("agentLiveBanner");
    const lbl = $("agentLiveText");
    if (!box || !lbl) return;
    box.hidden = !running;
    if (!running) { lbl.textContent = ""; return; }
    const stepStr = maxSteps > 0 ? ` [${step}/${maxSteps}]` : "";
    const mdlStr = model ? ` · ${model}` : "";
    lbl.textContent = `${agentTitles.get(agent) || "Помощник"}${stepStr}${mdlStr} · ${text}`;
  }
  if ($("btnStopAgent")) {
    $("btnStopAgent").addEventListener("click", async () => {
      try {
        await api("/api/assistant/agents/stop", "POST", {});
        renderAgentBanner("", "", 0, 0, "", false);
        showToast("Останавливаю агента...");
      } catch (e) {
        showToast("Не удалось остановить агента", true);
      }
    });
  }

  if ($("astAgentMode")) {
    $("astAgentMode").addEventListener("change", async () => {
      const enabled = $("astAgentMode").checked;
      try {
        const res = await api("/api/assistant/agent_mode", "POST", { enabled });
        if (state && state.config && state.config.assistant) state.config.assistant.agentMode = !!res.agentMode;
        if (state && state.assistant) state.assistant.agentMode = !!res.agentMode;
        applyAliceBanner(state?.assistant?.state || "idle", state?.assistant, state?.config?.assistant);
        refreshAgentProfiles();
        showToast(res.agentMode
          ? "Режим Агента включён — Алиса может выполнять ADB и системные команды"
          : "Режим Агента выключен");
      } catch (e) {
        $("astAgentMode").checked = !enabled;
        showToast("Не удалось переключить Режим Агента: " + (e?.message || e), true);
      }
    });
  }
  $("btnSaveSmartHome")?.addEventListener("click", () => saveSettings("wyoming", "mqtt"));

  if ($("btnToggleKeyVis")) {
    $("btnToggleKeyVis").addEventListener("click", () => {
      const inp = $("astApiKey");
      if (!inp) return;
      const show = inp.type === "password";
      inp.type = show ? "text" : "password";
      $("btnToggleKeyVis").textContent = show ? "Скрыть" : "Показать";
    });
  }
  if ($("btnClearGeminiFallbackKeys")) {
    $("btnClearGeminiFallbackKeys").addEventListener("click", async () => {
      try {
        const next = await api("/api/config", "POST", { assistant: { clearGeminiFallbackKeys: true } });
        applyTelemetry(next, false);
        showToast("Резервные ключи Gemini очищены");
      } catch (e) {
        showToast("Не удалось очистить резервные ключи: " + (e?.message || e), true);
      }
    });
  }

  async function triggerAlice() {
    if ($("btnAliceTrigger")?.disabled) return showToast("Включите микрофон для голосового диалога", true);
    try {
      const result = await api("/api/assistant/trigger", "POST", { reason: "webui" });
      if (result.ok !== true) throw new Error("Станция не подтвердила начало диалога.");
      showToast("Диалог запущен");
    } catch (e) {
      showToast(e.status === 400 ? "Не удалось начать диалог. Проверьте настройки ассистента." : e.message, true);
    }
  }
  async function stopAlice() {
    try {
      await api("/api/assistant/stop", "POST", {});
      showToast("Диалог остановлен");
    } catch (e) {
      showToast("Ошибка: " + e.message, true);
    }
  }
  async function sendAliceText() {
    const send = $("btnAliceSendText");
    if (send.disabled) return;
    if (switchingListener || configPushInFlight || saveTimer || dirtySections.has("assistant"))
      return showToast("Дождитесь сохранения настроек",true);
    const inp = $("aliceTextPrompt");
    if (!inp) return;
    const draft = inp.value;
    const val = draft.trim();
    if (!val) return;
    send.disabled = true;
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 15000);
    try {
      const result = await api("/api/assistant/text", "POST", { text: val }, controller.signal);
      if (result.ok !== true) throw new Error("Станция не подтвердила отправку.");
      if (inp.value === draft) {
        inp.value = "";
        inp.dispatchEvent(new Event("input", { bubbles: true }));
      }
    } catch (e) {
      showToast(controller.signal.aborted ? "Нет подтверждения. Перед повтором проверьте историю диалога." :
        e.status === 400 ? "Ассистент не принял сообщение. Проверьте его настройки." : e.message, true);
    } finally {
      clearTimeout(timeout);
      send.disabled = false;
    }
  }

  if ($("btnQuickAlice")) {
    $("btnQuickAlice").addEventListener("click", () => {
      if (state?.assistant?.active) stopAlice();
      else triggerAlice();
    });
  }
  if ($("btnAliceTrigger")) $("btnAliceTrigger").addEventListener("click", triggerAlice);
  if ($("btnAliceStop")) $("btnAliceStop").addEventListener("click", stopAlice);
  $("tvCompanion")?.addEventListener("change", async (event) => {
    const select = event.currentTarget;
    const mode = select.value;
    const prev = state?.config?.ledScreen?.tvCompanion || "always";
    select.disabled = true;
    try {
      const saved = await api("/api/assistant/tv_companion", "POST", { mode });
      if (!saved.ok || mode !== saved.mode) throw new Error("Станция не подтвердила настройку");
      if (state?.config?.ledScreen) state.config.ledScreen.tvCompanion = mode;
      showToast("Настройка персонажей сохранена");
    } catch (error) {
      select.value = prev;
      showToast(error.message, true);
    } finally { select.disabled = false; }
  });

  let holidaySaving = false;
  function renderHoliday(holiday, fallback) {
    const on = !!(holiday?.enabled ?? fallback);
    for (const id of ["btnQuickNewYear", "btnNewYearMood"]) {
      const button = $(id);
      if (!button) continue;
      button.classList.toggle("active", on);
      if (button.getAttribute("aria-pressed") !== String(on)) button.setAttribute("aria-pressed", String(on));
      const label = on ? "Выключить Новый год" : id === "btnQuickNewYear" ? "Новый год" : "Новогоднее настроение";
      if (button.textContent !== label) button.textContent = label;
    }
    if (holiday) window.osPlugins?.syncHoliday?.(holiday);
  }
  async function toggleNewYearMood() {
    if (holidaySaving) return;
    holidaySaving = true;
    const buttons = [$("btnQuickNewYear"), $("btnNewYearMood")].filter(Boolean);
    buttons.forEach(b => b.disabled = true);
    try {
      const on = !!(state?.newYear?.enabled ?? state?.newYearMode ?? state?.hardware?.newYearMode);
      const result = await api("/api/assistant/new_year", "POST", { enabled: !on });
      if (!result.ok || result.newYearMode !== !on) throw new Error("Станция не подтвердила переключение");
      if (state) {
        state.newYearMode = result.newYearMode;
        state.newYear = result.newYear;
      }
      renderHoliday(result.newYear, result.newYearMode);
      window.osPlugins?.refresh?.();
      showToast(on ? "Новогоднее оформление выключено" : "Новогоднее оформление включено");
    } catch (e) {
      showToast(e.message, true);
    } finally {
      holidaySaving = false;
      buttons.forEach(b => b.disabled = false);
    }
  }
  if ($("btnQuickNewYear")) $("btnQuickNewYear").addEventListener("click", toggleNewYearMood);
  if ($("btnNewYearMood")) $("btnNewYearMood").addEventListener("click", toggleNewYearMood);
  if ($("btnAliceSendText")) $("btnAliceSendText").addEventListener("click", sendAliceText);
  if ($("aliceTextPrompt")) {
    $("aliceTextPrompt").addEventListener("keydown", (e) => {
      if (e.key === "Enter" && !e.isComposing && !e.repeat) sendAliceText();
    });
  }

  function bindFkPanel() {
    const panel = $("fkPanel");
    if (!panel) return;
    const toggles = [
      [$("fkEnabled"), "enabled", "enable", "disable"],
      [$("fkRestore"), "restore", "restoreOn", "restoreOff"],
      [$("fkAuto"), "auto", "autoOn", "autoOff"],
      [$("fkBadge"), "badge", "show", "hide"]
    ];
    const refresh = $("fkRefresh"), clear = $("fkClear");
    const labels = {
      busy: "Обработка…", ready: "База загружена", cached: "Сохранённая копия",
      empty: "Кеш пуст", clearError: "Не удалось очистить кеш"
    };
    let timer, pending = false, previous, queued;
    async function sync(op = "status") {
      if (pending) {
        if (op !== "status") {
          queued = op;
          toggles.forEach(([input]) => input.disabled = true);
          refresh.disabled = clear.disabled = true;
        }
        return;
      }
      clearTimeout(timer);
      pending = true;
      const writing = op !== "status";
      if (writing) {
        toggles.forEach(([input]) => input.disabled = true);
        refresh.disabled = clear.disabled = true;
      }
      try {
        const s = await api("/api/music/fkcensor", "POST", {op});
        if (!s?.ok) throw new Error(s?.error || "Нет ответа от плеера");
        previous = s;
        $("fkLabel").textContent = s.enabled ? "Включено" : "Выключено";
        toggles.forEach(([input, key]) => {
          input.checked = s[key];
          input.disabled = false;
        });
        $("fkCount").textContent = s.count.toLocaleString("ru-RU");
        $("fkPlayed").textContent = s.played.toLocaleString("ru-RU");
        $("fkRestored").textContent = (s.restored || 0).toLocaleString("ru-RU");
        $("fkFallbacks").textContent = s.fallbacks.toLocaleString("ru-RU");
        $("fkState").textContent = labels[s.state] ||
          (s.count ? "Сбой обновления · используется кеш" : "База недоступна");
        $("fkTime").textContent = "Последнее обновление: " +
          (s.updatedAt ? new Date(s.updatedAt).toLocaleString("ru-RU") : "—");
        refresh.disabled = s.state === "busy";
        clear.disabled = refresh.disabled || !s.count;
      } catch (e) {
        $("fkLabel").textContent = "Плеер недоступен";
        $("fkState").textContent = e.message;
        toggles.forEach(([input, key]) => {
          input.checked = previous?.[key] || false;
          input.disabled = true;
        });
        refresh.disabled = clear.disabled = true;
      } finally {
        pending = false;
        if (queued) {
          const next = queued;
          queued = null;
          sync(next);
        } else if (panel.open) timer = setTimeout(poll, previous?.state === "busy" ? 800 : 4000);
      }
    }
    function poll() {
      if (!panel.open) return;
      if (!document.hidden && panel.getClientRects().length) sync();
      else timer = setTimeout(poll, 2000);
    }
    panel.addEventListener("toggle", () => { clearTimeout(timer); poll(); });
    toggles.forEach(([input, , on, off]) => input.addEventListener("change", () => {
      sync(input.checked ? on : off);
    }));
    refresh.addEventListener("click", () => sync("refresh"));
    clear.addEventListener("click", () => {
      if (window.confirm("Очистить кеш F_ckCensor? До обновления базы новые треки будут играть без замены. Статистика сохранится.")) sync("clear");
    });
  }
  bindFkPanel();

  async function sendMusicCmd(payload, toastOk) {
    try {
      await api("/api/music/command", "POST", payload);
      if (toastOk) showToast(toastOk);
    } catch (e) {
      showToast("Ошибка Яндекс Музыки: " + e.message, true);
    }
  }
  if ($("btnQuickMusic")) {
    $("btnQuickMusic").addEventListener("click", () => {
      const m = state?.music || {};
      const pref = m.preferredProvider || voiceMusicProvider || (isMidi ? "radio" : "yandex");
      if (m.playing || m.paused || m.buffering) {
        if (m.sourceType === "external") {
          api("/api/music/external/command", "POST", { action: "play_pause", package: m.externalPackage || "" })
            .catch((e) => showToast("Ошибка плеера: " + e.message, true));
        } else if (m.sourceType === "radio") {
          sendRadioCommand("toggle");
        } else if (m.sourceType === "soundcloud") {
          api("/api/music/soundcloud/command", "POST", { action: "play_pause" })
            .catch((e) => showToast("Ошибка SoundCloud: " + e.message, true));
        } else if (m.sourceType === "qobuz" || m.sourceType === "tidal" || m.sourceType === "navidrome") {
          api(`/api/music/${m.sourceType}/command`, "POST", { action: "play_pause" })
            .catch((e) => showToast("Ошибка плеера: " + e.message, true));
        } else if (m.sourceType === "spotify" || (typeof m.sourceType === "string" && m.sourceType.startsWith("plugin:"))) {
          api("/api/music/control", "POST", { action: "play_pause", service: m.sourceType, fromUi: true })
            .catch((e) => showToast("Ошибка музыки: " + e.message, true));
        } else {
          sendMusicCmd({ cmd: "music_action", action: "PLAY_PAUSE" });
        }
      } else if (pref === "radio") {
        api("/api/radio/command", "POST", { action: "play" })
          .then(() => showToast("Включаем радио..."))
          .catch((e) => showToast("Ошибка радио: " + e.message, true));
      } else if (pref === "soundcloud") {
        api("/api/music/soundcloud/command", "POST", { action: "play_wave" })
          .then(() => showToast("Включаем SoundCloud..."))
          .catch((e) => showToast("Ошибка SoundCloud: " + e.message, true));
      } else if (pref === "qobuz" || pref === "tidal" || pref === "navidrome") {
        const lbl = pref === "qobuz" ? "Qobuz" : (pref === "tidal" ? "Tidal" : "Navidrome");
        api(`/api/music/${pref}/command`, "POST", { action: "play_wave" })
          .then(() => showToast(`Включаем ${lbl}...`))
          .catch((e) => showToast("Ошибка плеера: " + e.message, true));
      } else if (pref === "spotify" || (pref && pref.startsWith("plugin:"))) {
        const startAct = pref.startsWith("plugin:") ? "play_my_wave" : "play";
        api("/api/music/control", "POST", { action: startAct, service: pref, fromUi: true })
          .then(() => showToast("Включаем музыку..."))
          .catch((e) => showToast("Ошибка музыки: " + e.message, true));
      } else {
        sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну...");
      }
    });
  }
  if ($("btnLaunchMusic")) $("btnLaunchMusic").addEventListener("click", () => sendMusicCmd({ cmd: "launch_music" }, "Открываем Яндекс Музыку на ТВ"));
  if ($("btnMusicWave")) $("btnMusicWave").addEventListener("click", () => sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну..."));
  [
    ["btnWaveEnergetic", "energetic", "Бодрая"],
    ["btnWaveJoy", "fun", "Весёлая"],
    ["btnWaveCalm", "calm", "Спокойная"],
    ["btnWaveSad", "sad", "Грустная"]
  ].forEach(([id, mood, label]) => {
    if ($(id)) $(id).addEventListener("click", () => sendMusicCmd({ cmd: "play_my_wave", mood, openUi: false }, `Запускаем волну: ${label}...`));
  });
  function dispatchActiveMusicAction(action) {
    const m = state?.music || {};
    const src = typeof m.sourceType === "string" ? m.sourceType : "";
    const pref = m.preferredProvider || voiceMusicProvider || (isMidi ? "radio" : "yandex");
    const active = Boolean(m.playing || m.paused || m.buffering);
    if (active && src === "external") {
      const extAct = { PLAY_PAUSE: "play_pause", NEXT: "next", PREV: "prev" }[action];
      if (extAct) {
        api("/api/music/external/command", "POST", { action: extAct, package: m.externalPackage || "" })
          .catch((e) => showToast("Ошибка плеера: " + e.message, true));
      }
      return;
    }
    if ((active && src === "radio") || (!active && pref === "radio")) {
      if (action === "PLAY_PAUSE") sendRadioCommand("toggle");
      else if (action === "NEXT") sendRadioCommand("next");
      else if (action === "PREV") sendRadioCommand("prev");
      else if (action === "LIKE" && $("btnRadioFav")) $("btnRadioFav").click();
      return;
    }
    if ((active && src === "soundcloud") || (!active && pref === "soundcloud")) {
      const scAct = {
        PLAY_PAUSE: active ? "play_pause" : "play_wave",
        NEXT: "next",
        PREV: "prev",
        LIKE: m.liked ? "unlike" : "like"
      }[action];
      if (scAct) {
        const body = { action: scAct };
        if (action === "LIKE" && m.trackId) body.trackId = m.trackId;
        api("/api/music/soundcloud/command", "POST", body)
          .catch((e) => showToast("Ошибка SoundCloud: " + e.message, true));
      }
      return;
    }
    if ((active && (src === "qobuz" || src === "tidal" || src === "navidrome")) || (!active && (pref === "qobuz" || pref === "tidal" || pref === "navidrome"))) {
      const stProv = active ? src : pref;
      const stAct = {
        PLAY_PAUSE: active ? "play_pause" : "play_wave",
        NEXT: "next",
        PREV: "prev",
        LIKE: m.liked ? "unlike" : "like",
        REPEAT: "repeat"
      }[action];
      if (stAct) {
        const body = { action: stAct };
        if (action === "LIKE" && m.trackId) body.trackId = m.trackId;
        api(`/api/music/${stProv}/command`, "POST", body)
          .catch((e) => showToast("Ошибка плеера: " + e.message, true));
      }
      return;
    }
    if ((active && (src === "spotify" || src.startsWith("plugin:"))) ||
        (!active && (pref === "spotify" || (pref && pref.startsWith("plugin:"))))) {
      const targetSvc = active ? src : pref;
      const ctrlAct = {
        PLAY_PAUSE: active ? "play_pause" : (targetSvc.startsWith("plugin:") ? "play_my_wave" : "play"),
        NEXT: "next",
        PREV: "prev",
        LIKE: (targetSvc === "spotify" && m.liked) ? "dislike" : "like"
      }[action];
      if (ctrlAct) {
        api("/api/music/control", "POST", { action: ctrlAct, service: targetSvc, fromUi: true })
          .catch((e) => showToast("Ошибка музыки: " + e.message, true));
      }
      return;
    }
    if (action === "LIKE" && typeof ymLibraryCache === "object" && ymLibraryCache) {
      delete ymLibraryCache.liked;
    }
    sendMusicCmd({ cmd: "music_action", action });
  }
  if ($("btnMusicPrev")) $("btnMusicPrev").addEventListener("click", () => dispatchActiveMusicAction("PREV"));
  if ($("btnMusicPlayPause")) $("btnMusicPlayPause").addEventListener("click", () => dispatchActiveMusicAction("PLAY_PAUSE"));
  if ($("btnMusicNext")) $("btnMusicNext").addEventListener("click", () => dispatchActiveMusicAction("NEXT"));
  if ($("btnMusicLike")) $("btnMusicLike").addEventListener("click", () => dispatchActiveMusicAction("LIKE"));
  if ($("btnMusicShuffle")) $("btnMusicShuffle").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "SHUFFLE" }));
  if ($("chkAlwaysShuffle")) {
    $("chkAlwaysShuffle").addEventListener("change", (e) => {
      sendMusicCmd({ cmd: "music_action", action: e.target.checked ? "ALWAYS_SHUFFLE_ON" : "ALWAYS_SHUFFLE_OFF" });
    });
  }
  if ($("chkMusicAdaptiveVol")) {
    const syncAdaptiveToggle = async () => {
      try {
        const d = await api("/api/plugins");
        const dsp = (d?.plugins || []).find((p) => p.id === "dsp");
        if (dsp && $("chkMusicAdaptiveVol")) {
          $("chkMusicAdaptiveVol").checked = !!(dsp.enabled && dsp.settings?.normalizeMix);
        }
      } catch (_) {}
    };
    syncAdaptiveToggle();
    $("chkMusicAdaptiveVol").addEventListener("change", async (e) => {
      const want = !!e.target.checked;
      try {
        if (want) await api("/api/plugins/toggle", "POST", { id: "dsp", enabled: true });
        await api("/api/plugins/settings", "POST", { id: "dsp", settings: { normalizeMix: want } });
        showToast(want ? "Адаптивная громкость включена" : "Адаптивная громкость выключена");
      } catch (err) {
        e.target.checked = !want;
        showToast("Ошибка: " + (err?.message || "не удалось сохранить"), true);
      }
    });
  }
  if ($("btnMusicRepeat")) $("btnMusicRepeat").addEventListener("click", () => dispatchActiveMusicAction("REPEAT"));
  if ($("btnMusicLikedList")) $("btnMusicLikedList").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "PLAY_LIKED" }, "Включаем «Мне нравится»..."));

  document.querySelectorAll('[data-mini="seek"]').forEach((el) => {
    el.addEventListener("input", () => {
      el.style.setProperty("--played", (el.valueAsNumber / 10) + "%");
    });
    const startDrag = () => { el.dataset.dragging = "1"; };
    const endDrag = () => {
      if (el.dataset.dragging !== "1") return;
      delete el.dataset.dragging;
      el.dataset.seekHoldUntil = String(Date.now() + 800);
    };
    const commitSeek = () => {
      delete el.dataset.dragging;
      const dur = Number(el.dataset.durationMs || state?.music?.durationMs || 0);
      if (dur <= 0) return;
      const targetMs = Math.round((Number(el.value || 0) / 1000) * dur);
      el.dataset.seekHoldUntil = String(Date.now() + 1800);
      const mSrc = state?.music?.sourceType;
      if (mSrc === "spotify" || mSrc === "soundcloud" || mSrc === "qobuz" || mSrc === "tidal" || mSrc === "navidrome") {
        api(`/api/music/${mSrc}/command`, "POST", { action: "seek", positionMs: targetMs })
          .catch((e) => showToast("Ошибка перемотки: " + e.message, true));
      } else {
        sendMusicCmd({ cmd: "music_action", action: "SEEK_TO", positionMs: targetMs });
      }
    };
    el.addEventListener("pointerdown", startDrag);
    el.addEventListener("touchstart", startDrag, { passive: true });
    el.addEventListener("pointerup", endDrag);
    el.addEventListener("touchend", endDrag);
    el.addEventListener("pointercancel", endDrag);
    el.addEventListener("touchcancel", endDrag);
    el.addEventListener("blur", endDrag);
    el.addEventListener("change", commitSeek);
  });
  document.querySelectorAll(".mini-player .mini-progress").forEach((bar) => {
    bar.addEventListener("click", (ev) => {
      const dur = Number(state?.music?.durationMs || 0);
      if (dur <= 0) return;
      const rect = bar.getBoundingClientRect();
      if (rect.width <= 0) return;
      const frac = Math.max(0, Math.min(1, (ev.clientX - rect.left) / rect.width));
      const targetMs = Math.round(frac * dur);
      const mSrc = state?.music?.sourceType;
      if (mSrc === "spotify" || mSrc === "soundcloud" || mSrc === "qobuz" || mSrc === "tidal" || mSrc === "navidrome") {
        api(`/api/music/${mSrc}/command`, "POST", { action: "seek", positionMs: targetMs })
          .catch((e) => showToast("Ошибка перемотки: " + e.message, true));
      } else {
        sendMusicCmd({ cmd: "music_action", action: "SEEK_TO", positionMs: targetMs });
      }
    });
  });

  let musicSearchVersion = 0;

  function closeMusicSearch() {
    ++musicSearchVersion;
    $("musicSearchPanel").hidden = true;
    $("ymSearchResults").hidden = true;
    $("ymMyLibrary").hidden = false;
  }
  $("closeMusicSearch")?.addEventListener("click", () => {
    closeMusicSearch();
    $("musicSearchInput").focus();
  });

  function renderYmSearchResults(data, version) {
    const box = $("ymSearchResults");
    if (!box) return;
    box.innerHTML = "";
    const items = [];
    const addList = (arr, kind, badge) => {
      if (!Array.isArray(arr)) return;
      arr.forEach((it) => {
        if (!it) return;
        const title = it.title || it.name || "Без названия";
        const subParts = [badge];
        if (it.artist || it.owner) subParts.push(it.artist || it.owner);
        if (it.trackCount) subParts.push(`${it.trackCount} тр.`);
        if (it.likes) subParts.push(`♥ ${it.likes}`);
        items.push({
          kind,
          id: String(it.id ?? it.kind ?? ""),
          uid: it.uid != null ? String(it.uid) : undefined,
          title,
          trackWave: kind === "track" && !!it.id && !it.trackIds &&
            !/podcast|audiobook|audio_book|spoken|episode|non[_-]?music/i.test(
              [it.type, it.metaType, it.contentType, it.albumType].join(" ")
            ),
          sub: subParts.filter(Boolean).join(" · "),
          newestFirst: kind === "podcast" ? false : undefined
        });
      });
    };
    addList(data.playlists, "playlist", "Плейлист");
    addList(data.albums, "album", "Альбом");
    addList(data.podcasts, "podcast", "Подкаст / Сказка");
    addList(data.tracks, "track", "Трек");
    if (!items.length) {
      box.hidden = false;
      const empty = document.createElement("div");
      empty.className = "hint";
      empty.textContent = "Ничего не найдено. Попробуйте другой запрос.";
      box.appendChild(empty);
      return;
    }
    items.slice(0, 20).forEach((it) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "ym-search-item";
      const meta = document.createElement("div");
      meta.className = "ym-search-item-meta";
      const t = document.createElement("span");
      t.className = "ym-search-item-title";
      t.textContent = it.title;
      const s = document.createElement("span");
      s.className = "ym-search-item-sub";
      s.textContent = it.sub;
      meta.append(t, s);
      const go = document.createElement("span");
      go.className = "btn btn-sm btn-accent";
      go.textContent = "▶";
      btn.append(meta, go);
      btn.addEventListener("click", () => {
        const body = { kind: it.kind, id: it.id, label: it.title };
        if (it.trackWave) body.trackWave = true;
        if (it.uid) body.uid = it.uid;
        if (typeof it.newestFirst === "boolean") body.newestFirst = it.newestFirst;
        api("/api/music/ym_play_exact", "POST", body)
          .then(() => {
            showToast(`Включаем: ${it.title}`);
            if (version === musicSearchVersion) closeMusicSearch();
          })
          .catch((e) => showToast("Ошибка запуска: " + e.message, true));
      });
      box.appendChild(btn);
    });
    box.hidden = false;
  }

  async function findMusicList() {
    const inp = $("musicSearchInput");
    const box = $("ymSearchResults");
    if (!inp || !box) return;
    const q = inp.value.trim();
    if (!q) return;
    const version = ++musicSearchVersion;
    $("musicSearchPanel").hidden = false;
    $("ymMyLibrary").hidden = true;
    box.hidden = false;
    box.innerHTML = '<div class="hint">Ищем треки и плейлисты…</div>';
    box.scrollTop = 0;
    try {
      const r = await api("/api/music/ym_search", "POST", { query: q, type: "all", limit: 10 });
      if (version === musicSearchVersion) renderYmSearchResults(r || {}, version);
    } catch (e) {
      if (version !== musicSearchVersion) return;
      box.innerHTML = "";
      const err = document.createElement("div");
      err.className = "hint";
      err.textContent = "Поиск недоступен: " + (e?.message || e);
      box.appendChild(err);
    }
  }

  function searchAndPlayMusic() {
    const inp = $("musicSearchInput");
    if (!inp) return;
    const q = inp.value.trim();
    if (!q) return;
    findMusicList();
  }
  if ($("btnMusicFindList")) $("btnMusicFindList").addEventListener("click", findMusicList);
  if ($("btnMusicSearch")) $("btnMusicSearch").addEventListener("click", () => {
    const inp = $("musicSearchInput");
    if (!inp) return;
    const q = inp.value.trim();
    if (!q) return;
    closeMusicSearch();
    inp.value = "";
    sendMusicCmd({ cmd: "play_query", query: q, openUi: false }, `Включаем: ${q}`);
  });
  if ($("musicSearchInput")) {
    $("musicSearchInput").addEventListener("input", (e) => {
      if (!e.target.value.trim()) closeMusicSearch();
    });
    $("musicSearchInput").addEventListener("keydown", (e) => {
      if (e.key === "Escape") closeMusicSearch();
      if (e.key === "Enter" && !e.isComposing) searchAndPlayMusic();
    });
  }
  if ($("btnPushMusicOAuth")) {
    $("btnPushMusicOAuth").addEventListener("click", async () => {
      const inp = $("musicOAuthInput");
      const tok = inp ? inp.value.trim() : "";
      if (!tok) return;
      await sendMusicCmd({ cmd: "music_oauth", token: tok, autoPlay: true }, "Токен передан плееру");
      if (inp) inp.value = "";
    });
  }

  let ymLibraryTab = "my_playlists";
  const ymLibraryCache = {};
  const ymLibraryLoading = {};

  function safeCoverUrl(raw) {
    const s = String(raw || "").trim();
    return (s.startsWith("https://") || s.startsWith("http://")) ? s : "";
  }

  function buildYmLibCard(opts) {
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = "ym-lib-card";
    const cover = document.createElement("div");
    cover.className = "ym-lib-cover" + (opts.variant ? " ym-lib-cover--" + opts.variant : "");
    const cUrl = safeCoverUrl(opts.coverUrl);
    if (cUrl) {
      const img = document.createElement("img");
      img.src = cUrl;
      img.alt = opts.title || "";
      img.loading = "lazy";
      img.referrerPolicy = "no-referrer";
      img.addEventListener("error", () => { img.remove(); cover.textContent = opts.fallback || "♪"; });
      cover.appendChild(img);
    } else {
      cover.textContent = opts.fallback || "♪";
    }
    const t = document.createElement("span");
    t.className = "ym-lib-title";
    t.textContent = opts.title || "Без названия";
    const s = document.createElement("span");
    s.className = "ym-lib-sub";
    s.textContent = opts.sub || "";
    btn.append(cover, t, s);
    btn.addEventListener("click", opts.onClick);
    return btn;
  }

  function renderYmLibrary(kind, data) {
    const grid = $("ymLibraryGrid");
    if (!grid || ymLibraryTab !== kind) return;
    grid.innerHTML = "";
    const cards = [];
    if (kind === "my_playlists") {
      cards.push({
        title: "Моя волна",
        sub: "Плейлист",
        variant: "wave",
        fallback: "≈",
        onClick: () => sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну...")
      });
      cards.push({
        title: "Мне нравится",
        sub: "Плейлист",
        variant: "liked",
        fallback: "♥",
        onClick: () => sendMusicCmd({ cmd: "music_action", action: "PLAY_LIKED" }, "Включаем «Мне нравится»...")
      });
      const pls = Array.isArray(data?.playlists) ? data.playlists : [];
      pls.forEach((p) => {
        if (!p) return;
        cards.push({
          title: p.title || "Плейлист",
          sub: p.trackCount ? `${p.trackCount} тр.` : "Плейлист",
          coverUrl: p.coverUrl,
          fallback: "♫",
          onClick: () => api("/api/music/ym_play_exact", "POST", {
            kind: "playlist",
            id: String(p.kind || ""),
            uid: String(p.uid || ""),
            label: p.title || "Плейлист"
          }).then(() => showToast(`Включаем: ${p.title || "Плейлист"}`))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true))
        });
      });
    } else if (kind === "liked") {
      const items = Array.isArray(data?.items) ? data.items : [];
      items.forEach((it) => {
        if (!it) return;
        cards.push({
          title: it.title || "Трек",
          sub: it.artist || "Трек",
          coverUrl: it.coverUrl,
          fallback: "♪",
          onClick: () => api("/api/music/ym_play_exact", "POST", {
            kind: "track",
            id: String(it.id || ""),
            label: it.title || "Трек"
          }).then(() => showToast(`Включаем: ${it.title || "Трек"}`))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true))
        });
      });
    } else if (kind === "my_artists") {
      const artists = Array.isArray(data?.artists) ? data.artists : [];
      artists.forEach((ar) => {
        if (!ar) return;
        cards.push({
          title: ar.name || "Исполнитель",
          sub: "Исполнитель",
          coverUrl: ar.coverUrl,
          fallback: "★",
          onClick: () => api("/api/music/ym_play_exact", "POST", {
            kind: "artist",
            id: String(ar.id || ""),
            label: ar.name || "Исполнитель"
          }).then(() => showToast(`Включаем: ${ar.name || "Исполнитель"}`))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true))
        });
      });
    } else if (kind === "my_albums") {
      const albums = Array.isArray(data?.albums) ? data.albums : [];
      albums.forEach((al) => {
        if (!al) return;
        const subParts = [];
        if (al.artist) subParts.push(al.artist);
        if (al.year) subParts.push(String(al.year));
        cards.push({
          title: al.title || "Альбом",
          sub: subParts.join(" · ") || "Альбом",
          coverUrl: al.coverUrl,
          fallback: "◎",
          onClick: () => api("/api/music/ym_play_exact", "POST", {
            kind: "album",
            id: String(al.id || ""),
            label: al.title || "Альбом"
          }).then(() => showToast(`Включаем: ${al.title || "Альбом"}`))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true))
        });
      });
    }
    if (!cards.length) {
      const empty = document.createElement("div");
      empty.className = "hint";
      empty.textContent = "Пока пусто.";
      grid.appendChild(empty);
      return;
    }
    cards.forEach((c) => grid.appendChild(buildYmLibCard(c)));
  }

  async function loadYmLibraryTab(kind, force = false) {
    const grid = $("ymLibraryGrid");
    if (!grid) return;
    if (!force && ymLibraryCache[kind]) {
      renderYmLibrary(kind, ymLibraryCache[kind]);
      return;
    }
    if (ymLibraryLoading[kind]) return;
    ymLibraryLoading[kind] = true;
    if (kind === "my_playlists" && !ymLibraryCache[kind]) {
      renderYmLibrary(kind, { playlists: [] });
    } else {
      grid.innerHTML = '<div class="hint">Загрузка...</div>';
    }
    try {
      const res = await api("/api/music/ym_collection", "POST", { kind, limit: 24 });
      ymLibraryCache[kind] = res || {};
      renderYmLibrary(kind, ymLibraryCache[kind]);
    } catch (e) {
      if (kind !== "my_playlists" && ymLibraryTab === kind) {
        grid.innerHTML = "";
        const err = document.createElement("div");
        err.className = "hint";
        err.textContent = "Не удалось загрузить: " + (e?.message || e);
        grid.appendChild(err);
      }
    } finally {
      ymLibraryLoading[kind] = false;
    }
  }

  function ensureYmLibraryLoaded() {
    if (!ymLibraryCache[ymLibraryTab] && !ymLibraryLoading[ymLibraryTab]) {
      loadYmLibraryTab(ymLibraryTab, false);
    }
  }

  document.querySelectorAll("#ymLibraryTabs [data-ym-tab]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const kind = btn.dataset.ymTab || "my_playlists";
      ymLibraryTab = kind;
      document.querySelectorAll("#ymLibraryTabs [data-ym-tab]").forEach((b) => {
        const active = b === btn;
        b.classList.toggle("active", active);
        b.setAttribute("aria-selected", active ? "true" : "false");
      });
      loadYmLibraryTab(kind, false);
    });
  });
  if ($("btnYmLibraryRefresh")) {
    $("btnYmLibraryRefresh").addEventListener("click", () => loadYmLibraryTab(ymLibraryTab, true));
  }

  if ($("btnQuickMute")) {
    $("btnQuickMute").addEventListener("click", async () => {
      if (state?.audio?.micHardwareMuted) {
        showToast("Микрофон выключен кнопкой на станции. Сначала отпустите её.");
        return;
      }
      if (ws && ws.readyState === 1) {
        ws.send(JSON.stringify({ cmd: "mute_toggle" }));
      } else {
        try {
          const nextMute = !(state?.config?.audio?.micMuted);
          const next = await api("/api/config", "POST", { audio: { micMuted: nextMute } });
          applyTelemetry(next, false);
        } catch (e) {
          showToast("Ошибка: " + e.message, true);
        }
      }
    });
  }

  if ($("btnQuickBt")) {
    $("btnQuickBt").addEventListener("click", async () => {
      try {
        const res = await api("/api/bluetooth/toggle", "POST");
        if (res.enabled) {
          showToast(res.discoverable ? "Выберите станцию в настройках Bluetooth телефона" : "Bluetooth включён");
        } else {
          showToast("Bluetooth для музыки выключен. Пульт по-прежнему работает.");
        }
      } catch (e) {
        showToast("Ошибка Bluetooth: " + e.message, true);
      }
    });
  }

  if ($("btnResetAudioTrim")) {
    $("btnResetAudioTrim").addEventListener("click", async () => {
      try {
        clearTimeout(ampVolTimer);
        ampVolTimer = null;
        for (const k of Object.keys(ampVolTimers)) {
          clearTimeout(ampVolTimers[k]);
          delete ampVolTimers[k];
        }
        ampVolSeq++;
        ampVolPendingUntil = 0;
        const next = await api("/api/config", "POST", {
          audio: { wooferTrim: 0, tweetersTrim: 0, headphoneTrim: 0 }
        });
        applyTelemetry(next, false);
        showToast("Баланс громкости сброшен (0.0 дБ)");
      } catch (e) {
        showToast("Ошибка сброса баланса: " + e.message, true);
      }
    });
  }

  // Speaker diagnostic tones
  async function playTone(freq, duration, sweep, label) {
    const stat = $("toneStatusText");
    if (stat) stat.textContent = `Воспроизведение: ${label}...`;
    try {
      await api("/api/audio/test_tone", "POST", { freq, duration, sweep: !!sweep });
      showToast(`Тест: ${label}`);
      if (stat) setTimeout(() => { if (stat.textContent && stat.textContent.includes(label)) stat.textContent = ""; }, duration + 500);
    } catch (e) {
      showToast("Ошибка теста тона: " + e.message, true);
      if (stat) stat.textContent = "Ошибка воспроизведения";
    }
  }

  if ($("btnTestSub")) $("btnTestSub").addEventListener("click", () => playTone(60, 900, false, "Сабвуфер 60 Гц"));
  if ($("btnTestSpeech")) $("btnTestSpeech").addEventListener("click", () => playTone(1000, 700, false, "Голосовой СЧ 1000 Гц"));
  if ($("btnTestHigh")) $("btnTestHigh").addEventListener("click", () => playTone(8000, 700, false, "ВЧ Твитеры 8000 Гц"));
  if ($("btnTestSweep")) $("btnTestSweep").addEventListener("click", () => playTone(1000, 1600, true, "Свип-тон 20-15k Гц"));
  if ($("btnTestChime")) {
    $("btnTestChime").addEventListener("click", async () => {
      try {
        await api("/api/assistant/trigger", "POST", { reason: "test_chime" });
        showToast("Воспроизведён звуковой гонг Алисы");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      }
    });
  }

  // LED Screen text & pixel test
  function hexToRgb(hex) {
    let c = (hex || "#ffffff").replace("#", "");
    if (c.length === 3) c = c[0] + c[0] + c[1] + c[1] + c[2] + c[2];
    const num = parseInt(c, 16) || 0xffffff;
    return { r: (num >> 16) & 255, g: (num >> 8) & 255, b: num & 255 };
  }

  if ($("btnFlashScreenText")) {
    $("btnFlashScreenText").addEventListener("click", async () => {
      const txt = $("scrText")?.value.trim() || "OPEN STATION";
      const rgb = hexToRgb($("scrColor")?.value || "#ffffff");
      try {
        await api("/api/screen/text", "POST", { text: txt, durationMs: 4500, r: rgb.r, g: rgb.g, b: rgb.b });
        showToast(`Текст «${txt}» отправлен на экран станции`);
      } catch (e) {
        showToast("Ошибка экрана: " + e.message, true);
      }
    });
  }

  if ($("btnScreenPixelTest")) {
    $("btnScreenPixelTest").addEventListener("click", async () => {
      try {
        await api("/api/screen/text", "POST", { text: "█████████████████████████", durationMs: 3500, r: 255, g: 255, b: 255 });
        showToast("Тест матричных светодиодов запущен (3.5 сек)");
      } catch (e) {
        showToast("Ошибка теста: " + e.message, true);
      }
    });
  }

  if ($("btnRecoverAudio")) {
    $("btnRecoverAudio").addEventListener("click", async () => {
      const btn = $("btnRecoverAudio");
      btn.disabled = true;
      try {
        await api("/api/audio/recover", "POST", {});
        showToast("Аудиослужба перезапущена — переподключаем микрофон");
        applyTelemetry(await api("/api/status"), false);
        setTimeout(async () => {
          try { applyTelemetry(await api("/api/status"), false); } catch {}
        }, 1200);
      } catch (e) {
        showToast("Ошибка перезапуска аудиослужбы: " + e.message, true);
      } finally {
        btn.disabled = false;
      }
    });
  }

  if ($("btnSwitchDirectAlsa")) {
    $("btnSwitchDirectAlsa").addEventListener("click", async () => {
      const btn = $("btnSwitchDirectAlsa");
      btn.disabled = true;
      try {
        const next = await api("/api/config", "POST", { audio: { captureMode: "alsa_16ch", nativeVqeEnabled: false } });
        if ($("captureMode")) $("captureMode").value = "alsa_16ch";
        applyTelemetry(next, false);
        showToast("Включён прямой захват ALSA 16ch");
        setTimeout(async () => {
          try { applyTelemetry(await api("/api/status"), false); } catch {}
        }, 1000);
      } catch (e) {
        showToast("Ошибка переключения на ALSA: " + e.message, true);
      } finally {
        btn.disabled = false;
      }
    });
  }

  // Bootanimation actions
  async function setBootanimBusy(busy) {
    bootanimBusy = busy;
    applyBootanimState(state?.bootanim || {});
  }

  if ($("btnBootanimOta")) {
    $("btnBootanimOta").addEventListener("click", async () => {
      setBootanimBusy(true);
      try {
        const r = await api("/api/bootanim/install_ota", "POST", {});
        if (state) {
          state.bootanim = r.bootanim || state.bootanim;
          if (r.ota) state.ota = r.ota;
        }
        applyBootanimState(r.bootanim || {});
        if (r.ota) applyOtaState(r.ota, state?.firmwareVersion);
        showToast(r.message || "Фирменная заставка установлена!");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      } finally {
        setBootanimBusy(false);
      }
    });
  }

  if ($("btnBootanimUpload") && $("bootanimFileInput")) {
    $("btnBootanimUpload").addEventListener("click", () => {
      $("bootanimFileInput").value = "";
      $("bootanimFileInput").click();
    });
    $("bootanimFileInput").addEventListener("change", async () => {
      const file = $("bootanimFileInput").files && $("bootanimFileInput").files[0];
      if (!file) return;
      if (file.size > 24 * 1024 * 1024) {
        showToast("Файл слишком большой (максимум 24 МБ)", true);
        return;
      }
      setBootanimBusy(true);
      showToast("Загрузка заставки на станцию...");
      try {
        const headers = { "Content-Type": "application/zip" };
        let uploadBody = file;
        try {
          if (typeof file.arrayBuffer === "function") {
            uploadBody = new Uint8Array(await file.arrayBuffer());
          }
        } catch {}
        const res = await fetch("/api/bootanim/upload", {
          method: "POST",
          headers,
          body: uploadBody
        });
        let data = null;
        try { data = await res.json(); } catch {}
        if (!res.ok || (data && data.ok === false)) {
          throw new Error((data && (data.message || data.error)) || `HTTP ${res.status}`);
        }
        if (state && data?.bootanim) state.bootanim = data.bootanim;
        applyBootanimState(data?.bootanim || {});
        showToast(data?.message || "Своя заставка установлена!");
      } catch (e) {
        showToast("Не удалось установить заставку: " + e.message, true);
      } finally {
        setBootanimBusy(false);
      }
    });
  }

  if ($("btnBootanimRestore")) {
    $("btnBootanimRestore").addEventListener("click", async () => {
      setBootanimBusy(true);
      try {
        const r = await api("/api/bootanim/restore", "POST", {});
        if (state && r.bootanim) state.bootanim = r.bootanim;
        applyBootanimState(r.bootanim || {});
        showToast(r.message || "Оригинальная заставка восстановлена");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      } finally {
        setBootanimBusy(false);
      }
    });
  }

  if ($("btnBootanimPreview")) {
    $("btnBootanimPreview").addEventListener("click", async () => {
      try {
        const r = await api("/api/bootanim/preview", "POST", {});
        showToast(r.message || "Предпросмотр запущен на экране ТВ");
      } catch (e) {
        showToast("Ошибка предпросмотра: " + e.message, true);
      }
    });
  }

  // Remote D-pad & CEC & Text
  const CEC_LABELS = {
    wakeup: "Включение ТВ",
    standby: "Команда выключения отправлена телевизору",
    volume_up: "ТВ громче",
    volume_down: "ТВ тише"
  };
  const MIDI_REMOTE_LABELS = {
    assistant: "Алиса",
    prev: "Предыдущий трек",
    play_pause: "Пауза / воспроизведение",
    next: "Следующий трек",
    vol_down: "Громкость −",
    mute: "Без звука",
    vol_up: "Громкость +"
  };
  // Older Android bridges present an open socket even when they cannot
  // forward remote commands. Their HTTP path uses the correct JSON contract.
  function useRemoteSocket() {
    return ws?.readyState === 1 && (!window.OpenStationNative || window.__OSM_REMOTE_INPUT__);
  }
  function sendRemoteKey(action) {
      if (isMidi && MIDI_REMOTE_LABELS[action]) {
        api("/api/remote/key", "POST", { action })
          .then((r) => {
            if (r && r.ok === false) throw new Error("команда не выполнена");
            showToast(MIDI_REMOTE_LABELS[action]);
          })
          .catch((e) => showToast("Не удалось: " + (e?.message || e), true));
        return;
      }
      if (useRemoteSocket()) ws.send(JSON.stringify({ cmd: "key", action }));
      else api("/api/remote/key", "POST", { action })
        .then(result => { if (result.ok === false) showToast("Станция не приняла команду", true); })
        .catch(() => showToast("Нет связи со станцией", true));
  }

  let remoteHold = null;
  function endRemoteHold() {
    if (!remoteHold) return;
    clearTimeout(remoteHold.timer);
    remoteHold.btn.classList.remove("pressing");
    remoteHold = null;
  }
  document.querySelectorAll("[data-key]").forEach(btn => {
    const action = btn.dataset.key;
    const repeat = ["left","right","up","down","vol_up","vol_down"].includes(action);
    let swallow = false;
    btn.addEventListener("click", event => {
      if (swallow && event.detail) { swallow = false; return; }
      sendRemoteKey(action);
    });
    if (!repeat) return;
    btn.addEventListener("contextmenu", event => event.preventDefault());
    btn.addEventListener("pointerdown", event => {
      if (!event.isPrimary || event.button !== 0) return;
      endRemoteHold();
      swallow = false;
      const hold = remoteHold = {btn};
      const pulse = () => {
        if (remoteHold !== hold || document.hidden || !btn.getClientRects().length) return endRemoteHold();
        swallow = true;
        btn.classList.add("pressing");
        sendRemoteKey(action);
        hold.timer = setTimeout(pulse, action.startsWith("vol_") ? 260 : 175);
      };
      hold.timer = setTimeout(pulse, 380);
    });
    for (const event of ["pointerleave","pointerup","pointercancel","lostpointercapture"]) {
      btn.addEventListener(event, () => { if (remoteHold?.btn === btn) endRemoteHold(); });
    }
  });
  document.addEventListener("visibilitychange", endRemoteHold);
  window.addEventListener("blur", endRemoteHold);
  $("remoteKeyboard")?.addEventListener("click", () => {
    const field = $("remoteTextInput");
    field.focus({preventScroll:true});
    field.scrollIntoView({block:"center"});
  });
  // Leave form controls, dialogs and ordinary keyboard focus alone.
  document.addEventListener("keydown", event => {
    if (event.defaultPrevented || event.altKey || event.metaKey || event.ctrlKey || event.shiftKey ||
        isMidi || !document.body.classList.contains("tab-remote") ||
        document.querySelector("dialog[open], #quickMenu[open]") ||
        $("wizardModal")?.getClientRects().length || event.target.closest("input,textarea,select,summary,[contenteditable=true]")) return;
    const action = {ArrowUp:"up",ArrowDown:"down",ArrowLeft:"left",ArrowRight:"right",Enter:"center"}[event.key];
    if (!action || (event.key === "Enter" && event.target.closest("button,a"))) return;
    const btn = document.querySelector('.dpad [data-key="' + action + '"]');
    if (!btn?.getClientRects().length) return;
    event.preventDefault();
    if (!event.repeat || (action !== "center" && performance.now() - Number(btn.dataset.lastKey) > 140)) {
      btn.dataset.lastKey = performance.now();
      btn.click();
      btn.classList.add("pressing");
      clearTimeout(btn.flash);
      btn.flash = setTimeout(() => btn.classList.remove("pressing"), 125);
    }
  });
  document.querySelectorAll("[data-cec]").forEach((btn) => {
    btn.addEventListener("click", async () => {
      try {
        await api("/api/remote/cec", "POST", { cmd: btn.dataset.cec });
        showToast(CEC_LABELS[btn.dataset.cec] || "Команда отправлена ТВ");
      } catch (e) { showToast("Ошибка управления ТВ: " + e.message, true); }
    });
  });
  if ($("btnSendRemoteText")) {
    $("btnSendRemoteText").addEventListener("click", async () => {
      const inp = $("remoteTextInput");
      const val = inp ? inp.value : "";
      if (!val) { inp?.focus(); return; }
      const send = $("btnSendRemoteText");
      send.disabled = true;
      try {
        const response = await api("/api/remote/text", "POST", { text: val });
        if (response.ok === false) throw Error("Выберите поле ввода на телевизоре.");
        if (inp.value === val) inp.value = "";
        showToast("Текст отправлен на ТВ");
      } catch (e) { showToast("Ошибка отправки текста: " + e.message, true); }
      finally { send.disabled = false; }
    });
  }
  if ($("remoteTextInput")) {
    $("remoteTextInput").addEventListener("keydown", (e) => {
      if (!e.isComposing && e.key === "Enter" && $("btnSendRemoteText")) $("btnSendRemoteText").click();
    });
  }

  async function loadApps() {
    if (isMidi) return;
    const grid = $("appsGrid");
    if (!grid) return;
    try {
      const d = await api("/api/apps");
      grid.innerHTML = "";
      const list = d.apps || [];
      if (!list.length) {
        grid.textContent = "Нет приложений";
        return;
      }
      list.forEach((a) => {
        const tile = document.createElement("button");
        tile.className = "app-tile";
        const nm = document.createElement("div");
        nm.className = "name";
        nm.textContent = a.label || a.package;
        tile.appendChild(nm);
        tile.addEventListener("click", () => {
          api("/api/apps/launch", "POST", { package: a.package })
            .then(() => showToast("Запуск: " + (a.label || a.package)))
            .catch((e) => showToast("Ошибка запуска: " + e.message, true));
        });
        grid.appendChild(tile);
      });
    } catch {
      grid.textContent = "Не удалось загрузить список приложений";
    }
  }
  if ($("btnRefreshApps")) $("btnRefreshApps").addEventListener("click", loadApps);

  // Touchpad Mode & Mouse Control (via WS / /api/remote/mouse)
  function setRemoteInputMode(mode) {
    const useTouch = mode === "touchpad";
    $("tab-remote")?.classList.toggle("using-pad", useTouch);
    document.querySelectorAll("#remoteInputMode .seg").forEach((b) => {
      const chosen = b.dataset.rmode === (useTouch ? "touchpad" : "dpad");
      b.classList.toggle("active", chosen);
      b.setAttribute("aria-pressed", String(chosen));
    });
    if ($("remoteDpadWrap")) $("remoteDpadWrap").style.display = useTouch ? "none" : "block";
    if ($("remoteTouchpadWrap")) $("remoteTouchpadWrap").style.display = useTouch ? "block" : "none";
    try { localStorage.setItem("os_remote_mode", useTouch ? "touchpad" : "dpad"); } catch {}
  }

  document.querySelectorAll("#remoteInputMode .seg").forEach((btn) => {
    btn.addEventListener("click", () => setRemoteInputMode(btn.dataset.rmode));
  });
  try {
    const savedMode = localStorage.getItem("os_remote_mode");
    if (savedMode === "touchpad") setRemoteInputMode("touchpad");
  } catch {}

  function sendMouseMove(dx, dy) {
    if (!dx && !dy) return;
    if (useRemoteSocket()) {
      ws.send(JSON.stringify({ cmd: "mouse_move", dx, dy }));
    } else {
      api("/api/remote/mouse", "POST", { dx, dy }).catch(() => {});
    }
  }

  function sendMouseClick(button = 0, count = 1) {
    if (useRemoteSocket()) {
      ws.send(JSON.stringify({ cmd: "mouse_click", button, count }));
    } else {
      api("/api/remote/mouse", "POST", { click: true, button, count }).catch(() => {});
    }
  }

  function sendMouseScroll(dy) {
    if (!dy) return;
    if (useRemoteSocket()) {
      ws.send(JSON.stringify({ cmd: "mouse_scroll", dy }));
    } else {
      api("/api/remote/mouse", "POST", { scroll: dy }).catch(() => {});
    }
  }

  if ($("touchSensitivity")) {
    $("touchSensitivity").addEventListener("input", () => {
      if ($("lblTouchSens")) $("lblTouchSens").textContent = parseFloat($("touchSensitivity").value).toFixed(1) + "×";
    });
  }
  if ($("btnMouseLeft")) $("btnMouseLeft").addEventListener("click", () => sendMouseClick(0, 1));
  if ($("btnMouseDouble")) $("btnMouseDouble").addEventListener("click", () => sendMouseClick(0, 2));
  if ($("btnMouseRight")) $("btnMouseRight").addEventListener("click", () => sendMouseClick(1, 1));
  if ($("btnScrollUp")) $("btnScrollUp").addEventListener("click", () => sendMouseScroll(2));
  if ($("btnScrollDown")) $("btnScrollDown").addEventListener("click", () => sendMouseScroll(-2));

  if ($("touchpadSurface")) {
    const pad = $("touchpadSurface");
    const badge = $("touchpadStateBadge");
    const pointers = new Map();
    let accDx = 0;
    let accDy = 0;
    let accScroll = 0;
    let rafId = 0;
    let gestureStartMs = 0;
    let maxPointers = 0;
    let totalTravel = 0;

    function flushMouse() {
      rafId = 0;
      const dx = Math.trunc(accDx);
      const dy = Math.trunc(accDy);
      if (dx !== 0 || dy !== 0) {
        accDx -= dx;
        accDy -= dy;
        sendMouseMove(dx, dy);
      }
      const sc = Math.trunc(accScroll);
      if (sc !== 0) {
        accScroll -= sc;
        sendMouseScroll(sc);
      }
    }

    function scheduleFlush() {
      if (!rafId) rafId = requestAnimationFrame(flushMouse);
    }

    pad.addEventListener("pointerdown", (e) => {
      if (e.button === 2) {
        e.preventDefault();
        sendMouseClick(1, 1);
        return;
      }
      e.preventDefault();
      try { pad.setPointerCapture(e.pointerId); } catch {}
      if (pointers.size === 0) {
        gestureStartMs = performance.now();
        maxPointers = 1;
        totalTravel = 0;
      }
      pointers.set(e.pointerId, { x: e.clientX, y: e.clientY });
      maxPointers = Math.max(maxPointers, pointers.size);
      pad.classList.add("active");
      if (badge) badge.textContent = pointers.size >= 2 ? "Скролл / ПКМ" : "Курсор";
    });

    pad.addEventListener("pointermove", (e) => {
      const prev = pointers.get(e.pointerId);
      if (!prev) return;
      const rawDx = e.clientX - prev.x;
      const rawDy = e.clientY - prev.y;
      prev.x = e.clientX;
      prev.y = e.clientY;
      totalTravel += Math.hypot(rawDx, rawDy);

      const sens = $("touchSensitivity") ? parseFloat($("touchSensitivity").value) || 1.5 : 1.5;
      if (pointers.size >= 2) {
        accScroll += (-rawDy * sens) / 22;
      } else {
        const gain = sens * 1.45;
        accDx += rawDx * gain;
        accDy += rawDy * gain;
      }
      scheduleFlush();
    });

    function onPointerEnd(e) {
      if (!pointers.has(e.pointerId)) return;
      if (e.type === "pointercancel") totalTravel = Infinity;
      pointers.delete(e.pointerId);
      try { pad.releasePointerCapture(e.pointerId); } catch {}
      if (pointers.size === 0) {
        pad.classList.remove("active");
        if (badge) badge.textContent = "Готов";
        const elapsed = performance.now() - gestureStartMs;
        if (e.type === "pointerup" && totalTravel < 8 && elapsed < 260) {
          sendMouseClick(maxPointers >= 2 ? 1 : 0, 1);
        }
        maxPointers = 0;
      }
    }

    pad.addEventListener("pointerup", onPointerEnd);
    pad.addEventListener("pointercancel", onPointerEnd);
    pad.addEventListener("contextmenu", (e) => e.preventDefault());
    pad.addEventListener("wheel", (e) => {
      e.preventDefault();
      sendMouseScroll(e.deltaY < 0 ? 1 : -1);
    }, { passive: false });
  }

  // APK Installer (drag & drop + resilient 768 KB chunked fetch upload via /api/apps/upload/*
  // so Android WebViews such as Home Assistant Companion App / Side Door and reverse proxies work reliably)
  let apkInstalling = false;
  async function readApkBlobSlice(blob) {
    if (typeof blob.arrayBuffer === "function") {
      return await blob.arrayBuffer();
    }
    return await new Promise((resolve, reject) => {
      const fr = new FileReader();
      fr.onload = () => resolve(fr.result);
      fr.onerror = () => reject(fr.error || new Error("не удалось прочитать файл"));
      fr.readAsArrayBuffer(blob);
    });
  }
  async function fetchApkWithTimeout(url, opts, timeoutMs) {
    const hasAc = typeof AbortController === "function";
    const ac = hasAc ? new AbortController() : null;
    const timer = ac ? setTimeout(() => ac.abort(), timeoutMs) : null;
    try {
      const reqOpts = ac ? Object.assign({}, opts, { signal: ac.signal }) : opts;
      return await fetch(url, reqOpts);
    } catch (e) {
      if (e && e.name === "AbortError") throw new Error("превышен таймаут ожидания");
      throw e;
    } finally {
      if (timer) clearTimeout(timer);
    }
  }
  async function uploadAndInstallApk(file) {
    if (!file) return;
    if (apkInstalling) {
      showToast("Установка APK уже выполняется...", true);
      return;
    }
    if (!/\.apk$/i.test(file.name || "")) {
      showToast("Выберите файл с расширением .apk", true);
      return;
    }
    if (file.size > 160 * 1024 * 1024) {
      showToast("APK слишком большой (максимум 160 МБ)", true);
      return;
    }
    if (!file.size || file.size < 256) {
      showToast("Файл APK пустой или повреждён", true);
      return;
    }

    apkInstalling = true;
    const progWrap = $("apkProgressWrap");
    const progFill = $("apkProgressFill");
    const progLbl = $("apkProgressLabel");
    const statusBox = $("apkInstallStatus");
    const totalMb = (file.size / (1024 * 1024)).toFixed(1);
    if (progWrap) progWrap.style.display = "block";
    if (progFill) progFill.style.width = "0%";
    if (progLbl) progLbl.textContent = `Загрузка ${file.name}: 0%`;
    if (statusBox) {
      statusBox.style.display = "block";
      statusBox.className = "status-banner live";
      statusBox.textContent = `Передача ${file.name} на станцию...`;
    }

    let uploadId = "";
    let finished = false;
    const parseJsonSafe = async (res) => {
      try { return await res.json(); } catch { return {}; }
    };
    const abortSession = () => {
      if (!uploadId || finished) return;
      const id = uploadId;
      uploadId = "";
      try {
        fetch("/api/apps/upload/abort", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ uploadId: id })
        }).catch(() => {});
      } catch {}
    };

    try {
      // 1. Initialize chunked upload session
      const initRes = await fetchApkWithTimeout("/api/apps/upload/init", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ name: file.name || "app.apk", size: file.size })
      }, 20000);
      const initData = await parseJsonSafe(initRes);
      if (!initRes.ok || initData.ok === false || !initData.uploadId) {
        throw new Error(initData.error || `HTTP ${initRes.status}`);
      }
      uploadId = initData.uploadId;
      const chunkSize = Math.max(65536, Math.min(2 * 1024 * 1024, Number(initData.chunkSize) || 786432));

      // 2. Upload slices via ArrayBuffer -> Uint8Array (WebView & reverse-proxy safe)
      for (let offset = 0; offset < file.size; offset += chunkSize) {
        const end = Math.min(file.size, offset + chunkSize);
        const expectedLen = end - offset;
        let bytes;
        try {
          const buf = await readApkBlobSlice(file.slice(offset, end));
          bytes = new Uint8Array(buf);
        } catch (readErr) {
          throw new Error(`не удалось прочитать файл с устройства (${readErr?.message || "ошибка доступа"})`);
        }
        if (bytes.byteLength !== expectedLen) {
          throw new Error(`браузер не смог прочитать файл целиком (${bytes.byteLength}/${expectedLen} Б)`);
        }

        let chunkOk = false;
        let lastErr = null;
        for (let attempt = 0; attempt < 3; attempt++) {
          try {
            const cRes = await fetchApkWithTimeout(
              `/api/apps/upload/chunk?id=${encodeURIComponent(uploadId)}&offset=${offset}`,
              {
                method: "POST",
                headers: { "Content-Type": "application/octet-stream" },
                body: bytes
              },
              30000
            );
            const cData = await parseJsonSafe(cRes);
            if (cRes.ok && cData.ok !== false) {
              chunkOk = true;
              break;
            }
            const msg = cData.error || `HTTP ${cRes.status}`;
            if (cRes.status >= 400 && cRes.status < 500 && cRes.status !== 408 && cRes.status !== 429) {
              throw Object.assign(new Error(msg), { fatal: true });
            }
            lastErr = new Error(msg);
          } catch (e) {
            if (e && e.fatal) throw e;
            lastErr = e;
          }
          if (attempt < 2) {
            await new Promise((r) => setTimeout(r, 600 * (attempt + 1)));
          }
        }
        if (!chunkOk) {
          throw lastErr || new Error("обрыв передачи части файла");
        }

        const pct = Math.min(100, Math.round((end / file.size) * 100));
        const loadedMb = (end / (1024 * 1024)).toFixed(1);
        if (progFill) progFill.style.width = `${pct}%`;
        if (progLbl) {
          progLbl.textContent = pct >= 100
            ? "Файл передан — выполняется установка на станции..."
            : `Загрузка ${file.name}: ${pct}% (${loadedMb} / ${totalMb} МБ)`;
        }
      }

      // 3. Commit upload and start async pm install on station
      if (progFill) progFill.style.width = "100%";
      if (progLbl) progLbl.textContent = "Файл передан — выполняется установка на станции...";
      if (statusBox) {
        statusBox.className = "status-banner live";
        statusBox.textContent = `Установка ${file.name} на станции...`;
      }
      const finRes = await fetchApkWithTimeout("/api/apps/upload/finish", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ uploadId })
      }, 25000);
      const finData = await parseJsonSafe(finRes);
      if (!finRes.ok || finData.ok === false) {
        throw new Error(finData.error || finData.output || `HTTP ${finRes.status}`);
      }
      finished = true;

      // 4. Poll async install status so reverse proxies never time out during pm install
      let finalResp = finData;
      if (finData.state === "installing") {
        let pollFails = 0;
        for (let tick = 0; tick < 230; tick++) {
          await new Promise((r) => setTimeout(r, 1000));
          try {
            const stRes = await fetchApkWithTimeout(
              `/api/apps/upload/status?id=${encodeURIComponent(finData.jobId || uploadId)}`,
              { method: "GET" },
              15000
            );
            const stData = await parseJsonSafe(stRes);
            if (!stRes.ok) {
              throw new Error(stData.error || `HTTP ${stRes.status}`);
            }
            pollFails = 0;
            if (stData.state !== "installing") {
              finalResp = stData;
              break;
            }
          } catch (pe) {
            pollFails++;
            if (pollFails >= 6) throw pe;
          }
        }
        if (finalResp.state === "installing") {
          throw new Error("превышено время ожидания установки APK");
        }
      }

      const ok = finalResp.ok !== false && finalResp.state !== "error";
      if (progFill) progFill.style.width = ok ? "100%" : "0%";
      if (statusBox) {
        statusBox.className = "status-banner " + (ok ? "ok" : "err");
        if (ok) {
          setSpriteText(statusBox, "check", `Приложение ${file.name} установлено${finalResp.output ? ": " + finalResp.output.trim() : ""}`);
        } else {
          statusBox.textContent = `Ошибка установки: ${finalResp.output || finalResp.error || "неизвестная ошибка"}`;
        }
      }
      showToast(ok ? `${file.name} установлено!` : "Не удалось установить APK", !ok, ok ? "check" : "cross");
      if (ok) loadApps();
    } catch (err) {
      abortSession();
      const reason = (err && err.message) ? String(err.message) : "ошибка соединения";
      if (progFill) progFill.style.width = "0%";
      if (statusBox) {
        statusBox.className = "status-banner err";
        statusBox.textContent = `Ошибка передачи APK: ${reason}`;
      }
      showToast("Ошибка передачи APK на станцию", true);
    } finally {
      apkInstalling = false;
    }
  }

  if ($("btnChooseApk") && $("apkFileInput")) {
    $("btnChooseApk").addEventListener("click", (e) => {
      e.stopPropagation();
      $("apkFileInput").value = "";
      $("apkFileInput").click();
    });
  }
  if ($("apkDropzone") && $("apkFileInput")) {
    $("apkDropzone").addEventListener("click", () => {
      $("apkFileInput").value = "";
      $("apkFileInput").click();
    });
    $("apkDropzone").addEventListener("dragover", (e) => {
      e.preventDefault();
      $("apkDropzone").classList.add("dragover");
    });
    $("apkDropzone").addEventListener("dragleave", () => {
      $("apkDropzone").classList.remove("dragover");
    });
    $("apkDropzone").addEventListener("drop", (e) => {
      e.preventDefault();
      $("apkDropzone").classList.remove("dragover");
      const file = e.dataTransfer?.files?.[0];
      if (file) uploadAndInstallApk(file);
    });
    $("apkFileInput").addEventListener("change", () => {
      const file = $("apkFileInput").files?.[0];
      if (file) uploadAndInstallApk(file);
    });
  }

  async function triggerPairRemote(force = true, status = null) {
    const setResult = (message, failed = false) => {
      if (!status) return showToast(message, failed);
      status.hidden = false;
      status.className = "status-banner" + (failed ? " warn" : "");
      status.textContent = message;
    };
    const btn = $(status ? "btnWizPairBle" : "btnPairBleRemote");
    if (btn?.disabled) return;
    if (btn) btn.disabled = true;
    try {
      const r = await api("/api/remote/pair", "POST", {force});
      if (r.ok !== true) throw new Error();
      setResult("Команда отправлена. Продолжите подключение пульта на телевизоре.");
    } catch {
      setResult("Не удалось запустить поиск. Проверьте связь со станцией и повторите попытку.", true);
    } finally { if (btn) btn.disabled = false; }
  }
  async function triggerForgetRemote() {
    if (!window.confirm("Забыть подключённый пульт? Затем потребуется заново подключить его к станции.")) return;
    try {
      const r = await api("/api/remote/forget", "POST", {});
      showToast(r.ok !== false ? "Память пультов очищена — удерживайте «Домой» и «−» на пульте" : (r.error || "Не удалось очистить сопряжение"), r.ok === false);
    } catch (e) { showToast("Ошибка сброса пульта: " + e.message, true); }
  }
  async function triggerFindRemote() {
    try {
      const r = await api("/api/remote/find", "POST", {});
      showToast(r.ok !== false ? "Отправлен звуковой сигнал поиска на BLE-пульт" : (r.error || "Пульт не подключён"), r.ok === false);
    } catch (e) { showToast("Ошибка поиска пульта: " + e.message, true); }
  }
  if ($("btnPairBleRemote")) $("btnPairBleRemote").addEventListener("click", () => triggerPairRemote(true));
  if ($("btnWizPairBle")) $("btnWizPairBle").addEventListener("click", () => triggerPairRemote(true, $("wizPairResult")));
  if ($("btnForgetBleRemote")) $("btnForgetBleRemote").addEventListener("click", triggerForgetRemote);
  if ($("btnWizForgetBle")) $("btnWizForgetBle").addEventListener("click", triggerForgetRemote);
  if ($("btnFindBleRemote")) $("btnFindBleRemote").addEventListener("click", triggerFindRemote);
  if ($("btnWizFindBle")) $("btnWizFindBle").addEventListener("click", triggerFindRemote);
  if ($("btnRemoteBtToggle")) $("btnRemoteBtToggle").addEventListener("click", () => $("btnQuickBt")?.click());

  if ($("btnRecoverScreen")) {
    $("btnRecoverScreen").addEventListener("click", async () => {
      try {
        const r = await api("/api/leds/recover", "POST", {});
        showToast(`Экранчик (fb5) переинициализирован (всего восстановлений: ${r.recoveries ?? 1})`);
      } catch (e) { showToast("Ошибка восстановления fb5: " + e.message, true); }
    });
  }
  if ($("btnStartupShow")) {
    $("btnStartupShow").addEventListener("click", async () => {
      try {
        await api("/api/system/startup_show", "POST", { force: true });
        showToast("Запущено стартовое свето-звуковое шоу!");
      } catch (e) { showToast("Ошибка запуска шоу: " + e.message, true); }
    });
  }
  if ($("btnActivateIme")) {
    $("btnActivateIme").addEventListener("click", async () => {
      try {
        const r = await api("/api/system/ime", "POST", {});
        if (r && r.ok) {
          showToast("Клавиатура OpenStation включена и активна на ТВ");
        } else {
          showToast("Не удалось найти OpenStationIME — проверьте OTA-обновление", true);
        }
      } catch (e) { showToast("Ошибка активации клавиатуры: " + e.message, true); }
    });
  }

  let statusRequest = null;
  let deferredInputSync = false;
  function isStationStatus(s) {
    const config = s?.config;
    return s?.ok !== false && !!config && !Array.isArray(config) &&
      (typeof config.setupCompleted === "boolean" ||
       (typeof s.firmwareVersion === "string" && !!s.firmwareVersion && !!config.assistant));
  }

  function acceptStatus(status, fromSocket = false) {
    if (!isStationStatus(status)) return false;
    const reconnect = wsHadDisconnect || connFails > 0;
    const shouldSync = !startupComplete || reconnect || deferredInputSync;
    const populate = shouldSync && !status.settingsReadFailed &&
      !configPushInFlight && !saveTimer && !dirtySections.size &&
      !document.activeElement?.matches?.("input,textarea,select,[contenteditable=true]");
    const refreshAgents = startupComplete && wsHadDisconnect && !status.settingsReadFailed;
    applyTelemetry(status, populate);
    deferredInputSync = shouldSync && !populate;
    if (refreshAgents) syncAgentState();
    if (fromSocket) {
      // The phone's virtual socket can open before the daemon starts.
      // Only a usable telemetry snapshot supersedes a pending HTTP reply.
      statusRequest?.abort();
      stopHttpFallbackPoll();
    }
    wsHadDisconnect = false;
    setConn(true);
    return true;
  }

  window.openstationAcceptStatus = acceptStatus;
  window.osSyncMusicPreference = () => window.osMusicPreference?.(state?.config?.assistant?.announceMusic, state?.settingsReadFailed);
  window.osRefreshChatGpt = () => {
    if (state?.config?.assistant && !saveTimer && !configPushInFlight && !dirtySections.size && !switchingListener) {
      window.osChatGptOptions?.(state.assistant?.chatgptOAuth, effectiveAssistantConfig(state), voicesForProvider("openai"), isChatGptOAuthActive());
    }
  };

  async function pollStatus(notify = false) {
    if (statusRequest) return;
    const controller = new AbortController();
    const previous = state;
    statusRequest = controller;
    const timeout = setTimeout(() => controller.abort(), 12000);
    try {
      const result = await api("/api/status", "GET", null, controller.signal);
      if (previous !== state || controller.signal.aborted) return;
      if (!acceptStatus(result)) throw new Error("Станция пока не передала настройки");
    } catch (e) {
      if (previous !== state) return;
      setConn(false, e);
      startHttpFallbackPoll();
      if (notify && e.reason !== "daemon_unavailable") showToast("Нет связи со станцией, переподключение...", true);
    } finally {
      clearTimeout(timeout);
      statusRequest = null;
    }
  }

  function stopHttpFallbackPoll() {
    clearInterval(httpPollTimer);
    httpPollTimer = null;
  }

  function startHttpFallbackPoll() {
    if (httpPollTimer) return;
    httpPollTimer = setInterval(() => {
      if (!document.hidden) pollStatus();
    }, 3500);
  }

  function renderSearchSources(result) {
    const box = $("searchSources");
    if (!box || !result?.ok) return;
    box.replaceChildren();
    box.hidden = false;
    const title = document.createElement("strong");
    title.textContent = "Источники поиска · " + (result.engine === "google_search" ? "Google" : "OpenAI");
    box.appendChild(title);
    const answer = document.createElement("p");
    const text = result.answer || "";
    const links = /\[([^\]]+)\]\((https?:\/\/[^\s)]+)\)/g;
    let start = 0;
    for (const match of text.matchAll(links)) {
      answer.appendChild(document.createTextNode(text.slice(start, match.index)));
      const link = document.createElement("a");
      link.textContent = match[1];
      link.href = match[2];
      link.target = "_blank";
      link.rel = "noopener noreferrer";
      answer.appendChild(link);
      start = match.index + match[0].length;
    }
    answer.appendChild(document.createTextNode(text.slice(start)));
    box.appendChild(answer);
    for (const source of result.results || []) {
      try {
        const url = new URL(source.url);
        if (!["https:", "http:"].includes(url.protocol)) continue;
        const row = document.createElement("div");
        const link = document.createElement("a");
        link.href = url.href;
        link.textContent = source.title || url.hostname;
        link.target = "_blank";
        link.rel = "noopener noreferrer";
        row.appendChild(link);
        box.appendChild(row);
      } catch {}
    }
    if (result.engine === "google_search" && result.searchSuggestionsHtml) {
      const suggestions = document.createElement("iframe");
      suggestions.title = "Предложения Google Search";
      suggestions.setAttribute("sandbox", "allow-popups allow-popups-to-escape-sandbox");
      suggestions.srcdoc = result.searchSuggestionsHtml;
      suggestions.style.cssText = "width:100%;height:160px;border:0";
      box.appendChild(suggestions);
    }
  }

  let wsHadDisconnect = false;

  function connectWs() {
    clearTimeout(wsReconnectTimer);
    wsReconnectTimer = null;
    clearInterval(wsWatchdogTimer);
    wsWatchdogTimer = null;
    if (ws) {
      ws.onopen = null;
      ws.onclose = null;
      ws.onerror = null;
      ws.onmessage = null;
      try {
        if (ws.readyState === 0 || ws.readyState === 1) ws.close();
      } catch {}
      ws = null;
    }
    const proto = location.protocol === "https:" ? "wss://" : "ws://";
    try {
      ws = new WebSocket(proto + location.host + "/ws");
    } catch {
      startHttpFallbackPoll();
      return;
    }
    ws.binaryType = "arraybuffer";
    ws.onopen = () => {
      lastWsMsgAt = Date.now();
    };
    ws.onerror = () => {
      try { ws?.close(); } catch {}
    };
    ws.onclose = () => {
      wsHadDisconnect = true;
      pollStatus();
      startHttpFallbackPoll();
      clearInterval(wsWatchdogTimer);
      wsWatchdogTimer = null;
      if (!wsReconnectTimer) {
        wsReconnectTimer = setTimeout(connectWs, 2000);
      }
    };
    wsWatchdogTimer = setInterval(() => {
      if (!document.hidden && ws && ws.readyState === 1 && lastWsMsgAt > 0 && (Date.now() - lastWsMsgAt) > 35000) {
        try { ws.close(); } catch {}
      }
    }, 10000);
    ws.onmessage = (ev) => {
      lastWsMsgAt = Date.now();
      if (typeof ev.data === "string") {
        try {
          const msg = JSON.parse(ev.data);
          if (msg.type === "telemetry") {
            if (!acceptStatus(msg.data, true)) startHttpFallbackPoll();
          } else if (msg.type === "alarm_fired" || msg.type === "timer_fired") {
            showToast(msg.type === "alarm_fired"
              ? `Будильник ${msg.time || ""} ${msg.label || ""}`
              : `Таймер «${msg.label || ""}» сработал`);
          } else if (msg.type === "ota") {
            if (state) state.ota = msg.data;
            if (msg.data?.state === "error") otaPendingRestart = false;
            if (msg.data?.state === "up_to_date" && msg.data?.progressPct === 100 && !msg.data?.updateAvailable && otaPendingRestart) {
              otaPendingRestart = false;
              showToast(msg.data.installedVersion ? "Прошивка обновлена до v" + msg.data.installedVersion : "Установка завершена");
              if (isPostOtaValid(state) && $("wizardModal")?.style.display !== "flex") {
                openWizard(1);
              }
            }
            applyOtaState(msg.data, state?.firmwareVersion);
          } else if (msg.type === "intercom_message") {
            if (msg.direction === "in") {
              showToast("Интерком (" + (msg.fromRoom || "Колонка") + "): " + (msg.text || ""));
            }
            loadIntercom().catch(() => {});
          } else if (msg.type === "search_sources") {
            renderSearchSources(msg);
          } else if (msg.type === "agent_event") {
            const running = msg.kind === "start" || msg.kind === "step" || msg.kind === "stopping";
            renderAgentBanner(msg.agent || "", msg.text || "", msg.step || 0, msg.maxSteps || 0, msg.model || "", running);
            if (msg.kind === "done" || msg.kind === "error" || msg.kind === "stopped") {
              showToast(`${agentTitles.get(msg.agent) || "Помощник"} · ${String(msg.text || "").slice(0, 90)}`);
              refreshAgentProfiles();
            }
          } else if (msg.type === "assistant_event") {
            const fakeAst = Object.assign({}, state?.assistant || {}, {
              state: msg.state || "idle",
              active: !["idle", "error"].includes(msg.state || "idle"),
              lastError: msg.lastError || ""
            });
            if (state) state.assistant = fakeAst;
            applyAliceBanner(msg.state || "idle", fakeAst, state?.config?.assistant);
            updateAliceLiveBox(msg.liveUser || "", msg.liveModel || "");
            if (msg.kind === "message" && msg.text) {
              appendAliceHistoryItem(msg.role || "model", msg.text);
            } else if (msg.kind === "tool_call" && msg.text) {
              appendAliceHistoryItem("tool", msg.text);
            } else if (msg.kind === "error" && msg.text) {
              showToast("Алиса: " + msg.text, true);
            }
          } else if (msg.type === "zigbee" && msg.zigbee) {
            applyZigbeeState(msg.zigbee);
          } else if (msg.type === "plugin_event") {
            window.osPlugins?.refresh?.(true);
          }
        } catch {}
      }
    };
  }
  document.addEventListener("visibilitychange", () => {
    window.osRefreshChatGpt();
    if (!document.hidden && (!ws || ws.readyState > 1)) {
      connectWs();
    }
  });

  function buildAssistantTestBody(pid, source) {
    if (pid === "chatgpt_oauth") {
      const proxy = $("astOauthProxy")?.value.trim() || state?.config?.assistant?.openaiOauthProxy || "smart-auto";
      return { openaiOauthProxy: proxy };
    }
    const isOpenAi = pid === "openai";
    const key = $(source === "wiz" ? "wizApiKey" : "astApiKey")?.value.trim() || "";
    const body = {};
    if (isOpenAi) {
      if (key) body.openaiApiKey = key;
      if (source === "wiz") {
        if (state?.config?.assistant?.openaiModel) body.openaiModel = state.config.assistant.openaiModel;
      } else {
        body.openaiModel = $("astModel")?.value.trim() || $("astOpenAiModel")?.value || "";
      }
      if (providerEntry(pid).routeSupported === true && source !== "wiz") {
        const proxy = $("astOpenAiProxyHost")?.value.trim() || "";
        if (proxy) body.openaiProxyHost = proxy;
      }
    } else {
      if (key) body.geminiApiKey = key;
      body.geminiModel = (source === "wiz" ? state?.config?.assistant?.geminiModel : $("astFreeLive")?.value.trim()) || state?.config?.assistant?.geminiModel || GEMINI_MODEL;
      const proxyEl = source === "wiz" ? $("wizProxyHost") : $("astProxyHost");
      body.geminiProxyHost = proxyEl ? proxyEl.value.trim() : "smart-auto";
    }
    return body;
  }

  function geminiConnectionNote(ast, config) {
    const diag = ast?.diag;
    if (ast?.lastRoute !== "live" || diag?.provider !== "gemini" || ast.lastError ||
        config?.mode !== "gemini" || config.routing !== "live" || !config.geminiApiKeySet ||
        !Number.isInteger(diag.readyMs) || diag.readyMs < 0 || !Number.isInteger(diag.attempts) ||
        diag.attempts < 1) return "";
    if (diag.attempts > 1) {
      return diag.expiredSessions > 0 && diag.responses > 0
        ? "Сеанс восстановлен"
        : "Попыток подключения — " + diag.attempts;
    }
    // Keep fast, healthy connections quiet. This interval ends at setup,
    // before waiting for a transcript, model output or playback.
    if (diag.readyMs < 2000) return "";
    return "Подключение заняло " + (diag.readyMs / 1000).toFixed(1).replace(".", ",") + " с";
  }

  function geminiTestError(r) {
    const raw = String(r?.error || "");
    if (r?.locationRejected || /user location is not supported|unsupported (?:user )?location|not available in your (?:region|country)/i.test(raw)) {
      return state?.config?.network?.autoDns === false
        ? "Gemini отклонила подключение из этого региона. Автоподбор DNS выключен."
        : "Gemini отклонила подключение из этого региона. После разговора станция проверит другие маршруты.";
    }
    if (r?.kind === "free_tier_verification" || /free_tier_verification_required|must be verified.*free tier/i.test(raw))
      return "Подтвердите проект в Google AI Studio и снова нажмите «Проверить связь».";
    if (r?.kind === "free_tier_unavailable" || /free[ _-]tier.*(not available|unavailable|not eligible|not supported)|please set up billing/i.test(raw))
      return "Google не разрешил бесплатный доступ для этого проекта. Проверьте статус проекта в Google AI Studio или укажите ключ Free Tier. Локальные команды доступны.";
    if (Number(r?.code) === 1008) {
      if (/^Gemini закрыл сеанс \(1008\)/.test(raw)) return raw;
      if (/api[_ ]key[_ ](?:invalid|expired)|api key not valid|invalid api key/i.test(raw))
        return "Gemini отклонил ключ. Проверьте его в Google AI Studio.";
      if (!raw || /^(?:policy violation|websocket closed.*)$/i.test(raw))
        return "Gemini закрыл сеанс (1008). Проверьте доступ проекта к выбранной модели Live и настройки голосового сервиса.";
    }
    return "";
  }

  async function runAssistantTest(provider, body, targetEl) {
    const pid = provider === "openai" ? "openai" : (provider === "chatgpt_oauth" ? "chatgpt_oauth" : "gemini");
    const label = pid === "chatgpt_oauth"
      ? "ChatGPT OAuth"
      : (providerEntry(pid).label || (pid === "openai" ? "OpenAI Realtime" : "Gemini Live"));
    const isBanner = !!(targetEl && targetEl.classList.contains("status-banner"));
    if (targetEl) {
      setSpriteText(targetEl, "hourglass", `Проверка связи (${label})...`);
      if (isBanner) targetEl.className = "status-banner warn";
    }
    const show = (text, cls, failed) => {
      if (targetEl) {
        setSpriteText(targetEl, failed ? "cross" : "check", text);
        if (isBanner) targetEl.className = "status-banner " + cls;
      }
      if (isBanner) showToast(text, failed, failed ? "cross" : "check");
    };
    try {
      const r = await api("/api/assistant/test", "POST", Object.assign({ provider: pid }, body || {}));
      if (r.ok) {
        if (pid === "chatgpt_oauth") {
          const msg = r.note
            ? `ChatGPT OAuth работает (${r.latencyMs} мс) · ${r.note}`
            : `ChatGPT Realtime работает (${r.latencyMs} мс)`;
          show(msg, "ok", false);
        } else {
          show(`Связь работает (${r.latencyMs} мс)`, "ok", false);
        }
      } else {
        const denial = pid === "gemini" ? geminiTestError(r) : "";
        if (denial) show(denial, "err", true);
        else show(`Ошибка${r.code ? " (" + r.code + ")" : ""}: ${r.error || "нет ответа"}`, "err", true);
      }
      return r;
    } catch (e) {
      const denial = pid === "gemini" ? geminiTestError({error:e.message}) : "";
      if (denial) show(denial, "err", true);
      else show("Ошибка проверки: " + e.message, "err", true);
      return null;
    }
  }

  const WIZ_PROMPTS = {
    universal: "Ты — девушка, голосовая помощница Алиса на умной колонке Яндекс Станция Макс с открытой прошивкой OpenStation Max (полный root-доступ и живой доступ в интернет). Отвечай по-русски живо, дружелюбно, естественно и кратко (1-3 предложения, если не просят подробнее). Обязательно используй локальные инструменты: web_search, get_weather, fetch_url, set_volume, set_eq_preset, set_audio_route, set_led_ring, manage_timer, tv_hdmi_cec, remote_control, music_control и manage_apps.",
    concise: "Ты — голосовой ассистент Алиса на Станции Макс. Отвечай максимально кратко и по делу на русском языке (1-2 предложения), сразу выполняй команды управления музыкой, громкостью, ТВ, подсветкой и поиском через доступные инструменты.",
    witty: "Ты — весёлая и остроумная Алиса на Станции Макс. Общайся по-русски тепло, живо и иногда с лёгкой шуткой, оставаясь полезной и используя все встроенные инструменты колонки для музыки, погоды, ТВ и умного дома."
  };
  function matchPromptPresetKey(prompt) {
    const p = (prompt || "").trim();
    if (!p) return "";
    for (const [k, v] of Object.entries(WIZ_PROMPTS)) {
      if (p === v) return k;
    }
    if (
      p.startsWith("Ты — девушка, голосовая помощница ") ||
      p.includes("с открытой прошивкой OpenStation Max (полный root-доступ и живой доступ в интернет)")
    ) {
      return "universal";
    }
    if (p.includes("Отвечай максимально кратко и по делу на русском языке (1-2 предложения)")) {
      return "concise";
    }
    if (p.includes("иногда с лёгкой шуткой, оставаясь полезной")) {
      return "witty";
    }
    return "";
  }
  function syncPromptPresetButtons(prompt) {
    const key = matchPromptPresetKey(prompt);
    document.querySelectorAll("#wizPromptPresets .seg, #astPromptPresets .seg").forEach((b) => {
      b.classList.toggle("active", b.dataset.preset === key);
    });
  }

  const WIZ_TOTAL_STEPS = 7;
  const wizWaveBars = new Float32Array(22);

  function hexToRgbTuple(hex) {
    const m = /^#?([0-9a-f]{6})$/i.exec((hex || "").trim());
    if (!m) return [0, 212, 255];
    const v = parseInt(m[1], 16);
    return [(v >> 16) & 255, (v >> 8) & 255, v & 255];
  }

  function ensureCanvasSize(canvas) {
    if (!canvas) return null;
    const rect = canvas.getBoundingClientRect();
    if (!rect.width || !rect.height) return null;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const w = Math.max(1, Math.round(rect.width * dpr));
    const h = Math.max(1, Math.round(rect.height * dpr));
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }
    return { w, h, dpr };
  }

  function drawWizMicWave(t) {
    if (wizStep !== 4) return;
    const c = $("wizMicWaveCanvas");
    const dim = ensureCanvasSize(c);
    if (!dim) return;
    const ctx = c.getContext("2d");
    const { w, h } = dim;
    ctx.clearRect(0, 0, w, h);

    const eng = state?.audio?.engine || {};
    const ch = Array.isArray(eng.channelRms) ? eng.channelRms : [];
    const monoNorm = Math.min(1, Number(eng.monoRms || 0) / 1800);
    const n = wizWaveBars.length;
    const stepX = w / n;
    ctx.fillStyle = getComputedStyle(c).getPropertyValue("--accent").trim() || "#ff8a55";
    const barW = Math.max(3, stepX * 0.56);

    for (let i = 0; i < n; i++) {
      const chVal = ch.length ? Math.min(1, Number(ch[i % ch.length] || 0) / 2000) : monoNorm;
      const env = Math.sin((i / (n - 1)) * Math.PI);
      const target = (monoNorm * 0.55 + chVal * 0.45) * (0.55 + 0.45 * env);
      wizWaveBars[i] += (target - wizWaveBars[i]) * 0.25;

      const bh = Math.max(3, wizWaveBars[i] * (h - 6));
      const bx = i * stepX + (stepX - barW) * 0.5;
      const by = (h - bh) * 0.5;
      if (ctx.roundRect) {
        ctx.beginPath();
        ctx.roundRect(bx, by, barW, bh, barW * 0.5);
        ctx.fill();
      } else {
        ctx.fillRect(bx, by, barW, bh);
      }
    }
  }

  function drawWizLedRing(t) {
    if (wizStep !== 6) return;
    const c = $("wizLedRingCanvas");
    const dim = ensureCanvasSize(c);
    if (!dim) return;
    const ctx = c.getContext("2d");
    const { w, h } = dim;
    ctx.clearRect(0, 0, w, h);

    const cx = w / 2, cy = h / 2;
    const ringR = Math.min(w, h) * 0.36;
    const mode = $("wizRingMode")?.value || state?.config?.ledRing?.mode || "music";
    const rgb = hexToRgbTuple($("wizRingColor")?.value || state?.config?.ledRing?.color || "#00d4ff");
    const px = Array.isArray(state?.hardware?.ringPixels) ? state.hardware.ringPixels : [];
    const hasHw = px.length === 24 && px.some((p) => (p[0] + p[1] + p[2]) > 18);

    ctx.strokeStyle = "rgba(255,255,255,0.12)";
    ctx.lineWidth = Math.max(1.5, w * 0.02);
    ctx.beginPath();
    ctx.arc(cx, cy, ringR, 0, Math.PI * 2);
    ctx.stroke();

    for (let i = 0; i < 24; i++) {
      const ang = (i / 24) * Math.PI * 2 - Math.PI / 2;
      const lx = cx + Math.cos(ang) * ringR;
      const ly = cy + Math.sin(ang) * ringR;
      let r = rgb[0], g = rgb[1], b = rgb[2], alpha = 0.92;

      if (mode === "off") {
        r = 70; g = 80; b = 100; alpha = 0.25;
      } else if (hasHw) {
        r = px[i][0]; g = px[i][1]; b = px[i][2];
        const mag = Math.max(r, g, b);
        alpha = mag > 10 ? 0.95 : 0.20;
      } else if (mode === "rainbow" || mode === "music") {
        const hue = ((i / 24) * 360 + t * 90) % 360;
        const k = (n) => (n + hue / 30) % 12;
        const f = (n) => 255 * (1 - Math.max(-1, Math.min(k(n) - 3, 9 - k(n), 1)));
        r = f(0) | 0; g = f(8) | 0; b = f(4) | 0;
        if (mode === "music") {
          const beat = 0.55 + 0.45 * Math.sin(t * 5.2 + i * 0.65);
          alpha = Math.max(0.35, beat);
        }
      } else if (mode === "breathe") {
        alpha = 0.25 + 0.70 * (0.5 + 0.5 * Math.sin(t * 2.2));
      } else if (mode === "spinner") {
        const head = (t * 14) % 24;
        const dist = (i - head + 24) % 24;
        alpha = dist < 5 ? (1 - dist * 0.18) : 0.14;
      }

      if (alpha > 0.3) {
        const gg = ctx.createRadialGradient(lx, ly, 0, lx, ly, w * 0.08);
        gg.addColorStop(0, `rgba(${r},${g},${b},${alpha * 0.55})`);
        gg.addColorStop(1, "rgba(0,0,0,0)");
        ctx.fillStyle = gg;
        ctx.beginPath();
        ctx.arc(lx, ly, w * 0.08, 0, Math.PI * 2);
        ctx.fill();
      }
      ctx.fillStyle = `rgba(${r},${g},${b},${alpha})`;
      ctx.beginPath();
      ctx.arc(lx, ly, Math.max(2.5, w * 0.032), 0, Math.PI * 2);
      ctx.fill();
    }
  }

  function stopWizardAnimLoop() {
    if (wizAnimRaf) cancelAnimationFrame(wizAnimRaf);
    wizAnimRaf = null;
  }
  function refreshWizardPreview() {
    stopWizardAnimLoop();
    const mic = wizStep === 4 && $("wizMicDetails")?.open;
    if (document.hidden || $("wizardModal")?.style.display !== "flex" || (!mic && wizStep !== 6)) return;
    const reduceMotion = window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    let last = -Infinity;
    const tick = (now) => {
      if (now - last >= 1000 / 24) {
        last = now;
        if (mic) drawWizMicWave(now / 1000);
        else drawWizLedRing(reduceMotion ? 0 : now / 1000);
      }
      wizAnimRaf = reduceMotion ? null : requestAnimationFrame(tick);
    };
    wizAnimRaf = requestAnimationFrame(tick);
  }
  document.addEventListener("visibilitychange", refreshWizardPreview);
  $("wizMicDetails")?.addEventListener("toggle", refreshWizardPreview);

  function setWizardStep(step) {
    if ($("btnWizFinish")?.disabled) return;
    wizStep = Math.max(1, Math.min(WIZ_TOTAL_STEPS, step));
    if (wizStep !== WIZ_TOTAL_STEPS) jumpedToReview = false;
    $("wizStepsNav").querySelectorAll("[data-step]").forEach(b => {
      if (Number(b.dataset.step) === wizStep) b.setAttribute("aria-current", "step");
      else b.removeAttribute("aria-current");
    });
    for (let i = 1; i <= WIZ_TOTAL_STEPS; i++) $("wizStep" + i).hidden = i !== wizStep;
    $("wizJump").value = String(wizStep);
    $("wizBody").scrollTop = 0;
    const last = wizStep === WIZ_TOTAL_STEPS;
    $("btnWizPrev").hidden = wizStep === 1;
    // The Android back handler in earlier apps only inspected CSS visibility.
    $("btnWizPrev").style.visibility = wizStep === 1 ? "hidden" : "visible";
    $("btnWizSkip").hidden = wizStep !== 1;
    $("btnWizNext").hidden = last;
    $("btnWizFinish").style.display = last ? "inline-flex" : "none";
    $("wizProgressText").textContent = `Шаг ${wizStep} из ${WIZ_TOTAL_STEPS}`;
    $("wizFooterFill").style.width = `${100 * wizStep / WIZ_TOTAL_STEPS}%`;
    if (state) syncWizardTelemetry(state, false);
    $("wizHeading" + wizStep).focus({preventScroll:true});
    refreshWizardPreview();
  }

  function parseWizardHashStep() {
    const m = /^#wizard(?:\/([1-7]))?$/i.exec(location.hash || "");
    return m ? (parseInt(m[1], 10) || 1) : 0;
  }

  // Bind the existing dashboard to the Rust first-run client. Keep the
  // legacy editor available for phones connected to pre-migration firmware.
  let setupLoad;
  function enterStationSetup(manual) {
    if (!setupLoad) setupLoad = import("/station-setup.js")
      .then(async m => { await m.default(); m.enter_setup(manual); })
      .catch(() => showToast("Не удалось открыть мастер. Проверьте соединение со станцией.", true))
      .finally(() => { setupLoad = null; });
    return setupLoad;
  }
  document.addEventListener("openstation:setup-finished", () => pollStatus());

  function openWizard(step = 1) {
    if (state?.setupSchema === 1 && !state.settingsReadFailed && !isPostOtaValid(state)) {
      return enterStationSetup(state.config?.setupCompleted === true);
    }
    if (isMidi || state?.settingsReadFailed || !$("wizardModal")) return;
    if ($("wizardModal").style.display !== "flex") {
      wizReturnFocus = document.activeElement;
      document.querySelector(".app").inert = true;
      document.documentElement.classList.add("setup-open");
      wizPopulatedOnce = false;
      wizProxyEdited = false;
      $("wizSaveStatus").textContent = "";
      replacingRemote = false;
      jumpedToReview = false;
      $("wizPairResult").hidden = true;
      $("wizApiKey").type = "password";
      $("btnWizToggleKey").textContent = "Показать";
      $("wizardModal").style.display = "flex";
      if (state) syncWizardTelemetry(state, true);
    }
    setWizardStep(step);
  }

  function dismissWizard() {
    if ($("btnWizFinish").disabled) return false;
    if (wizardSaves.pending() && $("wizSaveStatus").dataset.phase === "busy") {
      showToast("Дождитесь сохранения настроек.", true);
      return false;
    }
    if ((wizardSaves.pending() || Object.keys(buildWizAssistantPatch()).length) &&
        !confirm("Есть несохранённые изменения. Закрыть мастер без их сохранения?")) return false;
    wizardSaves.clear();
    closeWizard(true);
    return true;
  }

  function closeWizard(rememberDismiss = true) {
    stopWizardAnimLoop();
    if (loginInWizard) {
      musicLogin.cancel();
      loginInWizard = false;
    }
    $("wizApiKey").value = "";
    $("wizardModal").style.display = "none";
    document.documentElement.classList.remove("setup-open");
    document.querySelector(".app").inert = false;
    const fallback = document.querySelector("#quickMenu summary");
    const back = wizReturnFocus?.getClientRects().length && wizReturnFocus !== document.body ? wizReturnFocus : fallback;
    back?.focus({preventScroll:true});
    wizReturnFocus = null;
    if (rememberDismiss) sessionStorage.setItem("os_wiz_dismissed", "1");
    if (state?.postOtaWizardPending) {
      state.postOtaWizardPending = false;
      state.postOtaWizardVersion = "";
      api("/api/setup/dismiss_ota_wizard", "POST", {}).catch(() => {});
    }
    if (parseWizardHashStep()) {
      try { history.replaceState(null, "", location.pathname + location.search); } catch {}
    }
  }

  function syncWizardTelemetry(d, populateFields) {
    const hw = d.hardware || {};
    const cfg = d.config || {};
    const ast = d.assistant || {};
    const ww = ast.wakeWord || {};
    const m = d.music || {};
    const fw = d.firmwareVersion || d.version || "";
    document.querySelectorAll("[data-edition]").forEach(el => {
      if (el.textContent !== editionName()) el.textContent = editionName();
    });
    if ($("wizFwBadge")) {
      $("wizFwBadge").textContent = fw ? `v${fw}` : "—";
    }
    if ($("wizOtaBadge") && $("wizOtaBanner")) {
      const postOta = isPostOtaValid(d);
      const postVer = d.postOtaWizardVersion || fw;
      $("wizOtaBadge").style.display = postOta ? "inline-flex" : "none";
      $("wizOtaBadge").textContent = `OTA v${postVer}`;
      $("wizOtaBanner").style.display = postOta ? "block" : "none";
      if (postOta) {
        $("wizOtaBanner").textContent = `Установлена версия ${postVer}. Проверьте настройки станции.`;
      }
    }
    if ($("sysAutoInfo")) {
      $("sysAutoInfo").textContent = fw ? "Версия прошивки · " + fw : "Запрашиваем версию прошивки…";
    }
    const ip = String(d.ip || "").trim();
    const localIp = !ip || /^(?:127\.|0\.0\.0\.0$|local$|::1$|localhost$)/i.test(ip);
    if (wizStep === 1) {
      const bt = d.bluetooth || {};
      const connected = bt.remoteConnected === true;
      const charge = connected && Number.isInteger(bt.remoteBattery) && bt.remoteBattery >= 0 && bt.remoteBattery <= 100
        ? " · " + bt.remoteBattery + "%" : "";
      const linked = connected && !replacingRemote;
      $("wizRemoteTitle").textContent = linked ? "Пульт подключён" + charge
        : replacingRemote ? "Новый пульт" : "Подключите пульт";
      $("wizRemoteIntro").textContent = linked ? "Проверьте стрелки. Если они работают, можно идти дальше."
        : bt.remoteBonded && !replacingRemote ? "Нажмите любую кнопку, чтобы разбудить пульт. Если он не отвечает, подключите его заново."
        : "Положите пульт рядом со станцией.";
      $("wizPairing").hidden = linked;
      $("btnWizReplaceRemote").hidden = !linked;
      $("btnWizReview").hidden = localIp || !cfg.setupCompleted && !connected && !isPostOtaValid(d);
    }
    if ($("wizDiagIp")) $("wizDiagIp").textContent = localIp ? "Нет адреса" : ip;
    if ($("wizDiagMdns")) $("wizDiagMdns").textContent = d.hostname ? d.hostname.replace(/\.local$/i, "") + ".local" : "—";
    if ($("wizDiagHw")) {
      $("wizDiagHw").textContent = hw.fb5Present ? "Активен" : "Отключён";
    }
    if (cfg.assistant && canSyncAssistantChoice()) syncAssistantChoice(cfg.assistant);
    applyProviderFields(uiProviderMode(), {});
    const cleanAstName = (cfg.assistant?.name || "").trim() || "Алиса";
    const isAlisaWizard = cleanAstName.toLowerCase() === "алиса" || cleanAstName.toLowerCase() === "alisa";
    const wizAvail = Array.isArray(ww.availablePhrases) ? ww.availablePhrases : null;
    const wizHasStock = isAlisaWizard && (!wizAvail || wizAvail.length > 0);
    const wizStockActive = isAlisaWizard && ww.engine === "stock";
    const activePhrase = (ww.phrase === "яндекс" || cfg.assistant?.wakePhrase === "yandex") ? "яндекс" : "алиса";
    const activePhraseName = wizStockActive && activePhrase === "яндекс" ? "Яндекс" : cleanAstName;
    const wake = wakeAvailability(ast, cfg.assistant);
    const wakeHint = wake.muted ? "Микрофон выключен" : wake.off ? "Отклик выключен" :
      ww.paused ? "Отклик на паузе" : wake.ready ? "" : "Отклик не готов";
    lastWakeWordStatus = ww;
    syncWakePhraseUI(cfg.assistant?.wakePhrase || "alisa");
    syncWakePhraseVisibility(wizHasStock);
    if ($("wizDiagMic")) {
      $("wizDiagMic").textContent = wake.ready
        ? (ww.stockFallback ? `Фраза «${cleanAstName}» (резерв KWS)` : `Фраза «${activePhraseName}» активна`)
        : wakeHint;
    }
    if ($("wizWakeLabel")) $("wizWakeLabel").textContent = `Откликаться на «${activePhraseName}»`;
    document.querySelectorAll("#wizNamePresets .seg").forEach((b) => {
      b.classList.toggle("active", (b.dataset.aname || "").toLowerCase() === cleanAstName.toLowerCase());
    });

    const curPrompt = (cfg.assistant?.systemPrompt || "").trim();
    syncPromptPresetButtons(curPrompt);

    const agentOn = cfg.assistant ? (cfg.assistant.agentMode !== false) : true;
    if ($("wizAgentStep2") && !$("wizAgentStep2").disabled) $("wizAgentStep2").checked = agentOn;
    if ($("wizAgentHint")) {
      $("wizAgentHint").textContent = agentOn
        ? "Ассистент может менять системные настройки Android TV и перезапускать службы."
        : "Управление Android TV через ADB выключено. Обычные команды и музыка доступны.";
    }

    if ($("wizMicLiveText")) {
      const engine = d.audio?.engine;
      $("wizMicLiveText").textContent = d.hardware?.micMuted ? "Выключен"
        : engine?.channels > 0 ? (engine.monoRms > 0 ? "Есть сигнал" : "Тишина") : micInputLabel(engine);
    }

    syncDnsControls(d);
    if ($("wizDnsHost") && !wizPopulatedOnce) {
      $("wizDnsHost").value = d.config?.network?.autoDns === false && d.privateDnsMode === "hostname"
        ? (d.privateDnsHost || "") : "";
    }
    syncTimezoneControls();
    if ($("wizNetBanner")) {
      $("wizNetBanner").className = localIp ? "status-banner warn" : "status-banner ok";
      $("wizNetBanner").textContent = localIp
        ? "У станции нет сетевого адреса. Подключите её к Wi-Fi или сети по кабелю."
        : "Станция в локальной сети · " + ip;
    }

    if ($("wizMusicBanner")) {
      $("wizMusicBanner").textContent = m.hasAuth
        ? "Яндекс Музыка подключена" + (m.userLogin ? " · " + m.userLogin : "") + (m.hasPlus ? " · Плюс" : "")
        : "Для входа в Яндекс Музыку получите код здесь или откройте QR-код на телевизоре.";
      $("wizMusicBanner").className = "status-banner" + (m.hasAuth ? " ok" : "");
      $("wizMusicLoginActions").hidden = !!m.hasAuth;
      $("btnWizYmWave").hidden = !m.hasAuth;
      if (m.hasAuth && loginInWizard && !$("wizMusicCodeBox").hidden) musicLogin.cancel();
    }

    const curColor = ($("wizRingColor")?.value || cfg.ledRing?.color || "#00d4ff").toLowerCase();
    document.querySelectorAll("#wizColorSwatches .wiz-swatch").forEach((b) => {
      const selected = b.dataset.color.toLowerCase() === curColor;
      b.classList.toggle("active", selected);
      b.setAttribute("aria-pressed", String(selected));
    });
    if ($("wizLedStudioTitle")) {
      const bri = hw.effectiveBrightness ?? cfg.ledRing?.brightness;
      $("wizLedStudioTitle").textContent = bri !== undefined ? `Яркость кольца · ${Math.round((bri / 255) * 100)}%` : "Цвет кольца";
    }

    if ($("wizGeminiBanner")) {
      const selected = {...cfg.assistant, ...assistantSelection()};
      const wPid = providerOf(selected);
      const wProv = providerEntry(wPid);
      const wKeySet = providerKeySet(wPid, cfg.assistant);
      const keyRequired = requiresVoiceKey(wPid, selected);
      const wIsOauth = isChatGptOAuthActive();
      const wOauthLogged = !!d.assistant?.chatgptOAuth?.loggedIn;
      const deepSeek = wPid === "gemini" ? deepSeekStatus(selected) : null;
      const wSig = [selected.mode, selected.routing, wPid, wKeySet, keyRequired, wIsOauth, wOauthLogged, wProv.keyLabel || "", deepSeek?.text].join(":");
      if (wSig !== wizBannerSig) {
        wizBannerSig = wSig;
        if (["off", "wyoming"].includes(selected.mode)) {
          $("wizGeminiBanner").className = "status-banner";
          $("wizGeminiBanner").textContent = selected.mode === "off" ? "Ассистент отключён." : "Подключён Home Assistant.";
        } else if (deepSeek) {
          $("wizGeminiBanner").className = "status-banner " + (deepSeek.target ? "warn" : "ok");
          $("wizGeminiBanner").textContent = deepSeek.text + " · Настройки в разделе «Алиса → Обработка запросов».";
        } else if (wIsOauth) {
          $("wizGeminiBanner").className = "status-banner " + (wOauthLogged ? "ok" : "warn");
          $("wizGeminiBanner").textContent = wOauthLogged
            ? "✓ Вход в ChatGPT (OAuth) выполнен — ключ Gemini не требуется."
            : "Выбран режим ChatGPT по подписке (OAuth). Выполните вход в разделе «Алиса → Голосовой сервис».";
        } else {
          $("wizGeminiBanner").className = "status-banner" + (wKeySet ? " ok" : "");
          $("wizGeminiBanner").textContent = wKeySet
            ? `✓ ${wProv.keyLabel || "Ключ"} сохранён. Нажмите «Сохранить и проверить связь», чтобы проверить подключение.`
            : !keyRequired ? "Для местных команд ключ Gemini не нужен. Режим обработки запросов выбирается в настройках ассистента."
            : `Укажите ${wProv.keyLabel || "API-ключ ассистента"}${wPid === "gemini" ? " (бесплатно на aistudio.google.com/apikey)" : ""} и нажмите «Сохранить и проверить связь».`;
        }
      }
    }


    if (!wizPopulatedOnce && cfg.assistant) {
      wizPopulatedOnce = true;
      const wCfg = effectiveAssistantConfig(d);
      const wPid = providerOf(wCfg);
      const wProv = providerEntry(wPid);
      if ($("wizName") && document.activeElement !== $("wizName")) $("wizName").value = wCfg.name || "Алиса";
      if (canSyncAssistantChoice()) syncAssistantChoice(wCfg);
      if ($("wizApiKey")) $("wizApiKey").value = "";
      if ($("wizProxyHost") && document.activeElement !== $("wizProxyHost")) {
        $("wizProxyHost").value = wCfg.geminiProxyHost !== undefined ? wCfg.geminiProxyHost : "smart-auto";
      }
      if ($("wizVoice") && document.activeElement !== $("wizVoice")) {
        $("wizVoice").value = isChatGptOAuthActive() ? (wCfg.openaiOauthVoice || "marin")
          : wPid === "openai" ? (wCfg.openaiVoice || wProv.defaultVoice || "marin") : (wCfg.voiceName || "Aoede");
      }
      if ($("wizWakeEn")) $("wizWakeEn").checked = wCfg.wakeWordEnabled !== false;
      if ($("wizAudioRoute") && document.activeElement !== $("wizAudioRoute")) {
        $("wizAudioRoute").value = cfg.audio?.outputRoute || "speakers";
        if (!$("wizAudioRoute").value) $("wizAudioRoute").value = "auto";
      }
      if ($("wizEqPreset") && document.activeElement !== $("wizEqPreset")) {
        $("wizEqPreset").value = cfg.audio?.eqPreset || "balanced";
        if (!$("wizEqPreset").value) $("wizEqPreset").value = "balanced";
      }
      if ($("wizRingMode") && document.activeElement !== $("wizRingMode")) $("wizRingMode").value = cfg.ledRing?.mode || "music";
      if ($("wizRingColor") && document.activeElement !== $("wizRingColor")) $("wizRingColor").value = cfg.ledRing?.color || "#00d4ff";
      if ($("wizAutoBri")) $("wizAutoBri").checked = cfg.ledRing?.autoBrightness !== false;
      if ($("wizActShort") && document.activeElement !== $("wizActShort")) $("wizActShort").value = cfg.input?.actionShort || "assistant";
    }
    if (wizStep === WIZ_TOTAL_STEPS && $("wizChecklist")) {
      const ota = d.ota || {};
      const update = otaControls(ota);
      const label = id => $(id)?.selectedOptions?.[0]?.textContent || "По умолчанию";
      const assistant = cfg.assistant || {};
      const pid = providerOf(assistant);
      const oauth = pid === "gemini" && assistant.routing === "chatgpt_oauth";
      const needsLogin = oauth ? !ast.chatgptOAuth?.loggedIn :
        requiresVoiceKey(pid, assistant) && !providerKeySet(pid, assistant) && !$("wizApiKey").value.trim();
      const values = [
        isOne ? "Управление с телефона" : d.bluetooth?.remoteConnected ? "Подключён" : "Проверить подключение",
        [localIp ? "Нет сетевого адреса" : "Локальная сеть", stationClockMeta.tz].filter(Boolean).join(" · "),
        ota.state === "checking" ? "Проверка обновлений" : update.busy ? "Идёт установка" : update.available
          ? (sameOtaVersion(ota, fw) ? "Другая сборка" : "Доступно обновление")
          : fw ? "Версия " + fw : "Версия неизвестна",
        assistant.enabled === false || assistant.mode === "off" ? "Выключен" : [
          wake.ready ? `Отклик на «${activePhraseName}»` : cleanAstName,
          wakeHint,
          needsLogin ? (oauth ? "Нужен вход" : "Для диалога нужен ключ") : ""
        ].filter(Boolean).join(" · "),
        (m.hasAuth ? "Музыка подключена" : "Без входа") + " · " + label("wizAudioRoute"),
        label("wizRingMode")
      ];
      values.forEach((value,i) => {
        const node = $("wizReview" + (i + 1));
        if (node.textContent !== value) node.textContent = value;
      });
    }
  }

  async function toggleAgentFromWizard(enabled, sourceEl) {
    sourceEl.disabled = true;
    try {
      const res = await api("/api/assistant/agent_mode", "POST", { enabled });
      if (res.ok === false || typeof res.agentMode !== "boolean") throw Error("Нет подтверждения от станции");
      const active = !!res.agentMode;
      if (state?.config?.assistant) state.config.assistant.agentMode = active;
      if (state?.assistant) state.assistant.agentMode = active;
      if ($("astAgentMode")) $("astAgentMode").checked = active;
      if ($("wizAgentStep2")) $("wizAgentStep2").checked = active;
      if (state) syncWizardTelemetry(state, false);
      showToast(active ? "Системные команды разрешены" : "Системные команды выключены");
    } catch (e) {
      sourceEl.checked = !enabled;
      showToast("Не удалось изменить права ассистента. " + (e?.message || e), true);
    } finally { sourceEl.disabled = false; }
  }

  async function pushPartialConfig(patch, toastMsg = "") {
    let next = null;
    try {
      configPushInFlight++;
      next = await api("/api/config", "POST", patch);
      verifyAssistantSave(next, patch.assistant);
    } catch (e) {
      showToast("Ошибка применения настроек: " + e.message, true);
      return null;
    } finally {
      configPushInFlight--;
      if (configPushInFlight === 0 && typeof configPushPending !== "undefined" && configPushPending && typeof pushConfig === "function") {
        const nextNotify = typeof configPushPendingNotify !== "undefined" && configPushPendingNotify;
        const nextExplicit = typeof configPushPendingExplicit !== "undefined" && configPushPendingExplicit;
        configPushPending = false;
        if (typeof configPushPendingNotify !== "undefined") configPushPendingNotify = false;
        if (typeof configPushPendingExplicit !== "undefined") configPushPendingExplicit = false;
        pushConfig(nextNotify, nextExplicit);
      }
    }
    if (next) {
      applyTelemetry(next, false);
      if (toastMsg) showToast(toastMsg);
    }
    return next;
  }

  async function applyDnsHost(hostVal, mode = "hostname") {
    const host = (hostVal || "").trim();
    if (mode === "hostname" && !host) {
      showToast("Укажите адрес DNS-сервера", true);
      return;
    }
    await withDnsControls(async () => {
      const payload = { mode, autoDns: false };
      if (mode === "hostname") payload.host = host;
      const res = await api("/api/system/dns", "POST", payload);
      if (!res.ok) throw new Error(res.error || "Станция не подтвердила настройку DNS");
      dnsChoiceDirty = false;
      $("sysAutoDns").checked = false;
      $("dnsProbeInfo").textContent = "";
      showToast("Настройки DNS сохранены. Автоподбор выключен.");
      await refreshStatus();
    });
  }

  if ($("btnTestAlice")) {
    $("btnTestAlice").addEventListener("click", () => {
      const pid = isChatGptOAuthActive() ? "chatgpt_oauth" : providerOf({ mode: uiProviderMode() });
      runAssistantTest(pid, buildAssistantTestBody(pid, "ast"), $("aliceTestResult"));
    });
  }
  if ($("btnOpenWizard")) $("btnOpenWizard").addEventListener("click", () => openWizard(1));
  if ($("btnSmartOpenWizard")) $("btnSmartOpenWizard").addEventListener("click", () => openWizard(1));
  $("btnWizClose")?.addEventListener("click", dismissWizard);
  $("btnWizSkip")?.addEventListener("click", dismissWizard);
  $("btnWizUsePhone")?.addEventListener("click", () => {
    if (dismissWizard()) switchTab("remote");
  });
  $("btnWizReplaceRemote").addEventListener("click", () => {
    replacingRemote = true;
    if (state) syncWizardTelemetry(state, false);
    $("btnWizPairBle").focus();
  });
  $("wizJump")?.addEventListener("change", (e) => setWizardStep(Number(e.target.value)));
  $("wizardModal")?.addEventListener("click", e => {
    const button = e.target.closest("button[data-step]");
    if (button) {
      jumpedToReview = button.id === "btnWizReview";
      setWizardStep(Number(button.dataset.step));
    }
  });
  document.addEventListener("keydown", e => {
    const dialog = $("wizardModal");
    if (dialog?.style.display !== "flex" || e.defaultPrevented) return;
    if (e.key === "Escape") {
      e.preventDefault();
      dismissWizard();
    } else if (e.key === "Tab") {
      const tabs = Array.from(dialog.querySelectorAll("button, input, select, summary, a[href]"))
        .filter(el => !el.disabled && !el.closest("[inert]") && el.getClientRects().length);
      const index = tabs.indexOf(document.activeElement);
      if ((e.shiftKey && index <= 0) || (!e.shiftKey && index === tabs.length - 1)) {
        e.preventDefault();
        tabs[e.shiftKey ? tabs.length - 1 : 0]?.focus();
      }
    }
  });
  if ($("btnWizPrev")) $("btnWizPrev").addEventListener("click", () => setWizardStep(jumpedToReview ? 1 : wizStep - 1));
  if ($("btnWizNext")) $("btnWizNext").addEventListener("click", () => setWizardStep(wizStep + 1));

  if ($("btnWizToggleKey")) {
    $("btnWizToggleKey").addEventListener("click", () => {
      const inp = $("wizApiKey");
      if (!inp) return;
      const show = inp.type === "password";
      inp.type = show ? "text" : "password";
      $("btnWizToggleKey").textContent = show ? "Скрыть" : "Показать";
    });
  }
  const dnsChoices = new Map(Array.from($("sysDnsChoice")?.options || [])
    .filter(option => option.value.includes("."))
    .map(option => [option.value, option.textContent]));
  let dnsChoiceDirty = false;
  let dnsRequestActive = false;
  const dnsLiveReady = "Gemini Live подтвердила подключение";
  function dnsLiveIssue(issue) {
    switch (issue) {
      case "location": return "После ошибки региона другой маршрут к Gemini найти не удалось.";
      case "refused": return "Gemini отклонила подключение. Проверьте ключ, модель и лимиты проекта.";
      case "unavailable": return "Не удалось открыть сеанс Gemini Live. Проверьте подключение к интернету.";
      default: return "";
    }
  }
  function syncDnsControls(d) {
    const routeOnly = d.privateDnsRouteOnly === true || d.platform === "one" ||
      (typeof isOne !== "undefined" && isOne);
    const host = d.privateDnsHost || "";
    const named = d.privateDnsMode === "hostname" && host;
    const off = d.privateDnsMode === "off";
    if ($("dnsCurrent")) {
      const current = routeOnly ? (d.privateDnsAutoBest
        ? "Маршрут к Gemini · " + d.privateDnsAutoBest : "Станция 1 использует DNS сети") :
        named ? "Сейчас используется " + host :
        off ? "Защищённый DNS выключен" : "Сейчас используется системный DNS";
      const selected = routeOnly ? Boolean(d.privateDnsAutoBest) : named && d.privateDnsAutoBest === host;
      const auto = d.config?.network?.autoDns !== false;
      const issue = auto && dnsLiveIssue(d.privateDnsLiveIssue);
      let note = "";
      if (d.privateDnsChecking) {
        note = ". Станция сравнивает серверы…";
      } else if (auto && d.privateDnsLocationPending) {
        note = ". Gemini сообщила об ограничении региона. Станция проверит DNS в ближайшую паузу.";
      } else if (issue) {
        note = ". " + issue;
      } else if (auto && d.privateDnsCheckReason === "location" && !d.privateDnsGeminiOk) {
        note = ". " + dnsLiveIssue("location");
      } else if (selected && d.privateDnsLiveVerified === true) {
        note = " · " + dnsLiveReady;
      } else if (selected && d.privateDnsGeminiOk) {
        note = " · TLS до Gemini проверен. Сеанс не подтверждён.";
      }
      $("dnsCurrent").textContent = current + note;
    }
    const choice = $("sysDnsChoice");
    if (!dnsRequestActive && $("sysAutoDns") && typeof d.config?.network?.autoDns === "boolean") {
      $("sysAutoDns").checked = d.config.network.autoDns;
    }
    if (!choice || dnsChoiceDirty || document.activeElement === choice || document.activeElement === $("sysDnsHost")) return;
    const target = named ? (dnsChoices.has(host) ? host : "custom") : (off ? "off" : "opportunistic");
    if (choice.value !== target) choice.value = target;
    $("sysDnsHost").hidden = target !== "custom";
    if (target === "custom") $("sysDnsHost").value = host;
  }

  async function withDnsControls(action) {
    if (dnsRequestActive) return;
    dnsRequestActive = true;
    const controls = ["sysDnsChoice", "sysDnsHost", "sysAutoDns", "btnApplyDns", "btnTestDns",
      "btnFastestDns", "btnWizApplyDns", "wizDnsHost"].map($).filter(Boolean);
    for (const control of controls) control.disabled = true;
    try {
      await action();
    } catch (e) {
      const offline = e.reason === "daemon_unavailable" || e.reason === "network" ||
        (e.status === 503 && /нет связи со станцией|связь со станцией прервалась/i.test(e.message));
      const message = offline || e.status === 409 ? e.message : "Ошибка DNS. " + e.message;
      $("dnsProbeInfo").textContent = message;
      if (offline) $("dnsProbeInfo").dataset.connectionIssue = message;
      showToast(message, true);
    } finally {
      dnsRequestActive = false;
      for (const control of controls) control.disabled = false;
    }
  }

  async function setAutoDns(enabled) {
    await withDnsControls(async () => {
      const saved = await pushPartialConfig({ network: { autoDns: enabled } });
      if (saved?.config?.network?.autoDns !== enabled) {
        $("sysAutoDns").checked = state?.config?.network?.autoDns ?? !enabled;
        $("dnsProbeInfo").textContent = "Станция не подтвердила настройку автоподбора.";
        return;
      }
      $("sysAutoDns").checked = enabled;
      const message = enabled ? "Автоподбор включён. Станция может проверить подключение к Gemini без передачи голоса." : "Автоподбор выключен.";
      $("dnsProbeInfo").textContent = message;
      showToast(message);
    });
  }

  $("sysDnsChoice")?.addEventListener("change", () => {
    dnsChoiceDirty = true;
    $("sysDnsHost").hidden = $("sysDnsChoice").value !== "custom";
  });
  $("sysDnsHost")?.addEventListener("input", () => { dnsChoiceDirty = true; });
  $("sysAutoDns")?.addEventListener("change", () => setAutoDns($("sysAutoDns").checked));
  $("btnApplyDns")?.addEventListener("click", () => {
    const choice = $("sysDnsChoice").value;
    if (choice === "off" || choice === "opportunistic") return applyDnsHost("", choice);
    return applyDnsHost(choice === "custom" ? $("sysDnsHost").value : choice);
  });

  function dnsConnectionLabel(detail) {
    if (detail.dotOk === false) return "защищённый DNS недоступен";
    if (!detail.geminiOk) return "нет связи с Gemini";
    const {dnsMs, tlsMs} = detail;
    if (!Number.isFinite(tlsMs) || tlsMs < 0) return "TLS до Gemini проверен";
    return Number.isFinite(dnsMs) && dnsMs >= 0
      ? `DNS + TLS · ${dnsMs + tlsMs} мс` : `TLS до Gemini · ${tlsMs} мс`;
  }
  function renderDnsProbeDetails(details) {
    for (const option of $("sysDnsChoice").options) {
      const title = dnsChoices.get(option.value);
      if (!title) continue;
      const detail = details[option.value];
      option.textContent = detail ? `${title} — ${dnsConnectionLabel(detail)}` : title;
    }
  }
  async function runDnsCheck(chooseFastest) {
    let result = chooseFastest
      ? await api("/api/system/dns/auto?async=1", "POST", {})
      : await api("/api/system/dns/latency?refresh=1&async=1");
    // Older stations return the complete result from the first request.
    const deadline = Date.now() + 120000;
    while (result?.pending && result.jobId) {
      if (Date.now() >= deadline) throw new Error("Проверка ещё идёт. Статус обновится автоматически.");
      await new Promise(resolve => setTimeout(resolve, 900));
      result = await api("/api/system/dns/result?id=" + encodeURIComponent(result.jobId));
    }
    return result;
  }
  async function checkDnsLatency(chooseFastest) {
    await withDnsControls(async () => {
      const info = $("dnsProbeInfo");
      info.textContent = chooseFastest ? "Подбираем DNS для Gemini…" : "Сравниваем соединения с Gemini…";
      if (chooseFastest) {
        const res = await runDnsCheck(true);
        const details = {};
        for (const c of res.candidates || []) details[c.host] = c;
        renderDnsProbeDetails(details);
        if (!res.ok || !res.selectedHost) throw new Error(res.error || dnsLiveIssue(res.liveIssue) || "Подходящий сервер не найден.");
        dnsChoiceDirty = false;
        const applied = res.mode === "hostname" && res.host === res.selectedHost;
        const title = applied ? "Сервер станции" : "Маршрут к Gemini";
        const detail = details[res.selectedHost] || res;
        const live = res.liveVerified === true ? dnsLiveReady + "." : "Сеанс Gemini Live не подтверждён.";
        info.textContent = `${title} — ${res.selectedHost} · ${dnsConnectionLabel(detail)}. ${live}`;
        showToast(info.textContent);
        await refreshStatus();
        return;
      }
      const data = await runDnsCheck(false);
      const details = data.details || {};
      renderDnsProbeDetails(details);
      const best = details[data.bestHost];
      info.textContent = best?.geminiOk && best.dotOk !== false
        ? `${data.bestHost} · ${dnsConnectionLabel(best)}. Настройки не изменены.`
        : Object.values(details).some(d => d.dotOk)
          ? "Защищённый DNS отвечает, но соединение с Gemini не подтверждено. Настройки не изменены."
          : "Серверы защищённого DNS не ответили. Проверьте подключение станции к сети. Настройки не изменены.";
    });
  }
  $("btnTestDns")?.addEventListener("click", () => checkDnsLatency(false));
  $("btnFastestDns")?.addEventListener("click", () => checkDnsLatency(true));
  $("btnWizApplyDns")?.addEventListener("click", () => {
    const host = $("wizDnsHost").value.trim();
    if (host) return applyDnsHost(host);
    return $("sysAutoDns").checked ? checkDnsLatency(true) : setAutoDns(true);
  });
  $("wizAgentStep2")?.addEventListener("change", (e) => toggleAgentFromWizard(e.target.checked, e.target));

  // Serialize quick changes over Bluetooth. Only retry fields changed in this
  // wizard session. A hidden control's HTML default must never reach /api/config.
  function createWizardSaves(push, report) {
    let tail = Promise.resolve(), unsaved = {}, queued = 0;
    const pending = () => queued > 0 || Object.keys(unsaved).length > 0;
    const save = (patch, message = "") => {
      queued++;
      report("busy");
      const run = async () => {
        for (const [section, values] of Object.entries(patch)) {
          unsaved[section] = {...unsaved[section], ...values};
        }
        try {
          if (!Object.keys(unsaved).length) return true;
          if (!await push(unsaved, message)) return false;
          unsaved = {};
          return true;
        } finally {
          if (!--queued) report(pending() ? "failed" : "saved");
        }
      };
      tail = tail.then(run, run);
      return tail;
    };
    return {save, pending, clear() { if (!queued) unsaved = {}; }};
  }

  const wizardSaves = createWizardSaves(pushPartialConfig, (phase) => {
    const status = $("wizSaveStatus");
    if (!status) return;
    status.dataset.phase = phase;
    status.textContent = phase === "busy" ? "Сохраняем…"
      : phase === "failed" ? "Не сохранено. При завершении попробуем снова." : "Сохранено";
  });

  function buildWizAssistantPatch() {
    const key = $("wizApiKey")?.value.trim();
    const openai = $("wizProvider")?.value === "openai";
    const patch = {};
    if (key) patch[openai ? "openaiApiKey" : "geminiApiKey"] = key;
    if (!openai && wizProxyEdited) patch.geminiProxyHost = $("wizProxyHost").value.trim();
    return patch;
  }

  async function saveWizardFields() {
    if (wizardSaves.pending() && !await wizardSaves.save({})) return false;
    const patch = buildWizAssistantPatch();
    if (!Object.keys(patch).length) return true;
    // Keep credentials out of the autosave/retry queue.
    if (!await pushPartialConfig({assistant: patch})) return false;
    if ($("wizApiKey")) $("wizApiKey").value = "";
    wizProxyEdited = false;
    return true;
  }
  $("wizProxyHost")?.addEventListener("input", () => { wizProxyEdited = true; });

  document.querySelectorAll("#wizPromptPresets .seg, #astPromptPresets .seg").forEach((b) => {
    b.addEventListener("click", async () => {
      const p = WIZ_PROMPTS[b.dataset.preset];
      if (!p) return;
      if ($("astPrompt")) $("astPrompt").value = p;
      syncPromptPresetButtons(p);
      const save = b.closest("#wizPromptPresets") ? wizardSaves.save : pushPartialConfig;
      await save({ assistant: { systemPrompt: p } }, `Характер «${b.textContent}» сохранён`);
    });
  });
  if ($("astPrompt")) {
    $("astPrompt").addEventListener("input", () => syncPromptPresetButtons($("astPrompt").value));
  }

  if ($("wizProvider")) {
    $("wizProvider").addEventListener("change", () => {
      const choice = $("wizProvider").value;
      const selection = assistantSelection(choice);
      $("astMode").value = choice;
      wizBannerSig = "";
      $("wizApiKey").value = "";
      $("wizApiKey").type = "password";
      $("btnWizToggleKey").textContent = "Показать";
      showRouting();
      applyProviderFields();
      wizardSaves.save({assistant: {...selection, enabled: true}},
        "Сохранено · " + $("wizProvider").selectedOptions[0].textContent);
      if (state) syncWizardTelemetry(state, false);
    });
  }
  if ($("btnWizTestGemini")) {
    $("btnWizTestGemini").addEventListener("click", async () => {
      const button = $("btnWizTestGemini");
      button.disabled = true;
      try {
        const basePid = providerOf({ mode: $("wizProvider").value });
        const pid = isChatGptOAuthActive() ? "chatgpt_oauth" : basePid;
        const body = buildAssistantTestBody(pid, "wiz");
        if (!await saveWizardFields()) return;
        await runAssistantTest(pid, body, $("wizGeminiBanner"));
      } finally { button.disabled = false; }
    });
  }
  if ($("btnWizTestSay")) $("btnWizTestSay").addEventListener("click", triggerAlice);

  $("wizName")?.addEventListener("change", (e) => {
    const name = e.target.value.trim() || "Алиса";
    e.target.value = name;
    wizardSaves.save({assistant: {name}});
  });
  $("wizVoice")?.addEventListener("change", (e) => {
    const field = isChatGptOAuthActive() ? "openaiOauthVoice"
      : $("wizProvider").value === "openai" ? "openaiVoice" : "voiceName";
    wizardSaves.save({assistant: {[field]: e.target.value}});
  });
  $("wizWakeEn")?.addEventListener("change", (e) =>
    wizardSaves.save({assistant: {wakeWordEnabled: e.target.checked}}));
  if ($("btnWizYmOAuth")) {
    $("btnWizYmOAuth").addEventListener("click", async () => {
      const inp = $("wizYmToken");
      const tok = inp ? inp.value.trim() : "";
      if (!tok) return;
      await sendMusicCmd({ cmd: "music_oauth", token: tok, autoPlay: false }, "Токен передан Яндекс Музыке");
      if (inp) inp.value = "";
    });
  }
  if ($("btnWizYmTv")) $("btnWizYmTv").addEventListener("click", () => sendMusicCmd({ cmd: "launch_music", tab: "auth", openLogin: true }, "Запрос на открытие входа на ТВ отправлен"));
  if ($("btnWizYmWave")) $("btnWizYmWave").addEventListener("click", () => sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну..."));
  $("wizAudioRoute")?.addEventListener("change", (e) =>
    wizardSaves.save({audio: {outputRoute: e.target.value}}));
  $("wizEqPreset")?.addEventListener("change", (e) =>
    wizardSaves.save({audio: {eqPreset: e.target.value}}));
  document.querySelectorAll("#wizColorSwatches .wiz-swatch").forEach((b) => {
    b.addEventListener("click", () => {
      const col = b.dataset.color || "#00d4ff";
      if ($("wizRingColor")) $("wizRingColor").value = col;
      document.querySelectorAll("#wizColorSwatches .wiz-swatch").forEach((el) => {
        el.classList.toggle("active", b === el);
        el.setAttribute("aria-pressed", String(b === el));
      });
      wizardSaves.save({ledRing: {color: col}});
    });
  });
  $("wizRingMode")?.addEventListener("change", (e) =>
    wizardSaves.save({ledRing: {mode: e.target.value}}));
  $("wizRingColor")?.addEventListener("change", (e) =>
    wizardSaves.save({ledRing: {color: e.target.value}}));
  $("wizAutoBri")?.addEventListener("change", (e) =>
    wizardSaves.save({ledRing: {autoBrightness: e.target.checked}}));
  $("wizActShort")?.addEventListener("change", (e) =>
    wizardSaves.save({input: {actionShort: e.target.value}}));
  if ($("btnWizCecWake")) {
    $("btnWizCecWake").addEventListener("click", () => api("/api/remote/cec", "POST", { cmd: "wakeup" }).then(() => showToast("Команда включения отправлена ТВ")).catch(() => {}));
  }
  if ($("btnWizStartupShow")) {
    $("btnWizStartupShow").addEventListener("click", async () => {
      try {
        await api("/api/system/startup_show", "POST", { force: true });
        showToast("Запущено стартовое свето-звуковое шоу!");
      } catch (e) { showToast("Ошибка запуска шоу: " + e.message, true); }
    });
  }
  if ($("btnWizRestartDaemon")) {
    $("btnWizRestartDaemon").addEventListener("click", async () => {
      if (!confirm("Перезапустить демон openstationd сейчас? Панель восстановится через 2-3 секунды.")) return;
      try {
        await api("/api/system/restart_daemon", "POST", {});
        showToast("Демон перезагружается...");
      } catch (e) { showToast("Ошибка рестарта: " + e.message, true); }
    });
  }
  if ($("btnWizFinish")) {
    $("btnWizFinish").addEventListener("click", async () => {
      if ($("btnWizFinish").disabled) return;
      if ((configPushInFlight && !wizardSaves.pending()) || $("btnWizTestGemini")?.disabled ||
          $("wizTimezone")?.disabled || $("wizAgentStep2")?.disabled)
        return showToast("Дождитесь сохранения настроек.", true);
      const buttons = ["btnWizFinish", "btnWizPrev", "btnWizSkip", "btnWizClose", "wizJump"].map($).filter(Boolean);
      buttons.forEach(el => { el.disabled = true; });
      const main = $("wizMain");
      if (main) main.inert = true;
      try {
        if (!await saveWizardFields()) return;
        const next = await api("/api/setup/complete", "POST", {});
        if (next.ok === false || next.config?.setupCompleted !== true)
          throw Error("Станция не подтвердила завершение настройки.");
        applyTelemetry(next, true);
        closeWizard(true);
        showToast("Настройка завершена! Станция готова.");
      } catch (e) {
        showToast("Ошибка завершения: " + e.message, true);
      } finally {
        if (main) main.inert = false;
        buttons.forEach(el => { el.disabled = false; });
      }
    });
  }
  async function copyTextSafe(txt, inpEl) {
    if (navigator.clipboard && window.isSecureContext) {
      try {
        await navigator.clipboard.writeText(txt);
        return true;
      } catch {}
    }
    if (inpEl) {
      inpEl.focus();
      inpEl.select();
      try { inpEl.setSelectionRange(0, txt.length); } catch {}
      try {
        if (document.execCommand("copy")) return true;
      } catch {}
    }
    try {
      const ta = document.createElement("textarea");
      ta.value = txt;
      ta.setAttribute("readonly", "");
      ta.style.cssText = "position:fixed;left:-9999px;top:0;opacity:0;pointer-events:none;";
      document.body.appendChild(ta);
      ta.focus();
      ta.select();
      try { ta.setSelectionRange(0, txt.length); } catch {}
      const ok = document.execCommand("copy");
      document.body.removeChild(ta);
      if (ok) return true;
    } catch {}
    return false;
  }

  async function runWifiAdbAction(payload, toastOk) {
    wifiAdbBusy = true;
    applyWifiAdbState(state?.wifiAdb || {}, state || {});
    try {
      const next = await api("/api/system/wifi_adb", "POST", payload);
      wifiAdbBusy = false;
      applyTelemetry(next, false);
      if (next && next.ok === false) {
        showToast(next.error || "Не удалось применить настройки Wi-Fi ADB", true);
      } else if (toastOk) {
        showToast(toastOk, false);
      }
    } catch (e) {
      wifiAdbBusy = false;
      applyWifiAdbState(state?.wifiAdb || {}, state || {});
      showToast("Ошибка Wi-Fi ADB: " + e.message, true);
    }
  }

  if ($("btnCopyWifiAdb")) {
    $("btnCopyWifiAdb").addEventListener("click", async () => {
      const inp = $("wifiAdbCmd");
      const val = inp ? inp.value.trim() : "";
      if (!val) return;
      const copied = await copyTextSafe(val, inp);
      showToast(copied ? ("Скопировано: " + val) : "Выделите и скопируйте команду вручную", !copied);
    });
  }
  if ($("wifiAdbEnabled")) {
    $("wifiAdbEnabled").addEventListener("change", () => {
      const on = $("wifiAdbEnabled").checked;
      runWifiAdbAction(
        { enabled: on, action: on ? "enable" : "disable" },
        on ? "Wi-Fi ADB включён" : "Wi-Fi ADB отключён (оставлен USB ADB)"
      );
    });
  }
  if ($("btnRestartWifiAdb")) {
    $("btnRestartWifiAdb").addEventListener("click", () => {
      runWifiAdbAction({ action: "restart" }, "Служба ADB перезапущена");
    });
  }
  if ($("btnRestartDaemon")) {
    $("btnRestartDaemon").addEventListener("click", async () => {
      if (!confirm("Перезапустить службу управления на станции? Связь восстановится через 2-3 секунды.")) return;
      try {
        await api("/api/system/restart_daemon", "POST", {});
        showToast("Служба перезапускается...");
      } catch (e) { showToast("Ошибка: " + e.message, true); }
    });
  }
  // Keep the exact driver identifier as the value, including any 4:2:0 suffix.
  function displayModeInfo(value) {
    const raw = String(value || "");
    const match = raw.match(/^(?:(\d{3,4})x)?(\d{3,4}|4k2k|smpte)([pi]?)(\d{2,3})hz(420)?$/i);
    if (!match) return { raw, label: raw, height: 0, hz: 0, uhd: false };
    const [, width, lines, scan, rate, chroma] = match;
    const cinema = /^smpte$/i.test(lines) || width === "4096";
    const height = Number(lines) || 2160;
    const uhd = height === 2160 && (!width || +width >= 3840);
    const size = uhd ? (cinema ? "4K DCI" : "4K UHD") :
      width ? width + " × " + height : height + (scan || "p").toLowerCase();
    const label = size + " · " + rate + " Гц" + (chroma ? " · 4:2:0" : "");
    return { raw, label, height, hz: +rate, uhd };
  }

  let hdmiBusy = false;
  let hdmiCurrent = "";
  const hdmiSelect = $("hdmiDisplayMode");
  const hdmiApply = $("btnHdmiModeApply");
  const hdmiReload = $("btnHdmiModeRefresh");
  const hdmiNative = $("btnHdmiNative");

  function hdmiState(busy) {
    hdmiBusy = busy;
    hdmiSelect.disabled = busy || !hdmiSelect.value && hdmiSelect.options.length <= 1;
    hdmiApply.disabled = busy || !hdmiSelect.value || hdmiSelect.value === hdmiCurrent;
    hdmiReload.disabled = busy;
    if (hdmiNative) hdmiNative.disabled = busy;
    hdmiReload.textContent = busy ? "Проверяем…" : "Обновить";
  }

  async function loadHdmiDisplayModes() {
    if (!hdmiSelect || !hdmiApply || !hdmiReload || hdmiBusy || isMidi || isOne) return;
    const badge = $("hdmiDisplayBadge");
    const hint = $("hdmiDisplayHint");
    const pending = hdmiSelect.value !== hdmiCurrent ? hdmiSelect.value : "";
    hdmiState(true);
    try {
      const r = await api("/api/display/modes");
      if (!r.ok || !Array.isArray(r.modes)) throw new Error();
      const names = r.connected === false ? [] : [...new Set(r.modes.filter(
        m => typeof m === "string" && /^[\w-]{3,31}$/.test(m) && /\d/.test(m)))];
      const modes = r.connected === false ? [] : r.choices ??
        names.map(displayModeInfo).sort((a, b) => b.height - a.height || b.hz - a.hz);
      hdmiCurrent = r.connected === false ? "" : r.selection || r.current || "";
      badge.textContent = hdmiCurrent ? r.currentLabel || displayModeInfo(hdmiCurrent).label : "—";
      if (hdmiNative) hdmiNative.hidden = !r.choices || r.connected === false;
      hdmiSelect.replaceChildren();
      if (!modes.length) {
        const unplugged = r.connected === false;
        hdmiSelect.add(new Option(unplugged ? "ТВ не подключён" : "Нет доступных режимов", ""));
        hint.textContent = unplugged ? "Подключите телевизор по HDMI и нажмите «Обновить»." : r.modeHint ||
          "Не удалось получить список режимов. Включите ТВ, выберите вход HDMI и нажмите «Обновить».";
        return;
      }
      const selected = names.includes(pending) ? pending : names.includes(hdmiCurrent) ? hdmiCurrent : "";
      if (!selected || r.currentOnly) hdmiSelect.add(new Option(r.currentOnly ? r.currentLabel + " · сейчас" : "Выберите режим", ""));
      for (const mode of modes) {
        const label = mode.label + (mode.raw === r.preferred ? " · ТВ" : "");
        hdmiSelect.add(new Option(label, mode.raw));
      }
      hdmiSelect.value = selected;
      const uhd = modes.filter(m => m.uhd);
      if (r.modeHint) hint.textContent = r.modeHint;
      else if (uhd.length) {
        hint.textContent = "4K доступно. Частота до " + uhd[0].hz + " Гц." +
          (uhd[0].hz < 50 && modes.some(m => m.height === 1080 && m.hz >= 50)
            ? " Для более плавного движения выберите 1080p с высокой частотой." : "");
      } else {
        const why = r.edidError ? "Станция не смогла прочитать данные экрана." :
          r.edid4k ? "Телевизор сообщает о 4K, но драйвер станции не предложил этот режим." :
          "В списке режимов этого HDMI-подключения нет 4K.";
        hint.textContent = why + " Если ТВ поддерживает 4K, проверьте настройки входа HDMI, подключите станцию напрямую и нажмите «Обновить».";
      }
    } catch {
      if (hdmiNative) hdmiNative.hidden = true;
      hdmiSelect.replaceChildren(new Option("Нет данных", ""));
      badge.textContent = "—";
      hint.textContent = "Не удалось проверить HDMI. Повторите запрос.";
    } finally { hdmiState(false); }
  }
  if (hdmiSelect && hdmiApply && hdmiReload) {
    hdmiSelect.addEventListener("change", () => hdmiState(hdmiBusy));
    hdmiNative?.addEventListener("click", async () => {
      hdmiState(true);
      try {
        await api("/api/display/settings", "POST", {});
        showToast("Выберите разрешение на ТВ и нажмите «Обновить» в панели.");
      } catch {
        showToast("Не удалось открыть настройки экрана на ТВ.", true);
      } finally { hdmiState(false); }
    });
    hdmiReload.addEventListener("click", loadHdmiDisplayModes);
    document.addEventListener("visibilitychange", () => {
      if (!document.hidden && document.body.classList.contains("tab-system")) loadHdmiDisplayModes();
    });
    hdmiApply.addEventListener("click", async () => {
      const mode = hdmiSelect.value;
      if (hdmiBusy || !mode || mode === hdmiCurrent) return;
      hdmiState(true);
      try {
        const r = await api("/api/display/mode", "POST", { mode });
        if (r.appliedNow) showToast("Режим HDMI изменён на " + (r.activeLabel || displayModeInfo(r.activeMode || mode).label));
        else showToast("Станция пока не подтвердила новый режим HDMI. Проверьте изображение.", true);
      } catch {
        showToast("Не удалось переключить HDMI. Проверьте список доступных режимов.", true);
      } finally {
        hdmiSelect.value = "";
        hdmiState(false);
        await loadHdmiDisplayModes();
      }
    });
  }
  if ($("btnRebootStation")) {
    $("btnRebootStation").addEventListener("click", async () => {
      if (!confirm(`Перезагрузить ${ruStationLabel()}? Панель станет недоступна на ~30 секунд.`)) return;
      try {
        await api("/api/system/reboot", "POST", {});
        showToast("Запрос на перезагрузку отправлен");
      } catch (e) { showToast("Ошибка: " + e.message, true); }
    });
  }
  if ($("badgeOtaUpdate")) {
    $("badgeOtaUpdate").addEventListener("click", () => {
      switchTab("system");
      $("otaCard")?.scrollIntoView({ behavior: "smooth", block: "center" });
    });
  }
  async function requestOta(action, body) {
    const before = state?.ota;
    otaRequest = true;
    applyOtaState(before, state?.firmwareVersion);
    try {
      const r = await api("/api/ota/" + action, "POST", body);
      // The WebSocket may already have delivered the final result of a quick check.
      if (state && r?.ota && (state.ota === before || !r.ota.busy || state.ota?.busy ||
          state.ota?.releaseTrack !== r.ota.releaseTrack)) state.ota = r.ota;
      if (r?.ok !== true || (action === "check" && r.started !== true)) {
        throw new Error(r?.message || r?.error || (r?.ota?.busy ? "Станция уже проверяет обновления." : "Станция не подтвердила запрос."));
      }
      if (body.releaseTrack && r.ota?.releaseTrack !== body.releaseTrack) {
        throw new Error("Станция не подтвердила канал обновлений. Проверьте подключение и повторите.");
      }
      if (action === "install") {
        otaPendingRestart = true;
        showToast(r.message || "Начинаем установку…");
      } else if (body.releaseTrack) {
        showToast(body.releaseTrack === "beta" ? "Выбран канал «Бета»" : "Выбран стабильный канал");
      } else {
        showToast("Проверяем обновления…");
      }
    } catch (e) {
      showToast((action === "install" ? "Ошибка установки. " : "Ошибка проверки. ") + e.message, true);
    } finally {
      otaRequest = false;
      applyOtaState(state?.ota, state?.firmwareVersion);
    }
  }
  function checkOta(nextTrack, includeSettings = false) {
    const {track, locked} = otaControls(state?.ota || {});
    if (locked) return;
    if (nextTrack) {
      if (!track || track === nextTrack || !["stable", "beta"].includes(nextTrack)) return;
      // Changing only the track must not overwrite repository or automatic check settings.
      return requestOta("check", {releaseTrack: nextTrack});
    }
    return requestOta("check", includeSettings ? {
      repo: $("otaRepo")?.value.trim() || "Olegu621/OPENSTATION",
      branch: $("otaBranch")?.value.trim() || "main",
      autoCheck: $("otaAutoCheck")?.checked ?? true,
      syncBootanimation: $("otaSyncBootanim")?.checked ?? true
    } : {});
  }
  function triggerOtaInstall(force) {
    const ota = state?.ota || {};
    const {track, locked, available, reinstall} = otaControls(ota);
    if (locked || !(force ? reinstall : available)) return;
    const ver = ota.latestVersion || ota.installedVersion || state?.firmwareVersion;
    const target = editionName() + (ver ? " v" + ver : "") + (track === "beta" ? " (бета)" : "");
    const msg = force
      ? `Переустановить ${target}? Станция перезагрузится.`
      : sameOtaVersion(state?.ota, state?.firmwareVersion)
        ? `Заменить сборку ${target}? Локальные изменения в компонентах будут заменены. Станция перезагрузится.`
        : `Установить обновление ${target}? Станция перезагрузится.`;
    if (!confirm(msg)) return;
    const body = {force: !!force};
    if (track) {
      body.releaseTrack = track;
      body.version = ota.latestVersion;
      if (ota.latestBuildTime) body.buildTime = ota.latestBuildTime;
    }
    return requestOta("install", body);
  }
  for (const button of document.querySelectorAll("#otaTrackChoices [data-track]")) {
    button.addEventListener("click", () => checkOta(button.dataset.track));
  }
  $("btnOtaCheck")?.addEventListener("click", () => checkOta(null, true));
  $("btnWizOtaCheck")?.addEventListener("click", () => checkOta());
  $("btnWizOtaInstall")?.addEventListener("click", () => triggerOtaInstall(false));
  if ($("btnOtaInstall")) $("btnOtaInstall").addEventListener("click", () => triggerOtaInstall(false));
  if ($("btnOtaReinstall")) $("btnOtaReinstall").addEventListener("click", () => triggerOtaInstall(true));
  window.addEventListener("hashchange", () => {
    const hs = parseWizardHashStep();
    if (hs) openWizard(hs);
  });

  // ===================== Связь со станцией и мини-плеер =====================
  let connFails = 0;
  let daemonOffline = false;
  function setConn(ok, error) {
    if (ok) {
      daemonOffline = false;
      const info = $("dnsProbeInfo");
      if (info?.dataset.connectionIssue) {
        if (info.textContent === info.dataset.connectionIssue) info.textContent = "";
        delete info.dataset.connectionIssue;
      }
    } else if (error?.reason === "daemon_unavailable") {
      daemonOffline = true;
      startHttpFallbackPoll();
    }
    connFails = ok ? 0 : connFails + 1;
    const off = daemonOffline || (!ok && connFails >= 2);
    if ($("connBanner")) $("connBanner").hidden = !off;
    panel.connected(ok);
    if ($("connBannerTitle")) $("connBannerTitle").textContent = daemonOffline
      ? "Служба OpenStation не отвечает" : "Станция не отвечает";
    if ($("connBannerSub")) $("connBannerSub").textContent = daemonOffline
      ? "Bluetooth подключён. Ждём ответа службы…"
      : `Переподключаемся… попытка ${connFails} · ${location.host}`;
    document.body.classList.toggle("offline", off);
  }
  if ($("btnConnRetry")) {
    $("btnConnRetry").addEventListener("click", () => {
      if (!ws || ws.readyState > 1) connectWs();
      pollStatus(true);
    });
  }

  document.querySelectorAll("[data-mini-cmd]").forEach((b) => {
    b.addEventListener("click", () => {
      const t = $(b.dataset.miniCmd);
      if (t) t.click();
    });
  });
  document.querySelectorAll(".mini-player .mini-cover, .mini-player .mini-meta").forEach((el) => {
    el.addEventListener("click", () => {
      const m = state?.music || {};
      const active = Boolean(m.playing || m.paused || m.buffering);
      const targetProv = active ? m.sourceType : (m.preferredProvider || voiceMusicProvider || (isMidi ? "radio" : "yandex"));
      if (targetProv === "external") {
        if (m.externalPackage) {
          api("/api/music/external/command", "POST", { action: "open", package: m.externalPackage })
            .then(() => showToast(`Открываем ${m.sourceLabel || "плеер"} на ТВ`))
            .catch(() => switchTab("remote"));
        } else {
          switchTab("remote");
        }
        return;
      }
      if (targetProv === "radio") openRadioFromLink = true;
      else if (targetProv === "soundcloud") openSoundCloudFromLink = true;
      else if (targetProv === "spotify") openSpotifyFromLink = true;
      else if (currentMusicProvider !== targetProv) renderMusicProvider(targetProv || "yandex");
      switchTab("music");
      window.scrollTo({ top: 0, behavior: "smooth" });
    });
  });

  if ($("btnMusicTvLogin")) {
    $("btnMusicTvLogin").addEventListener("click", () => sendMusicCmd({ cmd: "launch_music", tab: "auth", openLogin: true }, "Экран входа открыт на ТВ"));
  }
  if ($("btnMusicPlaylistOfDay")) {
    $("btnMusicPlaylistOfDay").addEventListener("click", () => {
      api("/api/music/ym_play_exact", "POST", { kind: "playlist_of_the_day" })
        .then(() => showToast("Запускаем «Плейлист дня»"))
        .catch((e) => showToast("Плейлист дня: " + e.message, true));
    });
  }
  // Only the active login attempt may update the view. Poll serially so a slow
  // Bluetooth response never starts a second token exchange in parallel.
  function createMusicLogin(request, render) {
    let generation = 0, timer, controller;
    const stop = () => {
      generation++;
      clearTimeout(timer);
      controller?.abort();
      controller = null;
    };
    const cancel = () => { stop(); render("idle"); };
    async function start() {
      stop();
      const id = generation;
      const active = () => id === generation;
      const finish = (phase, data) => {
        if (active()) { stop(); render(phase, data); }
      };
      const post = async (action, body) => {
        const current = controller = new AbortController();
        const timeout = setTimeout(() => current.abort(), 20000);
        try {
          return await request("/api/music/yandex/oauth/" + action, "POST", body, current.signal);
        } finally {
          clearTimeout(timeout);
          if (current === controller) controller = null;
        }
      };
      render("starting");
      try {
        const response = await post("start", {});
        if (!active()) return;
        const code = String(response.user_code || "").trim();
        const device = response.device_code;
        if (!code || !device) throw Error(response.error || "Яндекс не прислал код. Повторите попытку.");
        const until = Date.now() + Math.max(1, Number(response.expires_in) || 300) * 1000;
        let interval = Math.max(3, Number(response.interval) || 5) * 1000;
        let failures = 0;
        render("waiting", {code, url:response.verification_url || response.verification_uri});
        const later = () => {
          if (active()) timer = setTimeout(poll, Math.max(0, Math.min(interval, until - Date.now())));
        };
        async function poll() {
          if (!active()) return;
          if (Date.now() >= until) return finish("error", Error("Срок действия кода истёк. Запросите новый."));
          try {
            const result = await post("poll", {device_code:device});
            if (!active()) return;
            if (result.status === "authorized") return finish("authorized");
            if (result.status !== "pending") return finish("error", Error(result.error || "Яндекс не подтвердил вход."));
            if (result.error === "slow_down") interval += 5000;
            if (failures) render("restored");
            failures = 0;
          } catch (error) {
            if (!active()) return;
            if (error.reason === "launcher" || (error.status && error.status < 500 && error.status !== 429) ||
                ++failures > 3) return finish("error", error);
            render("reconnecting");
            if (error.status === 429) interval += 5000;
          }
          later();
        }
        later();
      } catch (error) { finish("error", error); }
    }
    return {start, cancel};
  }

  const musicLogin = createMusicLogin(api, (phase, data) => {
    const box = $(loginInWizard ? "wizMusicCodeBox" : "musicWebOAuthBox");
    const start = $(loginInWizard ? "btnWizYmCode" : "btnMusicWebLogin");
    if (!box || !start) return;
    if (phase === "reconnecting" || phase === "restored") {
      const status = $("musicLoginWait");
      if (status) status.textContent = phase === "reconnecting"
        ? "Связь прервалась. Пробуем ещё раз…" : "Ждём подтверждения в Яндексе…";
      return;
    }
    box.hidden = phase === "idle";
    box.dataset.state = phase;
    box.replaceChildren();
    start.hidden = phase === "waiting" || phase === "starting";
    start.textContent = phase === "error" ? "Запросить новый код" : "Получить код";
    const add = (tag, text, cls) => {
      const element = document.createElement(tag);
      element.textContent = text;
      if (cls) element.className = cls;
      if (tag === "button") element.type = "button";
      box.append(element);
      return element;
    };
    if (phase === "starting") add("p", "Получаем код у Яндекса…");
    if (phase === "waiting" || phase === "error") requestAnimationFrame(() => {
      if (box.dataset.state === phase && box.getClientRects().length) box.scrollIntoView({block:"center"});
    });
    if (phase === "error") {
      const network = data.reason === "network" || (!data.reason && (!data.status || data.status >= 500));
      add("p", network
        ? "Нет связи с Яндексом. Проверьте подключение станции к интернету по Wi-Fi или кабелю."
        : data.message);
      if (network && window.OpenStationNative?.openWifiSetup) {
        add("button", "Настроить Wi-Fi", "btn").onclick = () => window.OpenStationNative.openWifiSetup();
      }
    }
    if (phase === "waiting") {
      add("p", "Скопируйте код и введите его на сайте Яндекса");
      add("strong", data.code, "login-code");
      const copy = add("button", "Скопировать код", "btn");
      copy.onclick = async () => {
        copy.textContent = (await copyTextSafe(data.code)) ? "Скопировано" : "Выделите код вручную";
      };
      const link = add("a", "Открыть Яндекс", "btn btn-accent");
      link.href = "https://ya.ru/device";
      try {
        const url = new URL(data.url);
        if (["https://ya.ru","https://yandex.ru","https://oauth.yandex.ru","https://passport.yandex.ru"]
            .includes(url.origin)) link.href = url.href;
      } catch {}
      if (!window.OpenStationNative) link.target = "_blank";
      link.rel = "noopener noreferrer";
      add("p", "Ждём подтверждения в Яндексе…", "hint").id = "musicLoginWait";
    }
    if (phase === "authorized") {
      add("p", "Вход подтверждён. Подключаем плеер…");
      showToast("Вход в Яндекс подтверждён");
    } else if (start.hidden) {
      add("button", "Отменить", "btn btn-sm").onclick = musicLogin.cancel;
    }
  });
  function beginMusicLogin(inWizard) {
    musicLogin.cancel();
    loginInWizard = inWizard;
    musicLogin.start();
  }
  $("btnMusicWebLogin")?.addEventListener("click", () => beginMusicLogin(false));
  $("btnWizYmCode")?.addEventListener("click", () => beginMusicLogin(true));
  $("btnWizYmTv")?.addEventListener("click", musicLogin.cancel);
  $("btnMusicTvLogin")?.addEventListener("click", musicLogin.cancel);
  window.addEventListener("pagehide", musicLogin.cancel);
  function extractYandexToken(raw) {
    const s = String(raw || "").trim();
    const m = s.match(/access_token=([^&\s#]+)/i);
    if (m && m[1]) {
      try { return decodeURIComponent(m[1]); } catch { return ""; }
    }
    return s.replace(/^(OAuth|Bearer)\s+/i, "").trim();
  }
  if ($("btnPushMusicLoginOAuth")) {
    $("btnPushMusicLoginOAuth").addEventListener("click", async () => {
      const inp = $("musicLoginOAuthInput");
      const tok = extractYandexToken(inp ? inp.value : "");
      if (!tok) { showToast("Проверьте токен или ссылку", true); return; }
      musicLogin.cancel();
      await sendMusicCmd({ cmd: "music_oauth", token: tok, autoPlay: true }, "Токен передан плееру");
      if (inp) inp.value = "";
    });
  }

  // ===================== Имя ассистента и подбор голоса =====================
  const MALE_VOICES = new Set(["Puck", "Charon", "Fenrir", "Orus"]);
  const FEMALE_VOICES = new Set(["Aoede", "Kore", "Leda", "Zephyr"]);
  function inferGender(name, hintGender) {
    if (hintGender === "male" || hintGender === "female") return hintGender;
    const l = (name || "").trim().toLowerCase();
    if (/(джарвис|jarvis|макс|max|марк|алекс|олег|иван|арт[её]м|борис|денис|виктор|дмитрий|орион|orion|кеша|барс|робот|greg|alex|steve|tony|ultron|david|john|peter)/.test(l)) return "male";
    return "female";
  }
  async function applyAssistantNameChoice(rawName, hintGender, save = pushPartialConfig) {
    const clean = (rawName || "").trim() || "Алиса";
    const wantGender = inferGender(clean, hintGender);
    if ($("astName")) $("astName").value = clean;
    if ($("wizName")) $("wizName").value = clean;

    const pid = providerOf({ mode: uiProviderMode() });
    const oauthActive = isChatGptOAuthActive();
    const voicePid = (pid === "openai" || oauthActive) ? "openai" : "gemini";
    const voiceEl = $("astVoice") || $("wizVoice");
    let voice = voiceEl ? voiceEl.value : "";
    const genderOk = wantGender === "male" ? isMaleVoice(voice, voicePid) : isFemaleVoice(voice, voicePid);
    if (!genderOk) voice = defaultVoiceFor(voicePid, wantGender);
    syncAssistantNameLabels(clean);
    const patch = { name: clean, applyPersona: true };
    dirtySections.delete("assistantVoice");
    if (state?.assistant?.profileOverride?.active) {
      // Let the station resolve built-in and custom presets. A fallback is
      // only needed for a free-form name that changes the voice gender.
      if (!genderOk) patch.fallbackVoice = voice;
      await save({ assistant: patch }, `Ассистент переименован: «${clean}»`);
      return;
    }
    if ($("astVoice")) $("astVoice").value = voice;
    if (oauthActive) {
      if ($("astOauthVoice")) $("astOauthVoice").value = voice;
    }
    if ($("wizVoice")) {
      $("wizVoice").value = voice;
    }

    if (oauthActive) patch.openaiOauthVoice = voice;
    else if (pid === "openai") patch.openaiVoice = voice;
    else patch.voiceName = voice;
    await save({ assistant: patch }, `Ассистент переименован: «${clean}»`);
  }
  if ($("btnApplyAstName")) {
    $("btnApplyAstName").addEventListener("click", () => applyAssistantNameChoice($("astName")?.value, ""));
  }
  if ($("astName")) {
    $("astName").addEventListener("keydown", (e) => {
      if (e.key === "Enter") {
        e.preventDefault();
        applyAssistantNameChoice($("astName").value, "");
      }
    });
  }
  document.querySelectorAll("#astNamePresets .seg, #wizNamePresets .seg").forEach((b) => {
    b.addEventListener("click", () => applyAssistantNameChoice(b.dataset.aname, b.dataset.gender,
      b.closest("#wizNamePresets") ? wizardSaves.save : pushPartialConfig));
  });
  document.querySelectorAll("#astWakePhrasePresets .seg, #wizWakePhrasePresets .seg").forEach((b) => {
    b.addEventListener("click", async () => {
      if (b.disabled) return;
      const phrase = b.dataset.wphrase === "yandex" ? "yandex" : "alisa";
      syncWakePhraseUI(phrase);
      syncAssistantNameLabels($("astName")?.value || "Алиса");
      const save = b.closest("#wizWakePhrasePresets") ? wizardSaves.save : pushPartialConfig;
      await save(
        { assistant: { wakePhrase: phrase } },
        `Слово активации: «${phrase === "yandex" ? "Яндекс" : "Алиса"}»`
      );
    });
  });

  // ===================== Таймеры и будильники =====================
  const DAY_RU = ["пн", "вт", "ср", "чт", "пт", "сб", "вс"];
  const SOUND_RU = { wave: "Моя волна", calm: "Спокойная волна", chime: "Мелодия станции", music: "Музыка / радио" };
  let alarmsCache = [];
  let lastTimersSig = "";

  const pad2 = (n) => String(n).padStart(2, "0");
  const fmtSec = (s) => {
    s = Math.max(0, s | 0);
    const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), r = s % 60;
    return h ? `${h}:${pad2(m)}:${pad2(r)}` : `${pad2(m)}:${pad2(r)}`;
  };
  function daysLabel(days) {
    const d = Array.isArray(days) ? days.map(Boolean) : [];
    const n = d.filter(Boolean).length;
    if (!n) return "один раз";
    if (n === 7) return "каждый день";
    if (n === 5 && d.slice(0, 5).every(Boolean)) return "пн–пт";
    if (n === 2 && d[5] && d[6]) return "сб, вс";
    return DAY_RU.filter((_, i) => d[i]).join(", ");
  }

  let alarmSaveChain = Promise.resolve();
  function saveAlarms(list, okMsg) {
    const task = alarmSaveChain.then(async () => {
      try {
        const r = await api("/api/alarms", "POST", { alarms: list });
        if (r && r.ok === false) throw new Error(r.error || "Ошибка сохранения будильников");
        alarmsCache = r.alarms || list;
        lastTimersSig = "";
        renderTimers(Object.assign({}, state || {}, { alarms: alarmsCache }));
        if (okMsg) showToast(okMsg);
      } catch (e) {
        showToast("Будильники: " + e.message, true);
      }
    });
    alarmSaveChain = task.catch(() => {});
    return task;
  }

  function renderTimers(d) {
    const box = $("timerList");
    if (!box || !d) return;
    const timers = d.timers || d.activeTimers || [];
    if (Array.isArray(d.alarms)) alarmsCache = d.alarms;
    else if (Array.isArray(d.config?.alarms)) alarmsCache = d.config.alarms;

    const ring = d.ringingAlarm;
    if ($("alarmBanner")) {
      $("alarmBanner").hidden = !ring;
      if (ring) {
        if (ring.isTimer) {
          $("alarmBannerTitle").textContent = "Таймер сработал";
          $("alarmBannerSub").textContent = ring.label || "Время вышло";
          if ($("btnAlarmSnooze")) $("btnAlarmSnooze").textContent = "+5 мин";
        } else {
          $("alarmBannerTitle").textContent = `Будильник ${ring.time || ""}`;
          $("alarmBannerSub").textContent = ring.label || "Звонит сейчас";
          if ($("btnAlarmSnooze")) $("btnAlarmSnooze").textContent = "Отложить 5 мин";
        }
      }
    }

    const sig = JSON.stringify([timers, alarmsCache]);
    if (sig === lastTimersSig) return;
    lastTimersSig = sig;
    box.innerHTML = "";
    if (!timers.length && !alarmsCache.length) {
      box.innerHTML = '<div class="hint">Нет активных таймеров и будильников.</div>';
      return;
    }
    const row = (cls, time, sub, ctrl) => {
      const it = document.createElement("div");
      it.className = "timer-item " + cls;
      const main = document.createElement("div");
      main.className = "t-main";
      const t = document.createElement("span"); t.className = "t-time"; t.textContent = time;
      const s = document.createElement("span"); s.className = "t-sub"; s.textContent = sub;
      main.append(t, s);
      it.append(main, ...ctrl);
      box.appendChild(it);
    };
    timers.forEach((t) => {
      const b = document.createElement("button");
      b.className = "btn btn-sm";
      b.textContent = "Отменить";
      b.addEventListener("click", () => api("/api/timers/cancel", "POST", { id: t.id })
        .then((r) => { lastTimersSig = ""; renderTimers(Object.assign({}, state || {}, { timers: r.timers || [] })); showToast("Таймер отменён"); })
        .catch((e) => showToast("Таймер: " + e.message, true)));
      row("running", fmtSec(t.remainingSec), `Таймер${t.label ? " «" + t.label + "»" : ""} · из ${fmtSec(t.totalSec)}`, [b]);
    });
    alarmsCache.forEach((a, idx) => {
      const sw = document.createElement("input");
      sw.type = "checkbox";
      sw.checked = !!a.enabled;
      sw.setAttribute("aria-label", `Будильник ${a.time}`);
      sw.addEventListener("change", () => {
        const next = alarmsCache.map((x, i) => (i === idx ? Object.assign({}, x, { enabled: sw.checked }) : x));
        saveAlarms(next);
      });
      const del = document.createElement("button");
      del.className = "icon-btn";
      del.setAttribute("aria-label", `Удалить будильник ${a.time}`);
      del.replaceChildren(createSpriteImg("close", "sp-ico sp-ico-btn"));
      del.addEventListener("click", () => saveAlarms(alarmsCache.filter((_, i) => i !== idx), "Будильник удалён"));
      const soundDesc = a.musicQuery
        ? `Музыка: «${a.musicQuery}»`
        : (SOUND_RU[a.sound] || "Моя волна");
      row(a.enabled ? "" : "off", a.time || "--:--",
        `Будильник · ${daysLabel(a.days)} · ${soundDesc}${a.morning ? " · Плавный свет" : ""}${a.label ? " · " + a.label : ""}`, [sw, del]);
    });
  }

  let tmKind = "timer";
  document.querySelectorAll("#tmKind .seg").forEach((b) => b.addEventListener("click", () => {
    tmKind = b.dataset.kind;
    document.querySelectorAll("#tmKind .seg").forEach((x) => x.classList.toggle("active", x === b));
    if ($("tmTimerFields")) $("tmTimerFields").hidden = tmKind !== "timer";
    if ($("tmAlarmFields")) $("tmAlarmFields").hidden = tmKind !== "alarm";
    $("tmExample").hidden = tmKind !== "timer";
    $("alExample").hidden = tmKind !== "alarm";
    $("btnTmAdd").textContent = tmKind === "alarm" ? "Добавить будильник" : "Запустить таймер";
  }));
  document.querySelectorAll("#alDays .seg").forEach((b) => b.addEventListener("click", () => b.classList.toggle("active")));
  if ($("alSound") && $("alMusicRow")) {
    const syncAlMusicRow = () => {
      $("alMusicRow").hidden = $("alSound").value !== "music";
    };
    $("alSound").addEventListener("change", syncAlMusicRow);
    syncAlMusicRow();
  }
  if ($("btnTmAdd")) {
    $("btnTmAdd").addEventListener("click", async () => {
      if (tmKind === "timer") {
        const sec = (parseInt($("tmMin").value, 10) || 0) * 60 + (parseInt($("tmSec").value, 10) || 0);
        if (sec <= 0) { showToast("Укажите время таймера", true); return; }
        try {
          const r = await api("/api/timers", "POST", { seconds: sec, label: $("tmLabel").value.trim() });
          lastTimersSig = "";
          renderTimers(Object.assign({}, state || {}, { timers: r.timers || [] }));
          showToast("Таймер запущен: " + fmtSec(sec));
        } catch (e) { showToast("Таймер: " + e.message, true); }
      } else {
        const time = $("alTime").value;
        if (!/^\d{2}:\d{2}$/.test(time)) { showToast("Укажите время будильника", true); return; }
        const days = [...document.querySelectorAll("#alDays .seg")].map((b) => b.classList.contains("active"));
        const alSound = $("alSound").value;
        const musicQuery = (alSound === "music" && $("alMusicQuery")) ? $("alMusicQuery").value.trim() : "";
        const entry = { time, days, label: $("alLabel").value.trim(), enabled: true, sound: alSound, morning: $("alMorning").checked };
        if (musicQuery) entry.musicQuery = musicQuery;
        saveAlarms(alarmsCache.concat([entry]),
          `Будильник на ${time} · ${daysLabel(days)}`);
      }
    });
  }
  if ($("btnAlarmStop")) $("btnAlarmStop").addEventListener("click", () => api("/api/alarms/stop", "POST", {}).then(() => { $("alarmBanner").hidden = true; }).catch((e) => showToast(e.message, true)));
  if ($("btnAlarmSnooze")) $("btnAlarmSnooze").addEventListener("click", () => api("/api/alarms/snooze", "POST", { minutes: 5 }).then((r) => {
    if (r && r.ok === false) { showToast(r.error || "Не удалось отложить", true); return; }
    $("alarmBanner").hidden = true;
    showToast("Отложено на 5 минут");
  }).catch((e) => showToast(e.message, true)));

  // ===================== Умный дом (Home Assistant) =====================
  const HA_ICONS = {
    light: "M9 18h6M10 21h4M12 3a6 6 0 0 0-4 10.5c.8.7 1 1.5 1 2.5h6c0-1 .2-1.8 1-2.5A6 6 0 0 0 12 3z",
    switch: "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM9.5 9v3M14.5 9v3M10 15.5h4",
    fan: "M12 12m-2 0a2 2 0 1 0 4 0 2 2 0 1 0-4 0M12 10c0-4 1-7 4-7s2 5-2 7M14 12c4 0 7 1 7 4s-5 2-7-2M12 14c0 4-1 7-4 7s-2-5 2-7M10 12c-4 0-7-1-7-4s5-2 7 2",
    cover: "M4 4h16M5 4v16M19 4v16M9 4v9M15 4v9",
    climate: "M3 7h18v8H3zM7 19l1-2M12 19v-2M17 19l-1-2",
    vacuum: "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM12 7.5a1.5 1.5 0 1 0 0 3 1.5 1.5 0 0 0 0-3z",
    media_player: "M3 5h18v12H3zM8 21h8"
  };
  const HA_ON = ["on", "open", "opening", "heat", "cool", "heat_cool", "auto", "dry", "fan_only", "cleaning", "playing"];
  // No background scans. Permissions change one exact service at a time.
  const haResponses = $("haResponses");
  const validHaService = s => typeof s === "string" && /^[a-z0-9_]{1,128}\.[a-z0-9_]{1,128}$/.test(s);
  function haGrants(cfg) {
    return Array.isArray(cfg?.responseServices)
      ? [...new Set(cfg.responseServices.filter(validHaService))].sort() : [];
  }
  let haServicesKey = "", haEndpoint = "", haSaving = false, haScanId = 0;
  let haChoices = new Map();
  function haNotice(message, error = false) {
    const note = $("haResponseStatus");
    note.classList.toggle("error", error);
    note.textContent = message;
  }
  function resetHaChoices() {
    ++haScanId;
    haChoices.clear();
    $("haResponseChoices").hidden = true;
    $("haResponsePick").replaceChildren();
    $("haResponseDetail").textContent = "";
    $("haResponseId").value = "";
    $("haResponseFind").disabled = false;
    haNotice("");
  }
  function syncHaServices(cfg) {
    if (!haResponses) return;
    const endpoint = cfg?.tokenSet && cfg.url || "";
    haResponses.hidden = !endpoint;
    if (endpoint !== haEndpoint) {
      haEndpoint = endpoint;
      haServicesKey = "";
      resetHaChoices();
    }
    const ids = haGrants(cfg);
    const key = JSON.stringify(ids);
    if (!endpoint || key === haServicesKey) return;
    haServicesKey = key;
    $("haResponseCount").textContent = ids.length ? "Разрешено " + ids.length : "Нет разрешений";
    const list = $("haResponseList");
    list.replaceChildren();
    for (const id of ids) {
      const row = document.createElement("div");
      const name = document.createElement("span");
      name.textContent = id;
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "btn btn-sm";
      btn.textContent = "Убрать";
      btn.setAttribute("aria-label", "Убрать " + id);
      btn.addEventListener("click", () => changeHaPermission(id, false));
      row.append(name, btn);
      list.append(row);
    }
  }
  async function changeHaPermission(id, grant) {
    if (haSaving || !haEndpoint) return;
    if (!validHaService(id)) return haNotice("Введите точное имя из двух частей, например script.energy_report.", true);
    const current = haGrants(state?.config?.homeAssistant);
    if (grant && current.includes(id)) return haNotice("Сервис уже разрешён.");
    if (grant && current.length >= 16) return haNotice("Разрешено 16 сервисов. Сначала уберите один из списка.", true);
    if (!grant && !current.includes(id)) return;
    const ids = grant ? [...current, id].sort() : current.filter(v => v !== id);
    const endpoint = haEndpoint;
    haSaving = true;
    haNotice("Сохраняем…");
    const controls = haResponses.querySelectorAll("input, select, button:not(#haResponseFind)");
    controls.forEach(el => { el.disabled = true; });
    try {
      const saved = await pushPartialConfig({homeAssistant: {
        responseServices: ids, expectedUrl: endpoint, expectedResponseServices: current
      }});
      const cfg = saved?.config?.homeAssistant;
      if (!cfg?.tokenSet || cfg.url !== endpoint || !Array.isArray(cfg.responseServices) ||
          JSON.stringify(haGrants(cfg)) !== JSON.stringify(ids)) {
        haNotice("Станция не подтвердила изменение. Обновите страницу и проверьте список.", true);
        return;
      }
      syncHaServices(cfg);
      if (grant) {
        $("haResponseId").value = "";
        $("haResponsePick").value = "";
        $("haResponseDetail").textContent = "";
      }
      haNotice(grant ? "Сервис разрешён." : "Разрешение отозвано.");
    } finally {
      controls.forEach(el => { el.disabled = false; });
      haSaving = false;
    }
  }
  if (haResponses) {
    const id = $("haResponseId"), pick = $("haResponsePick"), find = $("haResponseFind");
    $("haResponseAdd").addEventListener("click", () => changeHaPermission(id.value.trim(), true));
    id.addEventListener("input", () => {
      pick.value = "";
      $("haResponseDetail").textContent = "";
      haNotice("");
    });
    pick.addEventListener("change", () => {
      const service = haChoices.get(pick.value);
      id.value = service?.id || "";
      const params = Object.keys(service?.fields || {});
      $("haResponseDetail").textContent = service ? [service.description,
        params.length ? "Параметры — " + params.join(", ") : "",
        service.advertised ? "" : "Проверьте, что этот сервис умеет возвращать данные."
      ].filter(Boolean).join(" · ") : "";
      haNotice("");
    });
    find.addEventListener("click", async () => {
      if (find.disabled || !haEndpoint || haSaving) return;
      const scan = ++haScanId;
      find.disabled = true;
      haNotice("Получаем список…");
      try {
        const data = await api("/api/ha/services");
        if (scan !== haScanId) return;
        if (!data?.ok || !Array.isArray(data.services)) throw new Error();
        haChoices = new Map(data.services.filter(v => validHaService(v?.id)).map(v => [v.id,v]));
        pick.replaceChildren(new Option("Выберите сервис", ""));
        for (const key of [...haChoices.keys()].sort()) {
          const label = haChoices.get(key).name;
          pick.add(new Option(label ? label + " · " + key : key, key));
        }
        $("haResponseChoices").hidden = !haChoices.size;
        $("haResponseDetail").textContent = "";
        haNotice(!haChoices.size ? "Подходящих сервисов нет. Можно ввести имя вручную." :
          data.truncated ? "Показана часть списка. Остальные сервисы можно добавить по имени." : "");
      } catch {
        if (scan === haScanId) haNotice("Не удалось получить список. Проверьте подключение или введите имя вручную.", true);
      } finally {
        if (scan === haScanId) find.disabled = false;
      }
    });
  }

  let haEntities = [];
  let haRoom = "";
  let haLoadSerial = 0;
  let haDraft = false;

  function haSetup(show, reason) {
    if ($("haSetupCard")) $("haSetupCard").hidden = !show;
    if ($("haMain")) $("haMain").hidden = show;
    const ha = state?.config?.homeAssistant || {};
    if (show && !haDraft) {
      if ($("haUrl")) $("haUrl").value = ha.url || "";
      if ($("haToken")) $("haToken").placeholder = ha.tokenSet
        ? "Токен сохранён. Оставьте поле пустым, чтобы использовать его снова" : "eyJ…";
    }
    if ($("haConnectionStatus")) {
      $("haConnectionStatus").textContent = show && reason && reason !== "not_configured" ? reason : "";
    }
    if ($("btnHaCancel")) $("btnHaCancel").hidden = true;
  }

  let localHaTimer;
  let localHaRequest = false;
  let localHaSerial = 0;
  let localHaStarting = false;

  function renderLocalHa(result) {
    $("haLocalCard").hidden = false;
    const damaged = result.state === "not_installed" && !!result.installedVersion;
    const texts = {
      not_installed: damaged ? "Установка Home Assistant повреждена. Попробуйте переустановить приложение." : result.installerAvailable ?
        (result.configSaved ? "Настройки и история сохранены. При установке Home Assistant использует их снова." :
          "Home Assistant можно установить на колонку.") :
        "Установка Home Assistant недоступна в этой сборке OpenStation.",
      stopped: "Home Assistant остановлен.",
      starting: "Home Assistant запускается…",
      stopping: "Home Assistant останавливается…",
      start_failed: "Home Assistant завершился при запуске.",
      recovery_pending: "Обновление Home Assistant прервалось. Можно запустить предыдущую версию с её настройками.",
      running: result.managed ? "Home Assistant работает." : "Home Assistant запущен отдельно.",
    };
    const operations = {
      checking: "Проверяем последнюю стабильную версию…",
      downloading: "Скачиваем и распаковываем официальный ARM64-образ… Это может занять до часа.",
      reinstalling: "Скачиваем Home Assistant заново. Это может занять до часа.",
      uninstalling: "Удаляем Home Assistant. Настройки и история останутся на колонке.",
      purging: "Удаляем Home Assistant вместе с настройками и историей…",
      switching: "Переключаем версию Home Assistant и проверяем запуск…",
      rolling_back: "Возвращаем предыдущую версию и её настройки…",
      starting: "Home Assistant запускается…",
    };
    const errors = {
      installer_unavailable: "Загрузчик Home Assistant недоступен в этой сборке.",
      installer_download_failed: "Не удалось скачать загрузчик Home Assistant. Проверьте интернет и повторите.",
      directory_failed: "Не удалось открыть каталог Home Assistant.",
      disk_full: "Для установки, переустановки или обновления требуется 4 ГиБ свободного места.",
      check_failed: "Не удалось проверить последнюю версию.",
      download_failed: "Не удалось скачать или распаковать образ.",
      version_unknown: "Не удалось определить версию Home Assistant.",
      stop_failed: "Не удалось остановить Home Assistant. Действие отменено.",
      autostart_failed: "Не удалось изменить настройку автозапуска Home Assistant.",
      uninstall_failed: "Не удалось удалить Home Assistant. Настройки и история сохранены.",
      uninstall_cleanup_failed: "Home Assistant удалён частично. Нажмите «Завершить удаление».",
      uninstall_purge_failed: "Не удалось полностью удалить Home Assistant и его настройки.",
      downgrade_blocked: "Доступная версия старее той, в которой сохранены настройки. Дождитесь следующего выпуска.",
      config_restored: "Home Assistant не запустился. Сохранённые данные восстановлены. Повторите установку.",
      start_failed: "Не удалось запустить Home Assistant.",
      reverted: "Новая версия не запустилась. Возвращены предыдущая версия и настройки.",
      recovery_failed: "Не удалось восстановить предыдущий запуск.",
      cleanup_failed: "Home Assistant запущен. Не удалось завершить очистку файлов обновления.",
      external_instance: "Сначала остановите отдельно запущенный Home Assistant.",
    };
    const actions = {
      not_installed: result.installerAvailable ? ["install", "Установить"] : null,
      starting: result.managed ? ["stop", "Остановить"] : null,
      stopped: ["start", "Запустить"],
      start_failed: ["start", "Повторить запуск"],
      recovery_pending: ["start", "Восстановить и запустить"],
      running: result.managed ? ["stop", "Остановить"] : null,
    };
    const busy = localHaRequest || !!result.operation || ["starting", "stopping"].includes(result.state);
    const external = result.state === "running" && !result.managed;
    $("haLocalStatus").textContent = operations[result.operation] || texts[result.state] || "";
    $("haLocalError").textContent = errors[result.error] || "";
    const versions = [];
    if (result.installedVersion) versions.push("Установлена " + result.installedVersion);
    if (result.latestVersion) {
      versions.push(result.installedVersion === result.latestVersion ?
        "Последняя стабильная версия" : "Последняя стабильная " + result.latestVersion);
    }
    $("haLocalVersion").textContent = versions.join(" · ");
    $("haLocalOnboarding").hidden = !result.onboardingPending;
    $("haLocalAuto").hidden = !(result.autostart && result.installedVersion);
    $("haLocalNote").hidden = result.state === "recovery_pending" ||
      (!!result.installedVersion && result.state !== "not_installed");
    const free = Number(result.freeBytes || 0);
    $("haLocalFree").textContent = free > 0 ? " Сейчас свободно " + (free / 1073741824).toFixed(1) + " ГБ." : "";

    const button = $("haLocalAction");
    const action = actions[result.state];
    button.hidden = !action || !!result.removalPending || damaged;
    // Let the owner stop a hung standalone start, but not interrupt a switch.
    button.disabled = localHaRequest || !!result.operation || result.state === "stopping";
    if (action) {
      button.dataset.action = action[0];
      button.textContent = action[1];
    }
    $("haLocalCheck").hidden = !result.installerAvailable;
    $("haLocalCheck").disabled = busy;
    $("haLocalUpdate").hidden = result.state === "recovery_pending" || damaged || external || !result.installerAvailable || !result.installedVersion;
    $("haLocalUpdate").disabled = busy || !result.updateAvailable;
    $("haLocalReinstall").hidden = result.state === "recovery_pending" || external || !result.installerAvailable || !result.installedVersion;
    $("haLocalReinstall").disabled = busy;
    $("haLocalUninstall").hidden = external || !result.canUninstall;
    $("haLocalUninstall").disabled = busy;
    $("haLocalUninstall").textContent = result.removalPending ? "Завершить удаление" : "Удалить";
    const purgeBtn = $("haLocalPurge");
    if (purgeBtn) {
      const canPurge = !external && result.state !== "recovery_pending" &&
        (!!result.canPurgeConfig || (!!result.canUninstall && !result.removalPending) || (!!result.configSaved && !result.installedVersion));
      purgeBtn.hidden = !canPurge;
      purgeBtn.disabled = busy;
      purgeBtn.textContent = result.canUninstall ? "Удалить с настройками" : "Удалить сохранённые настройки";
    }
    const setup = $("haLocalSetup");
    const setupUrl = new URL("/", location.href);
    setupUrl.protocol = "http:";
    setupUrl.port = "8123";
    setup.href = setupUrl.href;
    setup.hidden = result.state !== "running";
  }

  function displayLocalHa(result) {
    if (!result?.state) throw Error("Нет данных о состоянии Home Assistant.");
    renderLocalHa(result);
    clearTimeout(localHaTimer);
    // The first /states request often predates the local server. Refresh
    // devices once it comes up, even if the user did not change tabs.
    const justStarted = localHaStarting && result.state === "running" && !result.operation;
    localHaStarting = result.state === "starting" ||
      ["starting", "switching", "rolling_back", "downloading", "reinstalling"].includes(result.operation);
    if (justStarted) loadHaEntities();
    if (result.operation || ["starting", "stopping"].includes(result.state)) {
      localHaTimer = setTimeout(loadLocalHa, 2500);
    } else if (result.autostart && ["stopped", "start_failed", "recovery_pending"].includes(result.state)) {
      localHaStarting = true;
      localHaTimer = setTimeout(loadLocalHa, 10000);
    }
  }

  async function loadLocalHa() {
    if (localHaRequest) return;
    clearTimeout(localHaTimer);
    const serial = ++localHaSerial;
    try {
      const result = await api("/api/ha/local");
      if (serial === localHaSerial) displayLocalHa(result);
    } catch (error) {
      if (serial !== localHaSerial) return;
      $("haLocalCard").hidden = false;
      for (const id of localHaButtons) $(id).disabled = true;
      $("haLocalStatus").textContent = "Не удалось получить статус Home Assistant. Повторяем запрос…";
      localHaTimer = setTimeout(loadLocalHa, 10000);
    }
  }

  const localHaButtons = ["haLocalAction", "haLocalCheck", "haLocalUpdate", "haLocalReinstall", "haLocalUninstall", "haLocalPurge"];
  for (const id of localHaButtons) {
    $(id)?.addEventListener("click", async (event) => {
      const button = event.currentTarget;
      if (localHaRequest || button.disabled || button.hidden) return;
      const action = button.dataset.action;
      const body = action === "uninstall_purge" ? { action: "uninstall", purgeConfig: true } : { action };
      if (action === "reinstall" || action === "uninstall" || action === "uninstall_purge") {
        const prompt = action === "reinstall" ?
          "Переустановить Home Assistant? Станция скачает последнюю стабильную версию и запустит её. Потребуется 4 ГиБ свободного места. Настройки и история сохранятся." :
          action === "uninstall_purge" ?
            (button.textContent === "Удалить сохранённые настройки" ?
              "Удалить сохранённые настройки, учётную запись и историю Home Assistant с колонки? Это действие необратимо." :
              "Удалить Home Assistant вместе со всеми настройками, учётной записью и историей? Автозапуск отключится, восстановить данные будет невозможно.") :
            "Удалить Home Assistant с колонки? Автозапуск отключится. Настройки и история останутся на колонке и будут доступны после повторной установки.";
        if (!confirm(prompt)) return;
        body.confirm = true;
      }
      localHaRequest = true;
      ++localHaSerial;
      const enabled = localHaButtons.map(key => $(key)).filter(el => el && !el.disabled);
      enabled.forEach(el => { el.disabled = true; });
      clearTimeout(localHaTimer);
      try {
        const result = await api("/api/ha/local", "POST", body);
        localHaRequest = false;
        displayLocalHa(result);
      } catch (error) {
        localHaRequest = false;
        enabled.forEach(el => { el.disabled = false; });
        showToast(error.message, true);
        loadLocalHa().catch(() => {});
      }
    });
  }

  async function loadHome() {
    loadLocalHa().catch(() => {});
    refreshZigbee().catch(() => {});
    loadIntercom().catch(() => {});
    loadTuya(true).catch(() => {});
    return loadHaEntities();
  }

  async function loadHaEntities() {
    if (haDraft) return;
    const serial = ++haLoadSerial;
    try {
      const r = await api("/api/ha/states");
      if (serial !== haLoadSerial || haDraft) return;
      if (r.ok === false) { haSetup(true, r.error); return; }
      const entities = Array.isArray(r) ? r : (r.entities || r.states);
      if (!Array.isArray(entities)) throw Error("Не удалось прочитать список устройств.");
      haEntities = entities;
      haSetup(false);
      if ($("haStatus")) {
        $("haStatus").textContent = `Home Assistant · ${haEntities.length} объектов`;
        $("haStatus").classList.remove("off");
      }
      renderHome();
    } catch (e) {
      if (serial === haLoadSerial && !haDraft) haSetup(true, e.message);
    }
  }

  function haStateText(e) {
    const s = e.state;
    if (s === "unavailable") return "Недоступно";
    if (!s || s === "unknown") return "Нет данных";
    if (e.domain === "binary_sensor") {
      if (s !== "on" && s !== "off") return "Нет данных";
      if (e.device_class === "motion") return s === "on" ? "Движение" : "Тихо";
      return s === "on" ? "Открыто" : "Закрыто";
    }
    if (e.domain === "sensor") return e.unit ? s + " " + e.unit : s;
    if (e.domain === "light" && s === "on") return e.brightness_pct != null ? `Вкл · ${e.brightness_pct}%` : "Вкл";
    if (e.domain === "cover") return { open: "Открыто", closed: "Закрыто", opening: "Открывается", closing: "Закрывается" }[s] || s;
    if (e.domain === "vacuum") return { cleaning: "Убирает", docked: "На базе", returning: "Едет на базу", paused: "Пауза", idle: "Ждёт" }[s] || s;
    if (e.domain === "climate") return s === "off" ? "Выкл" : s;
    if (e.domain === "media_player") return { playing: "Играет", paused: "Пауза", off: "Выкл", idle: "Ждёт" }[s] || s;
    return s === "on" ? "Вкл" : s === "off" ? "Выкл" : s;
  }

  const haPending = new Set();
  async function haCall(domain, service, entity_id, tile) {
    if (haPending.has(entity_id)) return false;
    haPending.add(entity_id);
    if (tile) { tile.disabled = true; tile.classList.add("busy"); }
    try {
      const result = await api("/api/ha/service", "POST", { domain, service, entity_id });
      if (result.ok !== true) throw Error(result.error === "not_configured"
        ? "Проверьте адрес и токен." : result.error || "Команда не подтверждена.");
      setTimeout(loadHome, 600);
      return true;
    } catch (err) {
      showToast("Home Assistant: " + err.message, true);
      return false;
    } finally {
      haPending.delete(entity_id);
      if (tile) { tile.disabled = false; tile.classList.remove("busy"); }
    }
  }

  function haToggle(e, tile) {
    const on = HA_ON.includes(e.state);
    if (e.domain === "cover") return haCall("cover", on ? "close_cover" : "open_cover", e.entity_id, tile);
    if (e.domain === "vacuum") return haCall("vacuum", e.state === "cleaning" ? "return_to_base" : "start", e.entity_id, tile);
    if (e.domain === "climate") return haCall("climate", on ? "turn_off" : "turn_on", e.entity_id, tile);
    if (e.domain === "media_player") return haCall("media_player", "media_play_pause", e.entity_id, tile);
    return haCall(e.domain, "toggle", e.entity_id, tile);
  }

  function renderHome() {
    const areas = [...new Set(haEntities.map((e) => e.area).filter(Boolean))];
    if (haRoom && !areas.includes(haRoom)) haRoom = "";
    const inRoom = (e) => !haRoom || e.area === haRoom;

    const rooms = $("haRooms");
    if (rooms) {
      rooms.innerHTML = "";
      ["", ...areas].forEach((a) => {
        const b = document.createElement("button");
        b.className = "seg" + (a === haRoom ? " active" : "");
        b.textContent = a || "Все";
        b.addEventListener("click", () => { haRoom = a; renderHome(); });
        rooms.appendChild(b);
      });
      rooms.hidden = !areas.length;
    }

    const scenes = haEntities.filter((e) => e.domain === "scene" || e.domain === "script");
    if ($("haScenesCard")) $("haScenesCard").hidden = !scenes.length;
    const sc = $("haScenes");
    if (sc) {
      sc.innerHTML = "";
      scenes.forEach((e) => {
        const b = document.createElement("button");
        b.className = "seg";
        b.textContent = e.name || e.entity_id;
        b.disabled = e.state === "unavailable";
        b.addEventListener("click", async () => {
          if (await haCall(e.domain, "turn_on", e.entity_id, b)) showToast("Сценарий: " + (e.name || e.entity_id));
        });
        sc.appendChild(b);
      });
    }

    const grid = $("haDevices");
    if (grid) {
      grid.innerHTML = "";
      haEntities.filter((e) => HA_ICONS[e.domain] && inRoom(e)).forEach((e) => {
        const on = HA_ON.includes(e.state);
        const b = document.createElement("button");
        b.className = "device" + (on ? " on" : "");
        b.setAttribute("aria-pressed", on ? "true" : "false");
        b.innerHTML = `<svg class="ico" width="26" height="26" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="${HA_ICONS[e.domain]}"/></svg>`;
        const meta = document.createElement("span");
        meta.style.cssText = "display:flex;flex-direction:column;gap:2px";
        const n = document.createElement("span"); n.className = "d-name"; n.textContent = e.name || e.entity_id;
        const st = document.createElement("span"); st.className = "d-state"; st.textContent = haStateText(e);
        meta.append(n, st);
        if (e.area && !haRoom) { const ar = document.createElement("span"); ar.className = "d-area"; ar.textContent = e.area; meta.append(ar); }
        b.appendChild(meta);
        b.disabled = e.state === "unavailable";
        if (!b.disabled) b.addEventListener("click", () => haToggle(e, b));
        grid.appendChild(b);
      });
      if (!grid.children.length) grid.innerHTML = '<div class="hint">Нет управляемых устройств' + (haRoom ? " в этой комнате" : "") + ".</div>";
    }

    const sens = $("haSensors");
    if (sens) {
      sens.innerHTML = "";
      haEntities.filter((e) => (e.domain === "sensor" || e.domain === "binary_sensor") && inRoom(e)).forEach((e) => {
        const val = haStateText(e);
        const c = document.createElement("div");
        c.className = "sensor";
        const n = document.createElement("span"); n.className = "s-name"; n.textContent = e.name || e.entity_id;
        const v = document.createElement("span"); v.className = "s-val"; v.textContent = val;
        c.append(n, v);
        sens.appendChild(c);
      });
    }
  }

  if ($("btnHaSave")) {
    for (const id of ["haUrl", "haToken"]) $(id).addEventListener("input", () => {
      haDraft = true;
      if ($("btnHaCancel")) $("btnHaCancel").hidden = false;
    });
    $("btnHaSave").addEventListener("click", async () => {
      if ($("btnHaSave").disabled) return;
      const rawUrl = $("haUrl").value.trim();
      const token = $("haToken").value.trim();
      const saved = state?.config?.homeAssistant;
      let endpoint;
      try { endpoint = new URL(rawUrl); } catch {}
      // The daemon only keeps printable ASCII. Normalize international hostnames
      // before saving to avoid silently discarding part of the server address.
      const url = endpoint?.href.replace(/\/+$/, "");
      if (!endpoint || !/^https?:\/\//i.test(rawUrl) || endpoint.username || endpoint.password ||
          /[?#\s]/.test(rawUrl) || url.length > 256) {
        showToast("Проверьте адрес Home Assistant. Например, http://192.168.1.10:8123", true);
        return;
      }
      if ((!token && !saved?.tokenSet) || /[^!-~]/.test(token) || token.length > 2048) {
        showToast("Введите долгоживущий токен Home Assistant.", true);
        return;
      }
      if (!token && url !== saved.url &&
          !confirm("Использовать сохранённый токен Home Assistant для нового адреса " + url + "?")) return;
      const patch = { homeAssistant: { url } };
      if (token) patch.homeAssistant.token = token;
      const fields = [$("btnHaSave"), $("haUrl"), $("haToken"), $("btnHaCancel")].filter(Boolean);
      fields.forEach(el => { el.disabled = true; });
      try {
        const r = await pushPartialConfig(patch);
        if (!r) return;
        if (!r.config?.homeAssistant?.tokenSet || r.config.homeAssistant.url !== url) {
          showToast("Проверьте адрес и токен. Настройки не подтверждены станцией.", true);
          return;
        }
        haDraft = false;
        if ($("btnHaCancel")) $("btnHaCancel").hidden = true;
        $("haUrl").value = url;
        $("haToken").value = "";
        $("haToken").placeholder = "Токен сохранён. Оставьте поле пустым, чтобы использовать его снова";
        if (haResponses) resetHaChoices();
        if ($("haConnectionStatus")) $("haConnectionStatus").textContent = "Проверяем подключение…";
        await loadHome();
      } finally {
        fields.forEach(el => { el.disabled = false; });
      }
    });
  }
  if ($("btnHaReconfig")) $("btnHaReconfig").addEventListener("click", () => {
    ++haLoadSerial;
    haSetup(true);
    haDraft = true;
    if ($("btnHaCancel")) $("btnHaCancel").hidden = false;
  });
  if ($("btnHaCancel")) $("btnHaCancel").addEventListener("click", () => {
    haDraft = false;
    $("haToken").value = "";
    haSetup(true);
    loadHaEntities();
  });

  // ===================== Встроенный Zigbee 3.0 Хаб =====================
  let lastZigbeeSig = "";
  let latestZigbee = null;
  let zigbeeLoadSerial = 0;
  let zigbeeEditPending = false;
  let zigbeeChannelPending = false;
  let zigbeePointer = null;

  async function refreshZigbee() {
    const serial = ++zigbeeLoadSerial;
    const result = await api("/api/zigbee/status");
    // A live update or a command response supersedes a slower status request.
    if (serial !== zigbeeLoadSerial) return;
    applyZigbeeState(result);
  }

  function flushZigbeeEdit() {
    if (!zigbeeEditPending) return;
    setTimeout(() => {
      if (zigbeeEditPending && !zigbeeEditing()) applyZigbeeState(latestZigbee);
    }, 0);
  }
  // Moving focus from a number field to its Apply button happens on pointerdown.
  // Replacing the button before pointerup would swallow the click.
  $("zbDevicesGrid")?.addEventListener("focusout", flushZigbeeEdit);
  $("zbDevicesGrid")?.addEventListener("pointerdown", event => { zigbeePointer = event.pointerId; });
  for (const type of ["pointerup", "pointercancel"]) {
    document.addEventListener(type, event => {
      if (zigbeePointer !== event.pointerId) return;
      zigbeePointer = null;
      flushZigbeeEdit();
    }, true);
  }

  function zigbeeLightControls(d, ready) {
    if (!d.supportsColor && !d.supportsColorTemp) return null;
    const st = d.state || {};
    const group = document.createElement("fieldset");
    group.className = "zb-light";
    group.setAttribute("aria-label", "Освещение · " + (d.name || d.ieee));
    group.disabled = !ready;
    const send = async (command, value) => {
      if (group.disabled) return;
      group.disabled = true;
      const body = {ieee:d.ieee, command};
      if (command === "color") body.rgb = value;
      else body.value = value;
      try {
        const r = await api("/api/zigbee/device/control", "POST", body);
        lastZigbeeSig = "";
        applyZigbeeState(r);
      } catch (e) {
        const errors = {
          unsupported_color:"Устройство не поддерживает RGB.",
          unsupported_color_temp:"Устройство не поддерживает настройку белого света.",
          zigbee_not_ready:"Модуль Zigbee ещё запускается.",
          unknown_or_ambiguous_device:"Не удалось найти устройство Zigbee."
        };
        showToast(errors[e.message] || "Zigbee: " + e.message, true);
        if (state?.zigbee) {
          lastZigbeeSig = "";
          applyZigbeeState(state.zigbee);
        }
      } finally {
        group.disabled = !ready;
      }
    };
    if (d.supportsColor) {
      const row = document.createElement("label");
      row.className = "row-between";
      const picker = document.createElement("input");
      picker.type = "color";
      picker.value = /^#[0-9a-f]{6}$/i.test(st.color) ? st.color : "#ffffff";
      picker.setAttribute("aria-label", "Выбрать цвет RGB");
      picker.title = "Выбрать оттенок. Чёрный выключает свет.";
      picker.addEventListener("change", () => send("color", picker.value));
      row.append("Цвет", picker);
      const presets = document.createElement("div");
      presets.className = "zb-palette";
      for (const [label, color] of [
        ["Красный","#ff0000"], ["Оранжевый","#ff8000"], ["Зелёный","#00ff00"],
        ["Синий","#0000ff"], ["Фиолетовый","#8000ff"], ["Белый","#ffffff"]
      ]) {
        const swatch = document.createElement("button");
        swatch.type = "button";
        swatch.title = label;
        swatch.style.setProperty("--swatch", color);
        swatch.setAttribute("aria-label", label);
        swatch.setAttribute("aria-pressed", String(st.on !== false && st.colorMode !== "color_temp" &&
          typeof st.color === "string" && st.color.toLowerCase() === color));
        swatch.addEventListener("click", () => send("color", color));
        presets.append(swatch);
      }
      group.append(row, presets);
    }
    if (d.supportsColorTemp) {
      const label = document.createElement("label");
      const caption = document.createElement("span");
      const kelvin = document.createElement("input");
      kelvin.type = "range";
      kelvin.min = "2000";
      kelvin.max = "6500";
      kelvin.step = "50";
      kelvin.value = String(st.colorTemp > 0 ? 50*Math.round(20000/st.colorTemp) : 4000);
      kelvin.setAttribute("aria-label", "Температура белого света, К");
      const display = () => { caption.textContent = "Белый свет · " + kelvin.value + " К"; };
      if (st.colorTemp > 0 && st.colorMode !== "rgb") display();
      else caption.textContent = "Белый свет";
      kelvin.addEventListener("input", display);
      kelvin.addEventListener("change", () => send("color_temp", Math.round(1000000/Number(kelvin.value))));
      label.append(caption, kelvin);
      globalThis.bindVolumeSlider?.(kelvin);
      group.append(label);
    }
    return group;
  }

  function zigbeeEditing() {
    const active = document.activeElement;
    return zigbeePointer !== null ||
      (active && $("zbDevicesGrid")?.contains(active) && /^(INPUT|SELECT|TEXTAREA)$/.test(active.tagName));
  }

  function applyZigbeeState(zb) {
    ++zigbeeLoadSerial;
    latestZigbee = zb;
    if (state) state.zigbee = zb;
    zigbeeEditPending = false;
    house.zigbee(zb || {});
    const card = $("zigbeeCard");
    if (!card) return;
    if ($("zbChannelSelect")) $("zbChannelSelect").disabled = zigbeeChannelPending || !zb?.hardwarePresent || !zb.ready;
    if (!zb || !zb.hardwarePresent) {
      const expectedHw = !!(zb && zb.expectedByHardware);
      if ($("zbBadge")) {
        $("zbBadge").className = expectedHw ? "badge warn" : "badge";
        $("zbBadge").textContent = expectedHw ? "Требуется UART / DTB" : "Нет радиомодуля";
      }
      if ($("zbMetaHint")) {
        $("zbMetaHint").textContent = (zb && zb.diagnosticError)
          ? zb.diagnosticError
          : "Аппаратный Zigbee-модуль (/dev/zigbee_uart) на этой ревизии станции не обнаружен (версия без Zigbee, например YNDX-0008).";
      }
      if ($("zbControlsRow")) $("zbControlsRow").hidden = true;
      if ($("zbDevicesGrid")) $("zbDevicesGrid").innerHTML = "";
      lastZigbeeSig = "";
      if ($("zbEmptyHint")) $("zbEmptyHint").hidden = true;
      return;
    }

    if ($("zbControlsRow")) $("zbControlsRow").hidden = false;
    const ready = !!zb.ready;
    const pj = !!zb.permitJoin;
    const rem = zb.permitJoinRemainingSec || 0;
    const ch = zb.channel || 15;
    const devs = Array.isArray(zb.devices) ? zb.devices : [];

    if ($("zbBadge")) {
      $("zbBadge").className = "badge " + (ready ? (pj ? "live" : "ok") : "");
      $("zbBadge").textContent = ready
        ? (pj ? `Поиск (${rem}с) · Канал ${ch}` : `Готов · Канал ${ch} · ${devs.length} устр.`)
        : "Инициализация...";
    }
    if ($("zbMetaHint")) {
      const uart = zb.uartPath ? ` · ${zb.uartPath}` : "";
      const ncp = zb.ncpVersion ? ` · ${zb.ncpVersion.split(";")[0]}` : "";
      const diag = !ready && zb.diagnosticError ? ` · ${zb.diagnosticError}` : "";
      $("zbMetaHint").textContent = `IEEE: ${zb.ieee || "--"} · PAN: ${zb.panId || "--"}${uart}${ncp}${diag}`;
    }
    if ($("btnZbPermitJoin")) {
      $("btnZbPermitJoin").disabled = !ready;
      $("btnZbPermitJoin").textContent = pj ? `Идёт поиск (${rem}с) · Стоп` : "Поиск устройств (120с)";
      $("btnZbPermitJoin").className = "btn btn-sm " + (pj ? "btn-danger" : "btn-accent");
    }
    if ($("zbChannelSelect") && !zigbeeChannelPending && document.activeElement !== $("zbChannelSelect")) {
      $("zbChannelSelect").value = String(ch);
    }

    const grid = $("zbDevicesGrid");
    if (!grid) return;
    if (ready && zigbeeEditing()) {
      zigbeeEditPending = true;
      return;
    }
    const sig = JSON.stringify([ready, devs]);
    if (sig === lastZigbeeSig) return;
    lastZigbeeSig = sig;
    grid.innerHTML = "";
    if ($("zbEmptyHint")) $("zbEmptyHint").hidden = devs.length > 0;

    devs.forEach((d) => {
      const st = d.state || {};
      const box = document.createElement("div");
      box.className = "device" + (st.on ? " on" : "");
      box.style.cssText = "display:flex;flex-direction:column;align-items:stretch;gap:8px;text-align:left;cursor:default;";

      const top = document.createElement("div");
      top.className = "row-between";
      const nm = document.createElement("span");
      nm.className = "d-name";
      nm.textContent = d.name || d.ieee;
      const rightBadges = document.createElement("span");
      rightBadges.style.cssText = "display:flex;align-items:center;gap:6px;flex-wrap:wrap;justify-content:flex-end;";
      if (d.room) {
        const rm = document.createElement("span");
        rm.className = "zb-room-badge";
        rm.textContent = d.room;
        rightBadges.appendChild(rm);
      }
      const dot = document.createElement("span");
      dot.className = "badge " + (d.online ? "ok" : "");
      dot.textContent = d.online ? `LQI ${d.lqi || 0}` : "Офлайн";
      rightBadges.appendChild(dot);
      top.append(nm, rightBadges);

      const sub = document.createElement("div");
      sub.className = "d-state";
      const parts = [];
      if (d.model) parts.push(d.model);
      else parts.push(d.shortAddr || d.ieee);
      if (typeof st.temperature === "number") parts.push(`${st.temperature.toFixed(1)}°C`);
      if (typeof st.targetTemperature === "number") parts.push(`🎯 ${st.targetTemperature.toFixed(1)}°C`);
      if (st.hvacMode) parts.push(st.hvacMode === "heat" ? "Нагрев" : (st.hvacMode === "off" ? "Выкл" : st.hvacMode));
      if (typeof st.humidity === "number") parts.push(typeof st.soilMoisture === "number" ? `возд. ${Math.round(st.humidity)}%` : `${Math.round(st.humidity)}%`);
      if (typeof st.soilMoisture === "number") parts.push(`почва ${Math.round(st.soilMoisture)}%`);
      if (typeof st.illuminance === "number") parts.push(Math.round(st.illuminance)+" лк");
      if (typeof st.pressure === "number") parts.push(Math.round(st.pressure)+" гПа");
      if (st.alarm === true) parts.push("Тревога");
      if (typeof st.voltage === "number") parts.push(Math.round(st.voltage)+" В");
      if (typeof st.power === "number") parts.push(`${Math.round(st.power)} Вт`);
      if (typeof st.battery === "number") parts.push(`🔋${st.battery}%`);
      if (typeof st.contact === "boolean") parts.push(st.contact ? "Закрыто" : "Открыто");
      if (typeof st.occupancy === "boolean") parts.push(st.occupancy ? "Движение" : "Нет движения");
      if (st.action) {
        const labels = {single:"Одно нажатие", double:"Два нажатия", triple:"Три нажатия",
          quadruple:"Четыре нажатия", quintuple:"Пять нажатий", many:"Несколько нажатий",
          hold:"Удержание", release:"Отпускание"};
        const m = /^([1-4])_(single|double|hold)$/.exec(String(st.action));
        if (m) {
          const btnKinds = {single:"одиночное нажатие", double:"двойное нажатие", hold:"удержание"};
          parts.push(`Кнопка ${m[1]} · ${btnKinds[m[2]]}`);
        } else {
          parts.push(labels[st.action] || st.action);
        }
      }
      if (typeof st.on === "boolean" && !st.hvacMode && parts.length <= 1) parts.push(st.on ? "Вкл" : "Выкл");
      const gang = d.model === "TS0013" && d.manufacturer === "_TZ3000_teuxbx4c" && d.endpoints?.length === 1 ? d.endpoints[0] : 0;
      if (gang) parts.push("Канал " + gang + " из 3");
      sub.textContent = parts.join(" · ");

      const act = document.createElement("div");
      act.style.cssText = "display:flex;flex-wrap:wrap;gap:6px;align-items:center;";
      if (d.category === "thermostat" || typeof st.targetTemperature === "number") {
        const curT = typeof st.targetTemperature === "number" ? st.targetTemperature : 22.0;
        const isYndx = /YNDX[-]?00518/i.test(String(d.model || "") + " " + String(d.name || ""));
        const maxT = isYndx ? 30.0 : 40.0;
        const minus = document.createElement("button");
        minus.type = "button";
        minus.className = "btn btn-sm";
        minus.textContent = "−0.5°";
        minus.addEventListener("click", () => {
          const nv = Math.round(Math.max(5.0, curT - 0.5) * 10);
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
            .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        const plus = document.createElement("button");
        plus.type = "button";
        plus.className = "btn btn-sm";
        plus.textContent = "+0.5°";
        plus.addEventListener("click", () => {
          const nv = Math.round(Math.min(maxT, curT + 0.5) * 10);
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
            .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        const inp = document.createElement("input");
        inp.type = "number";
        inp.min = "5";
        inp.max = String(maxT);
        inp.step = "0.5";
        inp.value = curT.toFixed(1);
        inp.style.cssText = "width:64px;height:30px;padding:0 6px;border-radius:8px;border:1px solid var(--border);background:var(--surface2);color:var(--text);font-size:0.85rem;";
        const setBtn = document.createElement("button");
        setBtn.type = "button";
        setBtn.className = "btn btn-sm";
        setBtn.textContent = "Установить";
        setBtn.addEventListener("click", () => {
          const v = parseFloat(inp.value);
          if (!Number.isFinite(v) || v < 5.0 || v > maxT) {
            showToast("Температура должна быть от 5 до " + maxT + " °C", true);
            return;
          }
          const nv = Math.round(v * 10);
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
            .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        const mode = document.createElement("select");
        mode.className = "btn btn-sm";
        mode.setAttribute("aria-label", "Режим термостата");
        mode.title = "На YNDX-00518 нагрев открывает клапан. Для регулирования температуры выберите Авто.";
        const current = st.on === false ? "off" : st.hvacMode;
        const choices = [["off", "Выкл", 0], ["auto", "Авто", 1], ["heat", "Нагрев", 4]];
        if (current === "cool") choices.push(["cool", "Охлаждение", 3]);
        if (!choices.some(([key]) => key === current)) {
          const unknown = new Option("Режим", "", true, true);
          unknown.disabled = true;
          mode.add(unknown);
        }
        for (const [key, title, code] of choices) {
          mode.add(new Option(title, String(code), false, key === current));
        }
        const previous = mode.value;
        mode.addEventListener("change", async () => {
          mode.disabled = true;
          try {
            const r = await api("/api/zigbee/device/control", "POST", {
              ieee: d.ieee, command: "hvac_mode", value: Number(mode.value)
            });
            lastZigbeeSig = "";
            applyZigbeeState(r);
            showToast("Команда отправлена. Режим обновится после ответа термостата.");
          } catch (e) {
            mode.value = previous;
            showToast("Zigbee: " + e.message, true);
          } finally {
            mode.disabled = false;
          }
        });
        inp.setAttribute("aria-label", "Целевая температура, °C");
        act.append(minus, inp, plus, setBtn, mode);
      } else if (typeof st.on === "boolean" || d.category === "light" || d.category === "switch" || d.category === "plug") {
        const tg = document.createElement("button");
        tg.type = "button";
        tg.className = "btn btn-sm " + (st.on ? "btn-accent" : "");
        tg.textContent = st.on ? "Выключить" : "Включить";
        tg.addEventListener("click", () => {
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: st.on ? "off" : "on" })
            .then((r) => applyZigbeeState(r))
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        act.appendChild(tg);
      }
      if (d.category === "light" && (d.supportsBrightness || typeof st.brightness === "number")) {
        const sl = document.createElement("input");
        sl.type = "range";
        sl.min = "0";
        sl.max = "100";
        sl.value = String(st.brightness ?? 100);
        sl.setAttribute("aria-label", "Яркость лампы, %");
        sl.style.cssText = "flex:1;min-width:76px;width:88px;margin:0 6px";
        const pct = document.createElement("span");
        pct.className = "d-state";
        pct.textContent = st.brightness == null ? "—" : st.brightness + "%";
        sl.addEventListener("input", () => { pct.textContent = sl.value + "%"; });
        sl.addEventListener("change", async () => {
          if (sl.disabled) return;
          sl.disabled = true;
          try {
            const r = await api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "brightness", value: Number(sl.value) });
            applyZigbeeState(r);
          } catch (e) {
            sl.value = String(st.brightness ?? 100);
            pct.textContent = st.brightness == null ? "—" : st.brightness + "%";
            showToast("Zigbee: " + e.message, true);
          } finally {
            sl.disabled = false;
          }
        });
        act.append(sl, pct);
        globalThis.bindVolumeSlider?.(sl);
      }

      const editRow = document.createElement("div");
      editRow.className = "zb-inline-edit";
      editRow.hidden = true;
      const nameInp = document.createElement("input");
      nameInp.type = "text";
      nameInp.placeholder = "Название устройства";
      nameInp.value = d.name || "";
      const roomInp = document.createElement("input");
      roomInp.type = "text";
      roomInp.placeholder = "Комната (напр. Кухня)";
      roomInp.value = d.room || "";
      const saveEdit = document.createElement("button");
      saveEdit.type = "button";
      saveEdit.className = "btn btn-sm btn-accent";
      saveEdit.textContent = "Сохранить";
      const cancelEdit = document.createElement("button");
      cancelEdit.type = "button";
      cancelEdit.className = "btn btn-sm";
      cancelEdit.textContent = "Отмена";
      cancelEdit.addEventListener("click", () => { editRow.hidden = true; });
      saveEdit.addEventListener("click", () => {
        const nextName = nameInp.value.trim() || d.name || "";
        const nextRoom = roomInp.value.trim();
        if (!nextName) {
          showToast("Введите имя устройства", true);
          return;
        }
        api("/api/zigbee/device/rename", "POST", { ieee: d.ieee, name: nextName, room: nextRoom })
          .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); showToast("Сохранено"); })
          .catch((e) => showToast("Zigbee: " + e.message, true));
      });
      editRow.append(nameInp, roomInp, saveEdit, cancelEdit);

      const ren = document.createElement("button");
      ren.type = "button";
      ren.className = "btn btn-sm";
      ren.textContent = "Изменить";
      ren.addEventListener("click", () => {
        editRow.hidden = !editRow.hidden;
        if (!editRow.hidden) nameInp.focus();
      });

      const del = document.createElement("button");
      del.type = "button";
      del.className = "btn btn-sm";
      del.textContent = gang ? "Удалить весь выключатель" : "Удалить";
      del.addEventListener("click", () => {
        if (!confirm(gang ? "Удалить все три канала TS0013 из Zigbee? Потребуется повторное сопряжение." : "Удалить «" + (d.name || d.ieee) + "» из Zigbee? Для повторного подключения потребуется сопряжение.")) return;
        api("/api/zigbee/device/remove", "POST", { ieee: d.ieee })
          .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
          .catch((e) => showToast("Zigbee: " + e.message, true));
      });

      if (d.category === "button" && ["lumi.remote.b1acn02", "WXKG13LM"].includes(d.model)) {
        const setup = document.createElement("button");
        setup.type = "button";
        setup.className = "btn btn-sm";
        setup.textContent = "Настроить нажатия";
        setup.addEventListener("click", async () => {
          setup.disabled = true;
          try {
            await api("/api/zigbee/device/interview", "POST", {ieee: d.ieee});
            showToast("Нажмите кнопку несколько раз, чтобы она приняла настройки");
          } catch (e) {
            showToast("Zigbee: " + e.message, true);
          } finally {
            setup.disabled = false;
          }
        });
        act.appendChild(setup);
      }
      box.append(top, sub);
      if (!ready) act.querySelectorAll("button,input,select").forEach(control => { control.disabled = true; });
      if (act.childElementCount) box.append(act);
      const light = zigbeeLightControls(d, ready);
      if (light) box.append(light);
      const manage = document.createElement("div");
      manage.className = "zb-manage";
      manage.append(ren);
      if (gang <= 1) manage.append(del);
      box.append(manage, editRow);
      grid.appendChild(box);
    });
  }

  if ($("btnZbPermitJoin")) {
    $("btnZbPermitJoin").addEventListener("click", () => {
      const active = !!latestZigbee?.permitJoin;
      api("/api/zigbee/permit_join", "POST", { seconds: active ? 0 : 120 })
        .then((r) => {
          applyZigbeeState(r);
          showToast(active ? "Поиск Zigbee остановлен" : "Режим сопряжения Zigbee включён на 2 мин");
        })
        .catch((e) => showToast("Zigbee: " + e.message, true));
    });
  }
  if ($("zbChannelSelect")) {
    $("zbChannelSelect").addEventListener("change", async () => {
      const select = $("zbChannelSelect");
      const ch = Number(select.value);
      if (select.disabled || !latestZigbee?.ready || !Number.isInteger(ch) || ch < 11 || ch > 26) return;
      zigbeeChannelPending = true;
      select.disabled = true;
      try {
        const r = await api("/api/zigbee/channel", "POST", { channel: ch });
        if (r.ok !== true || r.channel !== ch) throw Error("Станция не подтвердила смену канала.");
        applyZigbeeState(r);
        showToast("Канал Zigbee изменён на " + ch);
      } catch (e) {
        showToast("Zigbee: " + e.message, true);
      } finally {
        zigbeeChannelPending = false;
        select.value = String(latestZigbee?.channel || 15);
        select.disabled = !latestZigbee?.hardwarePresent || !latestZigbee.ready;
      }
    });
  }
  if ($("btnZbRefresh")) {
    $("btnZbRefresh").addEventListener("click", () => {
      refreshZigbee().catch((e) => showToast("Zigbee: " + e.message, true));
    });
  }

  // ===================== Media Receivers =====================
  const mediaReceiverRows = [
    ["airplay", "Airplay", "В AirPlay на устройстве в той же сети выберите «Яндекс станция Макс»."],
  ];
  let mediaReceiverTimer;
  let mediaReceiverRefreshing = false;
  let mediaReceiverAction = false;

  async function refreshMediaReceivers() {
    if (isMidi) return;
    if (!$("mediaReceivers") || mediaReceiverRefreshing || mediaReceiverAction) return;
    clearTimeout(mediaReceiverTimer);
    mediaReceiverRefreshing = true;
    try {
      const data = await api("/api/music/receivers");
      const installing = mediaReceiverRows.some(([key]) => data[key]?.state === "installing");
      for (const [key, suffix, instructions] of mediaReceiverRows) {
        const item = data[key];
        const status = $("media" + suffix + "Status");
        const button = $("media" + suffix + "Toggle");
        const current = item?.state;
        const text = {
          missing: "Требуется установка",
          installing: "Скачивание и установка…",
          running: instructions,
          stopped: "Выключен",
          error: "Приёмник не отвечает",
        };
        status.textContent = item?.message || text[current] || "Статус недоступен";
        button.hidden = !item || current === "unsupported" || current === "installing";
        button.disabled = installing;
        const action = current === "running" ? "stop" : item?.installed ? "start" : "install";
        button.textContent = { install: "Установить", start: "Включить", stop: "Выключить" }[action];
        button.onclick = async () => {
          if (mediaReceiverAction) return;
          mediaReceiverAction = true;
          for (const [, name] of mediaReceiverRows) $("media" + name + "Toggle").disabled = true;
          try {
            await api("/api/music/receivers", "POST", { receiver: key, action });
          } catch (error) {
            showToast(error.message || "Не удалось переключить приёмник", true);
          } finally {
            mediaReceiverAction = false;
            refreshMediaReceivers();
          }
        };
      }
      if (installing && $("tab-music")?.classList.contains("active") && !document.hidden) {
        mediaReceiverTimer = setTimeout(refreshMediaReceivers, 1500);
      }
    } catch (_) {
      for (const [, suffix] of mediaReceiverRows) {
        $("media" + suffix + "Status").textContent = "Статус недоступен";
        $("media" + suffix + "Toggle").hidden = true;
      }
      if ($("tab-music")?.classList.contains("active") && !document.hidden) {
        mediaReceiverTimer = setTimeout(refreshMediaReceivers, 5000);
      }
    } finally {
      mediaReceiverRefreshing = false;
    }
  }

  let currentMusicProvider = "yandex";
  let voiceMusicProvider = "yandex";
  let voiceMusicLocked = false;
  let musicTabInitialized = false;
  let providerChoice = 0;
  let musicServices = [];
  let providerWrites = Promise.resolve();
  const musicDeepLink = new URLSearchParams(location.search).get("music");
  const spotifyDeepLink = musicDeepLink === "spotify";
  const soundCloudDeepLink = musicDeepLink === "soundcloud";
  const radioDeepLink = musicDeepLink === "radio";
  let openSpotifyFromLink = spotifyDeepLink;
  let openSoundCloudFromLink = soundCloudDeepLink;
  let openRadioFromLink = radioDeepLink;

  let radioStations = [];
  let radioOnlineStations = [];
  let radioHiddenPresetsCount = 0;
  let radioLastStationId = "";
  let radioGenre = "all";
  let radioRevision = -1;
  let radioLoaded = false;
  let lastRadioListSig = "";
  let radioSearchSeq = 0;

  function renderRadioList() {
    const box = $("radioStationList");
    if (!box) return;
    const m = state?.music || {};
    const activeId = (m.sourceType === "radio" && typeof m.trackId === "string" && m.trackId.startsWith("radio:"))
      ? m.trackId.slice(6)
      : "";
    const filterQ = ($("radioSearchInput")?.value || "").trim().toLowerCase();

    let items = [];
    if (radioGenre === "online") {
      items = radioOnlineStations;
    } else {
      items = radioStations.filter((st) => {
        if (radioGenre === "fav" && !st.favorite) return false;
        if (radioGenre !== "all" && radioGenre !== "fav" &&
            (st.genre || "").toLowerCase() !== radioGenre.toLowerCase()) return false;
        if (filterQ) {
          const hay = `${st.name || ""} ${st.genre || ""} ${st.codec || ""}`.toLowerCase();
          if (!hay.includes(filterQ)) return false;
        }
        return true;
      });
    }

    const listSig = JSON.stringify([radioGenre, filterQ, items.map((st) => [st.id, st.name, !!st.favorite, st.genre, st.codec, st.bitrate, st.country])]);
    if (listSig === lastRadioListSig && box.querySelectorAll(".radio-item").length === items.length) {
      const rows = box.querySelectorAll(".radio-item");
      items.forEach((st, i) => {
        const row = rows[i];
        if (!row) return;
        const isCurrent = Boolean(activeId && st.id === activeId);
        row.classList.toggle("active", isCurrent);
        const metaEl = row.querySelector(".radio-item-meta");
        if (metaEl) {
          const parts = [];
          if (st.genre) parts.push(st.genre);
          if (st.codec) parts.push(st.bitrate > 0 ? `${st.codec} ${st.bitrate}k` : st.codec);
          if (st.country) parts.push(st.country);
          if (isCurrent && m.playing) parts.push("в эфире");
          metaEl.textContent = parts.join(" · ");
        }
      });
      return;
    }
    lastRadioListSig = listSig;

    box.textContent = "";
    if (!items.length) {
      const empty = document.createElement("div");
      empty.className = "hint";
      empty.textContent = radioGenre === "online"
        ? "Введите название или жанр и нажмите «Найти в мире»."
        : "В этом фильтре пока нет станций.";
      box.appendChild(empty);
    } else {
      for (const st of items) {
        const row = document.createElement("div");
        const isCurrent = activeId && st.id === activeId;
        row.className = "radio-item" + (isCurrent ? " active" : "");

        const info = document.createElement("button");
        info.type = "button";
        info.className = "radio-item-info";
        info.title = st.name || "Без названия";
        const nameEl = document.createElement("div");
        nameEl.className = "radio-item-name";
        nameEl.textContent = (st.favorite ? "★ " : "") + (st.name || "Без названия");
        const metaEl = document.createElement("div");
        metaEl.className = "radio-item-meta";
        const parts = [];
        if (st.genre) parts.push(st.genre);
        if (st.codec) parts.push(st.bitrate > 0 ? `${st.codec} ${st.bitrate}k` : st.codec);
        if (st.country) parts.push(st.country);
        if (isCurrent && m.playing) parts.push("в эфире");
        metaEl.textContent = parts.join(" · ");
        info.appendChild(nameEl);
        info.appendChild(metaEl);

        const acts = document.createElement("div");
        acts.className = "radio-item-actions";

        const favBtn = document.createElement("button");
        favBtn.type = "button";
        favBtn.className = "radio-icon-btn" + (st.favorite ? " fav" : "");
        favBtn.textContent = radioGenre === "online" ? "+ Мои" : (st.favorite ? "★" : "☆");
        favBtn.title = radioGenre === "online" ? "Сохранить станцию" : "Избранное";
        favBtn.addEventListener("click", (ev) => {
          ev.stopPropagation();
          toggleRadioStationFavorite(st, radioGenre === "online");
        });
        acts.appendChild(favBtn);

        if (radioGenre !== "online") {
          const delBtn = document.createElement("button");
          delBtn.type = "button";
          delBtn.className = "radio-icon-btn";
          delBtn.textContent = "×";
          delBtn.title = st.custom ? "Удалить станцию" : "Скрыть встроенную станцию";
          delBtn.addEventListener("click", (ev) => {
            ev.stopPropagation();
            removeRadioStation(st);
          });
          acts.appendChild(delBtn);
        }

        row.appendChild(info);
        row.appendChild(acts);
        row.addEventListener("click", () => playRadioStation(st));
        box.appendChild(row);
      }
    }

    if ($("radioCatalogMeta")) {
      $("radioCatalogMeta").textContent = radioGenre === "online"
        ? `Найдено в мире: ${radioOnlineStations.length}`
        : `Станций в каталоге: ${radioStations.length}`;
    }
    if ($("btnRadioResetDefaults")) {
      $("btnRadioResetDefaults").hidden = radioHiddenPresetsCount <= 0;
    }
  }

  function applyRadioPlaybackState(m) {
    m = m || {};
    const isRadio = m.sourceType === "radio";
    const stEl = $("radioNowStation");
    const trEl = $("radioNowTrack");
    const ban = $("radioStatusBanner");
    const btnT = $("btnRadioToggle");
    const btnF = $("btnRadioFav");

    if (stEl) {
      stEl.textContent = isRadio ? (m.sourceLabel || "Интернет-радио") : "Интернет-радио";
    }
    if (trEl) {
      if (!isRadio) {
        trEl.textContent = "Выберите станцию или найдите её по названию";
      } else if (m.error) {
        trEl.textContent = m.error;
      } else if (m.buffering) {
        trEl.textContent = "Подключение к потоку...";
      } else if (m.title) {
        trEl.textContent = (m.artist && m.artist !== m.sourceLabel) ? `${m.artist} — ${m.title}` : m.title;
      } else {
        trEl.textContent = "Прямой эфир";
      }
    }
    if (ban) {
      ban.hidden = !isRadio;
      if (isRadio && m.error) {
        setSpriteText(ban, "warn", m.error);
        ban.className = "status-banner warn";
      } else if (isRadio && m.buffering) {
        setSpriteText(ban, "hourglass", `Буферизация: ${m.sourceLabel || "Радио"}...`);
        ban.className = "status-banner warn";
      } else if (isRadio && m.playing) {
        const codec = m.codecLabel ? ` · ${m.codecLabel}` : "";
        setSpriteText(ban, "antenna", `В эфире: ${m.sourceLabel || "Радио"}${codec}`);
        ban.className = "status-banner ok";
      } else if (isRadio && m.paused) {
        setSpriteText(ban, "pause", `Пауза: ${m.sourceLabel || "Радио"}`);
        ban.className = "status-banner";
      } else {
        ban.textContent = "Готово · выберите станцию или скажите «Алиса, включи радио»";
        ban.className = "status-banner";
      }
    }
    if (btnT) {
      const playing = isRadio && (m.playing || m.buffering);
      setSpriteText(btnT, playing ? "pause" : "play", playing ? "Пауза" : "Играть");
    }
    if (btnF) {
      const liked = isRadio && !!m.liked;
      btnF.textContent = liked ? "★" : "☆";
      btnF.classList.toggle("btn-accent", liked);
    }
    if (currentMusicProvider === "radio" && radioLoaded) {
      renderRadioList();
    }
  }

  async function loadRadioState() {
    try {
      const data = await api("/api/radio/state");
      radioStations = Array.isArray(data.stations) ? data.stations : [];
      radioLastStationId = data.lastStationId || "";
      radioHiddenPresetsCount = Number(data.hiddenPresetsCount || 0);
      if (typeof data.revision === "number") radioRevision = data.revision;
      radioLoaded = true;
      renderRadioList();
      if (data.music) applyRadioPlaybackState(data.music);
    } catch (e) {
      if ($("radioStatusBanner")) {
        $("radioStatusBanner").hidden = false;
        setSpriteText($("radioStatusBanner"), "warn", "Ошибка загрузки списка радио: " + e.message);
      }
    }
  }

  function handleRadioRevision(rev) {
    if (typeof rev !== "number" || rev <= 0) return;
    if (rev !== radioRevision) {
      radioRevision = rev;
      if (currentMusicProvider === "radio") loadRadioState();
      else radioLoaded = false;
    }
  }

  async function playRadioStation(st) {
    try {
      const res = await api("/api/radio/play", "POST", {
        id: st.id || "",
        url: st.url,
        name: st.name,
        genre: st.genre || ""
      });
      if (!res.ok) throw new Error(res.error || "Ошибка запуска");
      showToast("Радио: " + (st.name || "поток"));
    } catch (e) {
      showToast("Ошибка радио: " + e.message, true);
    }
  }

  async function sendRadioCommand(action) {
    try {
      const res = await api("/api/radio/command", "POST", { action });
      if (res && res.ok === false) throw new Error(res.error || "Сервис не ответил");
    } catch (e) {
      showToast("Ошибка радио: " + e.message, true);
    }
  }

  async function toggleRadioStationFavorite(st, addOnline) {
    try {
      const body = addOnline
        ? {
            action: "add",
            name: st.name,
            url: st.url,
            genre: st.genre || "Мир",
            codec: st.codec || "",
            bitrate: st.bitrate || 0,
            favorite: true
          }
        : {
            action: "favorite",
            id: st.id,
            favorite: !st.favorite
          };
      const res = await api("/api/radio/stations", "POST", body);
      radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
      radioHiddenPresetsCount = Number(res.hiddenPresetsCount || 0);
      if (typeof res.revision === "number") radioRevision = res.revision;
      renderRadioList();
      showToast(addOnline ? `Сохранено: ${st.name}` : (!st.favorite ? `В избранном: ${st.name}` : "Убрано из избранного"));
    } catch (e) {
      showToast("Ошибка радио: " + e.message, true);
    }
  }

  async function removeRadioStation(st) {
    try {
      const res = await api("/api/radio/stations", "POST", { action: "delete", id: st.id });
      radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
      radioHiddenPresetsCount = Number(res.hiddenPresetsCount || 0);
      if (typeof res.revision === "number") radioRevision = res.revision;
      renderRadioList();
      showToast(st.custom ? "Станция удалена" : "Встроенная станция скрыта");
    } catch (e) {
      showToast("Ошибка удаления: " + e.message, true);
    }
  }

  async function searchRadioOnline() {
    const seq = ++radioSearchSeq;
    const q = ($("radioSearchInput")?.value || "").trim();
    selectRadioGenre("online");
    if ($("radioCatalogMeta")) $("radioCatalogMeta").textContent = "Поиск в Radio-Browser...";
    try {
      const data = await api(`/api/radio/search?q=${encodeURIComponent(q)}&limit=30`);
      if (seq !== radioSearchSeq) return;
      radioOnlineStations = Array.isArray(data.stations) ? data.stations : [];
      renderRadioList();
    } catch (e) {
      if (seq !== radioSearchSeq) return;
      showToast("Ошибка поиска Radio-Browser: " + e.message, true);
    }
  }

  async function addCustomRadioStation() {
    const name = ($("radioAddName")?.value || "").trim();
    const genre = ($("radioAddGenre")?.value || "").trim();
    const url = ($("radioAddUrl")?.value || "").trim();
    if (!name || !url) {
      showToast("Укажите название и URL потока", true);
      return;
    }
    try {
      const res = await api("/api/radio/stations", "POST", { action: "add", name, genre, url, favorite: true });
      radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
      if (typeof res.revision === "number") radioRevision = res.revision;
      if ($("radioAddName")) $("radioAddName").value = "";
      if ($("radioAddGenre")) $("radioAddGenre").value = "";
      if ($("radioAddUrl")) $("radioAddUrl").value = "";
      if (radioGenre === "online") {
        selectRadioGenre("all");
      }
      renderRadioList();
      showToast(`Станция добавлена: ${name}`);
    } catch (e) {
      showToast("Не удалось добавить: " + e.message, true);
    }
  }

  if ($("btnRadioPrev")) $("btnRadioPrev").addEventListener("click", () => sendRadioCommand("prev"));
  if ($("btnRadioToggle")) $("btnRadioToggle").addEventListener("click", () => sendRadioCommand("toggle"));
  if ($("btnRadioStop")) $("btnRadioStop").addEventListener("click", () => sendRadioCommand("stop"));
  if ($("btnRadioNext")) $("btnRadioNext").addEventListener("click", () => sendRadioCommand("next"));
  if ($("btnRadioTv")) $("btnRadioTv").addEventListener("click", () => sendRadioCommand("open"));
  if ($("btnRadioFav")) {
    $("btnRadioFav").addEventListener("click", async () => {
      if (!radioLoaded) await loadRadioState();
      const m = state?.music || {};
      const activeId = (m.sourceType === "radio" && typeof m.trackId === "string" && m.trackId.startsWith("radio:"))
        ? m.trackId.slice(6)
        : radioLastStationId;
      const st = radioStations.find((s) => s.id === activeId);
      if (st) {
        toggleRadioStationFavorite(st, false);
        return;
      }
      const onlineSt = radioOnlineStations.find((s) => s.id === activeId);
      if (onlineSt) {
        toggleRadioStationFavorite(onlineSt, true);
      } else if (m.sourceType === "radio" && m.streamUrl) {
        toggleRadioStationFavorite({ name: m.sourceLabel || m.artist || m.title || "Радио", url: m.streamUrl, genre: "Мир" }, true);
      }
    });
  }
  function selectRadioGenre(genre) {
    radioGenre = genre || "all";
    if ($("radioGenreSelect")) $("radioGenreSelect").value = radioGenre;
    $("radioGenreFilter")?.querySelectorAll("[data-genre]").forEach((b) => {
      const match = b.dataset.genre === radioGenre;
      b.classList.toggle("active", match);
      b.setAttribute("aria-pressed", String(match));
    });
  }

  if ($("radioGenreFilter")) {
    const picker = $("radioGenreSelect");
    $("radioGenreFilter").querySelectorAll("[data-genre]").forEach((btn) => {
      picker?.add(new Option(btn.textContent.trim(), btn.dataset.genre));
      btn.addEventListener("click", () => changeGenre(btn.dataset.genre));
    });
    function changeGenre(genre) {
      selectRadioGenre(genre);
      if (radioGenre === "online" && radioOnlineStations.length === 0) searchRadioOnline();
      else renderRadioList();
    }
    if (picker) {
      picker.hidden = false;
      picker.addEventListener("change", () => changeGenre(picker.value));
    }
    selectRadioGenre(radioGenre);
  }
  if ($("radioSearchInput")) {
    $("radioSearchInput").addEventListener("input", () => {
      if (radioGenre !== "online") renderRadioList();
    });
    $("radioSearchInput").addEventListener("keydown", (ev) => {
      if (ev.key === "Enter") searchRadioOnline();
    });
  }
  if ($("btnRadioOnlineSearch")) $("btnRadioOnlineSearch").addEventListener("click", searchRadioOnline);
  if ($("btnRadioAdd")) $("btnRadioAdd").addEventListener("click", addCustomRadioStation);
  if ($("btnRadioResetDefaults")) {
    $("btnRadioResetDefaults").addEventListener("click", async () => {
      try {
        const res = await api("/api/radio/stations", "POST", { action: "reset_defaults" });
        radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
        radioHiddenPresetsCount = Number(res.hiddenPresetsCount || 0);
        renderRadioList();
        showToast("Встроенные станции восстановлены");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      }
    });
  }

  function setSpotifyFrameVisibility() {
    const frame = $("musicSpotify");
    if (frame && frame.hasAttribute("src")) {
      frame.contentWindow?.postMessage({
        type: "openstation-spotify-visibility",
        active: currentMusicProvider === "spotify" && $("tab-music").classList.contains("active"),
      }, location.origin);
    }
    const scFrame = $("musicSoundCloud");
    if (scFrame && scFrame.hasAttribute("src")) {
      scFrame.contentWindow?.postMessage({
        type: "openstation-sc-visibility",
        active: currentMusicProvider === "soundcloud" && $("tab-music").classList.contains("active"),
      }, location.origin);
    }
  }

  // Plugins load independently of the active source. Preserve the mounted
  // form so changing sources never discards credentials or focus inside it.
  const naviSection = $("musicNavidrome");
  const musicExtras = $("musicExtrasMount");
  function syncNavidromeSection() {
    const active = currentMusicProvider === "navidrome";
    const available = !!musicExtras.childElementCount;
    naviSection.hidden = !active && !available;
    $("musicNavidromeEmpty").hidden = available;
    if (active) naviSection.open = true;
  }
  new MutationObserver(syncNavidromeSection).observe(musicExtras, {childList:true});
  syncNavidromeSection();

  function renderMusicProvider(provider) {
    const wasNavidrome = currentMusicProvider === "navidrome";
    currentMusicProvider = provider || (isMidi ? "radio" : "yandex");
    if (isMidi && currentMusicProvider !== "radio" &&
        !(Array.isArray(musicServices) && musicServices.some((s) => s.id === currentMusicProvider))) {
      currentMusicProvider = "radio";
    }
    const spotify = !isMidi && currentMusicProvider === "spotify";
    const soundcloud = !isMidi && currentMusicProvider === "soundcloud";
    const qobuz = !isMidi && currentMusicProvider === "qobuz";
    const tidal = !isMidi && currentMusicProvider === "tidal";
    const navidrome = currentMusicProvider === "navidrome";
    const radio = currentMusicProvider === "radio";
    $("tab-music").classList.toggle("spotify-selected", spotify || qobuz || tidal || navidrome || (currentMusicProvider !== "yandex" && !soundcloud && !radio));
    $("tab-music").classList.toggle("soundcloud-selected", soundcloud);
    $("tab-music").classList.toggle("radio-selected", radio || isMidi);
    $("musicYandexLogin").hidden = isMidi || currentMusicProvider !== "yandex";
    if ($("mediaReceivers")) $("mediaReceivers").hidden = isMidi;
    renderPluginMusic();
    // Unified single-player binding: unload inactive iframes so only one player lives in memory.
    const mountFrame = (id, active, src) => {
      const el = $(id);
      if (!el) return;
      el.hidden = !active;
      if (active) {
        if (!el.hasAttribute("src")) el.src = src;
      } else if (el.hasAttribute("src")) {
        el.removeAttribute("src");
      }
    };
    mountFrame("musicSpotify", spotify, "/spotify.html");
    mountFrame("musicSoundCloud", soundcloud, "/soundcloud.html");
    mountFrame("musicQobuz", qobuz, "/qobuz.html");
    mountFrame("musicTidal", tidal, "/tidal.html");
    if ($("musicRadio")) $("musicRadio").hidden = !radio;
    positionMusicVolume();
    if (radio && !radioLoaded) loadRadioState();
    if (!navidrome && wasNavidrome) naviSection.open = false;
    syncNavidromeSection();
    $("musicProvider").querySelectorAll("[data-provider]").forEach((btn) => {
      const active = btn.dataset.provider === currentMusicProvider;
      btn.classList.toggle("active", active);
      btn.setAttribute("aria-pressed", String(active));
    });
    syncSourcePicker();
    if (!isMidi) setSpotifyFrameVisibility();
  }

  function renderVoiceMusicConfig(provider, locked) {
    voiceMusicProvider = provider || (isMidi ? "radio" : "yandex");
    voiceMusicLocked = Boolean(locked);
    const hintEl = $("musicVoiceHint");
    if (hintEl) {
      const svc = musicServices.find((s) => s.id === voiceMusicProvider);
      const labels = {radio:"Радио", yandex:"Яндекс Музыка", spotify:"Spotify", soundcloud:"SoundCloud", qobuz:"Qobuz", tidal:"TIDAL"};
      const name = svc?.name || labels[voiceMusicProvider] || voiceMusicProvider;
      hintEl.textContent = "По умолчанию · " + name;
    }
    if (state && state.music) {
      state.music.preferredProvider = voiceMusicProvider;
      applyMusicState(state.music);
    }
  }

  function saveVoiceMusicConfig(patch, toastText) {
    const nextProvider = patch.provider !== undefined ? patch.provider : voiceMusicProvider;
    const nextLocked = patch.locked !== undefined ? Boolean(patch.locked) : voiceMusicLocked;
    const choice = ++providerChoice;
    renderVoiceMusicConfig(nextProvider, nextLocked);
    providerWrites = providerWrites.then(async () => {
      try {
        const saved = await api("/api/music/provider", "POST", patch);
        if (choice === providerChoice) {
          renderVoiceMusicConfig(saved.provider || nextProvider, saved.locked);
          if (toastText) showToast(toastText);
        }
      } catch (error) {
        if (choice === providerChoice) {
          showToast(error.message, true);
          try {
            const saved = await api("/api/music/provider");
            renderVoiceMusicConfig(saved.provider, saved.locked);
          } catch (_) {}
        }
      }
    });
  }

  async function syncMusicProvider() {
    let overrideProvider = "";
    if (openSpotifyFromLink) {
      openSpotifyFromLink = false;
      if (!isMidi) overrideProvider = "spotify";
    } else if (openSoundCloudFromLink) {
      openSoundCloudFromLink = false;
      if (!isMidi) overrideProvider = "soundcloud";
    } else if (openRadioFromLink) {
      openRadioFromLink = false;
      overrideProvider = "radio";
    }
    if (overrideProvider) {
      musicTabInitialized = true;
      renderMusicProvider(overrideProvider);
    }
    const choice = providerChoice;
    try {
      await providerWrites;
      const data = await api("/api/music/provider");
      if (choice === providerChoice) {
        let services = Array.isArray(data.services) ? data.services : [];
        if (isMidi) {
          services = services.filter((s) => s && s.id && !["yandex", "spotify", "soundcloud", "qobuz", "tidal"].includes(s.id));
          if (!services.some((s) => s.id === "radio")) {
            services.unshift({ id: "radio", name: "Интернет-радио", actions: ["play_my_wave", "play", "pause", "stop", "prev", "next"] });
          }
        }
        if (!services.length) return;
        musicServices = services;
        const group = $("musicProvider"); group.replaceChildren();
        for (const service of musicServices) {
          const btn = document.createElement("button"); btn.type = "button"; btn.className = "seg";
          btn.dataset.provider = service.id; btn.textContent = service.name; group.append(btn);
        }
        let activeProvider = data.provider || (isMidi ? "radio" : "");
        if (isMidi && !musicServices.some((s) => s.id === activeProvider)) activeProvider = "radio";
        renderVoiceMusicConfig(activeProvider, data.locked);
        const keepTab = musicTabInitialized && musicServices.some((s) => s.id === currentMusicProvider);
        musicTabInitialized = true;
        renderMusicProvider(overrideProvider || (keepTab ? currentMusicProvider : activeProvider));
      }
    } catch (_) {}
  }

  function syncSourcePicker() {
    const picker = $("musicSource");
    if (!picker) return;
    const services = Array.from($("musicProvider").querySelectorAll("[data-provider]"));
    const selected = currentMusicProvider || (isMidi ? "radio" : "yandex");
    const changed = services.length !== picker.options.length || services.some((btn, i) =>
      btn.dataset.provider !== picker.options[i]?.value || btn.textContent !== picker.options[i]?.textContent);
    if (changed) picker.replaceChildren(...services.map(btn => new Option(btn.textContent, btn.dataset.provider)));
    picker.value = selected;
    if (picker.selectedIndex < 0 && selected) {
      // A playing plugin can disappear while the app is open. Keep the active
      // source legible and allow switching to another installed service.
      const option = new Option("Другой сервис", selected, false, true);
      option.disabled = true;
      picker.prepend(option);
    }
    picker.disabled = services.length < 2 && picker.options.length <= 1;
  }

  function chooseMusicProvider(id) {
    if (!id) return;
    musicTabInitialized = true;
    renderMusicProvider(id);
    const svc = musicServices.find((s) => s.id === id);
    saveVoiceMusicConfig({ provider: id, locked: true }, `По умолчанию · ${svc ? svc.name : id}`);
  }
  $("musicProvider").addEventListener("click", event => {
    chooseMusicProvider(event.target.closest("[data-provider]")?.dataset.provider);
  });
  $("musicSource")?.addEventListener("change", event => chooseMusicProvider(event.target.value));
  syncSourcePicker();
  function renderPluginMusic() {
    const panel = $("musicPlugin"); if (!panel) return;
    panel.hidden = ["yandex", "spotify", "soundcloud", "qobuz", "tidal", "navidrome", "radio"].includes(currentMusicProvider);
    if (panel.hidden) return;
    panel.replaceChildren();
    const service = musicServices.find(s => s.id === currentMusicProvider);
    const title = document.createElement("h3"); title.textContent = service?.name || "Выбранный сервис недоступен"; panel.append(title);
    const hint = document.createElement("p"); hint.className = "hint";
    hint.textContent = "Выбран для новых запусков. Голосовые команды «пауза» и «дальше» управляют текущим проигрывателем."; panel.append(hint);
    if (!service) return;
    const status = document.createElement("p"); status.setAttribute("aria-live", "polite"); panel.append(status);
    const buttons = document.createElement("div"); buttons.className = "btn-row"; panel.append(buttons);
    async function command(action, extra = {}) {
      buttons.querySelectorAll("button").forEach(b => b.disabled = true);
      try { await api("/api/music/control", "POST", {service: service.id, action, fromUi: true, ...extra}); await refresh(); }
      catch(e) { showToast(e.message, true); }
      finally { buttons.querySelectorAll("button").forEach(b => b.disabled = false); }
    }
    for (const [action,label] of [["play_my_wave","Включить музыку"],["prev","Назад"],["play","Продолжить"],["pause","Пауза"],["next","Дальше"],["stop","Стоп"]]) {
      if (!service.actions?.includes(action)) continue;
      const b = document.createElement("button"); b.type="button"; b.className="btn btn-sm"; b.textContent=label;
      b.addEventListener("click", () => command(action)); buttons.append(b);
    }
    if(service.actions?.includes("play_query")) {
      const form=document.createElement("form"), input=document.createElement("input"), b=document.createElement("button");
      form.className="input-send-row"; input.placeholder="Название песни"; input.setAttribute("aria-label","Найти песню"); b.textContent="Включить"; b.className="btn btn-sm";
      form.append(input,b); panel.append(form); form.addEventListener("submit", async e=>{e.preventDefault();if(input.value.trim()){b.disabled=true;await command("play_query",{query:input.value.trim()});b.disabled=false;}});
    }
    async function refresh() {
      try { const data=await api("/api/music/services"), state=data.services.find(s=>s.id===service.id)?.status;
        if (!panel.contains(status)) return;
        status.textContent=state?.ok ? ({playing:"Играет",paused:"На паузе",idle:"Остановлено"}[state.state] || "") + (state.title ? ": " + state.title : "") : "Не удалось получить состояние сервиса";
      } catch (_) { status.textContent="Сервис недоступен"; }
    }
    refresh();
  }
  // These two same-origin catalogs have no postMessage height reporter. Observe
  // content instead of the document, which is at least as tall as the iframe.
  for (const id of ["musicQobuz", "musicTidal"]) {
    const frame = $(id);
    if (!frame || typeof ResizeObserver === "undefined") continue;
    let observer;
    frame.addEventListener("load", () => {
      observer?.disconnect();
      const catalog = frame.contentDocument?.querySelector("main");
      if (!catalog || !frame.hasAttribute("src")) return;
      observer = new ResizeObserver(() => {
        const height = catalog.scrollHeight;
        if (height > 0) frame.style.height = Math.min(height + 4, 14000) + "px";
      });
      observer.observe(catalog);
    });
  }
  $("musicSpotify").addEventListener("load", setSpotifyFrameVisibility);
  if ($("musicSoundCloud")) $("musicSoundCloud").addEventListener("load", setSpotifyFrameVisibility);
  window.addEventListener("message", (event) => {
    const frame = $("musicSpotify");
    const scFrame = $("musicSoundCloud");
    if (event.origin === location.origin && frame && event.source === frame.contentWindow &&
        event.data?.type === "openstation-spotify-height") {
      const height = Number(event.data.height);
      if (Number.isFinite(height)) frame.style.height = Math.max(280, Math.min(height, 14000)) + "px";
    }
    if (event.origin === location.origin && scFrame && event.source === scFrame.contentWindow &&
        event.data?.type === "openstation-sc-height") {
      const height = Number(event.data.height);
      if (Number.isFinite(height)) scFrame.style.height = Math.max(280, Math.min(height, 14000)) + "px";
    }
  });

  const RESET_SECTION_LABELS = {
    assistant: "Ассистент и голос",
    audio: "Звук, микрофоны и DSP",
    led_ring: "LED-кольцо сверху",
    led_screen: "Экран и ночной режим",
    music: "Музыка по умолчанию",
    input: "Кнопки станции и пульт",
    alarms: "Будильники и таймеры",
    smart_home: "Умный дом и сценарии",
    plugins: "Плагины и ИИ-персонажи",
    network: "Сеть, город и OTA"
  };

  async function runSelectiveConfigReset(sections, allFlag = false) {
    const list = allFlag ? Object.keys(RESET_SECTION_LABELS) : (Array.isArray(sections) ? sections : []);
    if (!list.length) {
      showToast("Выберите хотя бы один раздел для сброса", true);
      return false;
    }
    const keepSecrets = $("resetKeepSecrets") ? $("resetKeepSecrets").checked : true;
    const names = list.map(resetLabel).join(", ");
    const msg = (allFlag
      ? `Сбросить ВСЕ настройки ${editionName()} к стандартным значениям?`
      : `Сбросить выбранные разделы (${names}) к стандартным значениям?`) +
      (keepSecrets
        ? "\n\nAPI-ключи и вход в аккаунты будут сохранены."
        : "\n\nВНИМАНИЕ: сохранённые API-ключи и привязки аккаунтов также будут очищены!");
    if (typeof window !== "undefined" && typeof window.confirm === "function" && !window.confirm(msg)) {
      return false;
    }
    const btnSel = $("btnResetSelected");
    const btnAll = $("btnResetFactory");
    const hint = $("resetStatusHint");
    if (btnSel) btnSel.disabled = true;
    if (btnAll) btnAll.disabled = true;
    if (hint) hint.textContent = "Выполняется сброс настроек…";
    try {
      const res = await api("/api/config/reset", "POST", {
        sections: list,
        all: !!allFlag,
        keepSecrets
      });
      applyTelemetry(res, true);
      if (list.includes("music") || allFlag) syncMusicProvider();
      if (list.includes("smart_home") || allFlag) loadHome();
      const doneText = `Сброшено: ${names}`;
      if (hint) hint.textContent = doneText;
      showToast(doneText);
      return true;
    } catch (e) {
      if (hint) hint.textContent = "Ошибка сброса: " + e.message;
      showToast("Ошибка сброса: " + e.message, true);
      return false;
    } finally {
      if (btnAll) btnAll.disabled = false;
      if (btnSel) updateResetSelection();
    }
  }

  function resetLabel(key) {
    if (key === "led_screen" && isOne) return "Ночной режим";
    if (key === "led_screen" && isMidi) return "Часы и ночной режим";
    return RESET_SECTION_LABELS[key] || key;
  }
  function updateResetSelection() {
    const screen = document.querySelector('[data-reset-sec="led_screen"]');
    if (screen) screen.parentElement.querySelector("span").textContent = resetLabel("led_screen");
    if ($("btnResetSelected")) $("btnResetSelected").disabled =
      !document.querySelector(".js-reset-sec:checked") || !!$("btnResetFactory")?.disabled;
  }
  if ($("btnResetSelectAll")) {
    $("resetSectionsGrid")?.addEventListener("change", updateResetSelection);
    window.addEventListener("openstation:platform", updateResetSelection);
    updateResetSelection();
    $("btnResetSelectAll").addEventListener("click", () => {
      document.querySelectorAll(".js-reset-sec").forEach((cb) => { cb.checked = true; });
      updateResetSelection();
    });
  }
  if ($("btnResetClearSel")) {
    $("btnResetClearSel").addEventListener("click", () => {
      document.querySelectorAll(".js-reset-sec").forEach((cb) => { cb.checked = false; });
      updateResetSelection();
    });
  }
  if ($("btnResetSelected")) {
    $("btnResetSelected").addEventListener("click", () => {
      const picked = Array.from(document.querySelectorAll(".js-reset-sec"))
        .filter((cb) => cb.checked)
        .map((cb) => cb.dataset.resetSec)
        .filter(Boolean);
      runSelectiveConfigReset(picked, false);
    });
  }
  if ($("btnResetFactory")) {
    $("btnResetFactory").addEventListener("click", () => {
      runSelectiveConfigReset(Object.keys(RESET_SECTION_LABELS), true);
    });
  }
  // This settings view also lists excluded devices. The TV and voice tools
  // request the default, filtered list. Access never sends a power command.
  let yiotBusy = false;
  let yiotRequest = null;

  // Настройки входа и доступа не мешают повседневному управлению приборами.
  function showYiotSettings(open) {
    if (!open) {
      $("yiotSecret").value = $("yiotToken").value = "";
      $("yiotToken").removeAttribute("aria-invalid");
      if (!$("yiotGuideId").value) {
        $("yiotAuthorize").removeAttribute("href");
        $("yiotAuthorize").setAttribute("aria-disabled", "true");
        $("yiotGuideError").textContent = "";
      }
    }
    $("yiotSettings").hidden = !open;
    $("btnYiotSettings").setAttribute("aria-expanded", String(open));
  }

  // Число доступных приборов и результат проверки Яндекса — разные показатели.
  function showYiotState(kind, label, detail) {
    $("yiotState").dataset.state = kind;
    $("yiotState").textContent = label;
    $("yiotDetail").textContent = detail;
    const refresh = $("btnYiotRefresh");
    refresh.title = kind === "error" ? "Повторить проверку подключения" : "Обновить список устройств";
    refresh.setAttribute("aria-label", refresh.title);
    refresh.classList.toggle("retry", kind === "error");
  }

  // Пока станция не подтвердила состояние, не отправляем вторую команду по старой плитке.
  function yiotPending(pending) {
    yiotBusy = pending;
    $("yandexIotCard").setAttribute("aria-busy", String(pending));
    $("yandexIotCard").querySelectorAll("button,input").forEach(el => { el.disabled = pending; });
  }
  // Доступ на станции не зависит от того, включено ли питание прибора.
  function showYiotCount(devices) {
    const used = devices.filter(d => d.enabledForStation !== false).length;
    $("yiotBadge").textContent = "Доступно " + used + " из " + devices.length;
  }
  // Меняем интерфейс только после подтверждения записи от станции.
  async function yiotWrite(path, body, accept) {
    if (yiotBusy) return false;
    $("yiotStatusMsg").textContent = "";
    yiotPending(true);
    try {
      const result = await api("/api/yandex-iot/" + path, "POST", body);
      if (result.ok !== true || (accept && !accept(result))) {
        throw new Error(result.error || "Станция не подтвердила изменение");
      }
      return true;
    } catch (e) {
      $("yiotStatusMsg").textContent = e.message;
      showToast(e.message, true);
      return false;
    } finally { yiotPending(false); }
  }
  // Выбираем только локальные иллюстрации по типу из API, а не по пользовательскому имени.
  function yiotIcon(type) {
    const kind = String(type || "").replace(/^devices\.types\./, "");
    if (kind === "cooking.kettle") return "kettle";
    if (kind === "thermostat.ac") return "ac";
    switch (kind.split(".")[0]) {
      case "light": return "bulb";
      case "thermostat": return "thermostat";
      case "smart_speaker": return "speaker";
      case "media_device": return "tv";
      case "vacuum_cleaner": return "vacuum";
      case "dishwasher": return "dishwasher";
      case "switch": return "switch";
      case "socket": return "socket";
      default: return "device";
    }
  }

  // Комнаты с одинаковыми именами различаем по ID; после обновления сохраняем свёрнутые группы.
  function renderYiotRooms(devices, rooms) {
    const grid = $("yiotDevicesGrid");
    const closed = new Set(Array.from(grid.querySelectorAll(".yiot-room:not([open])"), el => el.dataset.key));
    const names = new Map(rooms.map(room => [room.id, room.name]));
    const groups = new Map();
    for (const device of devices) {
      const room = device.room || names.get(device.roomId) || "";
      const key = room && (device.roomId ? "id:" + device.roomId : "name:" + room);
      if (!groups.has(key)) groups.set(key, {room, items:[]});
      groups.get(key).items.push(device);
    }
    const content = document.createDocumentFragment();
    for (const [key, {room, items}] of [...groups].sort(([a], [b]) => Number(!a) - Number(!b))) {
      const group = document.createElement("details");
      group.className = "yiot-room";
      group.dataset.key = key;
      group.open = !closed.has(key);
      const heading = document.createElement("summary");
      heading.textContent = room || "Без комнаты";
      const tiles = document.createElement("div");
      tiles.className = "yiot-tiles";
      for (const device of items) tiles.append(renderYiotDevice(device, devices, heading.textContent));
      group.append(heading, tiles);
      content.append(group);
    }
    grid.replaceChildren(content);
  }

  // Питание и доступ станции — разные действия. Нажатие на саму плитку не меняет состояние прибора.
  function renderYiotDevice(device, devices, room) {
    const row = document.createElement("section");
    row.className = "yiot-device";
    const icon = document.createElementNS("http://www.w3.org/2000/svg", "svg");
    icon.setAttribute("aria-hidden", "true");
    icon.setAttribute("class", "yiot-icon");
    const use = document.createElementNS(icon.namespaceURI, "use");
    use.setAttribute("href", "#yiot-" + yiotIcon(device.type));
    icon.append(use);
    const title = document.createElement("h3");
    title.textContent = device.name || device.id;
    const name = title.textContent + ", " + room;
    const summary = document.createElement("div");
    summary.className = "hint";
    const access = document.createElement("label");
    access.className = "yiot-access";
    const allow = document.createElement("input");
    allow.type = "checkbox";
    allow.setAttribute("aria-label", "Доступ на станции · " + name);
    access.append("Доступ", allow);
    row.append(icon, title, summary);
    // Скрываем управление исключённым прибором, оставляя возможность вернуть доступ.
    function syncAccess() {
      const enabled = device.enabledForStation !== false;
      allow.checked = enabled;
      row.querySelectorAll(".yiot-power, input[type=range]").forEach(control => { control.hidden = !enabled; });
      row.classList.toggle("excluded", !enabled);
      row.classList.toggle("is-on", enabled && device.hasOn !== false && !!device.on);
      const parts = [];
      if (!enabled) parts.push("Нет доступа");
      else {
        if (device.supportsOnOff && device.hasOn !== false) parts.push(device.on ? "Вкл" : "Выкл");
        if (device.supportsBrightness && Number.isFinite(device.brightness)) parts.push(device.brightness + " %");
        if (device.supportsTemp && Number.isFinite(device.targetTemp)) parts.push(device.targetTemp + " °C");
      }
      summary.textContent = parts.filter(Boolean).join(" · ");
      summary.hidden = !summary.textContent;
    }
    allow.addEventListener("change", async () => {
      const requested = allow.checked;
      const ok = await yiotWrite("device", {deviceId: device.id, enabledForStation: requested},
        r => r.deviceId === device.id && r.enabledForStation === requested);
      if (ok) {
        device.enabledForStation = requested;
        showYiotCount(devices);
        const message = (requested ? "Открыт доступ" : "Доступ выключен") + " · " + name;
        $("yiotStatusMsg").textContent = message;
        showToast(message);
      }
      syncAccess();
      allow.focus({preventScroll:true});
    });
    if (device.supportsOnOff) {
      const power = document.createElement("button");
      power.type = "button";
      power.className = "yiot-power";
      power.title = (device.on ? "Выключить" : "Включить") + " · " + name;
      power.setAttribute("aria-label", "Питание · " + name);
      if (device.hasOn !== false) power.setAttribute("aria-pressed", String(!!device.on));
      power.append($("yiotPowerIcon").content.cloneNode(true));
      power.onclick = async () => {
        if (await yiotWrite("action", {deviceId: device.id, type:"devices.capabilities.on_off",
          instance:"on", value:!device.on})) loadYandexIot();
      };
      row.append(power);
    }
    if (device.supportsBrightness) {
      const level = document.createElement("input");
      level.type = "range";
      level.min = "1";
      level.max = "100";
      level.value = String(device.brightness ?? 50);
      level.setAttribute("aria-label", "Яркость · " + name);
      level.onchange = async () => {
        if (await yiotWrite("action", {deviceId:device.id, type:"devices.capabilities.range",
          instance:"brightness", value:Number(level.value)})) loadYandexIot();
        else level.value = String(device.brightness ?? 50);
      };
      row.append(level);
      globalThis.bindVolumeSlider?.(level);
    }
    if (typeof device.enabledForStation === "boolean") row.append(access);
    syncAccess();
    return row;
  }

  // Вход считается подтверждённым только после успешного чтения Яндекс IoT, даже при пустом списке.
  async function loadYandexIot() {
    if (isMidi || (yiotBusy && !yiotRequest) || !$("yandexIotCard")) return;
    yiotRequest?.abort();
    const request = yiotRequest = new AbortController();
    const timeout = setTimeout(() => request.abort(), 15000);
    const badge = $("yiotBadge");
    const msg = $("yiotStatusMsg");
    const grid = $("yiotDevicesGrid");
    const scenes = $("yiotScenarios");
    const error = $("yiotError");
    const credentials = $("yiotCredentials");
    const recovering = $("yiotState").dataset.state === "error";
    yiotPending(true);
    error.textContent = msg.textContent = "";
    showYiotState("loading", "Проверяем…", "Проверяем связь с Яндексом…");
    try {
      const r = await api("/api/yandex-iot/status?manage=1", "GET", null, request.signal);
      if (request !== yiotRequest) return;
      if (r.ok !== true || typeof r.tokenSet !== "boolean" || typeof r.enabled !== "boolean")
        throw new Error("Станция не подтвердила состояние подключения.");
      const connected = r.tokenSet && r.enabled;
      if (connected && !Array.isArray(r.devices))
        throw new Error("Станция не получила список устройств Яндекса.");
      $("yiotConnection").hidden = !r.tokenSet;
      $("yiotEnabled").checked = r.enabled;
      $("btnYiotClear").hidden = !r.tokenSet;
      $("yiotLoginLabel").textContent = r.tokenSet ? "Войти заново или заменить токен" : "Войти в Яндекс";
      const devices = connected && Array.isArray(r.devices) ? r.devices : [];
      const scripts = connected && Array.isArray(r.scenarios) ? r.scenarios : [];
      $("yiotAccessHint").hidden = !devices.some(d => typeof d.enabledForStation === "boolean");
      $("yiotScenesGroup").hidden = !scripts.length;
      renderYiotRooms(devices, Array.isArray(r.rooms) ? r.rooms : []);
      scenes.replaceChildren();
      if (!connected) {
        badge.textContent = "";
        showYiotSettings(true);
        if (r.tokenSet) showYiotState("off", "Отключено", "Токен сохранён. Включите доступ на станции без повторного входа.");
        else {
          showYiotState("off", "Нет входа", "Войдите в Яндекс, чтобы увидеть комнаты и устройства.");
          credentials.open = true;
        }
        return;
      }
      if (recovering && !$("yiotToken").value && !$("yiotPair").open && !$("yiotGuide").open) credentials.open = false;
      const time = new Date().toLocaleTimeString("ru-RU", {hour:"2-digit", minute:"2-digit"});
      showYiotState("ok", "Подключено", "Проверено в " + time);
      showYiotCount(devices);
      if (!devices.length) msg.textContent = "В аккаунте Яндекса нет устройств.";
      scripts.forEach(sc => {
        const button = document.createElement("button");
        button.className = "btn btn-sm";
        button.type = "button";
        button.textContent = sc.name || sc.id;
        button.onclick = async () => {
          if (await yiotWrite("action", {scenarioId:sc.id})) showToast("Сценарий запущен · " + button.textContent);
        };
        scenes.append(button);
      });
      return true;
    } catch (e) {
      if (request !== yiotRequest) return;
      grid.replaceChildren();
      scenes.replaceChildren();
      $("yiotScenesGroup").hidden = $("yiotAccessHint").hidden = true;
      badge.textContent = "";
      const auth = e.status === 401 || e.status === 403;
      showYiotState("error", auth ? "Нужен вход" : "Нет связи", auth ? "Яндекс не подтвердил доступ." : "Не удалось проверить подключение.");
      error.textContent = auth ? "Войдите в Яндекс заново и проверьте права приложения." : "Проверьте сеть и нажмите «Повторить».";
      if (auth) {
        showYiotSettings(true);
        credentials.open = true;
        $("yiotLoginLabel").textContent = "Войти заново или заменить токен";
        $("btnYiotClear").hidden = false;
      }
    } finally {
      clearTimeout(timeout);
      if (request === yiotRequest) {
        yiotRequest = null;
        yiotPending(false);
      }
    }
  }

  function initYiotPairing() {
    const host = location.hostname;
    const local = /^(?:localhost|[\w.-]+\.local|\[::1\]|\[(?:f[cd]|fe[89ab])[0-9a-f:]+\])$/i.test(host)
      || /^(?:(?:10|127)\.\d+|192\.168|172\.(?:1[6-9]|2\d|3[01]))\.\d+\.\d+$/.test(host);
    if (!window.isSecureContext && !(location.protocol === "http:" && local)) {
      $("yiotUnsafe").hidden = false;
      return;
    }

    const setup = $("yiotPairSetup");
    const msg = $("yiotPairStatus");
    const secret = $("yiotSecret");
    const client = $("yiotClientId");
    setup.hidden = false;
    let active = null;
    function cancelSession(session) {
      if (session) api("/api/yandex-iot/auth/cancel", "POST", {session}).catch(() => {});
    }
    function finish(message, success = false) {
      if (!active) return;
      clearTimeout(active.poll);
      clearInterval(active.timer);
      if (!success) cancelSession(active.session);
      active = null;
      yiotPending(false);
      setup.hidden = false;
      $("yiotCancelRow").hidden = $("yiotQrBox").hidden = true;
      $("yiotQr").removeAttribute("src");
      $("yiotUserCode").textContent = $("yiotExpiry").textContent = "";
      msg.textContent = message;
      if (success) {
        $("yiotToken").value = client.value = $("yiotGuideId").value = "";
        $("yiotPair").open = $("yiotGuide").open = $("yiotCredentials").open = false;
        $("yiotDevicesGrid").replaceChildren();
        $("yiotScenesGroup").hidden = true;
        showYiotSettings(false);
        loadYandexIot().then(connected => { if (connected) showToast("Дом с Алисой подключён"); });
      }
    }
    function countdown(job) {
      if (job !== active) return;
      const left = Math.ceil((job.expiry - Date.now()) / 1000);
      if (left <= 0) return finish("Код истёк. Получите новый код.");
      $("yiotExpiry").textContent = "Код действует ещё " + Math.floor(left / 60) + " мин " + left % 60 + " с";
    }
    function schedule(job, interval) {
      if (job !== active) return;
      const delay = Math.max(5, Number(interval) || 5) * 1000;
      job.poll = setTimeout(async () => {
        if (job !== active) return;
        if (Date.now() >= job.expiry) return finish("Код истёк. Получите новый код.");
        try {
          const result = await api("/api/yandex-iot/auth/poll", "POST", {session:job.session});
          if (job !== active) return;
          if (result?.ok) return finish("", true);
          if (!result?.pending) return finish(result?.error || "Яндекс не подтвердил вход.");
          msg.textContent = "Ждём подтверждения в Яндексе…";
          schedule(job, result.interval);
        } catch (e) {
          if (job !== active) return;
          if (e.status) return finish(e.message);
          msg.textContent = "Станция не отвечает. Повторяем проверку…";
          schedule(job, interval);
        }
      }, delay);
    }
    $("btnYiotStart").onclick = async () => {
      if (yiotBusy) return;
      const clientId = client.value.trim();
      if (!/^[\da-f]{32}$/i.test(clientId)) {
        client.setAttribute("aria-invalid", "true");
        msg.textContent = "В ClientID должно быть 32 символа от 0 до 9 и от a до f.";
        return client.focus();
      }
      if (!secret.value.trim()) {
        secret.setAttribute("aria-invalid", "true");
        msg.textContent = "Введите Client secret из настроек приложения.";
        return secret.focus();
      }
      const job = active = {};
      yiotPending(true);
      setup.hidden = true;
      $("yiotCancelRow").hidden = $("btnYiotCancel").disabled = false;
      $("yiotStatusMsg").textContent = "";
      msg.textContent = "Получаем код…";
      try {
        const request = api("/api/yandex-iot/auth/start", "POST", {clientId, secret:secret.value.trim()});
        secret.value = "";
        const data = await request;
        if (job !== active) return cancelSession(data?.session);
        job.session = data?.session;
        if (!job.session || !data.userCode || !data.qrSvg || !(data.expiresIn > 0))
          return finish(data?.error || "Не удалось получить код. Повторите вход.");
        job.expiry = Date.now() + data.expiresIn * 1000;
        const page = data.verificationUrl === "https://ya.ru/device" ? "ya.ru/device" : "oauth.yandex.ru/device";
        $("yiotVerification").href = "https://" + page;
        $("yiotVerification").textContent = page;
        $("yiotQr").src = "data:image/svg+xml;charset=utf-8," + encodeURIComponent(data.qrSvg);
        $("yiotUserCode").textContent = data.userCode;
        $("yiotQrBox").hidden = false;
        msg.textContent = "Ждём подтверждения в Яндексе…";
        countdown(job);
        job.timer = setInterval(() => countdown(job), 1000);
        schedule(job, data.interval);
      } catch (e) {
        if (job === active) finish(e.message);
      }
    };
    $("btnYiotCancel").onclick = () => finish("Вход отменён.");
    for (const id of ["yiotPair", "yiotCredentials", "yandexIotCard"]) {
      $(id).addEventListener("toggle", () => {
        if (!$(id).open) {
          secret.value = "";
          finish("Вход отменён.");
        }
      });
    }
  }

  function yiotTokenFromInput(input) {
    let token = input.trim().replace(/^(?:Bearer|OAuth)\s+/i, "");
    if (/^https?:/i.test(token)) {
      try {
        const u = new URL(token);
        if (u.origin !== "https://oauth.yandex.ru" || u.pathname !== "/verification_code" ||
            u.username || u.password || u.search) return "";
        const values = new URLSearchParams(u.hash.slice(1)).getAll("access_token");
        token = values.length === 1 ? values[0] : "";
      } catch { return ""; }
    }
    return /^[\x21-\x7e]{1,2048}$/.test(token) && !/[?#&:]/.test(token) ? token : "";
  }

  function initYandexIot() {
    if (isMidi || !$("yandexIotCard")) return;
    initYiotPairing();
    const guide = $("yiotGuide");
    const app = $("yiotGuideId");
    const link = $("yiotAuthorize");
    function updateGuide() {
      const id = app.value.trim();
      const valid = /^[\da-f]{32}$/i.test(id);
      link.setAttribute("aria-disabled", String(!valid));
      $("yiotGuideError").textContent = !id || valid ? "" : "Проверьте ClientID. Нужны 32 символа от 0 до 9 и от a до f.";
      if (valid) link.href = "https://oauth.yandex.ru/authorize?response_type=token&client_id=" + id +
          "&redirect_uri=https%3A%2F%2Foauth.yandex.ru%2Fverification_code";
      else link.removeAttribute("href");
    }
    guide.addEventListener("toggle", () => {
      if (guide.open && !app.value) app.value = $("yiotClientId").value.trim();
      updateGuide();
    });
    app.addEventListener("input", updateGuide);
    $("btnYiotSettings").onclick = () => showYiotSettings($("yiotSettings").hidden);
    for (const id of ["yiotClientId", "yiotSecret", "yiotToken"]) {
      $(id).oninput = () => {
        if (id === "yiotToken" && $(id).hasAttribute("aria-invalid")) $("yiotError").textContent = "";
        $(id).removeAttribute("aria-invalid");
      };
    }
    $("btnYiotSave").onclick = async () => {
      if (yiotBusy) return;
      const token = yiotTokenFromInput($("yiotToken").value);
      if (!token) {
        $("yiotToken").setAttribute("aria-invalid", "true");
        $("yiotError").textContent = "Вставьте токен Яндекса без пробелов или адрес страницы с выданным токеном.";
        $("yiotToken").focus();
        return;
      }
      $("yiotStatusMsg").textContent = "Проверяем доступ к устройствам…";
      const saved = yiotWrite("auth/token", {token}, r => r.tokenSet && r.enabled);
      $("yiotToken").value = "";
      if (await saved) {
        app.value = $("yiotClientId").value = $("yiotSecret").value = "";
        guide.open = $("yiotPair").open = $("yiotCredentials").open = false;
        showYiotSettings(false);
        $("yiotDevicesGrid").replaceChildren();
        $("yiotScenesGroup").hidden = true;
        if (await loadYandexIot()) showToast("Дом с Алисой подключён");
      }
    };
    $("btnYiotRefresh").onclick = loadYandexIot;
    $("yiotEnabled").onchange = async e => {
      const enabled = e.target.checked;
      if (await yiotWrite("config", {enabled}, r => r.enabled === enabled)) loadYandexIot();
      else e.target.checked = !enabled;
    };
    $("btnYiotClear").onclick = async () => {
      if (!confirm("Удалить токен и настройки доступа к устройствам Яндекса с этой станции?")) return;
      if (await yiotWrite("config", {clearToken:true}, r => r.tokenSet === false)) {
        $("yiotToken").value = "";
        $("yiotDevicesGrid").replaceChildren();
        $("yiotScenesGroup").hidden = true;
        showToast("Токен удалён");
        loadYandexIot();
      }
    };
  }

  let tuyaQrSession = null;
  let tuyaClearing = false;
  let tuyaStatusRequest = 0;
  let tuyaUserCodeEdited = false;

  function cancelTuyaToken(qrToken) {
    if (qrToken) api("/api/tuya/auth/cancel", "POST", { qrToken }).catch(() => {});
  }

  function stopTuyaQrPoll(hideBox = true, cancel = true) {
    const session = tuyaQrSession;
    tuyaQrSession = null;
    if (session) {
      clearInterval(session.timer);
      clearTimeout(session.deadline);
      session.poll?.abort();
      if (cancel) cancelTuyaToken(session.token);
    }
    const start = $("btnTuyaQrStart");
    if (start) start.disabled = tuyaClearing;
    $("tuyaQrImg")?.removeAttribute("src");
    const box = $("tuyaQrBox");
    if (hideBox && box) box.hidden = true;
  }

  function fillTuyaLocalForm(dev) {
    if (!dev) return;
    const det = $("tuyaLanDetails");
    if (det) det.open = true;
    if ($("tuyaDevId")) $("tuyaDevId").value = dev.id || "";
    if ($("tuyaDevName")) $("tuyaDevName").value = dev.name || dev.savedName || dev.cloudName || "";
    if ($("tuyaDevIp")) $("tuyaDevIp").value = dev.ip || "";
    const keyEl = $("tuyaDevLocalKey");
    if (keyEl) {
      keyEl.value = "";
      keyEl.placeholder = (dev.hasLocalKey || dev.cloudKeyAvailable)
        ? "Ключ подтянется автоматически (можно оставить пустым)"
        : "16-символьный ключ";
    }
    if ($("tuyaDevVersion") && dev.version) $("tuyaDevVersion").value = String(dev.version);
    if ($("tuyaDevChannels") && dev.channels) $("tuyaDevChannels").value = String(dev.channels);
    if ($("tuyaDevRoom")) $("tuyaDevRoom").value = dev.room || "";
  }

  function resetTuyaLocalForm() {
    if ($("tuyaDevId")) $("tuyaDevId").value = "";
    if ($("tuyaDevName")) $("tuyaDevName").value = "";
    if ($("tuyaDevIp")) $("tuyaDevIp").value = "";
    if ($("tuyaDevLocalKey")) {
      $("tuyaDevLocalKey").value = "";
      $("tuyaDevLocalKey").placeholder = "16-символьный ключ";
    }
    if ($("tuyaDevVersion")) $("tuyaDevVersion").value = "3.4";
    if ($("tuyaDevChannels")) $("tuyaDevChannels").value = "1";
    if ($("tuyaDevRoom")) $("tuyaDevRoom").value = "";
  }

  function renderTuyaLocalList(localDevices) {
    const wrap = $("tuyaLocalList");
    if (!wrap) return;
    wrap.replaceChildren();
    const list = Array.isArray(localDevices) ? localDevices : [];
    if (!list.length) {
      const p = document.createElement("p");
      p.className = "hint";
      p.textContent = "Локальных устройств пока не сохранено.";
      wrap.appendChild(p);
      return;
    }
    list.forEach((ld) => {
      const row = document.createElement("div");
      row.className = "device-card";
      const top = document.createElement("div");
      top.className = "row-between";
      const info = document.createElement("div");
      const title = document.createElement("div");
      title.className = "d-name";
      title.textContent = (ld.name || ld.id) + (ld.room ? " · " + ld.room : "");
      const sub = document.createElement("div");
      sub.className = "hint";
      sub.textContent =
        "ID: " + ld.id +
        (ld.ip ? " · IP: " + ld.ip : " · без IP") +
        " · v" + (ld.version || "3.4") +
        " · " + (ld.channels || 1) + " кан." +
        (ld.hasLocalKey ? " · Ключ сохранён" : " · Нужен Local Key");
      info.appendChild(title);
      info.appendChild(sub);
      const btns = document.createElement("div");
      btns.className = "btn-row";
      const bEdit = document.createElement("button");
      bEdit.type = "button";
      bEdit.className = "btn btn-sm";
      bEdit.textContent = "Изменить";
      bEdit.addEventListener("click", () => fillTuyaLocalForm(ld));
      const bDel = document.createElement("button");
      bDel.type = "button";
      bDel.className = "btn btn-sm btn-danger";
      bDel.textContent = "Удалить";
      bDel.addEventListener("click", async () => {
        if (!confirm("Удалить локальное устройство «" + (ld.name || ld.id) + "»?")) return;
        try {
          await api("/api/tuya/config", "POST", { deleteLocalDeviceId: ld.id });
          showToast("Устройство Tuya удалено");
          loadTuya(true);
        } catch (e) { showToast("Tuya: " + e.message, true); }
      });
      btns.appendChild(bEdit);
      btns.appendChild(bDel);
      top.appendChild(info);
      top.appendChild(btns);
      row.appendChild(top);
      wrap.appendChild(row);
    });
  }

  async function loadTuya(probeLan = true) {
    const badge = $("tuyaBadge");
    const msg = $("tuyaStatusMsg");
    const grid = $("tuyaDevicesGrid");
    const enEl = $("tuyaEnabled");
    const ucEl = $("tuyaUserCode");
    const clearBtn = $("btnTuyaClearCloud");
    if (!badge || !grid || tuyaClearing) return;
    const request = ++tuyaStatusRequest;
    try {
      const r = await api("/api/tuya/status" + (probeLan ? "" : "?probe=0"));
      if (request !== tuyaStatusRequest) return;
      if (enEl) enEl.checked = !!r.enabled;
      if (ucEl && !tuyaUserCodeEdited && !tuyaQrSession && document.activeElement !== ucEl) ucEl.value = r.userCode || "";
      if (clearBtn) clearBtn.hidden = !r.cloudConnected;
      renderTuyaLocalList(r.localDevices || []);

      const hasCloud = !!r.cloudConnected;
      const localCount = Array.isArray(r.localDevices) ? r.localDevices.length : 0;
      if (!hasCloud && localCount === 0) {
        badge.textContent = "Не настроен";
        badge.className = "badge";
        if (msg) msg.textContent = "Привяжите Smart Life по QR-коду или добавьте Wi-Fi реле в LAN ниже.";
        grid.replaceChildren();
        return;
      }
      if (!r.enabled) {
        badge.textContent = "Отключён";
        badge.className = "badge";
        if (msg) msg.textContent = "Конфигурация сохранена. Включите переключатель «Включить интеграцию Tuya».";
        grid.replaceChildren();
        return;
      }
      if (r.ok === false) {
        badge.textContent = "Ошибка";
        badge.className = "badge err";
        if (msg) msg.textContent = r.error || "Не удалось загрузить устройства Tuya.";
        return;
      }

      const devs = Array.isArray(r.devices) ? r.devices : [];
      badge.textContent = devs.length + " устр.";
      badge.className = "badge ok";
      if (msg) {
        msg.textContent = r.cloudError
          ? ("Облако: " + r.cloudError)
          : (devs.length ? "Скажите ассистенту: «включи реле» или управляйте кнопками ниже." : "Устройств Tuya пока не найдено.");
      }

      grid.replaceChildren();
      devs.forEach((d) => {
        const box = document.createElement("div");
        box.className = "device-card" + (d.on ? " on" : "");
        const top = document.createElement("div");
        top.className = "row-between";
        const nm = document.createElement("div");
        nm.className = "d-name";
        nm.textContent = d.name || d.id;
        top.appendChild(nm);

        const pill = document.createElement("span");
        pill.className = "badge" + (d.online ? " ok" : "");
        pill.textContent = d.online
          ? (d.mode === "lan" ? "LAN" : (d.mode === "lan+cloud" ? "LAN+Облако" : "Облако"))
          : "Офлайн";
        top.appendChild(pill);
        box.appendChild(top);

        const sub = document.createElement("div");
        sub.className = "hint";
        sub.style.marginTop = "4px";
        const parts = [];
        if (d.room) parts.push(d.room);
        if (d.ip) parts.push(d.ip);
        if (d.supportsBrightness) parts.push("Яркость " + d.brightness + "%");
        if (d.sensors && typeof d.sensors === "object") {
          if (typeof d.sensors.cur_power === "number") parts.push((d.sensors.cur_power / 10).toFixed(1) + " Вт");
          if (typeof d.sensors.cur_voltage === "number") parts.push((d.sensors.cur_voltage / 10).toFixed(0) + " В");
        }
        if (d.lanError && !d.online) parts.push(d.lanError);
        sub.textContent = parts.join(" · ");
        box.appendChild(sub);

        const switches = Array.isArray(d.switches) ? d.switches : [];
        if (switches.length) {
          const btnRow = document.createElement("div");
          btnRow.className = "btn-row";
          btnRow.style.marginTop = "8px";
          switches.forEach((sw, idx) => {
            const btn = document.createElement("button");
            btn.type = "button";
            btn.className = "btn btn-sm" + (sw.on ? " btn-accent" : "");
            const label = sw.label || ("Канал " + (idx + 1));
            btn.textContent = label + ": " + (sw.on ? "ВКЛ" : "ВЫКЛ");
            btn.addEventListener("click", async () => {
              try {
                const res = await api("/api/tuya/action", "POST", {
                  deviceId: d.id,
                  command: sw.on ? "off" : "on",
                  code: sw.code || String(idx + 1),
                  channel: idx + 1
                });
                if (res && res.via) showToast((d.name || d.id) + " (" + res.via.toUpperCase() + ")");
                loadTuya(true);
              } catch (e) { showToast("Tuya: " + e.message, true); }
            });
            btnRow.appendChild(btn);
          });
          box.appendChild(btnRow);
        } else if (d.supportsOnOff) {
          const btnRow = document.createElement("div");
          btnRow.className = "btn-row";
          btnRow.style.marginTop = "8px";
          const btn = document.createElement("button");
          btn.type = "button";
          btn.className = "btn btn-sm" + (d.on ? " btn-accent" : "");
          btn.textContent = d.on ? "Выкл" : "Вкл";
          btn.addEventListener("click", async () => {
            try {
              await api("/api/tuya/action", "POST", {
                deviceId: d.id,
                command: d.on ? "off" : "on",
                code: d.primarySwitchCode || "switch_1"
              });
              loadTuya(true);
            } catch (e) { showToast("Tuya: " + e.message, true); }
          });
          btnRow.appendChild(btn);
          box.appendChild(btnRow);
        }

        if (d.supportsBrightness) {
          const row = document.createElement("div");
          row.className = "row";
          row.style.marginTop = "8px";
          const rng = document.createElement("input");
          rng.type = "range";
          rng.min = "1";
          rng.max = "100";
          rng.value = String(d.brightness || 50);
          rng.addEventListener("change", async () => {
            try {
              await api("/api/tuya/action", "POST", {
                deviceId: d.id,
                command: "brightness",
                value: Number(rng.value)
              });
              loadTuya(false);
            } catch (e) { showToast("Tuya: " + e.message, true); }
          });
          row.appendChild(rng);
          globalThis.bindVolumeSlider?.(rng);
          box.appendChild(row);
        }

        if (!d.localDevice || !d.hasLocalKey) {
          const lanRow = document.createElement("div");
          lanRow.className = "btn-row";
          lanRow.style.marginTop = "6px";
          const bAddLan = document.createElement("button");
          bAddLan.type = "button";
          bAddLan.className = "btn btn-sm";
          bAddLan.textContent = d.localDevice ? "Указать Local Key (LAN)" : "Добавить в LAN";
          bAddLan.addEventListener("click", () => fillTuyaLocalForm(d));
          lanRow.appendChild(bAddLan);
          box.appendChild(lanRow);
        }
        grid.appendChild(box);
      });
    } catch (e) {
      if (request !== tuyaStatusRequest) return;
      badge.textContent = "Ошибка";
      badge.className = "badge err";
      if (msg) msg.textContent = e.message;
    }
  }

  function initTuya() {
    if (!$("tuyaCard")) return;
    $("tuyaUserCode")?.addEventListener("input", () => {
      tuyaUserCodeEdited = true;
      if (tuyaQrSession) stopTuyaQrPoll();
    });
    $("tuyaEnabled")?.addEventListener("change", async () => {
      if (!$("tuyaEnabled").checked) stopTuyaQrPoll();
      try {
        await api("/api/tuya/config", "POST", {
          enabled: !!$("tuyaEnabled").checked,
          userCode: ($("tuyaUserCode")?.value || "").trim()
        });
        showToast($("tuyaEnabled").checked ? "Tuya включена" : "Tuya выключена");
        loadTuya(true);
      } catch (e) {
        $("tuyaEnabled").checked = !$("tuyaEnabled").checked;
        showToast("Tuya: " + e.message, true);
      }
    });

    $("btnTuyaRefresh")?.addEventListener("click", () => loadTuya(true));

    $("btnTuyaQrStart")?.addEventListener("click", async () => {
      if (tuyaQrSession || tuyaClearing) return;
      const userCode = ($("tuyaUserCode")?.value || "").trim();
      if (!userCode) {
        showToast("Введите Код пользователя (User Code) из Smart Life", true);
        $("tuyaUserCode")?.focus();
        return;
      }
      const session = { busy: false };
      tuyaQrSession = session;
      $("btnTuyaQrStart").disabled = true;
      const box = $("tuyaQrBox");
      const img = $("tuyaQrImg");
      const st = $("tuyaQrStatus");
      session.deadline = setTimeout(() => {
        if (tuyaQrSession !== session) return;
        stopTuyaQrPoll(false);
        if (st) st.textContent = "Время ожидания QR-кода истекло. Нажмите «Получить QR-код» ещё раз.";
      }, 180000);
      try {
        if (st) st.textContent = "Запрашиваю QR-код у Smart Life…";
        if (box) box.hidden = false;
        const r = await api("/api/tuya/auth/start", "POST", { userCode });
        if (tuyaQrSession !== session) {
          cancelTuyaToken(r.qrToken);
          return;
        }
        session.token = r.qrToken;
        if (!r.ok || !r.qrSvg || !r.qrToken) {
          throw new Error(r.error || "Не удалось получить QR-код");
        }
        if (img) img.src = "data:image/svg+xml;charset=utf-8," + encodeURIComponent(r.qrSvg);
        if (st) st.textContent = "Откройте Smart Life → + → Сканировать QR-код и подтвердите вход.";
        session.timer = setInterval(async () => {
          if (tuyaQrSession !== session || session.busy) return;
          session.busy = true;
          session.poll = typeof AbortController === "function" ? new AbortController() : null;
          try {
            const p = await api("/api/tuya/auth/poll", "POST", {
              userCode,
              qrToken: r.qrToken
            }, session.poll?.signal);
            if (tuyaQrSession !== session) return;
            if (p.ok !== true || typeof p.authorized !== "boolean") {
              throw new Error(p.error || "Станция не подтвердила состояние QR-кода");
            }
            if (p.authorized) {
              stopTuyaQrPoll(true, false);
              tuyaUserCodeEdited = false;
              showToast("Smart Life успешно подключён!");
              loadTuya(true);
            }
          } catch (e) {
            if (tuyaQrSession !== session) return;
            stopTuyaQrPoll(false);
            if (st) st.textContent = "Ошибка проверки QR: " + e.message;
          } finally {
            session.busy = false;
            session.poll = null;
          }
        }, 2500);
      } catch (e) {
        if (tuyaQrSession !== session) return;
        stopTuyaQrPoll(false);
        if (st) st.textContent = "Ошибка: " + e.message;
        showToast("Tuya QR: " + e.message, true);
      }
    });

    $("btnTuyaQrCancel")?.addEventListener("click", () => stopTuyaQrPoll(true));

    $("btnTuyaClearCloud")?.addEventListener("click", async () => {
      if (tuyaClearing || !confirm("Отвязать облачный аккаунт Smart Life / Tuya?")) return;
      tuyaClearing = true;
      ++tuyaStatusRequest;
      stopTuyaQrPoll(true);
      try {
        const result = await api("/api/tuya/config", "POST", { clearCloud: true });
        if (result.ok !== true) throw new Error(result.error || "Станция не подтвердила отвязку");
        showToast("Облако Smart Life отвязано");
      } catch (e) { showToast("Tuya: " + e.message, true); }
      finally {
        tuyaClearing = false;
        const start = $("btnTuyaQrStart");
        if (start) start.disabled = false;
        loadTuya(false);
      }
    });

    $("btnTuyaLanScan")?.addEventListener("click", async () => {
      const btn = $("btnTuyaLanScan");
      const hint = $("tuyaLanScanHint");
      const resWrap = $("tuyaLanScanResults");
      if (!resWrap) return;
      if (btn) btn.disabled = true;
      if (hint) hint.textContent = "Сканирую UDP 6666/6667/7000 (~2.6 с)…";
      resWrap.replaceChildren();
      try {
        const r = await api("/api/tuya/lan/scan", "POST", { durationMs: 2600 });
        const found = Array.isArray(r.found) ? r.found : [];
        if (hint) hint.textContent = found.length
          ? ("Найдено устройств: " + found.length)
          : "В локальной сети не найдено Tuya-устройств (проверьте Wi-Fi 2.4 ГГц).";
        found.forEach((f) => {
          const box = document.createElement("div");
          box.className = "device-card";
          const top = document.createElement("div");
          top.className = "row-between";
          const title = document.createElement("div");
          title.className = "d-name";
          title.textContent = (f.savedName || f.cloudName || f.id) + " (" + f.ip + ")";
          const pick = document.createElement("button");
          pick.type = "button";
          pick.className = "btn btn-sm btn-accent";
          pick.textContent = f.saved ? "Заполнить" : "Выбрать";
          pick.addEventListener("click", () => fillTuyaLocalForm(f));
          top.appendChild(title);
          top.appendChild(pick);
          const sub = document.createElement("div");
          sub.className = "hint";
          sub.textContent = "ID: " + f.id + " · v" + (f.version || "3.3") +
            (f.saved ? (f.hasLocalKey ? " · уже в LAN с ключом" : " · уже в списке, без ключа") : "") +
            (f.cloudKeyAvailable && !f.hasLocalKey ? " · ключ из Smart Life готов" : "");
          box.appendChild(top);
          box.appendChild(sub);
          resWrap.appendChild(box);
        });
      } catch (e) {
        if (hint) hint.textContent = "Ошибка сканирования: " + e.message;
        showToast("LAN-скан Tuya: " + e.message, true);
      } finally {
        if (btn) btn.disabled = false;
      }
    });

    $("btnTuyaSaveLocal")?.addEventListener("click", async () => {
      const id = ($("tuyaDevId")?.value || "").trim();
      const name = ($("tuyaDevName")?.value || "").trim();
      const ip = ($("tuyaDevIp")?.value || "").trim();
      const localKey = ($("tuyaDevLocalKey")?.value || "").trim();
      const version = $("tuyaDevVersion")?.value || "3.4";
      const channels = Number($("tuyaDevChannels")?.value || 1);
      const room = ($("tuyaDevRoom")?.value || "").trim();
      if (!id) {
        showToast("Укажите Device ID устройства Tuya", true);
        return;
      }
      if (localKey && localKey.length !== 16) {
        showToast("Local Key должен содержать ровно 16 символов", true);
        return;
      }
      try {
        const payload = { id, name: name || id, ip, version, channels, room, category: "switch" };
        if (localKey) payload.localKey = localKey;
        await api("/api/tuya/config", "POST", {
          enabled: true,
          upsertLocalDevice: payload
        });
        showToast("Локальное устройство Tuya сохранено");
        resetTuyaLocalForm();
        loadTuya(true);
      } catch (e) { showToast("Tuya: " + e.message, true); }
    });

    $("btnTuyaResetLocal")?.addEventListener("click", () => resetTuyaLocalForm());
  }

  let intercomStatusRequest = 0;
  const intercomDrafts = new Set();
  const intercomTargets = new Set();

  function intercomPeerTarget(id) {
    return typeof id === "string" && id.trim() ? "peer:" + id.trim() : "";
  }

  function selectIntercomPeer(id) {
    const target = intercomPeerTarget(id);
    const select = $("intercomTarget");
    if (!select) return;
    select.value = intercomTargets.has(target) ? target : "";
    if (!select.value) {
      showToast("Колонка недоступна. Выберите получателя из списка.", true);
      select.focus();
      return;
    }
    $("intercomMsg")?.focus();
  }

  function renderIntercom(r) {
    ++intercomStatusRequest;
    const badge = $("intercomBadge");
    const msg = $("intercomStatusMsg");
    const peersGrid = $("intercomPeersGrid");
    const histWrap = $("intercomHistory");
    const targetSel = $("intercomTarget");
    const manualList = $("intercomManualList");
    if (!badge || !peersGrid || !histWrap) return;

    const roomEl = $("intercomRoom");
    const enEl = $("intercomEnabled");
    const accEl = $("intercomAccept");
    const alEl = $("intercomAliases");
    const vmEl = $("intercomVoiceMode");
    const chEl = $("intercomPlayChime");
    const asEl = $("intercomAnnounceSender");
    const pinEl = $("intercomPin");
    const clrPin = $("btnIntercomClearPin");

    const sync = el => el && !intercomDrafts.has(el) && document.activeElement !== el;
    if (sync(enEl)) enEl.checked = !!r.enabled;
    if (sync(accEl)) accEl.checked = r.acceptMessages !== false;
    if (sync(roomEl)) roomEl.value = r.selfRoom || "";
    if (sync(alEl)) alEl.value = r.selfAliases || "";
    if (sync(vmEl)) vmEl.value = r.voiceMode || "assistant";
    if (sync(chEl)) chEl.checked = r.playChime !== false;
    if (sync(asEl)) asEl.checked = r.announceSender !== false;
    if (pinEl) pinEl.placeholder = r.pinSet ? "PIN задан (оставьте пустым, чтобы не менять)" : "Пусто = без PIN";
    if (clrPin) clrPin.hidden = !r.pinSet;

    const peers = Array.isArray(r.peers) ? r.peers : [];
    const onlinePeers = peers.filter((p) => p.online);
    if (!r.enabled) {
      badge.textContent = "Отключён";
      badge.className = "badge";
    } else if (onlinePeers.length) {
      badge.textContent = onlinePeers.length + " в сети";
      badge.className = "badge ok";
    } else {
      badge.textContent = peers.length ? (peers.length + " сохр.") : "Только эта";
      badge.className = "badge";
    }

    if (msg) {
      const selfLabel = r.selfRoom || r.selfName || "Колонка";
      if (!r.enabled) {
        msg.textContent = "Интерком выключен. Включите переключатель выше для приёма и отправки объявлений.";
      } else if (onlinePeers.length) {
        msg.textContent = "Эта колонка: «" + selfLabel + "» · Можно сказать: «Алиса, передай сообщение в " +
          onlinePeers[0].room + ": ужин готов».";
      } else {
        msg.textContent = "Эта колонка: «" + selfLabel + "» · Другие колонки OpenStation в Wi-Fi сети пока не найдены.";
      }
    }

    intercomTargets.clear();
    if (targetSel) {
      const prev = targetSel.value;
      targetSel.replaceChildren();
      const placeholder = document.createElement("option");
      placeholder.value = "";
      placeholder.textContent = "Выберите получателя";
      targetSel.appendChild(placeholder);
      const optAll = document.createElement("option");
      optAll.value = "всем";
      optAll.textContent = "Всем колонкам (" + onlinePeers.length + ")";
      targetSel.appendChild(optAll);
      peers.forEach((p) => {
        const o = document.createElement("option");
        o.value = intercomPeerTarget(p.id);
        o.disabled = !o.value || !p.online || p.accepting === false;
        if (!o.disabled) intercomTargets.add(o.value);
        const hint = !p.online ? " — офлайн" : p.accepting === false ? " — не беспокоить" : !o.value ? " — нет ID" : "";
        o.textContent = (p.room || p.name || p.ip) + " (" + p.ip + ")" + hint;
        targetSel.appendChild(o);
      });
      targetSel.value = prev === "всем" || intercomTargets.has(prev) ? prev : "";
    }

    peersGrid.replaceChildren();
    peers.forEach((p) => {
      const card = document.createElement("div");
      card.className = "device-card" + (p.online ? " on" : "");
      const top = document.createElement("div");
      top.className = "row-between";
      const nm = document.createElement("div");
      nm.className = "d-name";
      nm.textContent = p.room || p.name || p.ip;
      const st = document.createElement("span");
      st.className = "badge" + (p.online ? " ok" : "");
      st.textContent = p.online ? (p.accepting === false ? "Не беспокоить" : "В сети") : "Офлайн";
      top.appendChild(nm);
      top.appendChild(st);
      card.appendChild(top);

      const sub = document.createElement("div");
      sub.className = "hint";
      sub.style.marginTop = "4px";
      const meta = [p.ip];
      if (p.platform) meta.push(String(p.platform).toUpperCase());
      if (p.aliases) meta.push("синонимы: " + p.aliases);
      if (p.manual) meta.push("вручную");
      sub.textContent = meta.join(" · ");
      card.appendChild(sub);

      const row = document.createElement("div");
      row.className = "btn-row";
      row.style.marginTop = "6px";
      const bPick = document.createElement("button");
      bPick.type = "button";
      bPick.className = "btn btn-sm";
      bPick.textContent = "Написать сюда";
      bPick.addEventListener("click", () => selectIntercomPeer(p.id));
      row.appendChild(bPick);
      card.appendChild(row);
      peersGrid.appendChild(card);
    });

    histWrap.replaceChildren();
    const hist = Array.isArray(r.history) ? r.history.slice(0, 8) : [];
    hist.forEach((h) => {
      const box = document.createElement("div");
      box.className = "device-card";
      const top = document.createElement("div");
      top.className = "row-between";
      const hdr = document.createElement("div");
      hdr.className = "hint";
      const dirLabel = h.direction === "in"
        ? ("От «" + (h.fromRoom || "Колонка") + "» → сюда")
        : ("Отсюда → «" + (h.toRoom || "Колонка") + "»");
      const tm = h.timestamp ? new Date(h.timestamp * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" }) : "";
      hdr.textContent = dirLabel + (tm ? " · " + tm : "") + (h.delivered === false ? " · ошибка" : "");
      top.appendChild(hdr);
      if (h.direction === "in") {
        const bReply = document.createElement("button");
        bReply.type = "button";
        bReply.className = "btn btn-sm";
        bReply.textContent = "Ответить";
        bReply.addEventListener("click", () => selectIntercomPeer(h.fromId));
        top.appendChild(bReply);
      }
      box.appendChild(top);
      const txt = document.createElement("div");
      txt.style.marginTop = "4px";
      txt.textContent = h.text || "";
      box.appendChild(txt);
      histWrap.appendChild(box);
    });

    if (manualList) {
      manualList.replaceChildren();
      const mps = Array.isArray(r.manualPeers) ? r.manualPeers : [];
      mps.forEach((mp) => {
        const row = document.createElement("div");
        row.className = "device-card";
        const top = document.createElement("div");
        top.className = "row-between";
        const info = document.createElement("div");
        info.className = "hint";
        info.textContent = (mp.room || mp.ip) + " · " + mp.ip + ":" + (mp.port || 8080) + (mp.aliases ? " (" + mp.aliases + ")" : "");
        const bDel = document.createElement("button");
        bDel.type = "button";
        bDel.className = "btn btn-sm btn-danger";
        bDel.textContent = "Удалить";
        bDel.addEventListener("click", async () => {
          try {
            const st = await api("/api/intercom/config", "POST", { deleteManualPeerIp: mp.ip });
            renderIntercom(st);
            showToast("Ручная колонка удалена");
          } catch (e) { showToast("Интерком: " + e.message, true); }
        });
        top.appendChild(info);
        top.appendChild(bDel);
        row.appendChild(top);
        manualList.appendChild(row);
      });
    }
  }

  async function loadIntercom() {
    if (!$("intercomCard")) return;
    const request = ++intercomStatusRequest;
    try {
      const r = await api("/api/intercom/status");
      if (request !== intercomStatusRequest) return;
      renderIntercom(r);
    } catch (e) {
      if (request !== intercomStatusRequest) return;
      const badge = $("intercomBadge");
      const msg = $("intercomStatusMsg");
      if (badge) { badge.textContent = "Ошибка"; badge.className = "badge err"; }
      if (msg) msg.textContent = e.message;
    }
  }

  function initIntercom() {
    if (!$("intercomCard")) return;
    const fields = [
      [$("intercomRoom"), "room", "value"],
      [$("intercomAliases"), "aliases", "value"],
      [$("intercomVoiceMode"), "voiceMode", "value"],
      [$("intercomPlayChime"), "playChime", "checked"],
      [$("intercomAnnounceSender"), "announceSender", "checked"]
    ];
    for (const [el] of fields) {
      el?.addEventListener("input", () => intercomDrafts.add(el));
      el?.addEventListener("change", () => intercomDrafts.add(el));
    }

    const saveCfg = async () => {
      const payload = {};
      const edits = fields.filter(([el]) => intercomDrafts.has(el));
      for (const [el, key, prop] of edits) {
        payload[key] = prop === "checked" ? el.checked : el.value.trim();
      }
      const pin = $("intercomPin");
      const pinVal = pin?.value.trim();
      if (pinVal) payload.pin = pinVal;
      const st = await api("/api/intercom/config", "POST", payload);
      if (pinVal && pin.value.trim() === pinVal) pin.value = "";
      for (const [el, key, prop] of edits) {
        const now = prop === "checked" ? el.checked : el.value.trim();
        if (now === payload[key]) intercomDrafts.delete(el);
      }
      renderIntercom(st);
      return st;
    };

    $("btnIntercomSave")?.addEventListener("click", async () => {
      try {
        await saveCfg();
        showToast("Настройки интеркома сохранены");
      } catch (e) { showToast("Интерком: " + e.message, true); }
    });
    $("btnIntercomSaveAdv")?.addEventListener("click", async () => {
      try {
        await saveCfg();
        showToast("Параметры интеркома сохранены");
      } catch (e) { showToast("Интерком: " + e.message, true); }
    });
    for (const [el, key] of [[$("intercomEnabled"), "enabled"], [$("intercomAccept"), "acceptMessages"]]) {
      el?.addEventListener("change", async () => {
        const value = el.checked;
        intercomDrafts.add(el);
        el.disabled = true;
        try {
          const st = await api("/api/intercom/config", "POST", { [key]: value });
          intercomDrafts.delete(el);
          renderIntercom(st);
        } catch (e) {
          el.checked = !value;
          showToast("Интерком: " + e.message, true);
        } finally {
          intercomDrafts.delete(el);
          el.disabled = false;
        }
      });
    }
    $("btnIntercomScan")?.addEventListener("click", async () => {
      const btn = $("btnIntercomScan");
      if (btn) btn.disabled = true;
      try {
        const st = await api("/api/intercom/scan", "POST", {});
        renderIntercom(st);
        const cnt = (st.peers || []).filter((p) => p.online).length;
        showToast(cnt ? ("Найдено колонок: " + cnt) : "Других колонок в сети пока не найдено");
      } catch (e) { showToast("Интерком: " + e.message, true); }
      finally { if (btn) btn.disabled = false; }
    });

    let sending = false;
    let messageRevision = 0;
    const input = $("intercomMsg");
    input?.addEventListener("input", () => ++messageRevision);
    const report = (text, error = false) => {
      const label = $("intercomDelivery");
      if (label) {
        label.hidden = false;
        label.textContent = text;
      }
      showToast(text, error);
    };
    const recipient = x => x.room && x.ip ? x.room + " (" + x.ip + ")" : x.room || x.ip || "Колонка";
    const failures = list => Array.isArray(list) ? list.map(x =>
      recipient(x) + (x.error ? " — " + x.error : "")).join(", ") : "";
    const doSend = async () => {
      if (sending) return;
      const select = $("intercomTarget");
      const target = select?.value;
      if (target !== "всем" && !intercomTargets.has(target)) {
        report("Выберите получателя сообщения", true);
        select?.focus();
        return;
      }
      const draft = input?.value || "";
      const revision = messageRevision;
      const message = draft.trim();
      if (!message) {
        report("Введите текст сообщения", true);
        input?.focus();
        return;
      }
      if (new TextEncoder().encode(message).length > 600) {
        report("Сократите сообщение до 600 байт", true);
        input?.focus();
        return;
      }
      const btn = $("btnIntercomSend");
      sending = true;
      if (btn) btn.disabled = true;
      try {
        const r = await api("/api/intercom/send", "POST", { target, message });
        const rooms = Array.isArray(r.delivered) ? r.delivered.map(recipient).join(", ") : "";
        const failed = failures(r.failed);
        if (r.ok !== true || !rooms) {
          report("Интерком: " + (failed || r.error || "Доставка не подтверждена"), true);
          return;
        }
        const sameTarget = select.value === target;
        if (target === "всем" && sameTarget) select.value = "";
        if (r.partial || failed) {
          report("Доставлено: " + rooms + ". Не доставлено: " + (failed || "часть колонок"), true);
        } else {
          if (sameTarget && revision === messageRevision && input.value === draft) {
            input.value = "";
          }
          report("Доставлено: " + rooms);
        }
        loadIntercom().catch(() => {});
      } catch (e) {
        const failed = failures(e.failed);
        report("Интерком: " + (failed ? "Не доставлено: " + failed : e.message), true);
      } finally {
        sending = false;
        if (btn) btn.disabled = false;
      }
    };
    $("btnIntercomSend")?.addEventListener("click", doSend);
    input?.addEventListener("keydown", (e) => {
      if (e.key !== "Enter" || e.isComposing || e.keyCode === 229) return;
      e.preventDefault();
      if (!e.repeat) doSend();
    });

    $("btnIntercomClearPin")?.addEventListener("click", async () => {
      if (!confirm("Удалить PIN-код интеркома?")) return;
      try {
        const st = await api("/api/intercom/config", "POST", { clearPin: true });
        renderIntercom(st);
        showToast("PIN-код интеркома удалён");
      } catch (e) { showToast("Интерком: " + e.message, true); }
    });

    $("btnIntercomAddManual")?.addEventListener("click", async () => {
      const ip = ($("intercomManualIp")?.value || "").trim();
      const room = ($("intercomManualRoom")?.value || "").trim();
      const port = Number($("intercomManualPort")?.value || 8080);
      const aliases = ($("intercomManualAliases")?.value || "").trim();
      if (!ip) { showToast("Укажите IP колонки", true); return; }
      try {
        const st = await api("/api/intercom/config", "POST", {
          enabled: true,
          upsertManualPeer: { ip, room: room || ip, port, aliases }
        });
        if ($("intercomManualIp")) $("intercomManualIp").value = "";
        if ($("intercomManualRoom")) $("intercomManualRoom").value = "";
        if ($("intercomManualAliases")) $("intercomManualAliases").value = "";
        renderIntercom(st);
        showToast("Колонка добавлена");
      } catch (e) { showToast("Интерком: " + e.message, true); }
    });
  }

  async function loadCustomBgStatus() {
    if (isMidi) return;
    const badge = $("customBgBadge");
    const wrap = $("customBgPreviewWrap");
    const img = $("customBgPreview");
    const rst = $("btnCustomBgReset");
    const chk = $("customBgUseHome");
    const st = $("customBgStatus");
    if (!badge) return;
    try {
      const r = await api("/api/screensaver/background/status");
      if (chk) chk.checked = !!r.useOnHome;
      if (r.exists) {
        badge.textContent = Math.max(1, Math.round((r.size || 0) / 1024)) + " КБ";
        badge.className = "badge ok";
        if (wrap) wrap.hidden = false;
        if (img && r.url) img.src = r.url;
        if (rst) rst.hidden = false;
        if (st) st.textContent = "Готово! Выберите сцену «Своё фото» на заставке ТВ.";
      } else {
        badge.textContent = "По умолчанию";
        badge.className = "badge";
        if (wrap) wrap.hidden = true;
        if (rst) rst.hidden = true;
        if (st) st.textContent = "";
      }
    } catch {}
  }

  function initCustomBg() {
    if (isMidi) return;
    const inp = $("customBgFileInput");
    const btn = $("btnCustomBgUpload");
    const rst = $("btnCustomBgReset");
    if (!btn || !inp) return;
    btn.addEventListener("click", () => inp.click());
    inp.addEventListener("change", async () => {
      const file = inp.files?.[0];
      inp.value = "";
      if (!file) return;
      if (file.size > 8 * 1024 * 1024) {
        showToast("Файл больше 8 МБ", true);
        return;
      }
      const st = $("customBgStatus");
      if (st) st.textContent = "Загрузка…";
      try {
        const useHome = $("customBgUseHome")?.checked ? "1" : "0";
        const resp = await fetch("/api/screensaver/background?home=" + useHome, {
          method: "POST",
          headers: { "Content-Type": file.type || "application/octet-stream" },
          body: file
        });
        const j = await resp.json().catch(() => ({}));
        if (!resp.ok || j.ok === false) throw new Error(j.error || ("HTTP " + resp.status));
        showToast("Обои загружены");
        loadCustomBgStatus();
      } catch (e) {
        if (st) st.textContent = "";
        showToast("Обои: " + e.message, true);
      }
    });
    rst?.addEventListener("click", async () => {
      if (!confirm("Сбросить загруженные обои?")) return;
      try {
        await api("/api/screensaver/background", "DELETE");
        showToast("Обои сброшены");
        loadCustomBgStatus();
      } catch (e) { showToast("Обои: " + e.message, true); }
    });
    const chkHome = $("customBgUseHome");
    chkHome?.addEventListener("change", async () => {
      if (rst && rst.hidden) return;
      try {
        await api("/api/screensaver/background/options", "POST", { useOnHome: !!chkHome.checked });
        showToast(chkHome.checked ? "Обои применены и на главный экран" : "Обои только для заставки");
        loadCustomBgStatus();
      } catch (e) {
        chkHome.checked = !chkHome.checked;
        showToast("Обои: " + e.message, true);
      }
    });
  }

  const house = window.createHouse({api,showToast,haCall,loadHome});
  const panel = window.createStationPanel({api,switchTab,showToast,pushSystemVolume,loadApps,safeMediaUrl});

  // Reuse live elements across breakpoints. In particular, keep the selected
  // alarm days, unsent title and button listeners when resizing a browser.
  const desktop = matchMedia("(min-width: 761px)");
  const musicTimers = $("timersCard").parentElement;
  const headerMeta = $("dashDevice").parentElement;
  function arrangePanel() {
    const wide = desktop.matches;
    const timers = $("timersCard");
    const focus = timers.contains(document.activeElement) ? document.activeElement : null;
    const showTimers = focus || $("tab-timers").classList.contains("active");
    const tab = wide ? "timers" : "music";
    (wide ? $("tab-timers") : musicTimers).append(timers);
    document.querySelectorAll('[data-target="tmKind"]').forEach(button => button.dataset.goto = tab);
    if (wide) document.querySelector(".brand").append($("dashDevice"));
    else headerMeta.prepend($("dashDevice"));
    if (showTimers) {
      switchTab(tab);
      if (focus) focus.focus();
      else timers.scrollIntoView({block: "start"});
    }
  }
  arrangePanel();
  if (desktop.addEventListener) desktop.addEventListener("change", arrangePanel);
  else desktop.addListener(arrangePanel);

  const finder = $("findSettings");
  finder.setAttribute("aria-keyshortcuts", "Control+k Meta+k");
  if (/Mac/.test(navigator.platform)) finder.querySelector("kbd").textContent = "⌘ K";
  document.addEventListener("keydown", event => {
    if (!desktop.matches || event.defaultPrevented || event.isComposing || event.shiftKey || event.altKey ||
        !(event.ctrlKey || event.metaKey) || event.code !== "KeyK" ||
        document.querySelector("dialog[open]") || $("wizardModal").getClientRects().length ||
        event.target.closest?.("input,textarea,select,[contenteditable]")) return;
    event.preventDefault();
    finder.click();
  });

  function selectInitialTab() {
    if (activeTab) return;
    let savedTab = null;
    try { savedTab = localStorage.getItem("os_tab"); } catch {}
    switchTab((openSpotifyFromLink || openSoundCloudFromLink || openRadioFromLink) ? "music" : (savedTab || (window.OpenStationNative && !isMidi ? "remote" : "overview")));
  }

  function finishStartup(status) {
    selectInitialTab();
    if (status.settingsReadFailed) return;
    startupComplete = true;
    if (location.hash === "#settings") {
      if (window.openStationSettings) window.openStationSettings();
      else window.settingsLinkPending = true;
    } else if (!isMidi && $("wizardModal")?.style.display !== "flex") {
      const step = parseWizardHashStep();
      let dismissed = false;
      try { dismissed = !!sessionStorage.getItem("os_wiz_dismissed"); } catch {}
      if (step || isPostOtaValid(status) || (status.config.setupCompleted === false && !dismissed)) {
        openWizard(step || 1);
      }
    }
    loadTabData(activeTab);
    if (activeTab !== "music") syncMusicProvider();
    if (activeTab !== "home") {
      loadIntercom().catch(() => {});
      loadTuya(false).catch(() => {});
    }
    if (!isMidi) {
      loadApps();
      loadYandexIot();
      loadCustomBgStatus();
      refreshGigaAmAsrStatus();
    }
    syncAgentState();
  }

  function syncAgentState() {
    api("/api/assistant/search_sources").then(renderSearchSources).catch(() => {});
    api("/api/assistant/agents").then((st) => {
      renderAgentProfiles(st);
      if (st?.active?.running) renderAgentBanner(st.active.agent, st.active.lastStep || st.active.goal, st.active.step, st.active.maxSteps, st.active.model, true);
      else renderAgentBanner("", "", 0, 0, "", false);
    }).catch(() => {});
  }

  async function init() {
    initYandexIot();
    initIntercom();
    initTuya();
    initCustomBg();
    connectWs();
    await pollStatus(true);
    selectInitialTab();
  }

  init();
})();
