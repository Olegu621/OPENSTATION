(() => {
  "use strict";
  const $ = (id) => document.getElementById(id);
  let items = [];
  let currentTrack = null;
  let seekDrag = false;
  let loggedIn = false;
  let pollAuthTimer = null;

  async function api(path, body) {
    const opts = body === undefined ? { credentials: "same-origin" } : {
      method: "POST", credentials: "same-origin",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body),
    };
    const r = await fetch(path, opts);
    const data = await r.json().catch(() => ({}));
    if (!r.ok || data.ok === false) throw new Error(data.error || "Ошибка Tidal");
    return data;
  }

  function showNotice(msg) {
    $("tdNotice").textContent = msg || "";
    $("tdNotice").hidden = !msg;
  }
  function fmtTime(ms) {
    const s = Math.floor(Math.max(0, ms || 0) / 1000);
    return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0");
  }
  function stopAuthPoll() {
    if (pollAuthTimer) { clearInterval(pollAuthTimer); pollAuthTimer = null; }
  }
  function renderStatus(st) {
    loggedIn = !!st.loggedIn;
    $("tdLogin").hidden = loggedIn;
    $("tdLinked").hidden = !loggedIn;
    if (loggedIn) {
      stopAuthPoll();
      $("tdDeviceBox").hidden = true;
      $("tdUserName").textContent = st.username || ("ID " + (st.userId || "Tidal"));
      $("tdUserSub").textContent = [st.countryCode, st.qualityLabel].filter(Boolean).join(" · ") || "Подключён";
      $("tdAccount").hidden = true;
    } else {
      $("tdAccount").hidden = false;
    }
    if (st.clientId && !$("tdClientId").value) $("tdClientId").value = st.clientId;
    if (st.quality) $("tdQuality").value = String(st.quality);
  }
  function renderTracks() {
    const box = $("tdTracks");
    box.replaceChildren();
    if (!items.length) {
      const p = document.createElement("p");
      p.className = "hint";
      p.textContent = loggedIn ? "Треки не найдены." : "Войдите в аккаунт Tidal, чтобы просматривать и слушать каталог.";
      box.appendChild(p);
      return;
    }
    items.forEach((tr) => {
      const row = document.createElement("div");
      row.className = "sp-row";
      const meta = document.createElement("div");
      meta.style.cssText = "flex:1;min-width:0;";
      const t = document.createElement("strong");
      t.textContent = tr.title || "Трек";
      const s = document.createElement("div");
      s.className = "hint";
      s.textContent = [tr.artist, tr.album, tr.badge].filter(Boolean).join(" · ");
      meta.append(t, s);
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "btn btn-sm btn-accent";
      btn.textContent = "Играть";
      btn.addEventListener("click", async () => {
        try {
          await api("/api/music/tidal/command", { action: "play", track: tr, queue: items });
          showNotice("");
        } catch (e) { showNotice(e.message); }
      });
      row.append(meta, btn);
      box.appendChild(row);
    });
  }
  async function loadBrowse(sec, query = "") {
    document.querySelectorAll("#tdSections .seg").forEach((b) => {
      const active = b.dataset.sec === sec;
      b.classList.toggle("active", active);
      b.setAttribute("aria-pressed", String(active));
    });
    try {
      const res = await api("/api/music/tidal/browse", { section: sec, query });
      items = Array.isArray(res.items) ? res.items : [];
      showNotice("");
      renderTracks();
    } catch (e) {
      items = [];
      showNotice(e.message);
      renderTracks();
    }
  }
  async function pollState() {
    try {
      const st = await api("/api/status");
      const m = st.music || {};
      const active = m.sourceType === "tidal" && (m.playing || m.paused || m.buffering || m.title);
      if (!active) {
        currentTrack = null;
        $("tdTransport").hidden = true;
        $("tdTitle").textContent = "Музыка Tidal";
        $("tdArtist").textContent = "Потоковое воспроизведение в FLAC / AAC через ваш аккаунт Tidal.";
        $("tdCover").hidden = true;
        return;
      }
      currentTrack = m;
      $("tdTransport").hidden = false;
      $("tdTitle").textContent = m.title || "Tidal";
      $("tdArtist").textContent = [m.artist, m.codec].filter(Boolean).join(" · ");
      if (m.coverUrl && /^https?:\/\//i.test(m.coverUrl)) {
        $("tdCover").src = m.coverUrl;
        $("tdCover").hidden = false;
      } else {
        $("tdCover").hidden = true;
      }
      $("tdPlayPause").textContent = m.playing ? "Пауза" : "Играть";
      if (!seekDrag) {
        const dur = Math.max(1000, Number(m.durationMs || 0));
        $("tdSeek").max = String(dur);
        $("tdSeek").value = String(Math.min(dur, Number(m.positionMs || 0)));
        $("tdPosition").textContent = fmtTime(m.positionMs);
        $("tdDuration").textContent = fmtTime(m.durationMs);
      }
    } catch (_) {}
  }

  $("tdAccountToggle").addEventListener("click", () => { $("tdAccount").hidden = !$("tdAccount").hidden; });
  $("tdDeviceForm").addEventListener("submit", async (e) => {
    e.preventDefault();
    stopAuthPoll();
    try {
      const res = await api("/api/music/tidal/auth", {
        mode: "device_start",
        clientId: $("tdClientId").value.trim(),
        clientSecret: $("tdClientSecret").value.trim()
      });
      $("tdUserCode").textContent = res.userCode || "";
      $("tdVerifyLink").href = res.verificationUriComplete || "https://link.tidal.com";
      $("tdDeviceBox").hidden = false;
      showNotice("Подтвердите вход по ссылке и коду выше…");
      const iv = Math.max(2000, Number(res.interval || 2) * 1000);
      pollAuthTimer = setInterval(async () => {
        try {
          const p = await api("/api/music/tidal/auth", { mode: "device_poll" });
          if (p.loggedIn) {
            renderStatus(p);
            showNotice("Tidal подключён");
            loadBrowse("discover");
          } else if (p.error) {
            stopAuthPoll();
            showNotice(p.error);
          }
        } catch (err) {
          stopAuthPoll();
          showNotice(err.message);
        }
      }, iv);
    } catch (err) { showNotice(err.message); }
  });
  $("tdTokenForm").addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      const st = await api("/api/music/tidal/auth", {
        mode: "token",
        accessToken: $("tdTokenInput").value.trim(),
        refreshToken: $("tdRefreshInput").value.trim(),
        clientId: $("tdClientId").value.trim(),
        clientSecret: $("tdClientSecret").value.trim(),
        countryCode: $("tdCountryInput").value.trim().toUpperCase()
      });
      $("tdTokenInput").value = "";
      $("tdRefreshInput").value = "";
      renderStatus(st);
      showNotice("Tidal подключён");
      loadBrowse("discover");
    } catch (err) { showNotice(err.message); }
  });
  $("tdLogout").addEventListener("click", async () => {
    stopAuthPoll();
    const st = await api("/api/music/tidal/auth", { mode: "logout" });
    renderStatus(st);
    showNotice("Вы вышли из Tidal");
  });
  $("tdQuality").addEventListener("change", async () => {
    try {
      const st = await api("/api/music/tidal/auth", { mode: "quality", quality: $("tdQuality").value });
      renderStatus(st);
    } catch (err) { showNotice(err.message); }
  });
  $("tdSections").addEventListener("click", (e) => {
    const b = e.target.closest("[data-sec]");
    if (b) loadBrowse(b.dataset.sec, $("tdSearchInput").value.trim());
  });
  $("tdSearchForm").addEventListener("submit", (e) => {
    e.preventDefault();
    loadBrowse("search", $("tdSearchInput").value.trim());
  });
  $("tdPlayWave").addEventListener("click", async () => {
    try { await api("/api/music/tidal/command", { action: "play_wave" }); showNotice(""); }
    catch (err) { showNotice(err.message); }
  });
  document.querySelectorAll("[data-td-act]").forEach((b) => {
    b.addEventListener("click", () => api("/api/music/tidal/command", { action: b.dataset.tdAct }).catch((err) => showNotice(err.message)));
  });
  $("tdLikeBtn").addEventListener("click", () => {
    if (!currentTrack || !currentTrack.trackId) return;
    api("/api/music/tidal/command", { action: currentTrack.liked ? "unlike" : "like", trackId: currentTrack.trackId })
      .catch((err) => showNotice(err.message));
  });
  $("tdSeek").addEventListener("input", () => { seekDrag = true; });
  $("tdSeek").addEventListener("change", () => {
    seekDrag = false;
    api("/api/music/tidal/command", { action: "seek", positionMs: Number($("tdSeek").value || 0) }).catch(() => {});
  });

  api("/api/music/tidal/status").then((st) => {
    renderStatus(st);
    if (st.loggedIn) loadBrowse("discover");
    else renderTracks();
  }).catch((e) => showNotice(e.message));
  pollState();
  setInterval(pollState, 2000);
})();
