(() => {
  "use strict";
  const $ = (id) => document.getElementById(id);
  let section = "discover";
  let items = [];
  let currentTrack = null;
  let seekDrag = false;
  let loggedIn = false;

  async function api(path, body) {
    const opts = body === undefined ? { credentials: "same-origin" } : {
      method: "POST", credentials: "same-origin",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body),
    };
    const r = await fetch(path, opts);
    const data = await r.json().catch(() => ({}));
    if (!r.ok || data.ok === false) throw new Error(data.error || "Ошибка Qobuz");
    return data;
  }

  function showNotice(msg) {
    $("qbNotice").textContent = msg || "";
    $("qbNotice").hidden = !msg;
  }
  function fmtTime(ms) {
    const s = Math.floor(Math.max(0, ms || 0) / 1000);
    return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0");
  }
  function renderStatus(st) {
    loggedIn = !!st.loggedIn;
    $("qbLogin").hidden = loggedIn;
    $("qbLinked").hidden = !loggedIn;
    if (loggedIn) {
      $("qbUserName").textContent = st.displayName || st.email || "Аккаунт Qobuz";
      $("qbUserSub").textContent = [st.subscription, st.qualityLabel].filter(Boolean).join(" · ") || "Подключён";
      $("qbAccount").hidden = true;
    } else {
      $("qbAccount").hidden = false;
    }
    if (st.quality) $("qbQuality").value = String(st.quality);
  }
  function renderTracks() {
    const box = $("qbTracks");
    box.replaceChildren();
    if (!items.length) {
      const p = document.createElement("p");
      p.className = "hint";
      p.textContent = loggedIn ? "Треки не найдены." : "Войдите в аккаунт Qobuz, чтобы просматривать и слушать каталог.";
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
          await api("/api/music/qobuz/command", { action: "play", track: tr, queue: items });
          showNotice("");
        } catch (e) { showNotice(e.message); }
      });
      row.append(meta, btn);
      box.appendChild(row);
    });
  }
  async function loadBrowse(sec, query = "") {
    section = sec;
    document.querySelectorAll("#qbSections .seg").forEach((b) => {
      const active = b.dataset.sec === sec;
      b.classList.toggle("active", active);
      b.setAttribute("aria-pressed", String(active));
    });
    try {
      const res = await api("/api/music/qobuz/browse", { section: sec, query });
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
      const active = m.sourceType === "qobuz" && (m.playing || m.paused || m.buffering || m.title);
      if (!active) {
        currentTrack = null;
        $("qbTransport").hidden = true;
        $("qbTitle").textContent = "Музыка Qobuz";
        $("qbArtist").textContent = "Потоковое воспроизведение в FLAC 16/44.1 — 24/192.";
        $("qbCover").hidden = true;
        return;
      }
      currentTrack = m;
      $("qbTransport").hidden = false;
      $("qbTitle").textContent = m.title || "Qobuz";
      $("qbArtist").textContent = [m.artist, m.codec].filter(Boolean).join(" · ");
      if (m.coverUrl && /^https?:\/\//i.test(m.coverUrl)) {
        $("qbCover").src = m.coverUrl;
        $("qbCover").hidden = false;
      } else {
        $("qbCover").hidden = true;
      }
      $("qbPlayPause").textContent = m.playing ? "Пауза" : "Играть";
      if (!seekDrag) {
        const dur = Math.max(1000, Number(m.durationMs || 0));
        $("qbSeek").max = String(dur);
        $("qbSeek").value = String(Math.min(dur, Number(m.positionMs || 0)));
        $("qbPosition").textContent = fmtTime(m.positionMs);
        $("qbDuration").textContent = fmtTime(m.durationMs);
      }
    } catch (_) {}
  }

  $("qbAccountToggle").addEventListener("click", () => { $("qbAccount").hidden = !$("qbAccount").hidden; });
  $("qbTokenForm").addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      const st = await api("/api/music/qobuz/auth", { mode: "token", userAuthToken: $("qbTokenInput").value.trim() });
      $("qbTokenInput").value = "";
      renderStatus(st);
      showNotice("Qobuz подключён");
      loadBrowse("discover");
    } catch (err) { showNotice(err.message); }
  });
  $("qbLoginForm").addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      const st = await api("/api/music/qobuz/auth", { mode: "login", email: $("qbEmail").value.trim(), password: $("qbPassword").value });
      $("qbPassword").value = "";
      renderStatus(st);
      showNotice("Qobuz подключён");
      loadBrowse("discover");
    } catch (err) { showNotice(err.message); }
  });
  $("qbLogout").addEventListener("click", async () => {
    const st = await api("/api/music/qobuz/auth", { mode: "logout" });
    renderStatus(st);
    showNotice("Вы вышли из Qobuz");
  });
  $("qbQuality").addEventListener("change", async () => {
    try {
      const st = await api("/api/music/qobuz/auth", { mode: "quality", quality: Number($("qbQuality").value) });
      renderStatus(st);
    } catch (err) { showNotice(err.message); }
  });
  $("qbSections").addEventListener("click", (e) => {
    const b = e.target.closest("[data-sec]");
    if (b) loadBrowse(b.dataset.sec, $("qbSearchInput").value.trim());
  });
  $("qbSearchForm").addEventListener("submit", (e) => {
    e.preventDefault();
    loadBrowse("search", $("qbSearchInput").value.trim());
  });
  $("qbPlayWave").addEventListener("click", async () => {
    try { await api("/api/music/qobuz/command", { action: "play_wave" }); showNotice(""); }
    catch (err) { showNotice(err.message); }
  });
  document.querySelectorAll("[data-qb-act]").forEach((b) => {
    b.addEventListener("click", () => api("/api/music/qobuz/command", { action: b.dataset.qbAct }).catch((err) => showNotice(err.message)));
  });
  $("qbLikeBtn").addEventListener("click", () => {
    if (!currentTrack || !currentTrack.trackId) return;
    api("/api/music/qobuz/command", { action: currentTrack.liked ? "unlike" : "like", trackId: currentTrack.trackId })
      .catch((err) => showNotice(err.message));
  });
  $("qbSeek").addEventListener("input", () => { seekDrag = true; });
  $("qbSeek").addEventListener("change", () => {
    seekDrag = false;
    api("/api/music/qobuz/command", { action: "seek", positionMs: Number($("qbSeek").value || 0) }).catch(() => {});
  });

  api("/api/music/qobuz/status").then((st) => {
    renderStatus(st);
    if (st.loggedIn) loadBrowse("discover");
    else renderTracks();
  }).catch((e) => showNotice(e.message));
  pollState();
  setInterval(pollState, 2000);
})();
