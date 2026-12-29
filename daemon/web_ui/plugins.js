/* ===================== PLUGIN RUNTIME v2 & DSP STUDIO ===================== */
(() => {
  const $ = (id) => document.getElementById(id);
  const tabEl = $("tab-plugins");
  if (!tabEl) return;

  let dataState = null;
  let personaVoiceContext = { ready: false, provider: "", voices: [], profile: {}, voiceName: "" };
  let currentModalPluginId = "";
  let modalDirty = false;
  let lastPrecisionOverlay = null;
  let dspPushTimer = null;
  let dspBusy = false;
  let dspRevision = 0;
  let refreshRevision = 0;
  const dspQueue = [];

  // Coalesce adjacent slider snapshots, but keep toggle/reset actions in order.
  function scheduleDspWrite(send, delay = 0, snapshot = false) {
    const revision = ++dspRevision;
    clearTimeout(dspPushTimer);
    dspPushTimer = null;
    if (snapshot && dspQueue[dspQueue.length - 1]?.snapshot === snapshot) dspQueue.pop();
    dspQueue.push({ revision, send, snapshot });
    if (delay) {
      dspPushTimer = setTimeout(() => {
        dspPushTimer = null;
        drainDspWrites();
      }, delay);
    }
    drainDspWrites();
  }

  async function drainDspWrites() {
    if (dspBusy) return;
    dspBusy = true;
    try {
      while (dspQueue.length) {
        if (dspQueue.length === 1 && dspPushTimer) break;
        const { revision, send } = dspQueue.shift();
        try {
          await send(() => revision === dspRevision);
        } catch (err) {
          toast("Ошибка DSP: " + err.message, true);
        }
      }
    } finally {
      dspBusy = false;
    }
  }

  const DSP_PRESETS = [
    { id: "music", label: "Музыка" },
    { id: "cinema", label: "Кино" },
    { id: "speech", label: "Речь" },
    { id: "studio", label: "Студия" },
    { id: "bass_punch", label: "Глубокий бас" },
    { id: "club", label: "Клуб" },
    { id: "vocal_clarity", label: "Вокал" },
    { id: "night", label: "Ночной" },
    { id: "stock", label: "Без коррекции" },
    { id: "custom", label: "Свой профиль" }
  ];
  const EQ16_LABELS = ["25","40","63","100","160","250","400","630","1k","1.6k","2.5k","4k","6.3k","10k","14k","18k"];

  async function reqJson(url, method = "GET", body = null, signal) {
    const opts = { method, headers: {}, signal };
    if (body !== null) {
      opts.headers["Content-Type"] = "application/json";
      opts.body = JSON.stringify(body);
    }
    const r = await fetch(url, opts);
    const txt = await r.text();
    let j = {};
    try { j = txt ? JSON.parse(txt) : {}; } catch { j = {}; }
    if (!r.ok || j.ok === false) {
      throw new Error(j.error || ("HTTP " + r.status));
    }
    return j;
  }

  function toast(msg, isErr = false) {
    if (typeof window.showToast === "function") {
      window.showToast(msg, isErr);
      return;
    }
    const el = $("toast");
    if (!el) return;
    el.textContent = msg;
    el.className = "toast show" + (isErr ? " err" : "");
    clearTimeout(toast._t);
    toast._t = setTimeout(() => { el.className = "toast"; }, 3000);
  }

  function fmtVal(val, unit) {
    const num = Number(val || 0);
    if (unit === "дБ") return (num > 0 ? "+" : "") + num.toFixed(1) + " дБ";
    if (unit === "%") return Math.round(num) + "%";
    if (unit === "Гц") return Math.round(num) + " Гц";
    return String(val);
  }

  function renderDspCurveSvg(svg, curve, roomOverlay = null) {
    if (!svg) return;
    svg.replaceChildren();
    const plot = svg.closest(".dsp-curve-panel");
    const hasCurve = Array.isArray(curve?.totalDb) && curve.totalDb.length >= 2;
    const hasRoom = Array.isArray(roomOverlay?.freqsHz) && roomOverlay.freqsHz.length >= 2;
    if (plot) plot.hidden = !hasCurve && !hasRoom;
    if (!hasCurve && !hasRoom) return;
    const ns = "http://www.w3.org/2000/svg";
    const W = 560, H = 155, padL = 34, padR = 12, padT = 14, padB = 22;
    const plotW = W - padL - padR;
    const plotH = H - padT - padB;
    const yMin = -18, yMax = 14;
    const yForDb = (db) => padT + ((yMax - Math.max(yMin, Math.min(yMax, db))) / (yMax - yMin)) * plotH;
    const xForHz = (hz) => padL + (Math.log10(Math.max(20, Math.min(20000, hz)) / 20) / Math.log10(1000)) * plotW;

    // dB horizontal grid lines
    for (const db of [12, 6, 0, -6, -12]) {
      const y = yForDb(db);
      const line = document.createElementNS(ns, "line");
      line.setAttribute("x1", String(padL));
      line.setAttribute("x2", String(W - padR));
      line.setAttribute("y1", y.toFixed(1));
      line.setAttribute("y2", y.toFixed(1));
      line.setAttribute("stroke", db === 0 ? "rgba(255,255,255,0.28)" : "rgba(255,255,255,0.08)");
      if (db === 0) line.setAttribute("stroke-dasharray", "4 4");
      svg.appendChild(line);

      const lbl = document.createElementNS(ns, "text");
      lbl.setAttribute("x", String(padL - 5));
      lbl.setAttribute("y", (y + 3).toFixed(1));
      lbl.setAttribute("text-anchor", "end");
      lbl.setAttribute("fill", "rgba(148,163,184,0.85)");
      lbl.setAttribute("font-size", "9.5");
      lbl.textContent = (db > 0 ? "+" : "") + db;
      svg.appendChild(lbl);
    }

    // Frequency vertical guides (20..20000 log10)
    const freqGuides = [
      [30, "30"], [100, "100"], [300, "300"], [1000, "1k"], [3000, "3k"], [10000, "10k"], [20000, "20k"]
    ];
    for (const [hz, txt] of freqGuides) {
      const x = xForHz(hz);
      const vline = document.createElementNS(ns, "line");
      vline.setAttribute("x1", x.toFixed(1));
      vline.setAttribute("x2", x.toFixed(1));
      vline.setAttribute("y1", String(padT));
      vline.setAttribute("y2", String(H - padB));
      vline.setAttribute("stroke", "rgba(255,255,255,0.06)");
      svg.appendChild(vline);

      const flbl = document.createElementNS(ns, "text");
      flbl.setAttribute("x", x.toFixed(1));
      flbl.setAttribute("y", String(H - 6));
      flbl.setAttribute("text-anchor", "middle");
      flbl.setAttribute("fill", "rgba(148,163,184,0.85)");
      flbl.setAttribute("font-size", "9.5");
      flbl.textContent = txt;
      svg.appendChild(flbl);
    }

    if (curve && Array.isArray(curve.totalDb) && curve.totalDb.length >= 2) {
      const traces = [
        { key: "hwWooferDb", color: "#10d281", width: 1.5, dash: "4 3" },
        { key: "hwTweeterDb", color: "#a855f7", width: 1.5, dash: "4 3" },
        { key: "swDb", color: "#38bdf8", width: 2.0, dash: "" },
        { key: "totalDb", color: "#e8c686", width: 2.8, dash: "" }
      ];

      for (const tr of traces) {
        const arr = curve[tr.key];
        if (!Array.isArray(arr) || arr.length < 2) continue;
        const pts = arr.map((g, i) => {
          const x = padL + (i / (arr.length - 1)) * plotW;
          const y = yForDb(g);
          return `${x.toFixed(1)},${y.toFixed(1)}`;
        }).join(" ");

        if (tr.key === "totalDb") {
          const area = document.createElementNS(ns, "polygon");
          const y0 = yForDb(0).toFixed(1);
          area.setAttribute("points", `${padL},${y0} ${pts} ${padL + plotW},${y0}`);
          area.setAttribute("fill", "rgba(232,198,134,0.12)");
          svg.appendChild(area);
        }

        const poly = document.createElementNS(ns, "polyline");
        poly.setAttribute("points", pts);
        poly.setAttribute("fill", "none");
        poly.setAttribute("stroke", tr.color);
        poly.setAttribute("stroke-width", String(tr.width));
        poly.setAttribute("stroke-linejoin", "round");
        poly.setAttribute("stroke-linecap", "round");
        if (tr.dash) poly.setAttribute("stroke-dasharray", tr.dash);
        svg.appendChild(poly);
      }
    }

    // Optional f64 precision room calibration overlay (measured / target / corrected).
    if (roomOverlay && Array.isArray(roomOverlay.freqsHz) && roomOverlay.freqsHz.length >= 2) {
      const freqs = roomOverlay.freqsHz;
      const overlays = [
        { key: "targetDb", color: "rgba(226,232,240,0.45)", width: 1.2, dash: "2 3" },
        { key: "measuredDb", color: "#fb7185", width: 1.8, dash: "5 3" },
        { key: "correctedDb", color: "#34d399", width: 2.2, dash: "" }
      ];
      for (const ov of overlays) {
        const arr = roomOverlay[ov.key];
        if (!Array.isArray(arr) || arr.length !== freqs.length) continue;
        const pts = arr.map((g, i) => `${xForHz(freqs[i]).toFixed(1)},${yForDb(g).toFixed(1)}`).join(" ");
        const poly = document.createElementNS(ns, "polyline");
        poly.setAttribute("points", pts);
        poly.setAttribute("fill", "none");
        poly.setAttribute("stroke", ov.color);
        poly.setAttribute("stroke-width", String(ov.width));
        poly.setAttribute("stroke-linejoin", "round");
        if (ov.dash) poly.setAttribute("stroke-dasharray", ov.dash);
        svg.appendChild(poly);
      }
    }
  }

  function updateDspPluginInPlace(newPlugin) {
    if (!dataState || !Array.isArray(dataState.plugins) || !newPlugin) return;
    const idx = dataState.plugins.findIndex((p) => p.id === newPlugin.id);
    if (idx >= 0) dataState.plugins[idx] = newPlugin;
    dataState.enabledCount = dataState.plugins.filter((p) => p.enabled).length;
    updateHeaderStats();
  }

  function updateHeaderStats() {
    if (!dataState) return;
    const plist = Array.isArray(dataState.plugins) ? dataState.plugins : [];
    const enabledCnt = plist.filter((p) => p.enabled).length;
    const line = $("plStatsLine");
    const text = plist.length ? `Включено ${enabledCnt} из ${plist.length}` : "Установленных плагинов пока нет";
    if (line.textContent !== text) line.textContent = text;
    $("plEmptyState").hidden = plist.length !== 0;
    $("plRetry").hidden = true;
  }

  // Link to the actual card mounted in another tab, including its enclosing
  // disclosure. Resolving on click also works after a background refresh.
  function renderModuleLinks(modules) {
    const list = $("plModuleLinks");
    $("plDirectory").hidden = modules.length === 0;
    const previous = new Map(Array.from(list.children, b => [b.dataset.module, b]));
    modules.forEach(({plugin, mount}, index) => {
      const section = mount.closest(".panel").id.slice(4);
      const tab = document.querySelector(`#tabNav [data-tab="${section}"]`);
      const name = plugin.name || plugin.id;
      const button = previous.get(plugin.id) || document.createElement("button");
      if (!button.dataset.module) {
        button.type = "button";
        button.className = "pl-directory-link";
        button.dataset.module = plugin.id;
        const icon = tab?.querySelector("svg")?.cloneNode(true);
        if (icon) {
          icon.setAttribute("aria-hidden", "true");
          button.append(icon);
        }
        const label = document.createElement("span");
        label.append(document.createElement("strong"), document.createElement("small"));
        button.append(label);
      }
      previous.delete(plugin.id);
      const label = button.lastElementChild;
      label.firstElementChild.textContent = name;
      label.lastElementChild.textContent = tab?.dataset.title || tab?.textContent.trim() || "";
      button.classList.toggle("enabled", Boolean(plugin.enabled));
      const state = document.createElement("span");
      state.textContent = plugin.enabled ? "Включён" : "Выключен";
      label.lastElementChild.append(" · ", state);
      button.onclick = () => {
        const card = Array.from(mount.children).find(c => c.dataset.pluginId === plugin.id);
        window.revealSetting(card || mount, "section");
      };
      if (button !== list.children[index]) list.insertBefore(button, list.children[index] || null);
    });
    previous.forEach(button => button.remove());
  }

  // Large controls such as the two calendars contain their own forms. Keep
  // them full width and remember the disclosure when the service updates.
  function settingsRow(plugin, card, expanded) {
    const row = document.createElement("details");
    row.className = "pl-settings-row";
    row.dataset.module = plugin.id;
    row.open = expanded || Boolean(plugin.enabled && plugin.runtime?.alarm?.active);
    const summary = document.createElement("summary");
    const name = document.createElement("strong");
    name.textContent = plugin.name || plugin.id;
    const status = document.createElement("span");
    status.className = plugin.enabled ? "enabled" : "";
    status.textContent = plugin.enabled ? "Включён" : "Выключен";
    summary.append(name, status);
    row.append(summary, card);
    return row;
  }

  function collectDspSettingsFromDom(root) {
    const s = {};
    root.querySelectorAll("[data-dsp-key]").forEach((el) => {
      const k = el.dataset.dspKey;
      if (el.type === "checkbox") s[k] = Boolean(el.checked);
      else if (el.dataset.dspStr === "1") s[k] = String(el.value || "");
      else if (el.dataset.dspInt === "1") s[k] = Math.round(Number(el.value || 0));
      else s[k] = Number(el.value || 0);
    });
    const activePreset = root.querySelector(".dsp-presets-bar .seg.active");
    if (activePreset) s.preset = activePreset.dataset.dspPreset || "custom";
    const eq16Els = Array.from(root.querySelectorAll("[data-dsp-eq16-idx]"));
    if (eq16Els.length === 16) {
      s.eq16Bands = eq16Els
        .sort((a, b) => Number(a.dataset.dspEq16Idx) - Number(b.dataset.dspEq16Idx))
        .map((el) => Math.max(-12, Math.min(12, Number(el.value || 0))));
    }
    return s;
  }

  function roomLabel(low, mid) {
    return [low && "до 110 Гц " + fmtVal(low, "дБ"), mid && "до 320 Гц " + fmtVal(mid, "дБ")].filter(Boolean).join(" · ");
  }

  function roomProposal(result) {
    const diagParts = [];
    if (Number.isFinite(Number(result.snrDb)) && Number(result.snrDb) !== 0) {
      diagParts.push(`SNR ${Number(result.snrDb).toFixed(1)} дБ`);
    }
    if (Number.isFinite(Number(result.coherence)) && Number(result.coherence) > 0) {
      diagParts.push(`совпадение ${Math.round(Number(result.coherence) * 100)}%`);
    }
    const diag = diagParts.length ? ` (${diagParts.join(", ")})` : "";
    const errors = {
      weak: [100, 225, 1000].includes(result.weakHz)
        ? `Микрофон плохо слышит сигнал ${result.weakHz} Гц${diag}. Проверьте, что звук идёт из динамиков станции, и повторите тест в тишине. Достаточно 25–35% громкости.`
        : `Микрофон плохо слышит сигнал${diag}. Выберите динамики станции и повторите тест в тишине при громкости 20–35%.`,
      input_unavailable: "Не удалось получить сигнал с микрофона без эхоподавления. Проверьте микрофон и повторите замер.",
      clipping: "Перегрузка микрофона. Уменьшите громкость.",
      noisy: `Замеры не совпали${diag}. Повторите в тихой комнате (громкость 20–35%, выход «Динамики»).`,
      timeout: "Не хватило аудиокадров. Проверьте микрофон.",
      cancelled: "Замер прерван. Оставьте микрофон включённым и не меняйте громкость или выход звука во время теста."
    };
    if (result.state !== "ready") throw new Error(errors[result.state] || "Нет результата замера");
    const { roomLowDb, roomMidDb } = result;
    if (![roomLowDb, roomMidDb].every(v => Number.isFinite(v) && v >= -3 && v <= 0))
      throw new Error("Некорректный результат замера");
    return {roomLowDb, roomMidDb};
  }

  // A settings POST only confirms persistence. The launcher reports the effect
  // separately after its ramp. Never replay a stale settings snapshot here.
  const dspReceipts = new WeakMap();

  function paintDspOutput(card, pl, rt) {
    const s = pl.settings || {};
    const on = Boolean(pl.enabled) && s.preset !== "stock";
    const state = rt.dspStatus;
    const verified = state === "applied";
    const local = (rt.eq16Backend || "").startsWith("Служба");
    const swBadge = card.querySelector(".js-dsp-sw-tag");
    const note = card.querySelector(".js-dsp-output-note");
    const eq = card.querySelector(".js-f64-eq16");
    const meter = card.querySelector(".js-mix-status");
    const label = card.querySelector(".js-dsp-state-lbl");
    const complete = verified && rt.stages === 2;
    const partial = verified && rt.stages === 1;
    const pending = state === "pending";
    const disabled = pl.enabled ? "Исходный звук" : "Обработка выключена";
    let hint = "";
    if (!on) {
      if (pl.enabled) hint = "Выберите профиль или измените настройки, чтобы включить обработку.";
    } else if (pending) {
      hint = "Проверяем настройки звука на станции…";
    } else if (partial || state === "unavailable") {
      hint = local && s.eq16Enabled
        ? "Эквалайзер работает только со звуком службы OpenStation. На другие приложения он не влияет."
        : "Автобас и коррекция комнаты в Android недоступны.";
    } else if (state === "failed") {
      hint = "Настройки сохранены. Android не подтвердил профиль. Проверьте, не управляет ли звуком другой эквалайзер.";
    } else if (state === "offline") {
      hint = "Нет связи с лаунчером. После подключения проверьте профиль ещё раз.";
    } else if (!verified) {
      hint = "Эта версия лаунчера не подтверждает настройки звука.";
    } else if (rt.postEqBands === 6 && s.eq16Enabled) {
      hint = "Android поддерживает 6 полос. Станция объединила соседние полосы эквалайзера.";
    }
    if (label) label.textContent = pl.enabled ? "Включён" : "Выключен";
    if (swBadge) {
      swBadge.textContent = on ? rt.androidBackend || "Без подтверждения" : disabled;
      swBadge.classList.toggle("ok", on && complete);
      swBadge.classList.toggle("warn", on && !pending && !complete);
    }
    if (note) {
      if (note.textContent !== hint) note.textContent = hint;
      note.hidden = !hint;
    }
    if (eq) eq.textContent = !on || !s.eq16Enabled ? "выкл"
      : local || complete ? rt.eq16Backend || rt.studioDsp?.eq16Backend || "Нет данных"
      : pending ? "Проверяем…" : "Нет подтверждения";
    if (meter) meter.textContent = !on || !complete || !s.normalizeMix ? ""
      : Number.isFinite(rt.attenuationDb) && rt.attenuationDb >= 0
        ? "Текущее ослабление · " + fmtVal(rt.attenuationDb, "дБ").replace("+", "")
        : "Запустите музыку, чтобы измерить уровень звука.";
  }

  function observeDspReceipt(card, pl) {
    const rt = pl.runtime || {};
    const id = rt.dspRevision;
    const revision = dspRevision;
    const previous = dspReceipts.get(card);
    if (previous) {
      clearTimeout(previous.timer);
      previous.controller?.abort();
      dspReceipts.delete(card);
    }
    paintDspOutput(card, pl, rt);
    const needsCheck = status => ["pending", "failed", "offline"].includes(status);
    if (!pl.enabled || pl.settings?.preset === "stock" || !Number.isSafeInteger(id) ||
        id <= 0 || !needsCheck(rt.dspStatus)) return;
    const check = { timer: null, controller: null };
    dspReceipts.set(card, check);
    const delays = [800, 1250, 2500, 4000, 4000];
    const current = () => dspReceipts.get(card) === check && revision === dspRevision &&
      card.isConnected && !document.hidden && card.getClientRects().length > 0;
    async function read(index) {
      if (!current()) return;
      const controller = check.controller = new AbortController();
      const timeout = setTimeout(() => controller.abort(), 2500);
      try {
        const response = await reqJson("/api/plugins/dsp/status", "GET", null, controller.signal);
        if (!current() || response.dspRevision !== id || response.enabled !== pl.enabled ||
            response.preset !== pl.settings?.preset || !response.dspStatus) return;
        // Only update output indicators. Keep slider focus, draft values and scroll.
        Object.assign(rt, response);
        paintDspOutput(card, pl, rt);
        if (!needsCheck(rt.dspStatus)) return;
      } catch {
        // A failed status read says nothing about the previous write.
      } finally {
        clearTimeout(timeout);
        check.controller = null;
      }
      if (!current()) return;
      if (index + 1 < delays.length) {
        check.timer = setTimeout(() => read(index + 1), delays[index + 1]);
      } else if (rt.dspStatus === "pending") {
        paintDspOutput(card, pl, { ...rt, dspStatus: "offline", androidBackend: "Нет подтверждения" });
      }
    }
    check.timer = setTimeout(() => read(0), delays[0]);
  }

  function paintEqBand(el, out) {
    const gain = Number(el.value);
    const text = (gain > 0 ? "+" : "") + gain.toFixed(1);
    el.setAttribute("aria-valuetext", text + " дБ");
    const center = 50 + gain * 50 / 12;
    el.style.setProperty("--eq-start", Math.min(50, center) + "%");
    el.style.setProperty("--eq-end", Math.max(50, center) + "%");
    if (out) out.textContent = text;
  }

  function syncDspDomValues(card, pl) {
    const s = pl.settings || {};
    const rt = pl.runtime || {};
    card.classList.toggle("enabled", Boolean(pl.enabled));
    card.classList.toggle("bypassed", !pl.enabled);

    const sw = card.querySelector(".js-dsp-enable");
    if (sw) sw.checked = Boolean(pl.enabled);
    card.querySelectorAll(".dsp-presets-bar .seg").forEach((b) => {
      const chosen = b.dataset.dspPreset === (s.preset || "studio");
      b.classList.toggle("active", chosen);
      b.setAttribute("aria-pressed", String(chosen));
    });

    card.querySelectorAll("[data-dsp-key]").forEach((el) => {
      const k = el.dataset.dspKey;
      if (!(k in s)) return;
      if (el.type === "checkbox") {
        el.checked = Boolean(s[k]);
      } else if (document.activeElement !== el) {
        el.value = String(s[k]);
      }
      const out = card.querySelector(`[data-dsp-out="${k}"]`);
      if (out) out.textContent = fmtVal(el.value, el.dataset.dspUnit || "");
    });
    const eq16Arr = Array.isArray(s.eq16Bands) ? s.eq16Bands : [];
    const eq16On = Boolean(s.eq16Enabled);
    const eq16Wrap = card.querySelector(".js-dsp-eq16-wrap");
    if (eq16Wrap) eq16Wrap.classList.toggle("is-disabled", !eq16On);
    card.querySelectorAll("[data-dsp-eq16-idx]").forEach((el) => {
      const idx = Number(el.dataset.dspEq16Idx);
      const val = Number.isFinite(Number(eq16Arr[idx])) ? Number(eq16Arr[idx]) : 0;
      if (document.activeElement !== el && el.dataset.eq16Dragging !== "1") el.value = String(val);
      const out = card.querySelector(`[data-dsp-eq16-out="${idx}"]`);
      paintEqBand(el, out);
    });

    observeDspReceipt(card, pl);
    const room = card.querySelector(".js-room-current");
    const low = Number(s.roomLowDb || 0), mid = Number(s.roomMidDb || 0);
    const precBands = Array.isArray(s.roomBands) ? s.roomBands : [];
    const precCount = Number(rt.precisionRoomBandsCount ?? precBands.length ?? 0);
    room.textContent = precCount > 0
      ? `Прецизионная калибровка активна · ${precCount} IIR-полос SY6045S` + (low || mid ? " · " + roomLabel(low, mid) : "")
      : (low || mid ? "Сохранено · " + roomLabel(low, mid) : "Коррекция выключена");
    card.querySelector(".js-room-reset").hidden = !low && !mid && precCount <= 0;
    card.querySelector(".js-dsp-hardware").hidden = !!rt.ti;
    card.querySelector('[data-dsp-act="verify_hw"]').hidden = !!rt.ti;
    const hwBadge = card.querySelector(".js-dsp-hw-tag");
    if (hwBadge) {
      hwBadge.classList.remove("ok", "warn");
      if (rt.ti) {
        hwBadge.textContent = "TI TAS5825M · программный DSP";
      } else if (rt.pendingHw) {
        hwBadge.textContent = "Фильтры усилителя обновятся на паузе";
      } else if (!rt.hwSupported) {
        hwBadge.textContent = "Усилитель SY6045S не обнаружен";
      } else if (!pl.enabled || !s.hwDsp || s.preset === "stock") {
        hwBadge.textContent = "Фильтры усилителя выключены";
      } else if (rt.hwVerified) {
        hwBadge.textContent = "Фильтры усилителя применены";
        hwBadge.classList.add("ok");
      } else {
        hwBadge.textContent = "SY6045S: " + (rt.hwError || rt.hwStatus || "ошибка");
        hwBadge.classList.add("warn");
      }
    }
    const drcBadge = card.querySelector(".js-dsp-drc-tag");
    if (drcBadge) {
      const bothDrc = rt.wooferDrc === true && rt.tweetersDrc === true;
      const unknownDrc = rt.wooferDrc == null || rt.tweetersDrc == null;
      drcBadge.hidden = !!rt.ti;
      drcBadge.textContent = unknownDrc ? "Нет данных о защите динамиков" : bothDrc ? "Защита динамиков включена" : "Защита динамиков выключена";
      drcBadge.classList.toggle("ok", bothDrc);
      drcBadge.classList.toggle("err", !unknownDrc && !bothDrc);
    }

    const sd = rt.studioDsp || {};
    const setMeter = (cls, val) => { const el = card.querySelector(cls); if (el) el.textContent = val; };
    setMeter(".js-f64-c2", sd.proC2Active ? `${Number(sd.proC2GrDb || 0).toFixed(1)} дБ` : "байпас");
    setMeter(".js-f64-l2", sd.proL2Active ? `${Number(sd.proL2GrDb || 0).toFixed(1)} дБ` : "байпас");
    setMeter(".js-f64-tp", Number.isFinite(sd.proL2TruePeakDbtp) ? `${Number(sd.proL2TruePeakDbtp).toFixed(2)} dBTP` : "—");
    setMeter(".js-f64-lufs", Number.isFinite(sd.proL2MomentaryLufs)
      ? `${Number(sd.proL2MomentaryLufs).toFixed(1)} / ${Number(sd.proL2ShortTermLufs ?? sd.proL2MomentaryLufs).toFixed(1)}`
      : "—");
    setMeter(".js-f64-clarity", sd.clarityVxActive
      ? `${Number(sd.claritySnrDb || 0).toFixed(1)} дБ · ${Math.round((Number(sd.claritySpp || 0)) * 100)}%`
      : "выкл");

    const tele = card.querySelector(".js-dsp-telemetry");
    if (tele) {
      const ap = rt.androidPayload || {};
      const mbcInfo = ap.mbcEnabled
        ? `3-полосный MBC активен (пороги -14..-27 дБFS)`
        : "MBC компрессор в байпасе";
      const limInfo = ap.limiter
        ? `Лимитер ${Number(ap.limiter.thresholdDb ?? -0.5).toFixed(1)} дБ (×${Math.round(ap.limiter.ratio || 4)})`
        : "Лимитер по умолчанию";
      tele.textContent = `${mbcInfo} · ${limInfo} · Статус НЧ EQ: ${rt.wooferEq ? "ВКЛ" : "ВЫКЛ"} / ВЧ EQ: ${rt.tweetersEq ? "ВКЛ" : "ВЫКЛ"}`;
    }

    renderDspCurveSvg(card.querySelector(".dsp-svg"), rt.curve, lastPrecisionOverlay);
  }

  function buildDspStudioCard(pl) {
    const s = pl.settings || {};
    const card = document.createElement("div");
    card.className = "pl-card dsp-studio-card" + (pl.enabled ? " enabled" : " bypassed");
    card.dataset.pluginId = "dsp";

    const slider = (key, label, min, max, step, unit, isInt = false) => `
      <div class="dsp-row">
        <label><span>${label}</span><output data-dsp-out="${key}">${fmtVal(s[key] ?? 0, unit)}</output></label>
        <input type="range" aria-label="${label}" data-dsp-key="${key}" data-dsp-unit="${unit}" data-dsp-int="${isInt ? "1" : "0"}"
               min="${min}" max="${max}" step="${step}" value="${s[key] ?? 0}" />
      </div>`;

    const toggle = (key, label) => `
      <div class="form-row toggle-row" style="margin-bottom:8px;">
        <label style="font-size:0.82rem;">${label}</label>
        <input type="checkbox" aria-label="${label}" data-dsp-key="${key}" ${s[key] ? "checked" : ""} />
      </div>`;

    card.innerHTML = `
      <div class="pl-card-head">
        <div class="pl-card-id">
          <div class="pl-ico"><img class="pl-ico-img" src="${esc(safeIcon(pl.icon, "/sprites/dsp.svg"))}" alt="" aria-hidden="true" /></div>
          <div>
            <div class="pl-name">${esc(pl.name || "DSP Audio Studio")}</div>
            <div class="pl-meta">v${esc(pl.version || "2.0.0")} · Встроенный системный модуль</div>
          </div>
        </div>
        <div style="display:flex; align-items:center; gap:10px;">
          <span class="hint js-dsp-state-lbl" style="margin:0;"></span>
          <label class="pl-switch" title="Включить / обойти DSP-обработку (A/B тест)">
            <input type="checkbox" class="js-dsp-enable" aria-label="Обработка звука" ${pl.enabled ? "checked" : ""} />
            <span class="pl-slider"></span>
          </label>
        </div>
      </div>

      <p class="pl-desc">${esc(pl.description || "")}</p>

      <div class="pl-tags">
        <span class="pl-tag js-dsp-sw-tag">Android DSP</span>
        <span class="pl-tag js-dsp-hw-tag">SY6045S I2C</span>
        <span class="pl-tag js-dsp-drc-tag">DRC</span>
      </div>

      <div class="hint js-dsp-output-note" role="status" hidden></div>

      <div class="dsp-body">
        <div class="dsp-curve-panel">
          <div class="dsp-curve-head">
            <strong style="font-size:0.84rem; color:#f8fafc;">Расчётная АЧХ (20 Гц — 20 кГц)</strong>
            <div class="dsp-legend">
              <span><i class="dsp-dot" style="background:#e8c686;"></i>Итоговая</span>
              <span><i class="dsp-dot" style="background:#38bdf8;"></i>Android</span>
              <span><i class="dsp-dot" style="background:#10d281;"></i>Низкие</span>
              <span><i class="dsp-dot" style="background:#a855f7;"></i>Средние и высокие</span>
            </div>
          </div>
          <svg class="dsp-svg" viewBox="0 0 560 155" role="img" aria-label="Частотная характеристика DSP"></svg>
        </div>

        <div style="margin-top:12px;">
          <div class="dsp-presets-bar">
            ${DSP_PRESETS.map((p) => `<button type="button" class="seg${(s.preset || "studio") === p.id ? " active" : ""}" data-dsp-preset="${p.id}">${p.label}</button>`).join("")}
          </div>
        </div>

        <div class="dsp-subcard dsp-eq16-card js-dsp-eq16-wrap${s.eq16Enabled ? "" : " is-disabled"}" style="margin-top:12px;">
          <div class="dsp-eq16-head">
            <div>
              <h3 style="margin:0;">Эквалайзер · 16 полос</h3>
              <span class="hint" style="margin:2px 0 0; display:block;">Обработка · <strong class="js-f64-eq16">выкл</strong></span>
            </div>
            <div style="display:flex; align-items:center; gap:10px;">
              <button type="button" class="btn btn-xs js-eq16-reset">Сбросить</button>
              <label class="pl-switch" title="Включить / выключить 16-полосный эквалайзер">
                <input type="checkbox" aria-label="Включить эквалайзер" data-dsp-key="eq16Enabled" ${s.eq16Enabled ? "checked" : ""} />
                <span class="pl-slider"></span>
              </label>
            </div>
          </div>
          <div class="dsp-eq16-grid">
            ${EQ16_LABELS.map((lbl, i) => {
              const g = Array.isArray(s.eq16Bands) && Number.isFinite(Number(s.eq16Bands[i])) ? Number(s.eq16Bands[i]) : 0;
              return `<div class="dsp-eq16-col">
                <output class="dsp-eq16-val" data-dsp-eq16-out="${i}">${(g > 0 ? "+" : "") + g.toFixed(1)}</output>
                <div class="dsp-eq16-track"><input type="range" class="dsp-eq16-slider" data-dsp-eq16-idx="${i}" min="-12" max="12" step="0.5" value="${g}" aria-label="${lbl.endsWith("k") ? lbl.slice(0, -1) + " кГц" : lbl + " Гц"}" /></div>
                <span class="dsp-eq16-lbl">${lbl}</span>
              </div>`;
            }).join("")}
          </div>
        </div>

        <div class="dsp-subcard room-panel">
          <h3>Калибровка комнаты</h3>
          <div class="js-room-current"></div>
          <p class="hint">Поставьте музыку на паузу. Выберите «Динамики» и громкость 10–35%. Станция воспроизведёт тестовый звук и предложит коррекцию. Запись не сохраняется.</p>
          <div class="form-row" style="margin:8px 0;">
            <label style="font-size:0.82rem;">Режим калибровки</label>
            <select class="js-room-mode">
              <option value="precision" selected>Точный · 6 полос</option>
              <option value="quick">Быстрый · 2 полосы</option>
            </select>
          </div>
          <div class="btn-row">
            <button type="button" class="btn btn-sm btn-accent js-room-start">Измерить</button>
            <button type="button" class="btn btn-sm js-room-cancel" hidden>Отмена</button>
            <button type="button" class="btn btn-sm js-room-reset" hidden>Снять коррекцию</button>
          </div>
          <p role="status" class="js-room-info"></p>
          <div class="dsp-room-metrics js-room-metrics" hidden></div>
          <div class="js-room-bands-wrap" hidden></div>
          <button type="button" class="btn btn-sm btn-accent js-room-apply" hidden>Применить коррекцию</button>
        </div>

        <div class="dsp-subcard" style="margin-top:12px;">
          <h3>Динамика и микрофон</h3>
          <div class="dsp-cols" style="margin-top:8px;">
            <div>
              ${toggle("proC2Enabled", "Компрессор")}
              <div class="form-row" style="margin-bottom:8px;">
                <label style="font-size:0.82rem;">Характер компрессии</label>
                <select data-dsp-key="proC2Style" data-dsp-str="1">
                  ${[["clean", "Clean"], ["vocal", "Vocal"], ["mastering", "Mastering"], ["punch", "Punch"], ["bus", "Bus"], ["opto", "Opto"]]
                    .map(([v, l]) => `<option value="${v}" ${(s.proC2Style || "clean") === v ? "selected" : ""}>${l}</option>`).join("")}
                </select>
              </div>
              ${toggle("proL2Enabled", "Лимитер")}
              <div class="form-row" style="margin-bottom:8px;">
                <label style="font-size:0.82rem;">Режим лимитера</label>
                <select data-dsp-key="proL2Style" data-dsp-str="1">
                  ${[["transparent", "Transparent"], ["punchy", "Punchy"], ["dynamic", "Dynamic"], ["modern", "Modern"]]
                    .map(([v, l]) => `<option value="${v}" ${(s.proL2Style || "transparent") === v ? "selected" : ""}>${l}</option>`).join("")}
                </select>
              </div>
              ${toggle("proL2TruePeak", "Ограничивать межсэмпловые пики")}
              <div class="form-row" style="margin-bottom:8px;">
                <label style="font-size:0.82rem;">Точность детектора пиков</label>
                <select data-dsp-key="proL2Oversampling" data-dsp-int="1">
                  <option value="4" ${Number(s.proL2Oversampling ?? 4) === 4 ? "selected" : ""}>4× Kaiser-Sinc</option>
                  <option value="8" ${Number(s.proL2Oversampling ?? 4) === 8 ? "selected" : ""}>8× Kaiser-Sinc</option>
                </select>
              </div>
            </div>
            <div>
              ${toggle("clarityVxEnabled", "Выделять голос с микрофона")}
              ${slider("clarityVxStrength", "Подавление шума", 0, 100, 5, "%", true)}
              ${slider("clarityVxDereverb", "Подавление реверберации", 0, 100, 5, "%", true)}
              <div class="dsp-f64-meters">
                <div class="dsp-meter-pill"><span>Компрессор</span><strong class="js-f64-c2">—</strong></div>
                <div class="dsp-meter-pill"><span>Лимитер</span><strong class="js-f64-l2">—</strong></div>
                <div class="dsp-meter-pill"><span>True-Peak</span><strong class="js-f64-tp">—</strong></div>
                <div class="dsp-meter-pill"><span>LUFS (M / S)</span><strong class="js-f64-lufs">—</strong></div>
                <div class="dsp-meter-pill"><span>Голос · SNR и SPP</span><strong class="js-f64-clarity">—</strong></div>
              </div>
            </div>
          </div>
        </div>
        <div class="dsp-cols" style="margin-top:12px;">
          <div class="dsp-subcard">
            <h3>Звучание и динамика</h3>
            ${toggle("autoBass", "Бас на малой громкости")}
            ${toggle("normalizeMix", "Выровнять громкость приложений")}
            <div class="js-mix-status hint" role="status"></div>
            <p class="hint">Автобас работает ниже 45%, кроме режимов речи и ночного. Выравнивание приглушает громкие фрагменты до 6 дБ, если Android передаёт уровень звука.</p>
            ${slider("preGainDb", "Усиление на входе", -6, 6, 0.5, "дБ")}
            ${slider("subBassDb", "Глубина баса (60 Гц)", -6, 8, 0.5, "дБ")}
            ${slider("warmthDb", "Верхний бас (110–320 Гц)", -6, 6, 0.5, "дБ")}
            ${slider("presenceDb", "Разборчивость речи (1,8 кГц)", -6, 6, 0.5, "дБ")}
            ${slider("trebleAirDb", "Высокие частоты (13,5 кГц)", -6, 6, 0.5, "дБ")}
            ${slider("loudnessPct", "Тонкомпенсация", 0, 100, 5, "%", true)}
            ${slider("compAmountPct", "Сжатие динамического диапазона", 0, 100, 5, "%", true)}
            ${slider("limiterCeilingDb", "Порог лимитера", -6, 0, 0.5, "дБ")}
          </div>

          <div class="dsp-subcard js-dsp-hardware">
            <h3>Аппаратный DSP усилителей (SY6045S 48 кГц)</h3>
            ${toggle("hwDsp", "Аппаратные IIR-фильтры SY6045S")}
            ${slider("subsonicHz", "Срез инфранизких (Subsonic ФВЧ)", 25, 90, 1, "Гц", true)}
            ${toggle("notch120", "Режектор 120 Гц (резонанс корпуса)")}
            ${toggle("phaseApf", "Фазовая коррекция 260 Гц (APF)")}
            ${toggle("hwEqSwitch", "Штатный EQ кроссовера (ALSA)")}
            ${toggle("hwLimiter", "Защитный лимитер динамиков (DRC)")}
            <div class="dsp-telemetry-box js-dsp-telemetry">Инициализация телеметрии DSP...</div>
          </div>
        </div>
      </div>

      <div class="pl-card-foot">
        <div class="btn-row" style="margin-top:0;">
          <button type="button" class="btn btn-sm js-dsp-act" data-dsp-act="reset_studio"><img class="sp-ico" src="/sprites/undo.svg" alt="" aria-hidden="true" /> Вернуть профиль «Студия»</button>
          <button type="button" class="btn btn-sm js-dsp-act" data-dsp-act="verify_hw"><img class="sp-ico" src="/sprites/search.svg" alt="" aria-hidden="true" /> Проверить I2C</button>
        </div>
        <span class="hint" style="margin:0;">Применяется в реальном времени</span>
      </div>
    `;

    syncDspDomValues(card, pl);

    const measure = card.querySelector(".js-room-start");
    const cancelRoom = card.querySelector(".js-room-cancel");
    const roomModeEl = card.querySelector(".js-room-mode");
    const info = card.querySelector(".js-room-info");
    const metricsEl = card.querySelector(".js-room-metrics");
    const bandsWrap = card.querySelector(".js-room-bands-wrap");
    const applyRoom = card.querySelector(".js-room-apply");
    const resetRoom = card.querySelector(".js-room-reset");
    let proposal = null;
    let precisionResult = null;
    let roomBusy = false;

    const renderPrecisionDetails = (pr) => {
      if (!pr) {
        if (metricsEl) { metricsEl.hidden = true; metricsEl.replaceChildren(); }
        if (bandsWrap) { bandsWrap.hidden = true; bandsWrap.replaceChildren(); }
        return;
      }
      if (metricsEl) {
        metricsEl.hidden = false;
        const pills = [
          `SNR: ${Number(pr.snrDb || 0).toFixed(1)} дБ`,
          `RT60: ${Number(pr.meanRt60s || 0).toFixed(2)} с`,
          `H2/H3 THD: ${Number(pr.thdH2Pct || 0).toFixed(2)}% / ${Number(pr.thdH3Pct || 0).toFixed(2)}%`,
          `Когерентность: ${(Number(pr.coherence || 0) * 100).toFixed(1)}%`,
          `RMSE: ${Number(pr.rmseBeforeDb || 0).toFixed(2)} → ${Number(pr.rmseAfterDb || 0).toFixed(2)} дБ`
        ];
        metricsEl.innerHTML = pills.map((p) => `<span class="pl-tag ok">${esc(p)}</span>`).join("");
      }
      if (bandsWrap && Array.isArray(pr.bands) && pr.bands.length) {
        bandsWrap.hidden = false;
        bandsWrap.innerHTML = `<table class="dsp-room-bands-tbl"><thead><tr><th>Шина</th><th>Рег</th><th>Частота</th><th>Гейн</th><th>Q</th></tr></thead><tbody>${
          pr.bands.map((b) => `<tr><td>${esc(b.bus === "woofer" ? "НЧ Woofer" : "ВЧ Tweeters")}</td><td>0x${Number(b.reg || 0).toString(16).toUpperCase()}</td><td>${Math.round(Number(b.freqHz || 0))} Гц</td><td>${fmtVal(b.gainDb, "дБ")}</td><td>${Number(b.q || 0).toFixed(2)}</td></tr>`).join("")
        }</tbody></table>`;
      }
    };

    const writeRoom = (settings, precBands = null) => {
      if (!settings || roomBusy) return;
      roomBusy = true;
      applyRoom.disabled = resetRoom.disabled = true;
      scheduleDspWrite(async isLatest => {
        try {
          let res;
          if (precBands && precBands.length) {
            res = await reqJson("/api/plugins/action", "POST", {
              id: "dsp",
              actionId: "apply_precision_room",
              args: { bands: precBands, roomLowDb: settings.roomLowDb, roomMidDb: settings.roomMidDb }
            });
          } else {
            res = await reqJson("/api/plugins/settings", "POST", { id: "dsp", settings });
          }
          if (!isLatest()) return;
          if (!res.plugin) throw new Error("Станция не подтвердила настройку");
          updateDspPluginInPlace(res.plugin);
          syncDspDomValues(card, res.plugin);
          proposal = null;
          precisionResult = null;
          applyRoom.hidden = true;
          info.textContent = !res.plugin.enabled || res.plugin.settings?.preset === "stock"
            ? "Для коррекции включите DSP и выберите профиль со звуковой обработкой."
            : (precBands && precBands.length ? `Применены ${precBands.length} прецизионных IIR-фильтров SY6045S.` : "");
        } finally {
          roomBusy = false;
          applyRoom.disabled = resetRoom.disabled = false;
        }
      });
    };
    applyRoom.onclick = () => writeRoom(proposal, precisionResult?.bands || null);
    resetRoom.onclick = () => {
      if (roomBusy) return;
      roomBusy = true;
      resetRoom.disabled = applyRoom.disabled = true;
      lastPrecisionOverlay = null;
      renderPrecisionDetails(null);
      scheduleDspWrite(async isLatest => {
        try {
          const res = await reqJson("/api/plugins/action", "POST", { id: "dsp", actionId: "clear_precision_room", args: {} });
          if (!isLatest()) return;
          if (res.plugin) {
            updateDspPluginInPlace(res.plugin);
            syncDspDomValues(card, res.plugin);
          }
          proposal = null;
          precisionResult = null;
          applyRoom.hidden = true;
          info.textContent = "Коррекция комнаты сброшена.";
        } finally {
          roomBusy = false;
          resetRoom.disabled = applyRoom.disabled = false;
        }
      });
    };
    cancelRoom.onclick = async () => {
      cancelRoom.disabled = true;
      try { await reqJson("/api/audio/room/cancel", "POST", {}); } catch {}
    };
    measure.onclick = async () => {
      const mode = roomModeEl?.value === "quick" ? "quick" : "precision";
      const promptMsg = mode === "precision"
        ? "Проиграть двойной логарифмический свип (Farina ESS f64) через динамики и рассчитать 6-полосную калибровку SY6045S?"
        : "Проиграть два тестовых сигнала через динамики Макса и измерить отклик встроенным микрофоном?";
      if (!confirm(promptMsg)) return;
      measure.disabled = resetRoom.disabled = true;
      if (roomModeEl) roomModeEl.disabled = true;
      cancelRoom.hidden = false;
      cancelRoom.disabled = false;
      applyRoom.hidden = true;
      proposal = null;
      precisionResult = null;
      renderPrecisionDetails(null);
      info.textContent = "Начинаем замер…";
      try {
        let result = await reqJson("/api/audio/room", "POST", { playTest: true, mode });
        const maxPolls = mode === "precision" ? 60 : 24;
        for (let i = 0; (result.state === "measuring" || result.state === "analyzing") && i < maxPolls; ++i) {
          info.textContent = result.state === "analyzing"
            ? "Деконволюция f64, RT60 и оптимизация 6 полос SY6045S…"
            : (result.preparing ? "Готовим микрофон…" : "Измеряем отклик комнаты · " + (Number(result.progress) || 0) + "%");
          await new Promise(resolve => setTimeout(resolve, 400));
          result = await reqJson("/api/audio/room");
        }
        proposal = roomProposal(result);
        const { roomLowDb, roomMidDb } = proposal;
        if (result.precision && Array.isArray(result.precision.bands)) {
          precisionResult = result.precision;
          lastPrecisionOverlay = result.precision;
          renderPrecisionDetails(result.precision);
          const curDsp = dataState?.plugins?.find((p) => p.id === "dsp") || pl;
          renderDspCurveSvg(card.querySelector(".dsp-svg"), curDsp.runtime?.curve, lastPrecisionOverlay);
          const hasBands = result.precision.bands.length > 0;
          info.textContent = hasBands
            ? `Готово · ${result.precision.bands.length} фильтров SY6045S (RMSE ${Number(result.precision.rmseBeforeDb || 0).toFixed(2)} → ${Number(result.precision.rmseAfterDb || 0).toFixed(2)} дБ)`
            : "АЧХ уже близка к целевой кривой. Дополнительная коррекция не требуется.";
          applyRoom.textContent = hasBands ? `Применить ${result.precision.bands.length}-полосную калибровку` : "Применить коррекцию";
          applyRoom.hidden = !hasBands && !roomLowDb && !roomMidDb;
        } else {
          lastPrecisionOverlay = null;
          info.textContent = roomLowDb || roomMidDb
            ? "Предложение · " + roomLabel(roomLowDb, roomMidDb)
            : "Длительного затухания нет. Дополнительная коррекция не нужна.";
          applyRoom.textContent = "Применить коррекцию";
          applyRoom.hidden = !roomLowDb && !roomMidDb;
        }
      } catch (e) { info.textContent = e.message; }
      finally {
        measure.disabled = resetRoom.disabled = false;
        if (roomModeEl) roomModeEl.disabled = false;
        cancelRoom.hidden = true;
      }
    };

    const pushDspSettings = (delay = 0) => {
      // Snapshot before another touch can temporarily move a different slider.
      const settings = collectDspSettingsFromDom(card);
      settings.preset = "custom";
      scheduleDspWrite(async (isLatest) => {
        const res = await reqJson("/api/plugins/settings", "POST", { id: "dsp", settings });
        if (!isLatest()) return;
        if (res.plugin) {
          updateDspPluginInPlace(res.plugin);
          syncDspDomValues(card, res.plugin);
        }
        if (!delay) toast("Параметры DSP применены");
      }, delay, true);
    };

    card.querySelector(".js-dsp-enable")?.addEventListener("change", (e) => {
      const next = Boolean(e.target.checked);
      e.target.disabled = true;
      scheduleDspWrite(async (isLatest) => {
        try {
          const res = await reqJson("/api/plugins/toggle", "POST", { id: "dsp", enabled: next });
          if (isLatest() && res.plugin) {
            updateDspPluginInPlace(res.plugin);
            syncDspDomValues(card, res.plugin);
          }
          toast(next ? "DSP процессор включён" : "DSP в режиме байпаса (чистый тракт)");
        } catch (err) {
          e.target.checked = !next;
          toast(err.message, true);
        } finally {
          e.target.disabled = false;
        }
      });
    });

    card.querySelectorAll(".dsp-presets-bar .seg").forEach((btn) => {
      btn.addEventListener("click", () => {
        const preset = btn.dataset.dspPreset;
        if (!preset) return;
        scheduleDspWrite(async (isLatest) => {
          if (!card.querySelector(".js-dsp-enable")?.checked) {
            await reqJson("/api/plugins/toggle", "POST", { id: "dsp", enabled: true });
          }
          const res = await reqJson("/api/plugins/action", "POST", {
            id: "dsp",
            actionId: "set_preset",
            args: { preset }
          });
          if (!isLatest()) return;
          if (res.plugin) {
            updateDspPluginInPlace(res.plugin);
            syncDspDomValues(card, res.plugin);
          }
          toast("Профиль DSP: " + btn.textContent);
        }, 0);
      });
    });

    window.bindSettingSliders?.(card);
    const micOnlyRangeKeys = new Set(["clarityVxStrength", "clarityVxDereverb"]);
    const pushPartialDspRange = (el, delay = 0) => {
      const key = el.dataset.dspKey;
      const val = Math.round(Number(el.value || 0));
      scheduleDspWrite(async (isLatest) => {
        const res = await reqJson("/api/plugins/settings", "POST", { id: "dsp", settings: { [key]: val } });
        if (!isLatest()) return;
        if (res.plugin) {
          updateDspPluginInPlace(res.plugin);
          syncDspDomValues(card, res.plugin);
        }
        if (!delay) toast("Параметры микрофона применены");
      }, delay, true);
    };

    card.querySelectorAll('input[type="range"][data-dsp-key]').forEach((el) => {
      const isMicOnly = micOnlyRangeKeys.has(el.dataset.dspKey);
      el.addEventListener("input", () => {
        if (Number(el.dataset.touchScrollUntil || 0) > Date.now()) return;
        const out = card.querySelector(`[data-dsp-out="${el.dataset.dspKey}"]`);
        if (out) out.textContent = fmtVal(el.value, el.dataset.dspUnit || "");
        if (!isMicOnly) {
          card.querySelectorAll(".dsp-presets-bar .seg").forEach((b) => {
            b.classList.toggle("active", b.dataset.dspPreset === "custom");
            b.setAttribute("aria-pressed", String(b.dataset.dspPreset === "custom"));
          });
        }
        if (el.dataset.touchPending === "1") return;
        if (isMicOnly) pushPartialDspRange(el, 320);
        else pushDspSettings(320);
      });
      el.addEventListener("change", () => {
        if (Number(el.dataset.touchScrollUntil || 0) > Date.now() || el.dataset.touchPending === "1") return;
        if (isMicOnly) pushPartialDspRange(el, 0);
        else pushDspSettings();
      });
    });

    card.querySelectorAll('select[data-dsp-key]').forEach((el) => {
      el.addEventListener("change", () => {
        const key = el.dataset.dspKey;
        const val = el.dataset.dspInt === "1" ? Math.round(Number(el.value || 0)) : String(el.value || "");
        scheduleDspWrite(async isLatest => {
          const res = await reqJson("/api/plugins/settings", "POST", { id: "dsp", settings: { [key]: val } });
          if (isLatest() && res.plugin) {
            updateDspPluginInPlace(res.plugin);
            syncDspDomValues(card, res.plugin);
          }
          toast("Параметр DSP обновлён");
        });
      });
    });

    card.querySelectorAll('input[type="checkbox"][data-dsp-key]').forEach((el) => {
      el.addEventListener("change", () => {
        if (["autoBass", "normalizeMix", "proC2Enabled", "proL2Enabled", "proL2TruePeak", "clarityVxEnabled", "eq16Enabled"].includes(el.dataset.dspKey)) {
          const settings = { [el.dataset.dspKey]: el.checked };
          scheduleDspWrite(async isLatest => {
            const res = await reqJson("/api/plugins/settings", "POST", {id: "dsp", settings});
            if (isLatest() && res.plugin) {
              updateDspPluginInPlace(res.plugin);
              syncDspDomValues(card, res.plugin);
            }
          });
          return;
        }
        if (el.dataset.dspKey === "hwLimiter" && !el.checked) {
          if (!confirm("Отключение аппаратного DRC-лимитера снимает защиту динамиков от перегрузки на высокой громкости. Продолжить?")) {
            el.checked = true;
            return;
          }
        }
        pushDspSettings();
      });
    });

    const pushEq16Settings = (delay = 0, editedBand = null) => {
      const els = Array.from(card.querySelectorAll("[data-dsp-eq16-idx]"))
        .sort((a, b) => Number(a.dataset.dspEq16Idx) - Number(b.dataset.dspEq16Idx));
      const eq16Bands = els.map((x) => Math.max(-12, Math.min(12, Number(x.value || 0))));
      // The final change event replaces the debounced input. Keep the switch
      // in every EQ snapshot so that the first drag also enables the filter.
      const enBox = card.querySelector('input[type="checkbox"][data-dsp-key="eq16Enabled"]');
      if (editedBand && Math.abs(Number(editedBand.value)) > 0.01) enBox.checked = true;
      const payload = { eq16Enabled: enBox.checked, eq16Bands };
      scheduleDspWrite(async (isLatest) => {
        const res = await reqJson("/api/plugins/settings", "POST", { id: "dsp", settings: payload });
        if (!isLatest()) return;
        if (res.plugin) {
          updateDspPluginInPlace(res.plugin);
          syncDspDomValues(card, res.plugin);
        }
        if (!delay) {
          const bypass = !res.plugin?.enabled || res.plugin?.settings?.preset === "stock";
          toast(bypass ? "Настройки сохранены. Обработка DSP выключена." : "16-полосный эквалайзер сохранён");
        }
      }, delay, "eq16");
    };

    card.querySelectorAll("[data-dsp-eq16-idx]").forEach((el) => {
      const idx = el.dataset.dspEq16Idx;
      const startEqDrag = () => { el.dataset.eq16Dragging = "1"; };
      const endEqDrag = () => { delete el.dataset.eq16Dragging; };
      el.addEventListener("pointerdown", startEqDrag);
      el.addEventListener("touchstart", startEqDrag, { passive: true });
      el.addEventListener("pointerup", endEqDrag);
      el.addEventListener("touchend", endEqDrag);
      el.addEventListener("pointercancel", endEqDrag);
      el.addEventListener("touchcancel", endEqDrag);
      el.addEventListener("input", () => {
        paintEqBand(el, card.querySelector(`[data-dsp-eq16-out="${idx}"]`));
        pushEq16Settings(220, el);
      });
      el.addEventListener("change", () => {
        endEqDrag();
        pushEq16Settings(0, el);
      });
    });

    card.querySelector(".js-eq16-reset")?.addEventListener("click", () => {
      card.querySelectorAll("[data-dsp-eq16-idx]").forEach((el) => {
        el.value = "0";
        const out = card.querySelector(`[data-dsp-eq16-out="${el.dataset.dspEq16Idx}"]`);
        paintEqBand(el, out);
      });
      pushEq16Settings();
    });

    card.querySelectorAll(".js-dsp-act").forEach((btn) => {
      btn.addEventListener("click", () => {
        const actionId = btn.dataset.dspAct;
        btn.disabled = true;
        scheduleDspWrite(async (isLatest) => {
          try {
            const res = await reqJson("/api/plugins/action", "POST", { id: "dsp", actionId, args: {} });
            if (isLatest() && res.plugin) {
              updateDspPluginInPlace(res.plugin);
              syncDspDomValues(card, res.plugin);
            }
            if (actionId === "verify_hw") {
              toast(res.hwVerified ? "SY6045S регистры проверены и совпадают" : (res.hwSupported ? "Обнаружено расхождение регистров" : "I2C усилитель не найден"));
            } else {
              toast("DSP сброшен в профиль Studio Hi-Fi");
            }
          } catch (err) {
            toast(err.message, true);
          } finally {
            btn.disabled = false;
          }
        });
      });
    });

    return card;
  }

  function buildGenericPluginCard(item) {
    const card = document.createElement("div");
    card.className = "pl-card pl-generic" + (item.enabled ? " enabled" : "");
    card.dataset.pluginId = item.id;
    if (item.id === "instant-commands") card.dataset.phrases = JSON.stringify(item.runtime || {});
    if (item.id === "vpn-proxy") card.dataset.proxy = JSON.stringify(item.runtime || {});
    const cardActions = (Array.isArray(item.actions) ? item.actions : []).filter((a) => a && a.card);
    card.innerHTML = `
      <div class="pl-card-head">
        <div class="pl-card-id">
          <div class="pl-ico"><img class="pl-ico-img" src="${esc(safeIcon(item.icon, "/sprites/plugin.svg"))}" alt="" aria-hidden="true" /></div>
          <div>
            <div class="pl-name">${esc(item.name || item.id)}</div>
            <div class="pl-meta">v${esc(item.version || "1.0.0")} · ${esc(item.category || "Локальный модуль")}</div>
          </div>
        </div>
        <label class="pl-switch" title="Включить / выключить модуль">
          <input type="checkbox" class="js-pl-toggle" aria-label="Включить плагин ${esc(item.name || item.id)}" ${item.enabled ? "checked" : ""} />
          <span class="pl-slider"></span>
        </label>
      </div>
      <p class="pl-desc">${esc(item.description || "")}</p>
      ${cardActions.length ? `<div class="pl-quick-actions"></div><div class="pl-quick-result" hidden></div>` : ""}
      <div class="pl-card-foot">
        <button class="btn btn-sm js-pl-open" type="button">Настройки</button>
      </div>
    `;
    const qaBox = card.querySelector(".pl-quick-actions");
    const qaRes = card.querySelector(".pl-quick-result");
    if (qaBox) {
      cardActions.forEach((a) => {
        const btn = document.createElement("button");
        btn.type = "button";
        btn.className = "btn btn-sm" + (a.primary ? " btn-accent" : "");
        btn.textContent = a.label || a.id;
        btn.disabled = !item.enabled;
        btn.addEventListener("click", async () => {
          if (a.confirm && !confirm(a.confirm)) return;
          btn.disabled = true;
          try {
            const out = await reqJson("/api/plugins/action", "POST", { id: item.id, actionId: a.id, args: {} });
            const msg = (out && typeof out.message === "string" && out.message)
              ? out.message
              : (out && out.ok === false ? ("Ошибка: " + (out.error || "сбой")) : "Готово");
            if (qaRes) {
              qaRes.hidden = false;
              qaRes.textContent = msg;
              qaRes.classList.toggle("is-err", out && out.ok === false);
            }
            if (out && out.ok === false) toast(msg, true);
          } catch (err) {
            if (qaRes) {
              qaRes.hidden = false;
              qaRes.textContent = "Ошибка: " + err.message;
              qaRes.classList.add("is-err");
            }
            toast(err.message, true);
          } finally {
            btn.disabled = !item.enabled;
          }
        });
        qaBox.appendChild(btn);
      });
    }
    card.querySelector(".js-pl-toggle")?.addEventListener("change", async (e) => {
      const next = Boolean(e.target.checked);
      e.target.disabled = true;
      try {
        await reqJson("/api/plugins/toggle", "POST", { id: item.id, enabled: next });
        await refresh();
      } catch (err) {
        e.target.checked = !next;
        toast(err.message, true);
      } finally {
        e.target.disabled = false;
      }
    });
    card.querySelector(".js-pl-open")?.addEventListener("click", () => openDetailModal(item));
    return card;
  }

  // Plugin icons come from manifests: allow only a same-origin path like /sprites/x.svg.
  function safeIcon(icon, fallback) {
    return typeof icon === "string" && /^\/[A-Za-z0-9._\/-]{1,200}$/.test(icon) && !icon.startsWith("//") ? icon : fallback;
  }

  function esc(s) {
    return String(s == null ? "" : s)
      .replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;").replace(/'/g, "&#39;");
  }

  const FACES = [
    { id: "classic", label: "Классическое" },
    { id: "humanoid", label: "Гуманоид" },
    { id: "cyber_demon", label: "Кибер-демон" },
    { id: "symbiote", label: "Симбиот" },
    { id: "cat", label: "Кот" },
    { id: "robot", label: "Робот" },
    { id: "kawaii", label: "Кавай" },
    { id: "vector_alice", label: "Орбита" },
    { id: "kawaii_cat", label: "Котёнок" },
    { id: "bender_bot", label: "Стальной робот" },
    { id: "jarvis_hud", label: "Радар" },
    { id: "alien_ufo", label: "Летающая тарелка" },
    { id: "skull_punk", label: "Панк" },
    { id: "pixel_cool", label: "Тёмные очки" },
    { id: "wall_e", label: "Бинокль" },
    { id: "knight_kitt", label: "Сканер" },
    { id: "fox_kitsune", label: "Лиса" },
    { id: "cozmo_bot", label: "Роботёнок" },
    { id: "bmo_retro", label: "Ретро" },
    { id: "glados_eye", label: "Объектив" },
    { id: "protogen_visor", label: "Визор" },
    { id: "astro_helmet", label: "Космонавт" },
    { id: "dragon_mech", label: "Дракон" },
    { id: "anime_sparkle", label: "Искры" },
    { id: "marshmello_dj", label: "Диджей" },
    { id: "none", label: "Только часы" }
  ];

  function personaColor(p) {
    const raw = (p && typeof p.ringColor === "string") ? p.ringColor.trim() : "";
    return /^#[0-9a-f]{6}$/i.test(raw) ? raw : "#00d4ff";
  }

  function setPersonaVoiceContext(status) {
    const ast = status?.assistant || {};
    const cfg = status?.config?.assistant || {};
    const isOauthRoute = cfg.mode !== "openai" && cfg.routing === "chatgpt_oauth";
    const provider = ["gemini", "openai"].includes(ast.voiceProvider)
      ? ast.voiceProvider
      : (isOauthRoute ? "openai" : (["gemini", "openai"].includes(ast.provider) ? ast.provider : cfg.mode));
    const entry = (ast.providers || []).find((p) => p.id === provider);
    const voices = (Array.isArray(ast.voices) && (ast.voiceProvider || ast.provider) === provider ? ast.voices : entry?.voices || [])
      .filter((v) => v && typeof v.id === "string" && v.id);
    personaVoiceContext = {
      ready: ["gemini", "openai"].includes(provider) && voices.length > 0,
      provider: provider || "", voices,
      profile: ast.profileOverride || {},
      voiceName: ast.voiceName || (isOauthRoute ? cfg.openaiOauthVoice : (provider === "openai" ? cfg.openaiVoice : cfg.voiceName)) || ""
    };
  }

  async function refreshPersonaVoiceContext() {
    setPersonaVoiceContext(await reqJson("/api/status"));
    if (!personaVoiceContext.ready) throw new Error("Голоса активного ассистента пока недоступны");
    return personaVoiceContext;
  }

  function personaVoiceOptions(pl) {
    if (personaVoiceContext.ready) return personaVoiceContext.voices.map((v) => ({
      name: v.id, description: v.label || v.id, male: v.gender === "male"
    }));
    const provider = ["gemini", "openai"].includes(personaVoiceContext.provider) ? personaVoiceContext.provider : "gemini";
    return (Array.isArray(pl.runtime?.voices) ? pl.runtime.voices : [])
      .filter((v) => (v.provider || "gemini") === provider);
  }

  function effectivePersonaVoice(name, pl, personaId) {
    const ctx = personaVoiceContext;
    if (!ctx.ready) return name || "";
    const profile = ctx.profile;
    if (personaId && profile.active && profile.id === personaId &&
        ctx.voices.some((v) => v.id === profile.effectiveVoiceName)) return profile.effectiveVoiceName;
    if (ctx.voices.some((v) => v.id === name)) return name;
    if (profile.active && profile.voiceName === name && ctx.voices.some((v) => v.id === profile.effectiveVoiceName))
      return profile.effectiveVoiceName;
    const old = (pl.runtime?.voices || []).find((v) => v.name === name);
    if (old?.alternateVoice && ctx.voices.some((v) => v.id === old.alternateVoice)) return old.alternateVoice;
    const gender = old?.male === true ? "male" : "female";
    const preferred = ctx.provider === "openai"
      ? (gender === "male" ? "cedar" : "marin")
      : (gender === "male" ? "Charon" : "Aoede");
    return (ctx.voices.find((v) => v.id === preferred) || ctx.voices.find((v) => v.gender === gender) || ctx.voices[0]).id;
  }

  function openPersonaBuilder(pl, persona, voices, onSaved) {
    const rt = pl.runtime || {};
    const editorProvider = personaVoiceContext.ready ? personaVoiceContext.provider : "";
    const base = persona ? { ...persona } : {
      id: "custom_" + Date.now().toString(36),
      name: "", tagline: "", icon: "🙂", voiceName: personaVoiceContext.voiceName || "Leda", faceStyle: "classic",
      ringColor: "#00d4ff", speechStyle: "", characterPrompt: "", greeting: "",
      expressiveness: 50, humor: 50, talkativeness: 50, temperature: 0.8, builtin: false
    };
    // One editor at a time: a double click used to stack two modals over each other.
    document.querySelectorAll(".pl-persona-modal").forEach((m) => m.remove());
    const modal = document.createElement("div");
    modal.className = "pl-persona-modal";
    const female = (voices || []).filter((v) => !v.male);
    const male = (voices || []).filter((v) => v.male);
    const selectedVoice = effectivePersonaVoice(base.voiceName, pl, base.id);
    const opt = (v) => `<option value="${esc(v.name)}" ${v.name === selectedVoice ? "selected" : ""}>${esc(v.name)} — ${esc(v.description || "")}</option>`;
    modal.innerHTML = `
      <div class="pl-persona-sheet">
        <div class="pl-persona-sheet-head">
          <strong>${persona ? "Настроить персонажа" : "Новый персонаж"}</strong>
          <button type="button" class="btn btn-sm js-pb-close">✕</button>
        </div>
        <div class="pl-persona-form">
          <div class="form-row"><label>Имя</label><input type="text" class="js-pb-name" maxlength="48" value="${esc(base.name)}" placeholder="Например, Пятница" /></div>
          <div class="form-row"><label>Роль / подпись</label><input type="text" class="js-pb-tagline" maxlength="80" value="${esc(base.tagline)}" placeholder="Кто это и чем интересен" /></div>
          <div class="form-row"><label>Эмодзи</label><input type="text" class="js-pb-icon" maxlength="4" value="${esc(base.icon)}" /></div>
          <div class="form-row"><label>Голос</label>
            <select class="js-pb-voice">
              <optgroup label="Женские">${female.map(opt).join("")}</optgroup>
              <optgroup label="Мужские">${male.map(opt).join("")}</optgroup>
            </select>
            <div class="hint">Голоса ${esc(editorProvider === "gemini" ? "Gemini" : (editorProvider === "openai" ? "OpenAI" : (editorProvider || "ассистента")))}.${selectedVoice !== base.voiceName ? " Вместо " + esc(base.voiceName) + " выбран совместимый " + esc(selectedVoice) + "." : ""}</div>
          </div>
          <div class="form-row"><label>LED-лицо</label>
            <select class="js-pb-face">${FACES.map((f) => `<option value="${f.id}" ${f.id === base.faceStyle ? "selected" : ""}>${f.label}</option>`).join("")}</select>
          </div>
          <div class="form-row"><label>Цвет кольца</label><input type="color" class="js-pb-color" value="${esc(personaColor(base))}" /></div>
          <div class="form-row"><label>Стиль речи</label><input type="text" class="js-pb-speech" maxlength="80" value="${esc(base.speechStyle)}" placeholder="коротко, с иронией" /></div>
          ${sliderRow("pb-exp", "Эмоциональность", base.expressiveness)}
          ${sliderRow("pb-humor", "Юмор", base.humor)}
          ${sliderRow("pb-talk", "Разговорчивость", base.talkativeness)}
          <div class="form-row"><label>Температура <output class="js-pb-temp-out">${Number(base.temperature).toFixed(2)}</output></label>
            <input type="range" class="js-pb-temp" min="0.3" max="1.4" step="0.05" value="${Number(base.temperature)}" /></div>
          <div class="form-row"><label>Характер (system prompt)</label><textarea class="js-pb-prompt" rows="4" maxlength="600">${esc(base.characterPrompt)}</textarea></div>
          <div class="form-row"><label>Приветствие</label><textarea class="js-pb-greet" rows="2" maxlength="200">${esc(base.greeting)}</textarea></div>
        </div>
        <div class="btn-row">
          <button type="button" class="btn btn-sm js-pb-preview">🔊 Послушать в образе</button>
          <button type="button" class="btn btn-sm btn-accent js-pb-save">${persona ? "Сохранить и включить" : "Создать и включить"}</button>
        </div>
        <div class="hint js-pb-status"></div>
      </div>`;
    document.body.appendChild(modal);
    window.bindSettingSliders?.(modal);
    guardTouchScrollControls(modal);
    const q = (cls) => modal.querySelector(cls);
    const status = q(".js-pb-status");
    if (editorProvider === "openai") {
      q(".js-pb-temp").disabled = true;
      const hint = document.createElement("div"); hint.className = "hint";
      hint.textContent = "Температура применяется только в Gemini; значение сохранится для этого сервиса.";
      q(".js-pb-temp").parentElement.appendChild(hint);
    }
    q(".js-pb-temp").addEventListener("input", (e) => {
      q(".js-pb-temp-out").textContent = Number(e.target.value).toFixed(2);
    });
    ["pb-exp", "pb-humor", "pb-talk"].forEach((cls) => {
      const inp = q(`.js-${cls}`);
      const out = q(`.js-${cls}-out`);
      if (inp && out) {
        inp.addEventListener("input", (e) => {
          out.textContent = String(Number(e.target.value) || 0);
        });
      }
    });
    q(".js-pb-close").addEventListener("click", () => modal.remove());
    const collect = () => ({
      id: base.id,
      name: q(".js-pb-name").value.trim(),
      tagline: q(".js-pb-tagline").value.trim(),
      icon: q(".js-pb-icon").value.trim() || "🙂",
      voiceName: q(".js-pb-voice").value,
      faceStyle: q(".js-pb-face").value,
      ringColor: q(".js-pb-color").value,
      speechStyle: q(".js-pb-speech").value.trim(),
      characterPrompt: q(".js-pb-prompt").value.trim(),
      greeting: q(".js-pb-greet").value.trim(),
      expressiveness: Number(q(".js-pb-exp").value),
      humor: Number(q(".js-pb-humor").value),
      talkativeness: Number(q(".js-pb-talk").value),
      temperature: Number(q(".js-pb-temp").value)
    });
    q(".js-pb-preview").addEventListener("click", async () => {
      const p = collect();
      if (!p.greeting) return toast("Добавьте приветствие для прослушки", true);
      try {
        status.textContent = "Запрашиваю прослушивание…";
        const ctx = await refreshPersonaVoiceContext();
        if ((editorProvider && ctx.provider !== editorProvider) || !ctx.voices.some((v) => v.id === p.voiceName))
          throw new Error("Сервис ассистента изменился. Откройте редактор заново, чтобы выбрать его голос.");
        await reqJson("/api/plugins/action", "POST", { id: "live-personas", actionId: "preview", args: { voice: p.voiceName, text: p.greeting } });
        status.textContent = "Запрошено прослушивание: " + p.voiceName;
      } catch (err) { status.textContent = "Ошибка: " + err.message; }
    });
    q(".js-pb-save").addEventListener("click", async () => {
      const p = collect();
      if (!p.name) return toast("Укажите имя персонажа", true);
      if (!p.characterPrompt) p.characterPrompt = "Ты — " + p.name + ", живой собеседник.";
      if (!p.greeting) p.greeting = "Привет! Я " + p.name + ".";
      try {
        status.textContent = "Сохраняю…";
        if (editorProvider) {
          const ctx = await refreshPersonaVoiceContext();
          if (ctx.provider !== editorProvider || !ctx.voices.some((v) => v.id === p.voiceName))
            throw new Error("Сервис ассистента изменился. Откройте редактор заново, чтобы выбрать его голос.");
        }
        await reqJson("/api/plugins/action", "POST", { id: "live-personas", actionId: "save_persona", args: { persona: p } });
        modal.remove();
        toast("Персонаж «" + p.name + "» включён");
        if (onSaved) onSaved();
      } catch (err) { status.textContent = "Ошибка: " + err.message; }
    });
  }

  function sliderRow(cls, label, value) {
    const num = Number.isFinite(Number(value)) ? Math.max(0, Math.min(100, Number(value))) : 50;
    return `<div class="form-row"><label>${esc(label)} <output class="js-${cls}-out">${num}</output></label>
      <input type="range" class="js-${cls}" min="0" max="100" step="5" value="${num}" /></div>`;
  }

  function buildPersonaCard(pl) {
    const rt = pl.runtime || {};
    const s = pl.settings || {};
    const personas = Array.isArray(rt.personas) ? rt.personas : [];
    const voices = personaVoiceOptions(pl);
    const profile = personaVoiceContext.profile || {};
    const effectiveVoice = profile.active ? (profile.effectiveVoiceName || rt.activeVoice) : personaVoiceContext.voiceName;
    const activeId = rt.activePersona || s.activePersona || "alice_live";
    const card = document.createElement("div");
    card.className = "pl-card persona-studio" + (pl.enabled ? " enabled" : "");
    card.dataset.pluginId = pl.id;

    const chip = (p) => `
      <div class="persona-chip${p.id === activeId ? " active" : ""}" data-persona="${esc(p.id)}">
        <div class="persona-ico" style="box-shadow:0 0 0 2px ${esc(personaColor(p))} inset">${esc(p.icon || "🙂")}</div>
        <div class="persona-name">${esc(p.name)}${p.builtin ? "" : " · свой"}</div>
        <div class="persona-sub">${esc(p.tagline || p.speechStyle || "")}</div>
        <div class="persona-meta"><span>${esc(p.voiceName)}${personaVoiceContext.ready && effectivePersonaVoice(p.voiceName, pl, p.id) !== p.voiceName ? " → " + esc(effectivePersonaVoice(p.voiceName, pl, p.id)) : ""}</span> · <span>${esc(p.faceStyle)}</span></div>
        <div class="persona-actions">
          <button type="button" class="btn btn-xs js-p-select">Включить</button>
          <button type="button" class="btn btn-xs js-p-preview" title="Прослушать">🔊</button>
          <button type="button" class="btn btn-xs js-p-edit" title="${p.builtin ? "Клонировать" : "Изменить"}">✎</button>
          ${p.builtin ? "" : '<button type="button" class="btn btn-xs js-p-del" title="Удалить">🗑</button>'}
        </div>
      </div>`;

    card.innerHTML = `
      <div class="pl-card-head">
        <div class="pl-card-id">
          <div class="pl-ico"><img class="pl-ico-img" src="/sprites/plugin.svg" alt="" aria-hidden="true" /></div>
          <div>
            <div class="pl-name">${esc(pl.name)}</div>
            <div class="pl-meta">v${esc(pl.version)} · Живые персонажи · ${esc(voices.length)} голосов</div>
          </div>
        </div>
        <label class="pl-switch" title="Включить студию персонажей">
          <input type="checkbox" class="js-pers-toggle" ${pl.enabled ? "checked" : ""} />
          <span class="pl-slider"></span>
        </label>
      </div>
      <div class="persona-current" data-persona-state="${esc(JSON.stringify({
        id: activeId, enabled: pl.enabled, name: rt.activeName, voice: effectiveVoice, adapted: profile.voiceAdapted,
        wake: profile.effectiveWakeName, pause: rt.followUpSec,
        broMode: rt.broMode, toxicity: rt.toxicity, aggression: rt.aggression, rudeness: rt.rudeness, darkHumor: rt.darkHumor
      }))}">
        <span>Сейчас: <strong>${esc(rt.activeName || "Алиса")}</strong> · голос ${esc(effectiveVoice || "—")}${profile.voiceAdapted ? " (адаптирован)" : ""} · пауза ${esc(rt.followUpSec ?? 8)} с</span>
        <span class="pl-tag ${pl.enabled ? "ok" : ""}">${pl.enabled ? "Активна" : "Выключена"}</span>
      </div>
      <div class="persona-grid">${personas.map(chip).join("")}</div>
      <div class="btn-row persona-toolbar">
        <button type="button" class="btn btn-sm js-p-new">+ Создать своего</button>
        <button type="button" class="btn btn-sm js-p-reset">↺ Сбросить к встроенным</button>
        <span class="hint">Своих: ${personas.filter((p) => !p.builtin).length}/20</span>
      </div>
      <div class="persona-toggles">
        ${toggleRow("humanSpeech", "Живая речь", s.humanSpeech !== false)}
        ${toggleRow("affectiveDialog", "Эмоциональный диалог", s.affectiveDialog !== false)}
        ${toggleRow("sessionMemory", "Память беседы", s.sessionMemory !== false)}
        ${toggleRow("keepWakeWordOnSwitch", "Не менять слово активации", s.keepWakeWordOnSwitch !== false)}
        <div class="persona-pause">
          <span>Пауза после ответа</span>
          ${[0, 4, 8, 10, 18].map((n) => `<button type="button" class="seg js-p-followup${Number(rt.followUpSec ?? 8) === n ? " active" : ""}" data-sec="${n}">${n} с</button>`).join("")}
        </div>
      </div>
      <div class="pl-card-foot">
        <button type="button" class="btn btn-sm js-p-mem">Сбросить диалог</button>
        <span class="hint" style="margin:0;">Память: ${esc(rt.memoryCount || 0)} реплик</span>
      </div>`;

    if (personaVoiceContext.provider === "openai") {
      const affective = card.querySelector('[data-toggle="affectiveDialog"]');
      if (affective) { affective.disabled = true; affective.parentElement.title = "Эта настройка применяется только в Gemini"; }
    }

    const patch = async (settings, quiet) => {
      try {
        await reqJson("/api/plugins/settings", "POST", { id: "live-personas", settings });
        if (!quiet) toast("Настройки персонажей сохранены");
        await refresh();
      } catch (err) { toast(err.message, true); }
    };

    card.querySelectorAll("[data-toggle]").forEach((el) => {
      el.addEventListener("change", () => {
        patch({ [el.dataset.toggle]: el.checked }, false);
      });
    });

    card.querySelector(".js-pers-toggle")?.addEventListener("change", async (e) => {
      const next = Boolean(e.target.checked);
      try {
        await reqJson("/api/plugins/toggle", "POST", { id: "live-personas", enabled: next });
        toast(next ? "Студия персонажей включена" : "Студия выключена, голос и лицо сброшены");
        await refresh();
      } catch (err) { e.target.checked = !next; toast(err.message, true); }
    });

    card.querySelectorAll(".js-p-followup").forEach((btn) => {
      btn.addEventListener("click", () => patch({ followUpSec: Number(btn.dataset.sec) }));
    });

    card.querySelectorAll(".persona-chip").forEach((el) => {
      const id = el.dataset.persona;
      const p = personas.find((x) => x.id === id);
      el.querySelector(".js-p-select")?.addEventListener("click", async () => {
        try {
          await reqJson("/api/plugins/action", "POST", { id: "live-personas", actionId: "select", args: { persona: id, applyVisuals: true, greet: true } });
          toast("Включён персонаж: " + (p?.name || id));
          await refresh();
        } catch (err) { toast(err.message, true); }
      });
      el.querySelector(".js-p-preview")?.addEventListener("click", async () => {
        try {
          await refreshPersonaVoiceContext();
          const voice = effectivePersonaVoice(p?.voiceName, pl, p?.id);
          await reqJson("/api/plugins/action", "POST", { id: "live-personas", actionId: "preview", args: { voice, text: p?.greeting } });
          toast("Запрошено прослушивание: " + voice + (voice !== p?.voiceName ? " (вместо " + p?.voiceName + ")" : ""));
        } catch (err) { toast(err.message, true); }
      });
      el.querySelector(".js-p-edit")?.addEventListener("click", () => {
        const src = p ? { ...p } : null;
        if (src && src.builtin) { src.id = "custom_" + Date.now().toString(36); src.name = src.name + " (мой)"; src.builtin = false; }
        openPersonaBuilder(pl, src, voices, refresh);
      });
      el.querySelector(".js-p-del")?.addEventListener("click", async () => {
        if (!confirm("Удалить персонажа " + (p?.name || id) + "?")) return;
        try {
          await reqJson("/api/plugins/action", "POST", { id: "live-personas", actionId: "delete_persona", args: { id } });
          toast("Персонаж удалён");
          await refresh();
        } catch (err) { toast(err.message, true); }
      });
    });

    card.querySelector(".js-p-new")?.addEventListener("click", () => openPersonaBuilder(pl, null, voices, refresh));
    card.querySelector(".js-p-reset")?.addEventListener("click", async () => {
      if (!confirm("Удалить всех своих персонажей и вернуть встроенных?")) return;
      try {
        await reqJson("/api/plugins/action", "POST", { id: "live-personas", actionId: "reset", args: {} });
        toast("Вернул встроенных персонажей");
        await refresh();
      } catch (err) { toast(err.message, true); }
    });
    card.querySelector(".js-p-mem")?.addEventListener("click", async () => {
      try {
        await reqJson("/api/plugins/action", "POST", { id: "live-personas", actionId: "memory_clear", args: {} });
        toast("Память беседы очищена");
        await refresh();
      } catch (err) { toast(err.message, true); }
    });

    window.bindSettingSliders?.(card);
    return card;
  }

  function toggleRow(key, label, checked) {
    return `<label class="persona-toggle"><input type="checkbox" data-toggle="${key}" ${checked ? "checked" : ""} /><span>${label}</span></label>`;
  }

  function buildAlertsCard(pl) {
    const rt = pl.runtime || {};
    const s = rt.settings || pl.settings || {};
    const alarm = rt.alarm || {};
    const card = document.createElement("div");
    card.className = "pl-card alerts-card" + (alarm.active ? " alarm" : "") + (pl.enabled ? " enabled" : "");
    card.dataset.pluginId = pl.id;

    const num = (key, label, min, max, step) => `
      <div class="form-row"><label>${label}</label>
        <input type="number" data-alert-key="${key}" min="${min}" max="${max}" step="${step}" value="${esc(s[key] ?? "")}" /></div>`;
    const text = (key, label, ph) => `
      <div class="form-row"><label>${label}</label>
        <input type="text" data-alert-key="${key}" value="${esc(s[key] ?? "")}" placeholder="${esc(ph || "")}" /></div>`;
    const tog = (key, label) => `
      <label class="alerts-toggle"><input type="checkbox" data-alert-key="${key}" ${s[key] !== false ? "checked" : ""} /><span>${label}</span></label>`;

    card.innerHTML = `
      <div class="pl-card-head">
        <div class="pl-card-id">
          <div class="pl-ico"><img class="pl-ico-img" src="/sprites/plugin.svg" alt="" aria-hidden="true" /></div>
          <div>
            <div class="pl-name">${esc(pl.name)}</div>
            <div class="pl-meta">v${esc(pl.version)} · radar-map · open-meteo · МЧС RSS</div>
          </div>
        </div>
        <label class="pl-switch" title="Включить мониторинг">
          <input type="checkbox" class="js-alerts-toggle" ${pl.enabled ? "checked" : ""} />
          <span class="pl-slider"></span>
        </label>
      </div>
      <div class="alerts-status ${alarm.active ? "alarm" : "ok"}">
        <div class="alerts-status-title">${alarm.active ? esc(alarm.title || "ТРЕВОГА") : "Спокойно"}</div>
        <div class="alerts-status-sub">${alarm.active ? esc(alarm.detail || alarm.place || "") : "Активных угроз нет"}</div>
        <div class="alerts-status-meta">
          <span>радар: ${esc(rt.radarStatus || "—")}</span>
          <span>погода: ${esc(rt.weatherStatus || "—")}</span>
          <span>море: ${esc(rt.marineStatus || "—")}</span>
          <span>опрос: ${esc(rt.lastPollSec ?? "—")} с назад</span>
        </div>
      </div>
      <div class="alerts-grid">
        <div class="alerts-subcard">
          <h3>Что отслеживать</h3>
          ${tog("bpla", "БПЛА")}
          ${tog("rocket", "Ракеты")}
          ${tog("wind", "Сильный ветер")}
          ${tog("sea_storm", "Шторм на море")}
          ${tog("voice", "Голосовое оповещение")}
          ${tog("chime", "Сирена перед оповещением")}
          ${tog("led", "LED-анимации и индикация")}
          ${tog("announce_clear", "Озвучивать отбой")}
        </div>
        <div class="alerts-subcard">
          <h3>Где и как</h3>
          <div class="form-row"><label>Область</label>
            <select data-alert-key="scope">
              <option value="city" ${s.scope === "city" ? "selected" : ""}>Город</option>
              <option value="region" ${s.scope === "region" ? "selected" : ""}>Регион</option>
            </select>
          </div>
          ${text("city", "Город", "например, Воронеж")}
          ${text("region", "Регион", "Воронежская область")}
          <details class="adv-details" style="margin-top:8px;">
            <summary style="font-size:.86rem; cursor:pointer;">Пороги, RSS и webhook</summary>
            <div class="adv-details-body" style="padding-top:8px; display:grid; gap:8px;">
              ${num("pollSec", "Интервал опроса, сек", 20, 300, 5)}
              ${num("windThresholdMs", "Порог ветра, м/с", 3, 60, 1)}
              ${num("waveThresholdM", "Порог волны, м", 0.2, 15, 0.1)}
              ${num("repeatMin", "Повтор оповещения, мин", 1, 60, 1)}
              ${num("radiusKm", "Радиус поиска города, км", 5, 500, 5)}
              ${text("mchsRssUrl", "RSS МЧС (необязательно)", "https://.../rss")}
              <div class="form-row"><label>Токен webhook</label>
                <input type="password" data-alert-key="webhookToken" value="" placeholder="${s.webhookToken ? "токен задан (скрыт)" : "не задан"}" /></div>
              <div class="hint">Webhook: <code>${esc(location.origin)}/api/plugins/alerts/webhook</code> · JSON <code>{"type":"bpla","text":"...","place":"...","token":"..."}</code>${rt.webhook ? "" : " · маршрут не зарегистрирован"}${s.webhookToken ? "" : " · <strong>задайте токен</strong>: без него webhook отключён"}</div>
            </div>
          </details>
        </div>
      </div>
      <div class="btn-row alerts-actions">
        <button type="button" class="btn btn-sm btn-accent js-alerts-save">Сохранить</button>
        <button type="button" class="btn btn-sm js-alerts-act" data-act="check">Проверить сейчас</button>
        <button type="button" class="btn btn-sm js-alerts-act" data-act="ack">Подтвердить</button>
        <button type="button" class="btn btn-sm js-alerts-act" data-act="reset">Сбросить</button>
      </div>
      <details class="adv-details" style="margin-top:8px;">
        <summary style="font-size:.86rem; cursor:pointer;">Тестовые тревоги</summary>
        <div class="btn-row alerts-actions" style="margin-top:8px;">
          <button type="button" class="btn btn-sm js-alerts-act" data-act="test_bpla">Тест БПЛА</button>
          <button type="button" class="btn btn-sm js-alerts-act" data-act="test_rocket">Тест ракеты</button>
          <button type="button" class="btn btn-sm js-alerts-act" data-act="test_wind">Тест ветра</button>
          <button type="button" class="btn btn-sm js-alerts-act" data-act="test_storm">Тест шторма</button>
        </div>
      </details>`;

    card.querySelector(".js-alerts-toggle")?.addEventListener("change", async (e) => {
      const next = Boolean(e.target.checked);
      try {
        await reqJson("/api/plugins/toggle", "POST", { id: "alerts", enabled: next });
        toast(next ? "Мониторинг тревог включён" : "Мониторинг выключен");
        await refresh();
      } catch (err) { e.target.checked = !next; toast(err.message, true); }
    });

    card.querySelector(".js-alerts-save")?.addEventListener("click", async () => {
      const out = {};
      card.querySelectorAll("[data-alert-key]").forEach((el) => {
        const k = el.dataset.alertKey;
        if (k === "webhookToken" && (!el.value || el.value === "••••")) return;
        if (el.type === "checkbox") out[k] = el.checked;
        else if (el.type === "number") out[k] = Number(el.value || 0);
        else out[k] = el.value;
      });
      try {
        await reqJson("/api/plugins/settings", "POST", { id: "alerts", settings: out });
        toast("Настройки оповещений сохранены");
        await refresh();
      } catch (err) { toast(err.message, true); }
    });

    card.querySelectorAll(".js-alerts-act").forEach((btn) => {
      btn.addEventListener("click", async () => {
        btn.disabled = true;
        try {
          const res = await reqJson("/api/plugins/action", "POST", { id: "alerts", actionId: btn.dataset.act, args: {} });
          if (btn.dataset.act === "check") toast(res.polling ? "Проверяю источники…" : "Готово");
          else if (btn.dataset.act === "ack") toast("Повторы приглушены");
          else if (btn.dataset.act === "reset") toast("Тревога сброшена");
          else toast("Тест: " + btn.textContent);
          await refresh();
        } catch (err) { toast(err.message, true); }
        finally { btn.disabled = false; }
      });
    });

    return card;
  }

  function spRoleLabel(role) {
    if (role === "master") return "Ведущая";
    if (role === "slave") return "Ведомая";
    if (role === "auto") return "Авто";
    return "Ожидание";
  }

  function spChannelLabel(ch) {
    if (ch === "left") return "Левый (L)";
    if (ch === "right") return "Правый (R)";
    if (ch === "stereo") return "Стерео";
    return "—";
  }

  function syncStereoPairCard(card, pl) {
    const rt = pl.runtime || {};
    const s = pl.settings || {};
    const state = pl.enabled ? (rt.state || "searching") : "off";
    card.classList.toggle("enabled", Boolean(pl.enabled));
    card.classList.toggle("connected", state === "connected");
    card.classList.toggle("error", state === "error");

    const sw = card.querySelector(".js-sp-toggle");
    if (sw) sw.checked = Boolean(pl.enabled);

    const statusBox = card.querySelector(".js-sp-status");
    const titleEl = card.querySelector(".js-sp-status-title");
    const subEl = card.querySelector(".js-sp-status-sub");
    if (statusBox) {
      statusBox.className = "sp-status js-sp-status " + (
        state === "connected" ? "ok" : (state === "error" ? "err" : (pl.enabled ? "searching" : "off"))
      );
    }
    const editionLabel = (typeof window !== "undefined" && window.__OPENSTATION_EDITION__) || "OpenStation Max";
    if (titleEl && subEl) {
      if (!pl.enabled) {
        titleEl.textContent = "Выключена";
        subEl.textContent = `Включите переключатель на обеих колонках ${editionLabel} — они найдут друг друга и подключатся сами.`;
      } else if (state === "connected") {
        const peerLabel = [rt.peerName || editionLabel, rt.peerIp].filter(Boolean).join(" · ");
        titleEl.textContent = "Подключено: " + peerLabel;
        subEl.textContent = `${spRoleLabel(rt.effectiveRole)} · ${spChannelLabel(rt.effectiveChannel)}` +
          (rt.peerVersion ? ` · v${rt.peerVersion}` : "") +
          (Number(rt.rttMs) >= 0 ? ` · задержка сети ${rt.rttMs} мс` : "");
      } else if (state === "connecting") {
        titleEl.textContent = "Подключение к второй станции…";
        subEl.textContent = rt.peerIp ? `Рукопожатие с ${rt.peerIp}` : "Согласование ролей и каналов…";
      } else if (state === "error") {
        titleEl.textContent = "Ошибка стереопары";
        subEl.textContent = rt.error || "Не удалось подключиться к второй станции.";
      } else {
        titleEl.textContent = "Поиск станций в локальной сети…";
        subEl.textContent = rt.configuredPeerIp
          ? `Ждём ответа от ${rt.configuredPeerIp}. Убедитесь, что «Стереопара» включена на второй колонке.`
          : `Убедитесь, что «Стереопара» включена на второй колонке ${editionLabel} в той же Wi-Fi сети.`;
      }
    }

    const setTxt = (cls, val) => { const el = card.querySelector(cls); if (el) el.textContent = val; };
    setTxt(".js-sp-role", spRoleLabel(rt.effectiveRole || "off"));
    setTxt(".js-sp-ch", spChannelLabel(rt.effectiveChannel || s.channel || "left"));
    setTxt(".js-sp-tx", String(rt.txPackets ?? 0));
    setTxt(".js-sp-rx", String(rt.rxPackets ?? 0));
    setTxt(".js-sp-drop", String(rt.rxDropped ?? 0));
    setTxt(".js-sp-rtt", Number(rt.rttMs) >= 0 ? `${rt.rttMs} мс` : "—");
    let audioStatus = "";
    if (state === "connected" && rt.effectiveRole === "master") {
      if (rt.captureMode === "loopback_all") {
        audioStatus = rt.hasOutputSignal === false ? "Ждём звук плеера" : "Звук станции";
        if (rt.captureRate) audioStatus += ` · ${rt.captureRate / 1000} кГц`;
        if (rt.hasOutputSignal && !rt.hwSplitActive && rt.effectiveChannel !== "stereo")
          audioStatus += " · На ведущей звучат оба канала";
      } else {
        audioStatus = "Только звук службы. Сигнал плеера недоступен";
      }
    } else if (state === "connected" && rt.effectiveRole === "slave" && typeof rt.receivingAudio === "boolean") {
      audioStatus = rt.receivingAudio ? "Получаем звук" : "Ждём звук от ведущей";
    }
    setTxt(".js-sp-local", (audioStatus ? audioStatus + " · " : "") +
      (rt.localIp ? `${rt.localIp} · UDP :${rt.port || 10710}` : `UDP :${rt.port || 10710}`));

    const peersWrap = card.querySelector(".js-sp-peers");
    if (peersWrap) {
      const peers = Array.isArray(rt.discoveredPeers) ? rt.discoveredPeers : [];
      if (!peers.length) {
        peersWrap.innerHTML = `<div class="hint" style="margin:0;">${pl.enabled ? "Пока другие станции с включённой стереопарой не ответили." : "Включите модуль, чтобы начать автопоиск."}</div>`;
      } else {
        peersWrap.innerHTML = peers.map((p) => `
          <div class="sp-peer-row${p.connected ? " connected" : ""}">
            <div class="sp-peer-info">
              <strong>${esc(p.name || editionLabel)}</strong>
              <span>${esc(p.ip)}${p.version ? " · v" + esc(p.version) : ""} · ${esc(spRoleLabel(p.effectiveRole || p.role))}${Number(p.rttMs) >= 0 ? " · " + esc(p.rttMs) + " мс" : ""}</span>
            </div>
            ${p.connected
              ? '<span class="pl-tag ok">Подключено</span>'
              : `<button type="button" class="btn btn-sm btn-accent js-sp-connect" data-ip="${esc(p.ip)}" ${pl.enabled ? "" : "disabled"}>Подключить</button>`}
          </div>`).join("");
        peersWrap.querySelectorAll(".js-sp-connect").forEach((btn) => {
          btn.addEventListener("click", async () => {
            btn.disabled = true;
            try {
              const res = await reqJson("/api/plugins/action", "POST", {
                id: "stereo_pair", actionId: "auto_connect", args: { peerIp: btn.dataset.ip || "" }
              });
              toast(res.message || "Подключение запущено");
              await refresh();
            } catch (err) { toast(err.message, true); }
            finally { btn.disabled = false; }
          });
        });
      }
    }

    card.querySelectorAll("[data-sp-key]").forEach((el) => {
      if (document.activeElement === el) return;
      const k = el.dataset.spKey;
      const raw = (k in s) ? s[k] : (k === "role" ? "auto" : k === "channel" ? "left" : k === "delayMs" ? 0 : k === "port" ? 10710 : k === "syncVolume" ? true : "");
      if (el.type === "checkbox") el.checked = Boolean(raw);
      else el.value = String(raw ?? "");
      if (k === "role" && el.value !== "master" && el.value !== "slave") el.value = "auto";
      if (k === "delayMs") {
        const out = card.querySelector(".js-sp-delay-out");
        if (out) out.textContent = `${Math.round(Number(el.value || 0))} мс`;
      }
    });

    card.querySelectorAll(".js-sp-act").forEach((btn) => {
      btn.disabled = !pl.enabled;
    });
  }

  function buildStereoPairCard(pl) {
    const s = pl.settings || {};
    const card = document.createElement("div");
    card.className = "pl-card stereo-pair-card" + (pl.enabled ? " enabled" : "");
    card.dataset.pluginId = pl.id;

    card.innerHTML = `
      <div class="pl-card-head">
        <div class="pl-card-id">
          <div class="pl-ico"><img class="pl-ico-img" src="${esc(safeIcon(pl.icon, "/sprites/dsp.svg"))}" alt="" aria-hidden="true" /></div>
          <div>
            <div class="pl-name">${esc(pl.name || "Стереопара")}</div>
            <div class="pl-meta">v${esc(pl.version || "2.0.0")} · Автопоиск в LAN · <span class="js-sp-local">UDP :10710</span></div>
          </div>
        </div>
        <label class="pl-switch" title="Включить автопоиск и стереопару">
          <input type="checkbox" class="js-sp-toggle" ${pl.enabled ? "checked" : ""} />
          <span class="pl-slider"></span>
        </label>
      </div>
      <div class="sp-status js-sp-status off">
        <div class="alerts-status-title js-sp-status-title">Выключена</div>
        <div class="alerts-status-sub js-sp-status-sub"></div>
      </div>
      <div class="dsp-f64-meters advanced-only">
        <div class="dsp-meter-pill"><span>Роль сейчас</span><strong class="js-sp-role">—</strong></div>
        <div class="dsp-meter-pill"><span>Канал</span><strong class="js-sp-ch">—</strong></div>
        <div class="dsp-meter-pill"><span>RTT сети</span><strong class="js-sp-rtt">—</strong></div>
        <div class="dsp-meter-pill"><span>TX пакеты</span><strong class="js-sp-tx">0</strong></div>
        <div class="dsp-meter-pill"><span>RX пакеты</span><strong class="js-sp-rx">0</strong></div>
        <div class="dsp-meter-pill"><span>Потери</span><strong class="js-sp-drop">0</strong></div>
      </div>
      <div class="btn-row sp-actions">
        <button type="button" class="btn btn-sm btn-accent js-sp-act" data-act="scan">Найти станции</button>
        <button type="button" class="btn btn-sm js-sp-act" data-act="auto_connect">Автоподключение</button>
        <button type="button" class="btn btn-sm js-sp-act" data-act="swap_channels">Поменять L/R</button>
        <button type="button" class="btn btn-sm js-sp-act" data-act="test_left">Тест L</button>
        <button type="button" class="btn btn-sm js-sp-act" data-act="test_right">Тест R</button>
        <button type="button" class="btn btn-sm js-sp-act" data-act="disconnect">Отключить</button>
      </div>
      <div class="alerts-grid">
        <div class="alerts-subcard">
          <h3>Найденные станции в сети</h3>
          <div class="sp-peers js-sp-peers"></div>
        </div>
        <div class="alerts-subcard">
          <h3>Настройки</h3>
          <div class="form-row"><label>Роль станции</label>
            <select data-sp-key="role">
              <option value="auto">Авто (рекомендуется)</option>
              <option value="master">Ведущая (отправляет канал)</option>
              <option value="slave">Ведомая (принимает канал)</option>
            </select>
          </div>
          <div class="form-row"><label>Канал ведущей станции</label>
            <select data-sp-key="channel">
              <option value="left">Левый (L)</option>
              <option value="right">Правый (R)</option>
              <option value="stereo">Стерео-дубль (оба)</option>
            </select>
          </div>
          <label class="alerts-toggle"><input type="checkbox" data-sp-key="syncVolume" ${s.syncVolume !== false ? "checked" : ""} /><span>Синхронизировать громкость с ведущей</span></label>
          <details class="adv-details" style="margin-top:8px;">
            <summary style="font-size:.86rem; cursor:pointer;">Ручной IP, порт и задержка</summary>
            <div class="adv-details-body" style="padding-top:8px; display:grid; gap:8px;">
              <div class="form-row"><label>Задержка ведомой <output class="js-sp-delay-out">${Math.round(Number(s.delayMs || 0))} мс</output></label>
                <input type="range" data-sp-key="delayMs" min="0" max="120" step="5" value="${esc(s.delayMs ?? 0)}" />
              </div>
              <div class="form-row"><label>IP второй станции (пусто = автопоиск)</label>
                <input type="text" data-sp-key="peerIp" value="${esc(s.peerIp || "")}" placeholder="Автопоиск в Wi-Fi" />
              </div>
              <div class="form-row"><label>UDP-порт звука</label>
                <input type="number" data-sp-key="port" min="1024" max="65534" step="1" value="${esc(s.port ?? 10710)}" />
              </div>
            </div>
          </details>
          <div class="btn-row" style="margin-top:8px;">
            <button type="button" class="btn btn-sm btn-accent js-sp-save">Сохранить</button>
          </div>
        </div>
      </div>`;

    syncStereoPairCard(card, pl);

    card.querySelector(".js-sp-toggle")?.addEventListener("change", async (e) => {
      const next = Boolean(e.target.checked);
      e.target.disabled = true;
      try {
        await reqJson("/api/plugins/toggle", "POST", { id: "stereo_pair", enabled: next });
        toast(next ? "Стереопара включена — ищу вторую станцию…" : "Стереопара выключена");
        await refresh();
      } catch (err) {
        e.target.checked = !next;
        toast(err.message, true);
      } finally { e.target.disabled = false; }
    });

    window.bindSettingSliders?.(card);
    card.querySelector('input[type="range"][data-sp-key="delayMs"]')?.addEventListener("input", (e) => {
      const out = card.querySelector(".js-sp-delay-out");
      if (out) out.textContent = `${Math.round(Number(e.target.value || 0))} мс`;
    });

    card.querySelector(".js-sp-save")?.addEventListener("click", async () => {
      const out = {};
      card.querySelectorAll("[data-sp-key]").forEach((el) => {
        const k = el.dataset.spKey;
        if (el.type === "checkbox") out[k] = el.checked;
        else if (el.type === "number" || el.type === "range") out[k] = Math.round(Number(el.value || 0));
        else out[k] = String(el.value || "").trim();
      });
      try {
        await reqJson("/api/plugins/settings", "POST", { id: "stereo_pair", settings: out });
        toast("Настройки стереопары сохранены");
        await refresh();
      } catch (err) { toast(err.message, true); }
    });

    card.querySelectorAll(".js-sp-act").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const actionId = btn.dataset.act;
        btn.disabled = true;
        try {
          const res = await reqJson("/api/plugins/action", "POST", { id: "stereo_pair", actionId, args: {} });
          toast(res.message || "Готово");
          await refresh();
        } catch (err) { toast(err.message, true); }
        finally { btn.disabled = false; }
      });
    });

    return card;
  }

  function buildAccessibilityCard(pl) {
    const card = document.createElement("section");
    card.className = "pl-card" + (pl.enabled ? " enabled" : "");
    card.dataset.pluginId = pl.id;
    card.setAttribute("aria-label", pl.name || "Спецвозможности (экранный диктор)");

    card.innerHTML = `
      <div class="pl-card-head">
        <div class="pl-card-id">
          <div class="pl-ico"><img class="pl-ico-img" src="${esc(safeIcon(pl.icon, "/sprites/shield.svg"))}" alt="" aria-hidden="true" /></div>
          <div>
            <h3 class="pl-name" style="margin:0;">${esc(pl.name || "Спецвозможности (экранный диктор)")}</h3>
            <div class="pl-meta">v${esc(pl.version || "1.0.0")} · Доступность · TalkBack / FocusReader</div>
          </div>
        </div>
        <label class="pl-switch" for="plA11yEnabledToggle" title="Включить или выключить автовосстановление экранного диктора">
          <input type="checkbox" id="plA11yEnabledToggle" class="js-a11y-toggle" aria-label="Удерживать выбранные службы спецвозможностей активными" ${pl.enabled ? "checked" : ""} />
          <span class="pl-slider" aria-hidden="true"></span>
        </label>
      </div>
      <p class="hint" id="plA11yHint" style="margin:8px 0;">Пакет платформы Яндекса остаётся включённым, но может сбрасывать список служб спецвозможностей. Включите плагин и выберите диктор — он будет восстанавливаться автоматически после перезагрузки и при сбросе в фоне без компьютера.</p>
      <div class="status-banner js-a11y-status" role="status" aria-live="polite">Загрузка списка служб…</div>
      <fieldset style="border:1px solid rgba(148,163,184,.25); border-radius:12px; padding:10px 12px; margin:10px 0;">
        <legend style="font-size:.86rem; font-weight:600; padding:0 6px;">Установленные службы AccessibilityService</legend>
        <div class="stack js-a11y-list" style="gap:8px;"></div>
      </fieldset>
      <details class="adv-details" style="margin:8px 0;">
        <summary style="font-size:.86rem; cursor:pointer;">Добавить службу вручную (package/service)</summary>
        <div class="form-row" style="margin-top:8px;">
          <div class="input-send-row">
            <input type="text" id="plA11yManual" class="js-a11y-manual" placeholder="ru.local.maxguide/ru.local.maxguide.FocusReader" autocomplete="off" spellcheck="false" />
            <button type="button" class="btn btn-sm js-a11y-add">Добавить</button>
          </div>
        </div>
      </details>
      <div class="btn-row">
        <button type="button" class="btn btn-sm btn-accent js-a11y-save">Сохранить и применить</button>
        <button type="button" class="btn btn-sm js-a11y-refresh">Обновить список</button>
        <button type="button" class="btn btn-sm btn-danger js-a11y-disable">Отключить диктор и автовосстановление</button>
      </div>
      <p class="hint" style="margin:8px 0 0;">При включённой службе спецвозможностей главное меню OpenStation остаётся доступным для пульта и озвучивания даже без подключённого HDMI-телевизора. Быстрый выбор: <code>ru.local.maxguide/ru.local.maxguide.FocusReader</code> или <code>com.google.android.marvin.talkback/com.google.android.marvin.talkback.TalkBackService</code>.</p>
    `;

    const toggleEl = card.querySelector(".js-a11y-toggle");
    const statusEl = card.querySelector(".js-a11y-status");
    const listEl = card.querySelector(".js-a11y-list");
    const manualInp = card.querySelector(".js-a11y-manual");
    let customComponents = [];
    let lastData = null;

    const renderList = (data) => {
      if (!listEl) return;
      const installed = Array.isArray(data?.installed) ? data.installed : [];
      const configured = Array.isArray(data?.services) ? data.services : [];
      const active = Array.isArray(data?.activeServices) ? data.activeServices : [];
      const activeSet = new Set(active);
      const cfgSet = new Set(configured);
      const byComp = new Map();
      installed.forEach((item) => byComp.set(item.component, item));
      [...configured, ...customComponents].forEach((comp) => {
        if (comp && !byComp.has(comp)) {
          byComp.set(comp, { component: comp, label: comp, enabled: activeSet.has(comp), configured: cfgSet.has(comp), missing: true });
        }
      });
      listEl.replaceChildren();
      if (!byComp.size) {
        const p = document.createElement("p");
        p.className = "hint";
        p.textContent = "Службы AccessibilityService не найдены. Установите TalkBack или диктор и нажмите «Обновить список», либо добавьте компонент вручную.";
        listEl.appendChild(p);
        return;
      }
      byComp.forEach((item) => {
        const row = document.createElement("div");
        row.className = "form-row toggle-row";
        row.style.margin = "0";
        const id = "pl_a11y_" + item.component.replace(/[^a-zA-Z0-9_]/g, "_");
        const lbl = document.createElement("label");
        lbl.htmlFor = id;
        const title = item.label && item.label !== item.component ? `${item.label} (${item.component})` : item.component;
        const badges = [];
        if (item.enabled || activeSet.has(item.component)) badges.push("активна");
        if (item.missing) badges.push("не найдена среди установленных");
        lbl.textContent = badges.length ? `${title} — ${badges.join(", ")}` : title;
        const cb = document.createElement("input");
        cb.type = "checkbox";
        cb.id = id;
        cb.dataset.a11yComponent = item.component;
        cb.checked = cfgSet.has(item.component) || customComponents.includes(item.component);
        row.append(lbl, cb);
        listEl.appendChild(row);
      });
    };

    const applyState = (data) => {
      lastData = data;
      const keep = Boolean(data?.keepEnabled);
      if (toggleEl) toggleEl.checked = keep;
      card.classList.toggle("enabled", keep);
      const active = Array.isArray(data?.activeServices) ? data.activeServices : [];
      const parts = [
        keep ? "Автовосстановление: включено" : "Автовосстановление: выключено",
        `accessibility_enabled=${data?.accessibilityEnabled ? "1" : "0"}`,
        active.length ? `Активны: ${active.join(", ")}` : "Активных служб нет"
      ];
      if ((data?.restoreCount || 0) > 0) parts.push(`Восстановлений: ${data.restoreCount}`);
      if (data?.lastError) parts.push(`Ошибка: ${data.lastError}`);
      if (statusEl) statusEl.textContent = parts.join(" · ");
      renderList(data);
    };

    const collectSelected = () => {
      const selected = [];
      listEl?.querySelectorAll('input[type="checkbox"][data-a11y-component]').forEach((cb) => {
        if (cb.checked) selected.push(cb.dataset.a11yComponent);
      });
      return selected;
    };

    const loadStatus = async () => {
      try {
        const data = await reqJson("/api/system/accessibility");
        applyState(data);
      } catch (err) {
        if (statusEl) statusEl.textContent = "Не удалось загрузить службы: " + err.message;
      }
    };

    toggleEl?.addEventListener("change", async (e) => {
      const next = Boolean(e.target.checked);
      e.target.disabled = true;
      try {
        const data = await reqJson("/api/system/accessibility", "POST", {
          keepEnabled: next,
          services: collectSelected(),
          mergeCurrent: next,
          applyNow: next
        });
        applyState(data);
        toast(next ? "Автовосстановление диктора включено" : "Автовосстановление приостановлено");
      } catch (err) {
        e.target.checked = !next;
        toast(err.message, true);
      } finally {
        e.target.disabled = false;
      }
    });

    card.querySelector(".js-a11y-refresh")?.addEventListener("click", async () => {
      await loadStatus();
      setTimeout(loadStatus, 1100);
    });

    card.querySelector(".js-a11y-add")?.addEventListener("click", () => {
      const raw = (manualInp?.value || "").trim();
      if (!/^[A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)+\/[A-Za-z0-9_.$]+$/.test(raw)) {
        toast("Укажите компонент в формате package/service", true);
        manualInp?.focus();
        return;
      }
      const prev = collectSelected();
      if (!customComponents.includes(raw)) customComponents.push(raw);
      manualInp.value = "";
      renderList({
        installed: lastData?.installed || [],
        services: [...new Set([...prev, raw])],
        activeServices: lastData?.activeServices || []
      });
      toast("Компонент добавлен — нажмите «Сохранить и применить»");
    });

    card.querySelector(".js-a11y-save")?.addEventListener("click", async () => {
      const services = collectSelected();
      const keepEnabled = Boolean(toggleEl?.checked);
      try {
        const data = await reqJson("/api/system/accessibility", "POST", {
          keepEnabled,
          services,
          mergeCurrent: keepEnabled,
          applyNow: keepEnabled
        });
        customComponents = [];
        applyState(data);
        toast(keepEnabled ? "Настройки диктора сохранены и применены" : "Настройки диктора сохранены");
      } catch (err) { toast(err.message, true); }
    });

    card.querySelector(".js-a11y-disable")?.addEventListener("click", async () => {
      try {
        const data = await reqJson("/api/system/accessibility", "POST", { disableNow: true });
        customComponents = [];
        applyState(data);
        toast("Автовосстановление и выбранные службы отключены");
      } catch (err) { toast(err.message, true); }
    });

    if (pl.runtime && typeof pl.runtime === "object") applyState(pl.runtime);
    loadStatus();
    return card;
  }

  function buildNavidromeCard(pl) {
    const card = document.createElement("div");
    card.className = "card pl-card pl-custom-card";
    card.dataset.pluginId = pl.id;
    const rt = pl.runtime || {};
    const st = pl.settings || {};
    card.innerHTML = `
      <div class="card-head" style="display:flex;justify-content:space-between;align-items:center;gap:10px;">
        <div>
          <h3 style="margin:0;">${esc(pl.name || "Navidrome (Subsonic)")}</h3>
          <span class="hint">Версия ${esc(pl.version || "1.0.0")} · Личная медиатека FLAC/MP3/Opus</span>
        </div>
        <label class="pl-switch" title="Включить или выключить Navidrome">
          <input type="checkbox" class="js-nd-toggle" ${pl.enabled ? "checked" : ""} />
          <span class="pl-slider"></span>
        </label>
      </div>
      <div class="status-banner js-nd-status" role="status" style="margin:8px 0;">${rt.connected ? "Подключено " + esc(rt.serverVersion || "") : (rt.configured ? "Настроен · нажмите «Проверить»" : "Не настроен")}</div>
      <div class="stack" style="gap:8px;">
        <input type="text" class="js-nd-url" placeholder="http://192.168.1.50:4533" value="${esc(st.server_url || "")}" autocomplete="off" />
        <div style="display:grid;grid-template-columns:1fr 1fr;gap:8px;">
          <input type="text" class="js-nd-user" placeholder="Логин" value="${esc(st.username || "")}" autocomplete="off" />
          <input type="password" class="js-nd-pass" placeholder="Пароль (оставьте пустым, если сохранён)" autocomplete="new-password" />
        </div>
        <div class="btn-row" style="gap:6px;flex-wrap:wrap;">
          <button type="button" class="btn btn-sm btn-accent js-nd-save">Сохранить</button>
          <button type="button" class="btn btn-sm js-nd-ping">Проверить</button>
          <button type="button" class="btn btn-sm js-nd-wave">Случайный микс</button>
          <button type="button" class="btn btn-sm js-nd-starred">Избранное</button>
          <button type="button" class="btn btn-sm js-nd-playlists">Плейлисты</button>
        </div>
        <div style="display:flex;gap:6px;">
          <input type="text" class="js-nd-q" placeholder="Поиск треков или альбомов…" style="flex:1;" />
          <button type="button" class="btn btn-sm js-nd-search">Найти</button>
        </div>
        <div class="stack js-nd-results" style="gap:6px;max-height:220px;overflow:auto;"></div>
      </div>
    `;
    const statusEl = card.querySelector(".js-nd-status");
    const resEl = card.querySelector(".js-nd-results");
    const showSongs = (songs) => {
      resEl.replaceChildren();
      if (!Array.isArray(songs) || !songs.length) {
        resEl.textContent = "Пусто.";
        return;
      }
      songs.forEach((s, idx) => {
        const row = document.createElement("button");
        row.type = "button";
        row.className = "btn btn-sm";
        row.style.cssText = "justify-content:space-between;text-align:left;";
        const left = document.createElement("span");
        left.textContent = `${s.title || "Трек"} — ${s.artist || ""}`;
        const right = document.createElement("span");
        right.className = "hint";
        right.style.margin = "0";
        right.textContent = s.badge || "▶";
        row.append(left, right);
        row.addEventListener("click", async () => {
          try {
            await reqJson("/api/plugins/action", "POST", {
              id: "navidrome", actionId: "play_queue", args: { tracks: songs, index: idx }
            });
            toast("Запущен Navidrome: " + (s.title || "трек"));
          } catch (e) { toast(e.message, true); }
        });
        resEl.appendChild(row);
      });
    };
    card.querySelector(".js-nd-toggle")?.addEventListener("change", async (e) => {
      try {
        await reqJson("/api/plugins/toggle", "POST", { id: "navidrome", enabled: e.target.checked });
        toast(e.target.checked ? "Navidrome включён" : "Navidrome выключен");
        await refresh();
      } catch (err) { e.target.checked = !e.target.checked; toast(err.message, true); }
    });
    card.querySelector(".js-nd-save")?.addEventListener("click", async () => {
      const settings = {
        server_url: card.querySelector(".js-nd-url").value.trim(),
        username: card.querySelector(".js-nd-user").value.trim(),
      };
      const pw = card.querySelector(".js-nd-pass").value;
      if (pw) settings.password = pw;
      try {
        await reqJson("/api/plugins/settings", "POST", { id: "navidrome", settings });
        card.querySelector(".js-nd-pass").value = "";
        toast("Настройки Navidrome сохранены");
        await refresh();
      } catch (err) { toast(err.message, true); }
    });
    card.querySelector(".js-nd-ping")?.addEventListener("click", async () => {
      try {
        const r = await reqJson("/api/plugins/action", "POST", { id: "navidrome", actionId: "ping", args: {} });
        statusEl.textContent = r.message || (r.ok ? "Подключено" : r.error || "Ошибка");
        toast(statusEl.textContent, !r.ok);
      } catch (err) { statusEl.textContent = err.message; toast(err.message, true); }
    });
    card.querySelector(".js-nd-wave")?.addEventListener("click", async () => {
      try {
        const r = await reqJson("/api/plugins/action", "POST", { id: "navidrome", actionId: "play_wave", args: {} });
        toast(r.ok ? `Случайный микс (${r.count || 0})` : (r.error || "Ошибка"), !r.ok);
      } catch (err) { toast(err.message, true); }
    });
    card.querySelector(".js-nd-starred")?.addEventListener("click", async () => {
      try {
        const r = await reqJson("/api/plugins/action", "POST", { id: "navidrome", actionId: "starred", args: {} });
        showSongs(r.songs || []);
      } catch (err) { toast(err.message, true); }
    });
    card.querySelector(".js-nd-playlists")?.addEventListener("click", async () => {
      try {
        const r = await reqJson("/api/plugins/action", "POST", { id: "navidrome", actionId: "playlists", args: {} });
        resEl.replaceChildren();
        (r.playlists || []).forEach((p) => {
          const b = document.createElement("button");
          b.type = "button";
          b.className = "btn btn-sm";
          b.textContent = `${p.name} (${p.songCount || 0})`;
          b.addEventListener("click", async () => {
            const tr = await reqJson("/api/plugins/action", "POST", { id: "navidrome", actionId: "playlist_tracks", args: { id: p.id } });
            showSongs(tr.songs || []);
          });
          resEl.appendChild(b);
        });
      } catch (err) { toast(err.message, true); }
    });
    card.querySelector(".js-nd-search")?.addEventListener("click", async () => {
      const q = card.querySelector(".js-nd-q").value.trim();
      if (!q) return;
      try {
        const r = await reqJson("/api/plugins/action", "POST", { id: "navidrome", actionId: "search", args: { query: q } });
        showSongs(r.songs || []);
      } catch (err) { toast(err.message, true); }
    });
    return card;
  }

  function buildOpenClawCard(pl) {
    const card = document.createElement("div");
    card.className = "card pl-card pl-custom-card";
    card.dataset.pluginId = pl.id;
    const rt = pl.runtime || {};
    const st = pl.settings || {};
    const labels = {
      connected: "Подключено как нода",
      connecting: "Подключение…",
      awaiting_approval: "Ожидает подтверждения на шлюзе (openclaw devices approve)",
      error: "Ошибка соединения",
      disconnected: "Отключено"
    };
    card.innerHTML = `
      <div class="card-head" style="display:flex;justify-content:space-between;align-items:center;gap:10px;">
        <div>
          <h3 style="margin:0;">${esc(pl.name || "OpenClaw Node")}</h3>
          <span class="hint">Версия ${esc(pl.version || "1.0.0")} · WebSocket нода (role: node)</span>
        </div>
        <label class="pl-switch" title="Включить или выключить OpenClaw Node">
          <input type="checkbox" class="js-oc-toggle" ${pl.enabled ? "checked" : ""} />
          <span class="pl-slider"></span>
        </label>
      </div>
      <div class="status-banner js-oc-status" role="status" style="margin:8px 0;">${esc(labels[rt.state] || rt.state || "Отключено")}${rt.lastError ? " · " + esc(rt.lastError) : ""}</div>
      <div class="stack" style="gap:8px;">
        <input type="text" class="js-oc-url" aria-label="Адрес шлюза" placeholder="ws://192.168.1.20:18789" value="${esc(st.gateway_url || "")}" autocomplete="off" />
        <div class="pl-node-fields">
          <input type="text" class="js-oc-name" aria-label="Имя станции в OpenClaw" placeholder="${esc((typeof window !== "undefined" && window.__OPENSTATION_EDITION__) || "OpenStation Max")}" value="${esc(st.node_name || (typeof window !== "undefined" && window.__OPENSTATION_EDITION__) || "OpenStation Max")}" />
          <input type="password" class="js-oc-tok" aria-label="Токен доступа" placeholder="Токен (по желанию)" autocomplete="new-password" />
        </div>
        <div class="hint" style="margin:0;">Device ID: <code>${esc(rt.deviceId || "создастся при подключении")}</code>${rt.nodeId ? " · Node: <code>" + esc(rt.nodeId) + "</code>" : ""}</div>
        <div style="display:flex;gap:12px;flex-wrap:wrap;font-size:.85rem;">
          <label><input type="checkbox" class="js-oc-speak" ${st.allow_speak !== false ? "checked" : ""} /> Озвучка и уведомления</label>
          <label><input type="checkbox" class="js-oc-ctrl" ${st.allow_control !== false ? "checked" : ""} /> Громкость и музыка</label>
          <label><input type="checkbox" class="js-oc-ha" ${st.allow_ha === true ? "checked" : ""} /> Home Assistant</label>
        </div>
        <div class="btn-row" style="gap:6px;flex-wrap:wrap;">
          <button type="button" class="btn btn-sm btn-accent js-oc-save">Сохранить</button>
          <button type="button" class="btn btn-sm js-oc-reconnect">Переподключить</button>
          <button type="button" class="btn btn-sm js-oc-ping">Тест-событие</button>
        </div>
      </div>
    `;
    card.querySelector(".js-oc-toggle")?.addEventListener("change", async (e) => {
      try {
        await reqJson("/api/plugins/toggle", "POST", { id: "openclaw", enabled: e.target.checked });
        toast(e.target.checked ? "OpenClaw Node включён" : "OpenClaw Node выключен");
        await refresh();
      } catch (err) { e.target.checked = !e.target.checked; toast(err.message, true); }
    });
    card.querySelector(".js-oc-save")?.addEventListener("click", async () => {
      const settings = {
        gateway_url: card.querySelector(".js-oc-url").value.trim(),
        node_name: card.querySelector(".js-oc-name").value.trim() || ((typeof window !== "undefined" && window.__OPENSTATION_EDITION__) || "OpenStation Max"),
        allow_speak: card.querySelector(".js-oc-speak").checked,
        allow_control: card.querySelector(".js-oc-ctrl").checked,
        allow_ha: card.querySelector(".js-oc-ha").checked,
      };
      const tok = card.querySelector(".js-oc-tok").value;
      if (tok) settings.auth_token = tok;
      try {
        await reqJson("/api/plugins/settings", "POST", { id: "openclaw", settings });
        card.querySelector(".js-oc-tok").value = "";
        toast("Настройки OpenClaw сохранены");
        await refresh();
      } catch (err) { toast(err.message, true); }
    });
    card.querySelector(".js-oc-reconnect")?.addEventListener("click", async () => {
      try {
        await reqJson("/api/plugins/action", "POST", { id: "openclaw", actionId: "reconnect", args: {} });
        toast("Переподключение к OpenClaw…");
        setTimeout(refresh, 1200);
      } catch (err) { toast(err.message, true); }
    });
    card.querySelector(".js-oc-ping")?.addEventListener("click", async () => {
      try {
        const r = await reqJson("/api/plugins/action", "POST", { id: "openclaw", actionId: "send_event", args: {} });
        toast(r.ok ? "Событие отправлено в OpenClaw" : (r.error || "Нет соединения"), !r.ok);
      } catch (err) { toast(err.message, true); }
    });
    return card;
  }

  function buildMqttBrokerCard(pl) {
    const card = document.createElement("section");
    card.className = "pl-card" + (pl.enabled ? " enabled" : "");
    card.dataset.pluginId = pl.id;
    card.setAttribute("aria-label", pl.name || "MQTT Брокер");
    const rt = pl.runtime || {};
    const st = pl.settings || {};
    const port = Number(rt.port || st.port || 1883);
    const anon = st.allow_anonymous !== false;
    const statusText = rt.lastError
      ? `Ошибка: ${rt.lastError}`
      : (rt.running
          ? `Запущен на порту :${port} · клиентов: ${rt.clients || 0} · retained: ${rt.retained || 0} · сообщений: ${rt.messagesRouted || 0}`
          : (pl.enabled ? "Запуск брокера…" : "Выключен (включите для работы Zigbee + Home Assistant)"));
    card.innerHTML = `
      <div class="card-head" style="display:flex;justify-content:space-between;align-items:center;gap:10px;">
        <div>
          <h3 style="margin:0;">${esc(pl.name || "MQTT Брокер (3.1.1 / 5.0)")}</h3>
          <span class="hint">Версия ${esc(pl.version || "1.0.0")} · Встроенный TCP-брокер без сторонних APK</span>
        </div>
        <label class="pl-switch" title="Включить или выключить встроенный MQTT-брокер">
          <input type="checkbox" class="js-mq-toggle" ${pl.enabled ? "checked" : ""} />
          <span class="pl-slider"></span>
        </label>
      </div>
      <div class="status-banner js-mq-status" role="status" style="margin:8px 0;">${esc(statusText)}</div>
      <div class="stack" style="gap:8px;">
        <div style="display:grid;grid-template-columns:120px 1fr;gap:8px;align-items:center;">
          <input type="number" class="js-mq-port" min="1024" max="65535" value="${esc(port)}" placeholder="1883" aria-label="TCP порт MQTT-брокера" />
          <label style="font-size:.85rem;"><input type="checkbox" class="js-mq-anon" ${anon ? "checked" : ""} /> Разрешить анонимный вход в LAN</label>
        </div>
        <div style="display:grid;grid-template-columns:1fr 1fr;gap:8px;">
          <input type="text" class="js-mq-user" placeholder="Логин (если без анонимного)" value="${esc(st.username || "")}" autocomplete="off" />
          <input type="password" class="js-mq-pass" placeholder="${st.password ? "Пароль сохранён" : "Пароль"}" autocomplete="new-password" />
        </div>
        <p class="hint" style="margin:0;">Для встроенного Zigbee и Home Assistant укажите адрес станции и порт <code>${esc(port)}</code> (на самой станции: <code>127.0.0.1:${esc(port)}</code>).</p>
        <div class="btn-row" style="gap:6px;flex-wrap:wrap;">
          <button type="button" class="btn btn-sm btn-accent js-mq-save">Сохранить</button>
          <button type="button" class="btn btn-sm js-mq-restart">Перезапустить</button>
          <button type="button" class="btn btn-sm js-mq-clear">Очистить retained</button>
        </div>
      </div>
    `;
    card.querySelector(".js-mq-toggle")?.addEventListener("change", async (e) => {
      try {
        await reqJson("/api/plugins/toggle", "POST", { id: "mqtt-broker", enabled: e.target.checked });
        toast(e.target.checked ? "MQTT-брокер включён" : "MQTT-брокер выключен");
        setTimeout(refresh, 400);
      } catch (err) { e.target.checked = !e.target.checked; toast(err.message, true); }
    });
    card.querySelector(".js-mq-save")?.addEventListener("click", async () => {
      const nextPort = Math.max(1024, Math.min(65535, Number(card.querySelector(".js-mq-port").value) || 1883));
      const settings = {
        port: nextPort,
        allow_anonymous: card.querySelector(".js-mq-anon").checked,
        username: card.querySelector(".js-mq-user").value.trim(),
      };
      const pass = card.querySelector(".js-mq-pass").value;
      if (pass) settings.password = pass;
      try {
        await reqJson("/api/plugins/settings", "POST", { id: "mqtt-broker", settings });
        card.querySelector(".js-mq-pass").value = "";
        toast("Настройки MQTT-брокера сохранены");
        setTimeout(refresh, 400);
      } catch (err) { toast(err.message, true); }
    });
    card.querySelector(".js-mq-restart")?.addEventListener("click", async () => {
      try {
        await reqJson("/api/plugins/action", "POST", { id: "mqtt-broker", actionId: "restart", args: {} });
        toast("MQTT-брокер перезапущен");
        setTimeout(refresh, 400);
      } catch (err) { toast(err.message, true); }
    });
    card.querySelector(".js-mq-clear")?.addEventListener("click", async () => {
      try {
        const r = await reqJson("/api/plugins/action", "POST", { id: "mqtt-broker", actionId: "clear_retained", args: {} });
        toast(r.message || "Retained очищены");
        await refresh();
      } catch (err) { toast(err.message, true); }
    });
    return card;
  }

  function buildGoogleCalendarCard(pl) {
    const rt = pl.runtime || {};
    const s = pl.settings || {};
    const mode = rt.mode || "unconfigured";
    const card = document.createElement("section");
    card.className = "pl-card" + (pl.enabled ? " enabled" : "");
    card.dataset.pluginId = pl.id;
    card.setAttribute("aria-label", pl.name || "Google Календарь");

    const localYmd = (deltaDays = 0) => {
      const offMin = Number(s.tz_offset_min ?? rt.tzOffsetMin ?? 180);
      const d = new Date(Date.now() + offMin * 60000 + deltaDays * 86400000);
      return d.toISOString().slice(0, 10);
    };
    const fmtEvtTime = (ev) => {
      if (ev.allDay) return "Весь день";
      const st = String(ev.start || "");
      const m = st.match(/T(\d\d:\d\d)/);
      const datePart = st.slice(0, 10);
      return m ? `${datePart} ${m[1]}` : st;
    };
    const shiftIso = (iso, addMin) => {
      const st = String(iso || "");
      const m = st.match(/^(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2})/);
      if (!m) return "";
      const utc = Date.UTC(+m[1], +m[2] - 1, +m[3], +m[4], +m[5]) + addMin * 60000;
      const nd = new Date(utc);
      return nd.toISOString().slice(0, 19);
    };

    card.innerHTML = `
      <div class="pl-card-head">
        <div class="pl-card-id">
          <div class="pl-ico"><img class="pl-ico-img" src="${esc(safeIcon(pl.icon, "/sprites/clock.svg"))}" alt="" aria-hidden="true" /></div>
          <div>
            <h3 class="pl-name" style="margin:0;">${esc(pl.name || "Google Календарь")}</h3>
            <div class="pl-meta">v${esc(pl.version || "1.1.0")} · ${mode === "oauth2" ? "Полный доступ (OAuth2)" : (mode === "ical" ? "Только чтение (iCal)" : "Не настроен")}</div>
          </div>
        </div>
        <label class="pl-switch" for="plCalEnabledToggle" title="Включить или выключить Google Календарь">
          <input type="checkbox" id="plCalEnabledToggle" class="js-cal-toggle" aria-label="Включить плагин Google Календарь" ${pl.enabled ? "checked" : ""} />
          <span class="pl-slider" aria-hidden="true"></span>
        </label>
      </div>
      <div class="status-banner js-cal-status" role="status" aria-live="polite">${esc(rt.lastError ? ("Ошибка: " + rt.lastError) : (rt.lastMessage || (mode === "unconfigured" ? "Вставьте приватную iCal-ссылку (просмотр) или настройте OAuth2 (создание и перенос)." : "Нажмите «Сегодня», чтобы загрузить события.")))}</div>
      <div class="btn-row" style="margin:8px 0;">
        <button type="button" class="btn btn-sm btn-accent js-cal-load" data-days="1" data-offset="0">Сегодня</button>
        <button type="button" class="btn btn-sm js-cal-load" data-days="1" data-offset="1">Завтра</button>
        <button type="button" class="btn btn-sm js-cal-load" data-days="7" data-offset="0">7 дней</button>
        <button type="button" class="btn btn-sm js-cal-open-settings" style="margin-left:auto;">Настройки</button>
      </div>
      <div class="js-cal-events stack" style="gap:6px; margin-bottom:10px;"></div>
      <details style="margin-top:6px;">
        <summary style="font-size:.88rem; cursor:pointer;">Новое событие</summary>
        <div class="adv-details-body" style="padding-top:10px; display:grid; gap:8px;">
          <input type="text" class="js-cal-new-title" placeholder="Название (например: Встреча с врачом)" />
          <div class="grid-2-tight">
            <input type="date" class="js-cal-new-date" value="${esc(localYmd(0))}" aria-label="Дата события" />
            <input type="time" class="js-cal-new-time" value="12:00" aria-label="Время начала" />
          </div>
          <div class="grid-2-tight">
            <input type="number" class="js-cal-new-dur" min="5" max="1440" value="60" placeholder="Длительность, мин" aria-label="Длительность в минутах" />
            <input type="text" class="js-cal-new-loc" placeholder="Место (необязательно)" />
          </div>
          <button type="button" class="btn btn-sm btn-accent js-cal-create">Создать событие</button>
        </div>
      </details>
      <details style="margin-top:8px;">
        <summary style="font-size:.88rem; cursor:pointer;">Подключение Google (OAuth2)</summary>
        <div class="adv-details-body" style="padding-top:10px; display:grid; gap:8px;">
          <p class="hint" style="margin:0;">Для создания и переноса событий укажите <code>client_id</code> и <code>client_secret</code> из Google Cloud Console (scope: <code>https://www.googleapis.com/auth/calendar.events</code>), откройте авторизацию с <code>access_type=offline&amp;prompt=consent</code> и вставьте полученный код ниже.</p>
          <input type="text" class="js-cal-cid" placeholder="OAuth2 Client ID" value="${esc(s.client_id || "")}" />
          <input type="password" class="js-cal-csec" placeholder="${s.client_secret ? "Client Secret сохранён (оставьте пустым)" : "OAuth2 Client Secret"}" />
          <input type="text" class="js-cal-code" placeholder="Authorization code из ссылки ответа" />
          <button type="button" class="btn btn-sm btn-accent js-cal-exchange">Обменять код на refresh_token</button>
        </div>
      </details>
    `;

    const statusEl = card.querySelector(".js-cal-status");
    const eventsEl = card.querySelector(".js-cal-events");
    let currentReadOnly = Boolean(rt.readOnly !== false && mode !== "oauth2");
    let lastQuery = { date: localYmd(0), days: 1 };

    const renderEvents = (events, readOnly) => {
      if (!eventsEl) return;
      eventsEl.replaceChildren();
      if (!Array.isArray(events) || !events.length) {
        const p = document.createElement("p");
        p.className = "hint";
        p.style.margin = "0";
        p.textContent = "Событий не найдено.";
        eventsEl.appendChild(p);
        return;
      }
      events.forEach((ev) => {
        const row = document.createElement("div");
        row.style.cssText = "display:flex;align-items:center;justify-content:space-between;gap:8px;padding:8px 10px;border-radius:10px;background:rgba(255,255,255,0.04);";
        const info = document.createElement("div");
        info.style.cssText = "min-width:0;flex:1;";
        const title = document.createElement("div");
        title.style.cssText = "font-weight:600;overflow:hidden;text-overflow:ellipsis;";
        title.textContent = ev.title || "Без названия";
        const meta = document.createElement("div");
        meta.className = "hint";
        meta.style.margin = "2px 0 0";
        meta.textContent = [fmtEvtTime(ev), ev.location].filter(Boolean).join(" · ");
        info.append(title, meta);
        row.appendChild(info);
        if (!readOnly && ev.id && !ev.allDay) {
          const btns = document.createElement("div");
          btns.style.cssText = "display:flex;gap:4px;flex-shrink:0;";
          const mkMove = (lbl, addMin) => {
            const b = document.createElement("button");
            b.type = "button";
            b.className = "btn btn-sm";
            b.textContent = lbl;
            b.addEventListener("click", async () => {
              const ns = shiftIso(ev.start, addMin);
              if (!ns) return;
              b.disabled = true;
              try {
                const res = await reqJson("/api/plugins/action", "POST", {
                  id: "google-calendar", actionId: "move_event", args: { event_id: ev.id, new_start: ns }
                });
                toast(res.message || "Перенесено");
                await loadEvents(lastQuery.date, lastQuery.days);
              } catch (err) { toast(err.message, true); }
              finally { b.disabled = false; }
            });
            return b;
          };
          btns.append(mkMove("+1 ч", 60), mkMove("+1 д", 1440));
          const del = document.createElement("button");
          del.type = "button";
          del.className = "btn btn-sm btn-danger";
          del.textContent = "×";
          del.setAttribute("aria-label", `Удалить событие ${ev.title || ""}`);
          del.addEventListener("click", async () => {
            if (!confirm(`Удалить событие «${ev.title || ""}»?`)) return;
            del.disabled = true;
            try {
              await reqJson("/api/plugins/action", "POST", {
                id: "google-calendar", actionId: "delete_event", args: { event_id: ev.id }
              });
              toast("Событие удалено");
              await loadEvents(lastQuery.date, lastQuery.days);
            } catch (err) { toast(err.message, true); }
            finally { del.disabled = false; }
          });
          btns.appendChild(del);
          row.appendChild(btns);
        }
        eventsEl.appendChild(row);
      });
    };

    const loadEvents = async (date, days) => {
      lastQuery = { date, days };
      if (statusEl) statusEl.textContent = "Загрузка событий…";
      try {
        const res = await reqJson("/api/plugins/action", "POST", {
          id: "google-calendar", actionId: "list_events", args: { date, days }
        });
        currentReadOnly = Boolean(res.readOnly);
        if (statusEl) statusEl.textContent = res.message || "Готово";
        renderEvents(res.events || [], currentReadOnly);
      } catch (err) {
        if (statusEl) statusEl.textContent = "Ошибка: " + err.message;
      }
    };

    renderEvents(rt.events || [], currentReadOnly);

    card.querySelector(".js-cal-toggle")?.addEventListener("change", async (e) => {
      const next = Boolean(e.target.checked);
      e.target.disabled = true;
      try {
        await reqJson("/api/plugins/toggle", "POST", { id: "google-calendar", enabled: next });
        toast(next ? "Google Календарь включён" : "Google Календарь выключен");
        await refresh();
      } catch (err) {
        e.target.checked = !next;
        toast(err.message, true);
      } finally { e.target.disabled = false; }
    });

    card.querySelector(".js-cal-open-settings")?.addEventListener("click", () => openDetailModal(pl));

    card.querySelectorAll(".js-cal-load").forEach((btn) => {
      btn.addEventListener("click", () => {
        const off = Number(btn.dataset.offset || 0);
        const days = Number(btn.dataset.days || 1);
        loadEvents(localYmd(off), days);
      });
    });

    card.querySelector(".js-cal-create")?.addEventListener("click", async () => {
      const title = card.querySelector(".js-cal-new-title")?.value.trim() || "";
      const date = card.querySelector(".js-cal-new-date")?.value || localYmd(0);
      const time = card.querySelector(".js-cal-new-time")?.value || "12:00";
      const dur = Number(card.querySelector(".js-cal-new-dur")?.value || 60);
      const loc = card.querySelector(".js-cal-new-loc")?.value.trim() || "";
      if (!title) { toast("Введите название события", true); return; }
      try {
        const res = await reqJson("/api/plugins/action", "POST", {
          id: "google-calendar",
          actionId: "create_event",
          args: { title, start: `${date}T${time}:00`, duration_minutes: dur, location: loc }
        });
        toast(res.message || "Событие создано");
        if (card.querySelector(".js-cal-new-title")) card.querySelector(".js-cal-new-title").value = "";
        await loadEvents(date, 1);
      } catch (err) { toast(err.message, true); }
    });

    card.querySelector(".js-cal-exchange")?.addEventListener("click", async () => {
      const cid = card.querySelector(".js-cal-cid")?.value.trim() || "";
      const csec = card.querySelector(".js-cal-csec")?.value.trim() || "";
      const code = card.querySelector(".js-cal-code")?.value.trim() || "";
      if (!code) { toast("Вставьте authorization code", true); return; }
      try {
        const res = await reqJson("/api/plugins/action", "POST", {
          id: "google-calendar",
          actionId: "exchange_code",
          args: { client_id: cid, client_secret: csec, auth_code: code }
        });
        toast(res.message || "OAuth2 подключён!");
        await refresh();
      } catch (err) { toast(err.message, true); }
    });

    return card;
  }

  function buildCalDavCalendarCard(pl) {
    const rt = pl.runtime || {};
    const s = pl.settings || {};
    const configured = Boolean(rt.configured || s.server_url);
    const card = document.createElement("section");
    card.className = "pl-card" + (pl.enabled ? " enabled" : "");
    card.dataset.pluginId = pl.id;
    card.setAttribute("aria-label", pl.name || "CalDAV Календарь");

    const localYmd = (deltaDays) => {
      const d = new Date(Date.now() + (deltaDays || 0) * 86400000);
      const y = d.getFullYear();
      const m = String(d.getMonth() + 1).padStart(2, "0");
      const day = String(d.getDate()).padStart(2, "0");
      return y + "-" + m + "-" + day;
    };
    const fmtEvtTime = (ev) => {
      if (ev.allDay) return (ev.date || "") + " · Весь день";
      if (ev.date && ev.time) return ev.date + " " + ev.time;
      return String(ev.start || "").replace("T", " ").slice(0, 16);
    };

    card.innerHTML = `
      <div class="pl-card-head">
        <div class="pl-card-id">
          <div class="pl-ico"><img class="pl-ico-img" src="${esc(safeIcon(pl.icon, "/sprites/clock.svg"))}" alt="" aria-hidden="true" /></div>
          <div>
            <h3 class="pl-name" style="margin:0;">${esc(pl.name || "CalDAV Календарь")}</h3>
            <div class="pl-meta">v${esc(pl.version || "1.0.0")} · ${configured ? (rt.acceptedOnly !== false ? "Только принятые" : "Все события") : "Не настроен"}${s.exclude_keywords ? " · фильтр слов" : ""}</div>
          </div>
        </div>
        <label class="pl-switch" for="plCaldavEnabledToggle" title="Включить или выключить CalDAV Календарь">
          <input type="checkbox" id="plCaldavEnabledToggle" class="js-cdav-toggle" aria-label="Включить плагин CalDAV Календарь" ${pl.enabled ? "checked" : ""} />
          <span class="pl-slider" aria-hidden="true"></span>
        </label>
      </div>
      <div class="status-banner js-cdav-status" role="status" aria-live="polite">${esc(rt.lastError ? ("Ошибка: " + rt.lastError) : (rt.status || (configured ? "Нажмите «Сегодня» или «Обновить»." : "Укажите URL CalDAV, логин и пароль приложения в «Настройки».")))}</div>
      <div class="btn-row" style="margin:8px 0; flex-wrap:wrap;">
        <button type="button" class="btn btn-sm btn-accent js-cdav-load" data-days="1" data-offset="0">Сегодня</button>
        <button type="button" class="btn btn-sm js-cdav-load" data-days="1" data-offset="1">Завтра</button>
        <button type="button" class="btn btn-sm js-cdav-load" data-days="7" data-offset="0">7 дней</button>
        <button type="button" class="btn btn-sm js-cdav-discover">Найти календари</button>
        <button type="button" class="btn btn-sm js-cdav-test-speak">Тест озвучки</button>
        <button type="button" class="btn btn-sm js-cdav-open-settings" style="margin-left:auto;">Настройки</button>
      </div>
      <div class="js-cdav-cals stack" style="gap:6px; margin-bottom:8px;"></div>
      <div class="js-cdav-events stack" style="gap:6px; margin-bottom:6px;"></div>
    `;

    const statusEl = card.querySelector(".js-cdav-status");
    const calsEl = card.querySelector(".js-cdav-cals");
    const eventsEl = card.querySelector(".js-cdav-events");

    const renderDiscovered = (cals) => {
      if (!calsEl) return;
      calsEl.replaceChildren();
      if (!Array.isArray(cals) || !cals.length) return;
      const lbl = document.createElement("div");
      lbl.className = "hint";
      lbl.style.margin = "0";
      lbl.textContent = "Найденные календари (нажмите, чтобы выбрать):";
      calsEl.appendChild(lbl);
      cals.forEach((c) => {
        const b = document.createElement("button");
        b.type = "button";
        b.className = "btn btn-sm";
        b.style.cssText = "justify-content:flex-start;text-align:left;width:100%;overflow:hidden;text-overflow:ellipsis;";
        b.textContent = (c.name || c.url) + (c.name && c.url && c.name !== c.url ? " — " + c.url : "");
        b.addEventListener("click", async () => {
          b.disabled = true;
          try {
            await reqJson("/api/plugins/settings", "POST", { id: "caldav-calendar", settings: { server_url: c.url } });
            toast("Выбран календарь: " + (c.name || c.url));
            await refresh();
          } catch (err) { toast(err.message, true); }
          finally { b.disabled = false; }
        });
        calsEl.appendChild(b);
      });
    };

    const renderEvents = (events) => {
      if (!eventsEl) return;
      eventsEl.replaceChildren();
      if (!Array.isArray(events) || !events.length) {
        const p = document.createElement("p");
        p.className = "hint";
        p.style.margin = "0";
        p.textContent = configured ? "Событий не найдено." : "Календарь ещё не подключён.";
        eventsEl.appendChild(p);
        return;
      }
      events.forEach((ev) => {
        const row = document.createElement("div");
        row.style.cssText = "display:flex;align-items:center;justify-content:space-between;gap:8px;padding:8px 10px;border-radius:10px;background:rgba(255,255,255,0.04);" + (ev.shouldAnnounce ? "" : "opacity:0.62;");
        const info = document.createElement("div");
        info.style.cssText = "min-width:0;flex:1;";
        const title = document.createElement("div");
        title.style.cssText = "font-weight:600;overflow:hidden;text-overflow:ellipsis;";
        title.textContent = ev.title || "Без названия";
        const meta = document.createElement("div");
        meta.className = "hint";
        meta.style.margin = "2px 0 0";
        meta.textContent = [fmtEvtTime(ev), ev.location].filter(Boolean).join(" · ");
        info.append(title, meta);

        const badge = document.createElement("span");
        badge.className = "badge";
        badge.style.flexShrink = "0";
        if (ev.announced) {
          badge.textContent = "♪ Озвучено";
        } else if (ev.shouldAnnounce) {
          badge.textContent = ev.partstat === "ACCEPTED" ? "✓ Принято" : "✓ Озвучится";
        } else if (ev.excludedByKeyword) {
          badge.textContent = "✗ фильтр: " + (ev.excludedKeyword || "");
        } else {
          badge.textContent = "⊘ " + (ev.skipReason || "пропущено");
        }
        row.append(info, badge);
        eventsEl.appendChild(row);
      });
    };

    renderDiscovered(rt.calendars || []);
    renderEvents(rt.events || []);

    card.querySelector(".js-cdav-toggle")?.addEventListener("change", async (e) => {
      const next = Boolean(e.target.checked);
      e.target.disabled = true;
      try {
        await reqJson("/api/plugins/toggle", "POST", { id: "caldav-calendar", enabled: next });
        toast(next ? "CalDAV Календарь включён" : "CalDAV Календарь выключен");
        await refresh();
      } catch (err) {
        e.target.checked = !next;
        toast(err.message, true);
      } finally { e.target.disabled = false; }
    });

    card.querySelector(".js-cdav-open-settings")?.addEventListener("click", () => openDetailModal(pl));

    card.querySelectorAll(".js-cdav-load").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const off = Number(btn.dataset.offset || 0);
        const days = Number(btn.dataset.days || 1);
        if (statusEl) statusEl.textContent = "Загрузка CalDAV…";
        btn.disabled = true;
        try {
          const res = await reqJson("/api/plugins/action", "POST", {
            id: "caldav-calendar",
            actionId: "list_events",
            args: { date: localYmd(off), days, include_filtered: true }
          });
          if (res.ok === false) throw new Error(res.error || "Ошибка CalDAV");
          if (statusEl) statusEl.textContent = res.message || "Готово";
          renderEvents(res.events || []);
        } catch (err) {
          if (statusEl) statusEl.textContent = "Ошибка: " + err.message;
        } finally { btn.disabled = false; }
      });
    });

    card.querySelector(".js-cdav-discover")?.addEventListener("click", async (e) => {
      const btn = e.currentTarget;
      btn.disabled = true;
      if (statusEl) statusEl.textContent = "Поиск календарей…";
      try {
        const res = await reqJson("/api/plugins/action", "POST", {
          id: "caldav-calendar", actionId: "discover_calendars", args: {}
        });
        if (res.ok === false) throw new Error(res.error || "Не удалось найти календари");
        if (statusEl) statusEl.textContent = res.message || "Готово";
        renderDiscovered(res.calendars || []);
      } catch (err) {
        if (statusEl) statusEl.textContent = "Ошибка: " + err.message;
      } finally { btn.disabled = false; }
    });

    card.querySelector(".js-cdav-test-speak")?.addEventListener("click", async (e) => {
      const btn = e.currentTarget;
      btn.disabled = true;
      try {
        const res = await reqJson("/api/plugins/action", "POST", {
          id: "caldav-calendar", actionId: "test_announce", args: {}
        });
        toast(res.message || "Тестовое напоминание отправлено");
      } catch (err) { toast(err.message, true); }
      finally { btn.disabled = false; }
    });

    return card;
  }

  let bannerObserver;
  function applyNewYearClasses(webOn, garlandOn) {
    document.documentElement.classList.toggle("os-new-year", Boolean(webOn));
    document.body.classList.toggle("os-new-year", Boolean(webOn));
    document.documentElement.classList.toggle("os-new-year-garland", Boolean(webOn && garlandOn));
  }
  // Early versions rendered 'boolean' as text and persisted the string "false".
  function settingFlag(value, fallback = false) {
    if (typeof value === "boolean") return value;
    if (typeof value === "number") return value !== 0;
    const text = String(value ?? "").trim().toLowerCase();
    if (text === "false" || text === "0") return false;
    if (text === "true" || text === "1") return true;
    return fallback;
  }
  let lastWebTheme, lastGarland;
  function updateNewYearTheme(plist) {
    const pl = (plist || []).find((p) => p.id === "new_year");
    const st = pl && pl.settings ? pl.settings : {};
    const webOn = Boolean(pl && pl.enabled && settingFlag(st.webTheme, true));
    const garlandOn = settingFlag(st.garland, true);
    if (webOn === lastWebTheme && garlandOn === lastGarland) return;
    applyNewYearClasses(webOn, garlandOn);
    try {
      if (webOn !== lastWebTheme) localStorage.setItem("os_new_year_web", webOn ? "1" : "0");
      if (garlandOn !== lastGarland) localStorage.setItem("os_new_year_garland", garlandOn ? "1" : "0");
    } catch (_) {}
    lastWebTheme = webOn;
    lastGarland = garlandOn;
  }
  try {
    if (localStorage.getItem("os_new_year_web") === "1") {
      applyNewYearClasses(true, localStorage.getItem("os_new_year_garland") !== "0");
    }
  } catch (_) {}

  function updateAlertsBanner(plist) {
    const pl = (plist || []).find((p) => p.id === "alerts");
    const alarm = pl && pl.runtime ? pl.runtime.alarm : null;
    const active = Boolean(pl && pl.enabled && alarm && alarm.active);
    document.body.classList.toggle("os-alert-visible", active);
    let el = document.getElementById("osAlertBanner");
    if (!active) {
      if (el) {
        bannerObserver?.disconnect();
        el.remove();
        document.body.style.removeProperty("--alert-height");
      }
      return;
    }
    if (!el) {
      el = document.createElement("div");
      el.id = "osAlertBanner";
      el.className = "os-alert-banner";
      el.innerHTML = `
        <div class="os-alert-ico">⚠</div>
        <div class="os-alert-text"><strong class="js-ab-title"></strong><span class="js-ab-sub"></span></div>
        <div class="os-alert-btns">
          <button type="button" class="btn btn-sm js-ab-ack">Подтвердить</button>
          <button type="button" class="btn btn-sm js-ab-reset">Сбросить</button>
        </div>`;
      document.body.appendChild(el);
      if (typeof ResizeObserver !== "undefined") {
        bannerObserver = new ResizeObserver(() => {
          if (el.isConnected) document.body.style.setProperty("--alert-height", el.offsetHeight + "px");
        });
        bannerObserver.observe(el);
      }
      el.querySelector(".js-ab-ack").addEventListener("click", async () => {
        try { await reqJson("/api/plugins/action", "POST", { id: "alerts", actionId: "ack", args: {} }); await refresh(); } catch (e) { toast(e.message, true); }
      });
      el.querySelector(".js-ab-reset").addEventListener("click", async () => {
        try { await reqJson("/api/plugins/action", "POST", { id: "alerts", actionId: "reset", args: {} }); await refresh(); } catch (e) { toast(e.message, true); }
      });
    }
    el.querySelector(".js-ab-title").textContent = alarm.title || "ТРЕВОГА";
    el.querySelector(".js-ab-sub").textContent = [alarm.place, alarm.detail].filter(Boolean).join(" · ");
    el.classList.toggle("acked", Boolean(alarm.acked));
    if (!bannerObserver) document.body.style.setProperty("--alert-height", el.offsetHeight + "px");
  }

  function render() {
    if (!dataState) return;
    const plist = Array.isArray(dataState.plugins) ? dataState.plugins : [];
    updateHeaderStats();

    const dspMount = $("soundDspMount") || $("plRootMount");
    if (dspMount) {
      const activeTag = document.activeElement?.dataset?.dspKey;
      const existingDsp = dspMount.querySelector('[data-plugin-id="dsp"]');
      const dspPlugin = plist.find((p) => p.uiMode === "dsp" || p.id === "dsp");

      if (dspPlugin && existingDsp) {
        syncDspDomValues(existingDsp, dspPlugin);
      } else {
        dspMount.replaceChildren();
        if (dspPlugin) dspMount.appendChild(buildDspStudioCard(dspPlugin));
        if (activeTag) dspMount.querySelector(`[data-dsp-key="${activeTag}"]`)?.focus();
      }
      guardTouchScrollControls(dspMount);
    }

    const extraMounts = [
      $("musicExtrasMount"),
      $("aliceExtrasMount"),
      $("instantVoiceMount"),
      $("serviceProxyMount"),
      $("soundExtrasMount"),
      $("screenExtrasMount"),
      $("homeExtrasMount"),
      $("systemExtrasMount")
    ].filter(Boolean);
    const customSec = $("plCustomSection");
    const customGrid = $("plCustomGrid");
    const targetForPlugin = (p) => {
      if (p.uiMode === "navidrome" || p.id === "navidrome") return $("musicExtrasMount") || customGrid;
      if (p.uiMode === "personas" || p.id === "live-personas") return $("aliceExtrasMount") || customGrid;
      if (p.id === "instant-commands") return $("instantVoiceMount") || customGrid;
      if (p.id === "vpn-proxy") return $("serviceProxyMount") || customGrid;
      if (p.uiMode === "stereo_pair" || p.id === "stereo_pair" || p.id === "volume_curve") return $("soundExtrasMount") || customGrid;
      if (p.id === "volume_display" || p.id === "new_year") return $("screenExtrasMount") || $("soundExtrasMount") || customGrid;
      if (p.uiMode === "mqtt_broker" || p.id === "mqtt-broker") return $("homeExtrasMount") || customGrid;
      if (p.uiMode === "accessibility" || p.id === "accessibility") return $("systemExtrasMount") || customGrid;
      return customGrid;
    };
    const buildPluginCard = (p) => {
      if (p.uiMode === "personas" || p.id === "live-personas") return buildPersonaCard(p);
      if (p.uiMode === "alerts" || p.id === "alerts") return buildAlertsCard(p);
      if (p.uiMode === "stereo_pair" || p.id === "stereo_pair") return buildStereoPairCard(p);
      if (p.uiMode === "accessibility" || p.id === "accessibility") return buildAccessibilityCard(p);
      if (p.uiMode === "google_calendar" || p.id === "google-calendar") return buildGoogleCalendarCard(p);
      if (p.uiMode === "caldav_calendar" || p.id === "caldav-calendar") return buildCalDavCalendarCard(p);
      if (p.uiMode === "navidrome" || p.id === "navidrome") return buildNavidromeCard(p);
      if (p.uiMode === "openclaw" || p.id === "openclaw") return buildOpenClawCard(p);
      if (p.uiMode === "mqtt_broker" || p.id === "mqtt-broker") return buildMqttBrokerCard(p);
      return buildGenericPluginCard(p);
    };
    if (customSec && customGrid) {
      const customs = plist.filter((p) => p.id !== "dsp" && p.uiMode !== "dsp");
      const spPlugin = customs.find((p) => p.uiMode === "stereo_pair" || p.id === "stereo_pair");
      const spMount = spPlugin ? targetForPlugin(spPlugin) : null;
      const existingSp = spMount ? spMount.querySelector('[data-plugin-id="stereo_pair"]') : null;
      const onlyUpdateSp = existingSp && spPlugin &&
        document.activeElement && existingSp.contains(document.activeElement);
      if (onlyUpdateSp) {
        syncStereoPairCard(existingSp, spPlugin);
      } else {
        extraMounts.forEach((m) => m.replaceChildren());
        const expanded = new Set(Array.from(customGrid.querySelectorAll(".pl-settings-row[open]"), row => row.dataset.module));
        const activeRow = document.activeElement?.closest(".pl-settings-row > summary")?.parentElement;
        customGrid.replaceChildren();
        const modules = [];
        const dsp = plist.find(p => p.id === "dsp" || p.uiMode === "dsp");
        if (dsp && dspMount && dspMount !== $("plRootMount")) modules.push({ plugin:dsp, mount:dspMount });
        const forms = [];
        customs.forEach((p) => {
          const dest = targetForPlugin(p);
          if (!dest) return;
          const card = buildPluginCard(p);
          if (dest !== customGrid) {
            modules.push({plugin:p, mount:dest});
            dest.append(card);
          } else if (card.classList.contains("pl-generic")) {
            const quick = card.querySelector(".pl-quick-actions");
            if (quick) card.querySelector(".pl-card-foot").prepend(quick);
            customGrid.append(card);
          } else {
            forms.push(settingsRow(p, card, expanded.has(p.id)));
          }
        });
        extraMounts.forEach((m) => guardTouchScrollControls(m));
        customGrid.append(...forms);
        if (activeRow) {
          const restored = forms.find(row => row.dataset.module === activeRow.dataset.module);
          restored?.querySelector("summary")?.focus({preventScroll:true});
        }
        customSec.hidden = !customGrid.childElementCount;
        modules.sort((a,b) => a.mount === b.mount ? 0 :
          (a.mount.compareDocumentPosition(b.mount) & Node.DOCUMENT_POSITION_FOLLOWING ? -1 : 1));
        renderModuleLinks(modules);
      }
    }

    if (currentModalPluginId && $("pluginDetailModal")?.style.display === "flex" && !modalDirty) {
      const updated = plist.find((p) => p.id === currentModalPluginId);
      if (updated) bindDetailModal(updated);
    }
  }

  function bindDetailModal(pl) {
    currentModalPluginId = pl.id;
    $("pluginDetailModal").dataset.module = pl.id;
    $("plModalTitle").textContent = (pl.icon && !pl.icon.startsWith("/") ? pl.icon + " " : "") + (pl.name || pl.id);
    $("plModalBadge").textContent = "v" + (pl.version || "1.0.0");
    $("plModalSub").textContent = pl.id === "new_year" ? pl.author || "" : `ID: ${pl.id} · Автор: ${pl.author || "Local"}`;
    $("plModalDesc").textContent = pl.description || "";
    $("plModalEnabledSwitch").checked = Boolean(pl.enabled);
    $("plModalEnabledSwitch").setAttribute("aria-label", "Включить плагин «" + (pl.name || pl.id) + "»");
    $("btnPlUninstall").style.display = pl.builtin ? "none" : "inline-flex";

    const toolsRow = $("plModalToolsRow");
    toolsRow.replaceChildren();
    (pl.tools || []).forEach((t) => {
      const span = document.createElement("span");
      span.className = "pl-tag tool";
      span.textContent = "Голос: " + t;
      toolsRow.appendChild(span);
    });

    const settingsBox = $("plModalSettingsBox");
    settingsBox.replaceChildren();
    const schema = Array.isArray(pl.settingsSchema) ? pl.settingsSchema : [];
    const curSettings = pl.settings || {};
    $("btnPlSaveSettings").style.display = schema.length ? "inline-flex" : "none";
    if (schema.length) {
      schema.forEach((f, index) => {
        const row = document.createElement("div");
        const toggle = f.type === "boolean" || f.type === "bool" || f.type === "checkbox";
        row.className = toggle ? "form-row toggle-row" : "form-row";
        const lbl = document.createElement("label");
        lbl.textContent = f.label || f.key;
        row.appendChild(lbl);
        const val = curSettings[f.key] ?? f.default ?? "";
        let inp;
        if (toggle) {
          inp = document.createElement("input");
          inp.type = "checkbox";
          inp.setAttribute("role", "switch");
          inp.checked = settingFlag(val, settingFlag(f.default));
        } else if (f.type === "select" && Array.isArray(f.options)) {
          inp = document.createElement("select");
          f.options.forEach((optVal) => {
            const o = document.createElement("option");
            const ov = (optVal && typeof optVal === "object") ? optVal.value : optVal;
            const ol = (optVal && typeof optVal === "object") ? (optVal.label ?? optVal.value) : optVal;
            o.value = String(ov);
            o.textContent = String(ol);
            if (String(val) === String(ov)) o.selected = true;
            inp.appendChild(o);
          });
        } else if (f.type === "range") {
          inp = document.createElement("input");
          inp.type = "range";
          if (typeof f.min === "number") inp.min = String(f.min);
          if (typeof f.max === "number") inp.max = String(f.max);
          inp.step = typeof f.step === "number" ? String(f.step) : "1";
          inp.value = String(val);
          const out = document.createElement("output");
          out.textContent = String(val);
          inp.addEventListener("input", () => { out.textContent = inp.value; });
          lbl.append(" ", out);
        } else {
          inp = document.createElement("input");
          inp.type = f.type === "secret" ? "password" : (f.type === "number" ? "number" : "text");
          inp.value = f.type === "secret" ? "" : String(val);
          if (f.placeholder && f.type !== "secret") inp.placeholder = String(f.placeholder);
          if (f.type === "secret" && val) inp.placeholder = "сохранено (оставьте пустым)";
          if (f.type === "number") {
            if (typeof f.min === "number") inp.min = String(f.min);
            if (typeof f.max === "number") inp.max = String(f.max);
            inp.step = typeof f.step === "number" ? String(f.step) : "any";
          }
        }
        inp.addEventListener("input", () => { modalDirty = true; });
        inp.addEventListener("change", () => { modalDirty = true; });
        inp.dataset.plSettingKey = f.key;
        inp.dataset.plSettingType = f.type || "string";
        inp.id = "plSetting" + index;
        lbl.htmlFor = inp.id;
        if (toggle) {
          const control = document.createElement("label");
          control.className = "pl-switch";
          const slider = document.createElement("span");
          slider.className = "pl-slider";
          control.append(inp, slider);
          row.appendChild(control);
        } else row.appendChild(inp);
        if (inp.type === "range") window.bindVolumeSlider?.(inp);
        if (f.type === "secret" && val) {
          const clrLbl = document.createElement("label");
          clrLbl.style.cssText = "display:inline-flex;align-items:center;gap:6px;margin-top:4px;font-size:0.78rem;color:var(--muted);";
          const clrCb = document.createElement("input");
          clrCb.type = "checkbox";
          clrCb.dataset.plSecretClear = f.key;
          clrCb.addEventListener("change", () => { modalDirty = true; });
          clrLbl.append(clrCb, document.createTextNode("Очистить сохранённый секрет"));
          row.appendChild(clrLbl);
        }
        settingsBox.appendChild(row);
      });
    }

    const curve = pl.runtime && Array.isArray(pl.runtime.curve) ? pl.runtime.curve : null;
    if (curve && curve.length) {
      const fmt = (v) => (Number(v) || 0).toFixed(1).replace("-", "−");
      const box = document.createElement("div");
      box.className = "form-row";
      const lbl = document.createElement("label");
      lbl.textContent = "Громкость динамиков: обычная → с плагином (дБ от максимума)";
      const txt = document.createElement("div");
      txt.className = "pl-meta";
      txt.style.lineHeight = "1.6";
      txt.textContent = curve.map((r) => `${r.pct}%: ${fmt(r.stockDb)} → ${fmt(r.pluginDb)}`).join(" · ");
      box.appendChild(lbl);
      box.appendChild(txt);
      settingsBox.appendChild(box);
    }

    const actBox = $("plModalActionsBox");
    actBox.replaceChildren();
    (pl.actions || []).forEach((a) => {
      // Saving already applies all effects, whereas preview re-applies the old settings.
      if (pl.id === "new_year" && a.id === "preview") return;
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "btn btn-sm btn-accent";
      btn.textContent = a.label || a.id;
      btn.style.marginRight = "6px";
      btn.addEventListener("click", async () => {
        if (a.confirm && !confirm(a.confirm)) return;
        try {
          const out = await reqJson("/api/plugins/action", "POST", { id: pl.id, actionId: a.id, args: {} });
          $("plModalResult").style.display = "block";
          $("plModalResult").textContent = (out && typeof out.message === "string" && out.message)
            ? out.message
            : JSON.stringify(out, null, 2);
        } catch (err) {
          $("plModalResult").style.display = "block";
          $("plModalResult").textContent = "Ошибка: " + err.message;
        }
      });
      actBox.appendChild(btn);
    });
  }

  function openDetailModal(pl) {
    if (!pl) return;
    modalDirty = false;
    $("plModalResult").style.display = "none";
    bindDetailModal(pl);
    $("pluginDetailModal").style.display = "flex";
  }

  async function refresh(background = false) {
    const request = ++refreshRevision;
    const revision = dspRevision;
    try {
      const [plugins, status] = await Promise.all([
        reqJson("/api/plugins"), reqJson("/api/status").catch(() => null)
      ]);
      if (request !== refreshRevision || revision !== dspRevision || dspBusy || dspPushTimer ||
          (background === true && userIsEditing())) return;
      dataState = plugins;
      setPersonaVoiceContext(status);
      if (!background) window.openstationAcceptStatus?.(status);
      render();
      updateAlertsBanner(Array.isArray(dataState.plugins) ? dataState.plugins : []);
      updateNewYearTheme(Array.isArray(dataState.plugins) ? dataState.plugins : []);
    } catch (err) {
      if (!dataState || !background) {
        $("plStatsLine").textContent = dataState ? "Не удалось обновить список" : "Не удалось загрузить плагины";
        $("plRetry").hidden = false;
      }
      if (!background) toast("Ошибка загрузки плагинов: " + err.message, true);
    }
  }

  // The emergency banner is global: update it even when another tab is open.
  async function refreshAlertBannerOnly() {
    try {
      const data = await reqJson("/api/plugins");
      const plist = Array.isArray(data.plugins) ? data.plugins : [];
      updateAlertsBanner(plist);
      updateNewYearTheme(plist);
    } catch {
      /* daemon restarting — keep the last banner state */
    }
  }

  document.addEventListener("openstation:persona-sync", () => refresh());
  $("plRetry")?.addEventListener("click", () => refresh());
  $("btnPluginImportOpen")?.addEventListener("click", () => {
    $("pluginImportModal").style.display = "flex";
  });
  $("btnPlImportClose")?.addEventListener("click", () => { $("pluginImportModal").style.display = "none"; });
  $("btnPlImportCloseFoot")?.addEventListener("click", () => { $("pluginImportModal").style.display = "none"; });
  $("btnPlDetailClose")?.addEventListener("click", () => { $("pluginDetailModal").style.display = "none"; });
  $("btnPlDetailCloseFoot")?.addEventListener("click", () => { $("pluginDetailModal").style.display = "none"; });
  document.addEventListener("keydown", (e) => {
    if (e.key !== "Escape") return;
    const personaModal = document.querySelector(".pl-persona-modal");
    if (personaModal) {
      personaModal.remove();
      return;
    }
    const importModal = $("pluginImportModal");
    if (importModal && importModal.style.display !== "none") {
      importModal.style.display = "none";
      return;
    }
    const detailModal = $("pluginDetailModal");
    if (detailModal && detailModal.style.display !== "none") {
      detailModal.style.display = "none";
    }
  });

  let pluginInstallBusy = false;
  async function installPluginRequest(body) {
    if (pluginInstallBusy) return;
    pluginInstallBusy = true;
    const buttons = [$("btnPlInstallUrl"), $("btnPlInstallJson")].filter(Boolean);
    buttons.forEach((button) => { button.disabled = true; });
    try {
      const r = await reqJson("/api/plugins/install", "POST", body);
      toast("Установлен модуль: " + (r.id || "ok"));
      $("pluginImportModal").style.display = "none";
      await refresh();
    } catch (err) {
      toast(err.message, true);
    } finally {
      pluginInstallBusy = false;
      buttons.forEach((button) => { button.disabled = false; });
    }
  }

  $("btnPlInstallUrl")?.addEventListener("click", async () => {
    const raw = ($("plManifestUrlInput")?.value || "").trim();
    let url;
    try { url = new URL(raw); } catch { return toast("Укажите полный HTTP(S)-адрес plugin.json", true); }
    if (!["http:", "https:"].includes(url.protocol) || url.username || url.password || url.hash) {
      return toast("Нужна HTTP(S)-ссылка без логина, пароля и фрагмента", true);
    }
    await installPluginRequest({ url: url.href });
  });

  $("btnPlInstallJson")?.addEventListener("click", async () => {
    const raw = ($("plCustomJsonInput")?.value || "").trim();
    if (!raw) return toast("Вставьте JSON манифест", true);
    let manifest;
    try { manifest = JSON.parse(raw); } catch { return toast("Некорректный JSON", true); }
    if (!manifest || typeof manifest !== "object" || Array.isArray(manifest)) return toast("Манифест должен быть JSON-объектом", true);
    if (manifest.files && (!Array.isArray(manifest.files) || manifest.files.length)) {
      return toast("Для плагина с дополнительными файлами используйте ссылку на plugin.json", true);
    }
    await installPluginRequest({ manifest });
  });

  $("plModalEnabledSwitch")?.addEventListener("change", async (e) => {
    if (!currentModalPluginId) return;
    const next = e.target.checked;
    try {
      await reqJson("/api/plugins/toggle", "POST", { id: currentModalPluginId, enabled: next });
      await refresh();
    } catch (err) {
      e.target.checked = !next;
      toast(err.message, true);
    }
  });

  $("btnPlSaveSettings")?.addEventListener("click", async () => {
    if (!currentModalPluginId) return;
    const settings = {};
    const box = $("plModalSettingsBox");
    if (currentModalPluginId === "new_year") {
      const count = box.querySelector('[data-pl-setting-key="snowCount"]');
      if (count && (!count.value || !count.reportValidity())) {
        count.focus();
        toast("Укажите от 20 до 140 снежинок с шагом 5", true);
        return;
      }
    }
    box.querySelectorAll("[data-pl-setting-key]").forEach((el) => {
      const k = el.dataset.plSettingKey;
      const t = el.dataset.plSettingType;
      if (el.type === "checkbox") settings[k] = el.checked;
      else if (t === "number" || t === "range") settings[k] = Number(el.value || 0);
      else if (t === "secret") {
        const clr = box.querySelector(`[data-pl-secret-clear="${k}"]`);
        if (clr && clr.checked) settings[k] = null;
        else if (el.value !== "") settings[k] = el.value;
      } else settings[k] = el.value;
    });
    try {
      await reqJson("/api/plugins/settings", "POST", { id: currentModalPluginId, settings });
      modalDirty = false;
      toast("Настройки сохранены");
      await refresh();
    } catch (err) {
      toast(err.message, true);
    }
  });

  $("btnPlUninstall")?.addEventListener("click", async () => {
    if (!currentModalPluginId) return;
    if (!confirm("Удалить модуль " + currentModalPluginId + "?")) return;
    try {
      await reqJson("/api/plugins/uninstall", "POST", { id: currentModalPluginId });
      $("pluginDetailModal").style.display = "none";
      toast("Модуль удалён");
      await refresh();
    } catch (err) {
      toast(err.message, true);
    }
  });

  let activeTouchRollback = null;
  document.addEventListener("scroll", () => {
    if (activeTouchRollback) activeTouchRollback();
  }, { capture: true, passive: true });

  // Cancel accidental slider drags and checkbox clicks triggered while scrolling vertically by finger.
  function guardTouchScrollControls(root) {
    if (!root || root.dataset.touchScrollGuarded === "1") return;
    root.dataset.touchScrollGuarded = "1";

    let active = null;
    const blocked = new WeakMap();

    const getBlockedState = (el) => {
      if (!el) return null;
      const st = blocked.get(el);
      if (!st || Date.now() >= st.until) return null;
      return st;
    };

    const resolveControl = (target) => {
      if (!(target instanceof Element)) return null;
      if (target.matches('input[type="range"]')) return { el: target, kind: "range" };
      if (target.matches('input[type="checkbox"]')) return { el: target, kind: "checkbox" };
      const lbl = target.closest("label, .pl-switch");
      if (lbl) {
        let cb = lbl.querySelector('input[type="checkbox"]');
        if (!cb && lbl.htmlFor) cb = document.getElementById(lbl.htmlFor);
        if (cb && cb.type === "checkbox") return { el: cb, label: lbl, kind: "checkbox" };
      }
      return null;
    };

    const restoreSavedState = (st) => {
      if (!st) return;
      const { el, kind, startVal, startChecked, origOutText, outEl, dspCard, origPreset } = st;
      if (kind === "range") {
        if (startVal !== null && el.value !== startVal) el.value = startVal;
        if (outEl && origOutText !== null) outEl.textContent = origOutText;
        if (dspCard && origPreset) {
          dspCard.querySelectorAll(".dsp-presets-bar .seg").forEach((b) => {
            b.classList.toggle("active", b.dataset.dspPreset === origPreset);
          });
        }
      } else if (kind === "checkbox" && startChecked !== null && el.checked !== startChecked) {
        el.checked = startChecked;
      }
    };

    const rollbackActive = () => {
      if (!active || active.gesture === "scroll") return;
      active.gesture = "scroll";
      if (activeTouchRollback === rollbackActive) activeTouchRollback = null;
      const { el, label, kind } = active;
      delete el.dataset.touchPending;
      const until = Date.now() + 450;
      const snapshot = { ...active, until };
      blocked.set(el, snapshot);
      if (label) blocked.set(label, snapshot);
      if (kind === "range") {
        el.dataset.touchScrollUntil = String(until);
      }
      restoreSavedState(snapshot);
    };

    root.addEventListener("touchstart", (e) => {
      if (e.touches.length !== 1) {
        rollbackActive();
        active = null;
        return;
      }
      const ctrl = resolveControl(e.target);
      if (!ctrl || ctrl.el.disabled) {
        active = null;
        if (activeTouchRollback === rollbackActive) activeTouchRollback = null;
        return;
      }
      const t = e.touches[0];
      const el = ctrl.el;
      // Suppress a delayed synthetic click, never the next intentional gesture.
      blocked.delete(el);
      const label = ctrl.label || el.closest("label, .pl-switch");
      if (label) blocked.delete(label);
      const dspCard = el.closest(".dsp-studio-card");
      const outEl = ctrl.kind === "range"
        ? (el.closest(".dsp-row, .form-row")?.querySelector("output")
           || (el.dataset.dspKey ? root.querySelector(`[data-dsp-out="${el.dataset.dspKey}"]`) : null))
        : null;
      active = {
        el,
        label,
        kind: ctrl.kind,
        gesture: "pending",
        startX: t.clientX,
        startY: t.clientY,
        startVal: ctrl.kind === "range" ? el.value : null,
        startChecked: ctrl.kind === "checkbox" ? el.checked : null,
        origOutText: outEl ? outEl.textContent : null,
        outEl,
        dspCard,
        origPreset: dspCard?.querySelector(".dsp-presets-bar .seg.active")?.dataset.dspPreset || null,
      };
      if (ctrl.kind === "range") {
        el.dataset.touchPending = "1";
        delete el.dataset.touchScrollUntil;
      }
      activeTouchRollback = rollbackActive;
    }, { capture: true, passive: true });

    root.addEventListener("touchmove", (e) => {
      if (!active || active.gesture !== "pending" || !e.touches.length) return;
      const t = e.touches[0];
      const dx = Math.abs(t.clientX - active.startX);
      const dy = Math.abs(t.clientY - active.startY);
      if (active.kind === "range") {
        const isVertical = Boolean(active.el.classList && active.el.classList.contains("dsp-eq16-slider"));
        const slideAxis = isVertical ? dy : dx;
        const scrollAxis = isVertical ? dx : dy;
        if (scrollAxis > 6 && scrollAxis > slideAxis * 1.15) {
          rollbackActive();
        } else if (slideAxis >= 7 && slideAxis > scrollAxis * 1.15) {
          active.gesture = "slide";
          if (activeTouchRollback === rollbackActive) activeTouchRollback = null;
          delete active.el.dataset.touchPending;
          active.el.dispatchEvent(new Event("input", { bubbles: true }));
        }
      } else if (dy > 7 || Math.hypot(dx, dy) > 10) {
        rollbackActive();
      }
    }, { capture: true, passive: true });

    const finishTouch = (cancelled) => {
      if (!active) return;
      const prev = active;
      active = null;
      if (activeTouchRollback === rollbackActive) activeTouchRollback = null;
      if (cancelled && prev.gesture !== "slide") {
        active = prev;
        rollbackActive();
        active = null;
        return;
      }
      if (prev.kind === "range") {
        delete prev.el.dataset.touchPending;
        if (prev.gesture === "pending" && prev.el.value !== prev.startVal) {
          prev.el.dispatchEvent(new Event("input", { bubbles: true }));
        }
      }
    };

    root.addEventListener("touchend", () => finishTouch(false), { capture: true, passive: true });
    root.addEventListener("touchcancel", () => finishTouch(true), { capture: true, passive: true });

    root.addEventListener("input", (e) => {
      const t = e.target;
      if (active && active.el === t) {
        if (active.gesture === "pending") {
          e.stopImmediatePropagation();
          return;
        }
        if (active.gesture === "scroll") {
          e.stopImmediatePropagation();
          restoreSavedState(active);
          return;
        }
      }
      const st = getBlockedState(t);
      if (st) {
        e.stopImmediatePropagation();
        restoreSavedState(st);
      }
    }, { capture: true });

    root.addEventListener("change", (e) => {
      const t = e.target;
      if (active && active.el === t && active.gesture === "scroll") {
        e.stopImmediatePropagation();
        restoreSavedState(active);
        return;
      }
      const st = getBlockedState(t);
      if (st) {
        e.stopImmediatePropagation();
        restoreSavedState(st);
      }
    }, { capture: true });

    root.addEventListener("click", (e) => {
      const lbl = e.target instanceof Element ? e.target.closest("label, .pl-switch") : null;
      const st = getBlockedState(e.target) || getBlockedState(lbl);
      if (st) {
        e.preventDefault();
        e.stopImmediatePropagation();
        restoreSavedState(st);
      }
    }, { capture: true });
  }

  guardTouchScrollControls(tabEl);
  guardTouchScrollControls($("pluginDetailModal"));

  function resumeDspReceipt() {
    const card = $("soundDspMount")?.querySelector('[data-plugin-id="dsp"]');
    if (!card || document.hidden || !card.getClientRects().length || dspBusy || dspPushTimer) return;
    const plugin = dataState?.plugins?.find(p => p.id === "dsp" || p.uiMode === "dsp");
    if (plugin) observeDspReceipt(card, plugin);
  }
  $("dspStudioFold")?.addEventListener("toggle", resumeDspReceipt);
  document.addEventListener("visibilitychange", resumeDspReceipt);

  window.osPlugins = { refresh, syncHoliday: (holiday) => {
    updateNewYearTheme([{ id: "new_year", enabled: holiday.enabled, settings: holiday }]);
  } };
  const pluginHostTabs = [
    tabEl, $("tab-music"), $("tab-alice"), $("tab-sound"), $("tab-home"), $("tab-system")
  ].filter(Boolean);
  const anyPluginTabActive = () => pluginHostTabs.some((el) => el.classList.contains("active"));
  refresh();
  // Live status for alerts/personas/stereo/moved plugin cards; the alarm banner stays global.
  // Re-rendering the cards wipes whatever is being typed, so a live refresh is skipped
  // while the user edits a field inside any plugin card or has the persona editor open.
  function userIsEditing() {
    if (dspBusy || dspPushTimer || activeTouchRollback ||
        document.querySelector(".pl-persona-modal, [data-eq16-dragging], #tab-alice.active [data-persona-editing], [data-plugin-editing]")) return true;
    const detailModal = $("pluginDetailModal");
    if (detailModal && detailModal.style.display === "flex") return true;
    const importModal = $("pluginImportModal");
    if (importModal && importModal.style.display === "flex") return true;
    const a = document.activeElement;
    if (!a || !/^(INPUT|TEXTAREA|SELECT)$/.test(a.tagName)) return false;
    return Boolean(tabEl.contains(a) || a.closest("[data-plugin-id], #soundDspMount, #musicExtrasMount, #aliceExtrasMount, #soundExtrasMount, #screenExtrasMount, #homeExtrasMount, #systemExtrasMount"));
  }
  setInterval(() => {
    if (document.hidden) return;
    if (anyPluginTabActive() && !userIsEditing()) refresh(true);
    else refreshAlertBannerOnly();
  }, 15000);
  setInterval(() => {
    if (document.hidden || userIsEditing()) return;
    const spActive = tabEl.classList.contains("active") || $("tab-sound")?.classList.contains("active");
    if (!spActive) return;
    const sp = Array.isArray(dataState?.plugins) ? dataState.plugins.find((p) => p.id === "stereo_pair") : null;
    if (sp && sp.enabled) refresh(true);
  }, 3000);
})();
