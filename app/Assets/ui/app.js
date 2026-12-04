(() => {
  const send = (payload) => {
    if (window.chrome && window.chrome.webview) {
      window.chrome.webview.postMessage(payload);
    }
  };

  const $ = (id) => document.getElementById(id);

  let patchbay = null;
  let renderDevices = [];
  let captureDevices = [];
  let sessions = [];
  let recordings = [];
  let captureTargets = [];
  let virtualCableInstalled = false;
  let running = true;
  let recordingActive = false;
  let previewSharedView = null;
  let cachedImgData = null;
  let pvFrameCount = 0;
  let pvFpsTimer = performance.now();
  let hwSpeakerPan = 0;

  const targetLeftWave = new Array(32).fill(0);
  const targetRightWave = new Array(32).fill(0);
  const smoothLeftWave = new Array(32).fill(0);
  const smoothRightWave = new Array(32).fill(0);
  const targetMicWave = new Array(32).fill(0);
  const smoothMicWave = new Array(32).fill(0);
  const targetMicSpec = new Array(16).fill(0);
  const smoothMicSpec = new Array(16).fill(0);
  const micSpecPeakHold = new Array(16).fill(0);
  let targetMicRawPeak = 0, targetMicOutPeak = 0;
  let smoothMicRawPeak = 0, smoothMicOutPeak = 0;
  const targetRecWave = new Array(22).fill(0);
  const smoothRecWave = new Array(22).fill(0);

  const ACCENTS = ["#00f5d4", "#38bdf8", "#8b5cf6", "#f43f8e", "#f59e0b", "#10b981"];

  // ========================================================
  // CUSTOM SLIDER (FlowSlider)
  // ========================================================
  class FlowSlider {
    constructor(el, onInput, onCommit) {
      this.el = el;
      this.onInput = onInput;
      this.onCommit = onCommit;
      this.min = parseFloat(el.dataset.min ?? "0");
      this.max = parseFloat(el.dataset.max ?? "100");
      this.step = parseFloat(el.dataset.step ?? "1");
      this.def = parseFloat(el.dataset.default ?? this.min);
      this.val = parseFloat(el.dataset.value ?? this.def);
      this.centerZero = el.classList.contains("center-zero");

      this.el.innerHTML = `
        <div class="csl-track">
          <div class="csl-fill"></div>
          ${this.centerZero ? '<div class="csl-center-tick"></div>' : ""}
        </div>
        <div class="csl-thumb"></div>
      `;
      this.fillEl = this.el.querySelector(".csl-fill");
      this.thumbEl = this.el.querySelector(".csl-thumb");

      const update = (clientX) => {
        const rect = this.el.getBoundingClientRect();
        if (rect.width <= 0) return;
        const pct = Math.max(0, Math.min(1, (clientX - rect.left) / rect.width));
        let raw = this.min + pct * (this.max - this.min);
        raw = Math.round(raw / this.step) * this.step;
        raw = Math.max(this.min, Math.min(this.max, Number(raw.toFixed(4))));
        if (raw !== this.val) {
          this.val = raw;
          this.render();
          if (this.onInput) this.onInput(this.val);
        }
      };

      this.el.addEventListener("pointerdown", (e) => {
        if (e.button !== 0) return;
        e.preventDefault();
        e.stopPropagation();
        this.el.setPointerCapture(e.pointerId);
        this.el.classList.add("dragging");
        update(e.clientX);
      });
      this.el.addEventListener("pointermove", (e) => {
        if (this.el.classList.contains("dragging")) update(e.clientX);
      });
      const done = (e) => {
        if (this.el.classList.contains("dragging")) {
          this.el.classList.remove("dragging");
          try { this.el.releasePointerCapture(e.pointerId); } catch {}
          if (this.onCommit) this.onCommit(this.val);
        }
      };
      this.el.addEventListener("pointerup", done);
      this.el.addEventListener("pointercancel", done);
      this.el.addEventListener("dblclick", (e) => {
        e.stopPropagation();
        this.setValue(this.def);
        if (this.onInput) this.onInput(this.val);
        if (this.onCommit) this.onCommit(this.val);
      });
      this.render();
    }

    setValue(v) {
      this.val = Math.max(this.min, Math.min(this.max, v));
      this.render();
    }

    render() {
      const pct = ((this.val - this.min) / (this.max - this.min)) * 100;
      this.thumbEl.style.left = `${pct}%`;
      if (this.centerZero) {
        if (pct >= 50) { this.fillEl.style.left = "50%"; this.fillEl.style.width = `${pct - 50}%`; }
        else { this.fillEl.style.left = `${pct}%`; this.fillEl.style.width = `${50 - pct}%`; }
      } else {
        this.fillEl.style.left = "0%";
        this.fillEl.style.width = `${pct}%`;
      }
    }
  }

  // ========================================================
  // 4-TAB FLUID NAVIGATION
  // ========================================================
  let currentScreen = "patchbay";
  function updateNavThumb(name = currentScreen) {
    const thumb = $("screenNavThumb");
    const activeBtn = document.querySelector(`#screenNav .nav-btn[data-screen="${name}"]`);
    if (!thumb || !activeBtn || !activeBtn.offsetWidth) return;
    thumb.style.width = `${activeBtn.offsetWidth}px`;
    thumb.style.transform = `translateX(${activeBtn.offsetLeft}px)`;
  }

  function switchScreen(name) {
    currentScreen = name || "patchbay";
    document.querySelectorAll("#screenNav .nav-btn").forEach((b) => b.classList.toggle("active", b.dataset.screen === currentScreen));
    updateNavThumb(currentScreen);
    $("screenPatchbay").classList.toggle("hidden", currentScreen !== "patchbay");
    $("screenSound").classList.toggle("hidden", currentScreen !== "sound");
    $("screenMic").classList.toggle("hidden", currentScreen !== "mic");
    $("screenRecorder").classList.toggle("hidden", currentScreen !== "recorder");
    send({ type: "setRecorderPreviewActive", active: currentScreen === "recorder" });
    if (currentScreen === "patchbay") { scheduleWires(); startWaveLoop(); }
    if (currentScreen === "sound") { syncSoundControls(); drawEqCurve(); startSpectrumLoop(); }
    if (currentScreen === "mic") { syncMicControls(); drawMicEqCurve(); startMicLoop(); }
    if (currentScreen === "recorder") {
      send({ type: "refreshCaptureTargets" });
      renderRecorderScreen();
      startRecWaveLoop();
    }
  }
  document.querySelectorAll("#screenNav .nav-btn").forEach((btn) => {
    btn.addEventListener("click", () => switchScreen(btn.dataset.screen));
  });
  window.addEventListener("resize", () => updateNavThumb());
  document.fonts?.ready?.then(() => updateNavThumb());
  setTimeout(() => updateNavThumb(), 0);

  // Flush Perimeter Edge Resize (6px sides, 12px corners) + Titlebar Drag
  let isWindowMaximized = false;
  const getEdgeHit = (e) => {
    if (isWindowMaximized) return null;
    const EDGE = 6;
    const CORNER = 12;
    const x = e.clientX, y = e.clientY, w = window.innerWidth, h = window.innerHeight;
    if (x <= CORNER && y <= CORNER) return { ht: 13, cur: "nwse-resize" };
    if (x >= w - CORNER && y <= CORNER && !e.target?.closest?.("button")) return { ht: 14, cur: "nesw-resize" };
    if (x <= CORNER && y >= h - CORNER) return { ht: 16, cur: "nesw-resize" };
    if (x >= w - CORNER && y >= h - CORNER) return { ht: 17, cur: "nwse-resize" };
    if (x <= EDGE) return { ht: 10, cur: "ew-resize" };
    if (x >= w - EDGE) return { ht: 11, cur: "ew-resize" };
    if (y <= EDGE) return { ht: 12, cur: "ns-resize" };
    if (y >= h - EDGE) return { ht: 15, cur: "ns-resize" };
    return null;
  };
  document.addEventListener("mousemove", (e) => {
    const hit = getEdgeHit(e);
    document.body.style.cursor = hit ? hit.cur : "";
  });
  document.addEventListener("mousedown", (e) => {
    if (e.button !== 0) return;
    const hit = getEdgeHit(e);
    if (hit) {
      e.preventDefault();
      e.stopPropagation();
      send({ type: "windowResize", ht: hit.ht });
    }
  }, true);

  // Titlebar Controls (drag from anywhere empty on #titlebar below outer 5px resize edge)
  $("titlebar").addEventListener("mousedown", (e) => {
    if (e.button !== 0 || getEdgeHit(e)) return;
    if (e.target.closest("button, .screen-nav, .flow-dd, input, select, a")) return;
    e.preventDefault();
    send({ type: "windowDrag" });
  });
  $("titlebar").addEventListener("dblclick", (e) => {
    if (getEdgeHit(e)) return;
    if (e.target.closest("button, .screen-nav, .flow-dd, input, select, a")) return;
    send({ type: "windowMaximize" });
  });
  $("pinBtn").addEventListener("click", () => send({ type: "togglePin" }));
  $("minBtn").addEventListener("click", () => send({ type: "windowMinimize" }));
  $("maxBtn").addEventListener("click", () => send({ type: "windowMaximize" }));
  $("closeBtn").addEventListener("click", () => send({ type: "windowClose" }));
  $("installDriverPill").addEventListener("click", () => send({ type: "installVirtualCable" }));

  function syncTopMuteButtons() {
    if (!patchbay) return;
    const media = patchbay.sources.filter((s) => s.kind !== 3);
    const mics = patchbay.sources.filter((s) => s.kind === 3);
    const audioMuted = media.length > 0 && media.every((s) => !!s.muted);
    const micMuted = mics.length > 0 && mics.every((s) => !!s.muted);
    const hearOn = !!patchbay.dsp?.micMonitorSelf;

    $("topAudioMuteBtn").classList.toggle("muted", audioMuted);
    $("topAudioMuteLabel").textContent = audioMuted ? "Muted" : "Audio";

    $("topHearBtn").classList.toggle("hear-active", hearOn);
    $("topHearBtn").classList.toggle("muted", !hearOn);
    $("topHearLabel").textContent = hearOn ? "Hear" : "Muted";

    $("topMicMuteBtn").classList.toggle("muted", micMuted);
    $("topMicMuteLabel").textContent = micMuted ? "Muted" : "Mic";
  }

  $("topAudioMuteBtn").addEventListener("click", () => {
    send({ type: "toggleAudioMute" });
  });

  $("topHearBtn").addEventListener("click", () => {
    if (!patchbay) return;
    ensureMicNode();
    patchbay.dsp.micMonitorSelf = !patchbay.dsp.micMonitorSelf;
    syncTopMuteButtons();
    syncMicControls();
    pushPatchbay();
  });

  $("topMicMuteBtn").addEventListener("click", () => {
    send({ type: "toggleMicMute" });
  });

  $("engineToggleBtn").addEventListener("click", () => {
    const want = !running;
    if (patchbay) { patchbay.autoStartEngine = want; pushPatchbay(); }
    send({ type: "toggleEngine", start: want });
  });

  $("trayToggle").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.minimizeToTray = !patchbay.minimizeToTray;
    $("trayToggle").classList.toggle("on", patchbay.minimizeToTray);
    pushPatchbay();
  });

  function pushPatchbay() {
    if (!patchbay) return;
    syncTopMuteButtons();
    send({ type: "updatePatchbay", patchbay });
  }

  // ========================================================
  // ADD SOURCE / ADD OUTPUT POPOVERS
  // ========================================================
  function closePopovers() {
    $("addSourceMenu").classList.add("hidden");
    $("addOutputMenu").classList.add("hidden");
  }
  document.addEventListener("click", closePopovers);

  $("addSourceBtn").addEventListener("click", (e) => {
    e.stopPropagation();
    const menu = $("addSourceMenu");
    const wasHidden = menu.classList.contains("hidden");
    closePopovers();
    if (!wasHidden) return;

    menu.innerHTML = `<div class="pop-section-label">Running Apps</div>`;
    if (sessions.length === 0) {
      const empty = document.createElement("div");
      empty.className = "pop-item";
      empty.style.opacity = "0.6";
      empty.style.cursor = "default";
      empty.textContent = "Play an app (Spotify, Chrome...) to see it here";
      menu.appendChild(empty);
    } else {
      sessions.forEach((s, idx) => {
        const btn = document.createElement("button");
        btn.className = "pop-item";
        const ico = s.iconDataUrl
          ? `<img src="${s.iconDataUrl}" alt="" />`
          : `<span class="pop-ico">♪</span>`;
        btn.innerHTML = `${ico}<span>${escapeHtml(s.displayName || s.processName)}</span>`;
        btn.addEventListener("click", (ev) => {
          ev.stopPropagation();
          addProcessSourceNode(s, idx);
          closePopovers();
        });
        menu.appendChild(btn);
      });
    }

    const sysLbl = document.createElement("div");
    sysLbl.className = "pop-section-label";
    sysLbl.textContent = "System & Mics";
    menu.appendChild(sysLbl);

    const addSysBtn = (title, sub, kind, devId, excl, accent) => {
      const b = document.createElement("button");
      b.className = "pop-item";
      b.innerHTML = `<span class="pop-ico" style="color:${accent}">●</span><span>${escapeHtml(title)}</span>`;
      b.addEventListener("click", (ev) => {
        ev.stopPropagation();
        if (!patchbay || patchbay.sources.length >= 8) return showToast("Max 8 source nodes reached", "error");
        patchbay.sources.push({
          id: "src_" + Date.now() + "_" + Math.floor(Math.random() * 999),
          kind, title, subtitle: sub, processName: "", deviceId: devId, excludeExe: excl,
          volume: 0.9, pan: 0, muted: false, accent,
          x: 42 + (patchbay.sources.length % 2) * 20,
          y: Math.min(410, 32 + patchbay.sources.length * 105),
          connections: patchbay.outputs[0] ? [patchbay.outputs[0].id] : []
        });
        renderPatchbay();
        syncSoundControls();
        syncMicControls();
        renderRecorderScreen();
        pushPatchbay();
        closePopovers();
      });
      menu.appendChild(b);
    };

    addSysBtn("All Desktop (Voice Excluded)", "Everything except voice chat", 1, "", "Discord.exe", "#00f5d4");
    addSysBtn("All Desktop (Pure)", "Full system audio", 1, "", "", "#38bdf8");
    captureDevices.forEach((d) => addSysBtn(d.name, "Microphone Input", 3, d.id, "", "#f59e0b"));
    menu.classList.remove("hidden");
  });

  function addProcessSourceNode(s, idx) {
    if (!patchbay) return;
    if (patchbay.sources.length >= 8) return showToast("Max 8 source nodes reached", "error");
    const procName = (s.processName || "").toLowerCase();
    const existing = patchbay.sources.find((x) => x.kind === 0 && (x.processName || "").toLowerCase() === procName);
    if (existing) return showToast(`${s.displayName || s.processName} is already in Audio Playground`);

    const accent = ACCENTS[idx % ACCENTS.length];
    const colOffset = patchbay.sources.length >= 4 ? 290 : 0;
    const rowIdx = patchbay.sources.length % 4;
    patchbay.sources.push({
      id: "src_" + Date.now() + "_" + Math.floor(Math.random() * 999),
      kind: 0,
      title: s.displayName || s.processName,
      subtitle: s.processName,
      processName: s.processName,
      deviceId: "",
      excludeExe: "",
      volume: 0.9,
      pan: 0,
      muted: false,
      accent,
      iconDataUrl: s.iconDataUrl || "",
      x: 42 + colOffset,
      y: 32 + rowIdx * 118,
      connections: patchbay.outputs[0] ? [patchbay.outputs[0].id] : []
    });
    renderPatchbay();
    syncSoundControls();
    renderRecorderScreen();
    pushPatchbay();
  }

  $("addOutputBtn").addEventListener("click", (e) => {
    e.stopPropagation();
    const menu = $("addOutputMenu");
    const wasHidden = menu.classList.contains("hidden");
    closePopovers();
    if (!wasHidden) return;

    menu.innerHTML = `<div class="pop-section-label">Audio Output Devices</div>`;
    renderDevices.forEach((d, idx) => {
      const b = document.createElement("button");
      b.className = "pop-item";
      b.innerHTML = `<span class="pop-ico" style="color:${ACCENTS[(idx + 2) % ACCENTS.length]}">◉</span><span>${escapeHtml(d.name)}</span>`;
      b.addEventListener("click", () => {
        if (!patchbay) return;
        const hwCount = patchbay.outputs.filter((o) => !o.isRecorder).length;
        if (hwCount >= 4) return showToast("Max 4 hardware/virtual outputs", "error");
        patchbay.outputs.push({
          id: "out_" + Date.now(),
          isRecorder: false,
          title: d.isVirtualCable ? "Virtual Mic" : d.name.split("(")[0].trim(),
          subtitle: d.name,
          deviceId: d.id,
          volume: 1.0,
          muted: false,
          enabled: true,
          accent: ACCENTS[(idx + 2) % ACCENTS.length],
          x: 720,
          y: Math.min(410, 40 + patchbay.outputs.length * 120)
        });
        renderPatchbay();
        pushPatchbay();
        closePopovers();
      });
      menu.appendChild(b);
    });
    menu.classList.remove("hidden");
  });

  $("autoArrangeBtn").addEventListener("click", () => {
    if (!patchbay) return;
    const canvas = $("patchbayCanvas");
    const cw = canvas.clientWidth || 1080;
    const ch = canvas.clientHeight || 540;
    const srcGap = Math.max(120, Math.floor((ch - 40) / Math.max(1, patchbay.sources.length)));
    patchbay.sources.forEach((s, i) => {
      s.x = 40;
      s.y = Math.min(ch - 140, 26 + i * Math.min(148, srcGap));
    });
    const outGap = Math.max(120, Math.floor((ch - 40) / Math.max(1, patchbay.outputs.length)));
    patchbay.outputs.forEach((o, i) => {
      o.x = Math.max(420, cw - 308);
      o.y = Math.min(ch - 140, 26 + i * Math.min(148, outGap));
    });
    renderPatchbay();
    pushPatchbay();
  });

  // ========================================================
  // NODE PATCHBAY RENDERER, DRAGGING & WIRE ROUTING
  // ========================================================
  const nodesLayer = $("nodesLayer");
  const wireLayer = $("wireLayer");
  const nodeCache = new Map(); // nodeId -> { card, model, isSource, bars, height, idle }
  let wiringFromSourceId = null;
  let tempWireMouse = null;
  let wireRafPending = false;

  function scheduleWires() {
    if (wireRafPending) return;
    wireRafPending = true;
    requestAnimationFrame(() => {
      wireRafPending = false;
      drawWires();
    });
  }

  function renderPatchbay() {
    if (!patchbay) return;
    nodesLayer.innerHTML = "";
    nodeCache.clear();

    const makeBarsHtml = () => {
      let h = "";
      for (let i = 0; i < 22; i++) h += `<div class="node-bar"></div>`;
      return h;
    };

    patchbay.sources.forEach((src, sIdx) => {
      const card = document.createElement("div");
      card.className = "node-card";
      card.dataset.nodeId = src.id;
      card.dataset.srcIdx = String(sIdx);
      card.style.transform = `translate3d(${src.x}px, ${src.y}px, 0)`;
      card.style.setProperty("--node-accent", src.accent || "#00f5d4");

      const matchedSess = src.kind === 0
        ? sessions.find((x) => (x.processName || "").toLowerCase() === (src.processName || "").toLowerCase())
        : null;
      const iconUrl = src.iconDataUrl || matchedSess?.iconDataUrl || "";
      const badgeInner = iconUrl
        ? `<img src="${iconUrl}" alt="" />`
        : src.kind === 3
          ? `<svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="${src.accent}" stroke-width="2.2"><path d="M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3Z"/><path d="M19 10v2a7 7 0 0 1-14 0v-2"/></svg>`
          : `<svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="${src.accent}" stroke-width="2.2"><polygon points="12 2 2 7 12 12 22 7 12 2"/><polyline points="2 17 12 22 22 17"/></svg>`;

      card.innerHTML = `
        <div class="node-head">
          <div class="node-id-group">
            <div class="node-badge">${badgeInner}</div>
            <div class="node-titles">
              <div class="node-title">${escapeHtml(src.title)}</div>
              <div class="node-sub">${escapeHtml(src.subtitle)}</div>
            </div>
          </div>
          <div class="node-actions">
            <button class="node-circle-btn mute-toggle ${src.muted ? "muted" : ""}" data-tip="Mute Source">
              <svg width="12" height="12" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2"><polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5"/>${src.muted ? '<line x1="23" y1="9" x2="17" y2="15"/><line x1="17" y1="9" x2="23" y2="15"/>' : '<path d="M15.54 8.46a5 5 0 0 1 0 7.07"/>'}</svg>
            </button>
            ${patchbay.sources.length > 1 ? `<button class="node-circle-btn remove-btn" data-tip="Remove Node">✕</button>` : ""}
          </div>
        </div>
        <div class="node-bars">${makeBarsHtml()}</div>
        <div class="node-slider-row">
          <div class="custom-slider" data-min="0" data-max="200" data-step="1" data-default="100" data-value="${Math.round(src.volume * 100)}"></div>
          <span class="node-vol-val">${Math.round(src.volume * 100)}%</span>
        </div>
        <div class="port-dot out" data-tip="Drag to an Output node to route audio"></div>
      `;

      wireNodeInteractions(card, src, true);
      nodesLayer.appendChild(card);
      nodeCache.set(src.id, {
        card,
        model: src,
        isSource: true,
        slotIdx: sIdx,
        bars: card.querySelectorAll(".node-bar"),
        height: card.offsetHeight || 128,
        waveSmooth: new Float32Array(22).fill(0.14),
        waveTarget: new Float32Array(22),
        waveRendered: new Float32Array(22).fill(0.14),
        hasActivity: false,
        idle: true
      });
    });

    let hwIdx = 0;
    patchbay.outputs.forEach((out) => {
      const card = document.createElement("div");
      card.className = "node-card";
      card.dataset.nodeId = out.id;
      const curHwIdx = out.isRecorder ? -1 : hwIdx;
      if (out.isRecorder) card.dataset.recNode = "1";
      else card.dataset.outIdx = String(hwIdx++);

      card.style.transform = `translate3d(${out.x}px, ${out.y}px, 0)`;
      card.style.setProperty("--node-accent", out.accent || "#8b5cf6");

      const badgeInner = out.isRecorder
        ? `<svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="${out.accent}" stroke-width="2.2"><circle cx="12" cy="12" r="8"/><circle cx="12" cy="12" r="3" fill="${out.accent}"/></svg>`
        : `<svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="${out.accent}" stroke-width="2.2"><polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5"/><path d="M15.54 8.46a5 5 0 0 1 0 7.07"/><path d="M19.07 4.93a10 10 0 0 1 0 14.14"/></svg>`;

      const actionHtml = out.isRecorder
        ? `<button class="node-circle-btn rec-node-btn ${recordingActive ? "rec-on" : ""}" data-tip="Start / Stop WAV Recording">●</button>`
        : `<button class="node-circle-btn mute-toggle ${out.muted ? "muted" : ""}" data-tip="Mute Output">
             <svg width="12" height="12" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2"><polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5"/>${out.muted ? '<line x1="23" y1="9" x2="17" y2="15"/><line x1="17" y1="9" x2="23" y2="15"/>' : '<path d="M15.54 8.46a5 5 0 0 1 0 7.07"/>'}</svg>
           </button>
           ${patchbay.outputs.filter((x) => !x.isRecorder).length > 1 ? `<button class="node-circle-btn remove-btn" data-tip="Remove Output">✕</button>` : ""}`;

      const sliderHtml = out.isRecorder
        ? `<div class="node-slider-row"><span class="node-sub" style="flex:1;">Click ● to record wired sources</span><span class="node-vol-val" id="recNodeClock">00:00</span></div>`
        : `<div class="node-slider-row">
             <div class="custom-slider" data-min="0" data-max="150" data-step="1" data-default="100" data-value="${Math.round(out.volume * 100)}"></div>
             <span class="node-vol-val">${Math.round(out.volume * 100)}%</span>
           </div>`;

      card.innerHTML = `
        <div class="port-dot in" data-tip="Drop wire here"></div>
        <div class="node-head">
          <div class="node-id-group">
            <div class="node-badge">${badgeInner}</div>
            <div class="node-titles">
              <div class="node-title">${escapeHtml(out.title)}</div>
              <div class="node-sub">${escapeHtml(out.subtitle)}</div>
            </div>
          </div>
          <div class="node-actions">${actionHtml}</div>
        </div>
        <div class="node-bars">${makeBarsHtml()}</div>
        ${sliderHtml}
      `;

      wireNodeInteractions(card, out, false);
      nodesLayer.appendChild(card);
      nodeCache.set(out.id, {
        card,
        model: out,
        isSource: false,
        slotIdx: curHwIdx,
        bars: card.querySelectorAll(".node-bar"),
        recBtn: card.querySelector(".rec-node-btn"),
        recClock: card.querySelector("#recNodeClock"),
        height: card.offsetHeight || 128,
        waveSmooth: new Float32Array(22).fill(0.14),
        waveTarget: new Float32Array(22),
        waveRendered: new Float32Array(22).fill(0.14),
        hasActivity: false,
        idle: true
      });
    });

    scheduleWires();
    startWaveLoop();
  }

  function wireNodeInteractions(card, model, isSource) {
    const head = card.querySelector(".node-head");
    head.addEventListener("pointerdown", (e) => {
      if (e.target.closest("button")) return;
      if (e.button !== 0) return;
      e.preventDefault();
      card.classList.add("dragging");
      head.setPointerCapture(e.pointerId);
      const startX = e.clientX, startY = e.clientY;
      const origX = model.x, origY = model.y;
      const canvasRect = $("patchbayCanvas").getBoundingClientRect();
      const cardW = 264;
      const cardH = card.offsetHeight || 128;

      const onMove = (mv) => {
        const nx = Math.max(14, Math.min(canvasRect.width - cardW - 14, origX + (mv.clientX - startX)));
        const ny = Math.max(12, Math.min(canvasRect.height - cardH - 12, origY + (mv.clientY - startY)));
        model.x = Math.round(nx);
        model.y = Math.round(ny);
        card.style.transform = `translate3d(${model.x}px, ${model.y}px, 0)`;
        scheduleWires();
      };
      const onUp = () => {
        card.classList.remove("dragging");
        head.removeEventListener("pointermove", onMove);
        head.removeEventListener("pointerup", onUp);
        pushPatchbay();
      };
      head.addEventListener("pointermove", onMove);
      head.addEventListener("pointerup", onUp);
    });

    // Mute
    const muteBtn = card.querySelector(".mute-toggle");
    if (muteBtn) {
      muteBtn.addEventListener("click", (e) => {
        e.stopPropagation();
        model.muted = !model.muted;
        renderPatchbay();
        syncSoundControls();
        pushPatchbay();
      });
    }

    // Recorder button on Recording node
    const recBtn = card.querySelector(".rec-node-btn");
    if (recBtn) {
      recBtn.addEventListener("click", (e) => {
        e.stopPropagation();
        send({ type: recordingActive ? "stopRecording" : "startRecording" });
      });
    }

    // Remove button
    const remBtn = card.querySelector(".remove-btn");
    if (remBtn) {
      remBtn.addEventListener("click", (e) => {
        e.stopPropagation();
        if (isSource) {
          patchbay.sources = patchbay.sources.filter((x) => x.id !== model.id);
        } else {
          patchbay.outputs = patchbay.outputs.filter((x) => x.id !== model.id);
          patchbay.sources.forEach((s) => { s.connections = s.connections.filter((cid) => cid !== model.id); });
        }
        renderPatchbay();
        syncSoundControls();
        syncMicControls();
        renderRecorderScreen();
        pushPatchbay();
      });
    }

    // Slider
    const slEl = card.querySelector(".custom-slider");
    const valEl = card.querySelector(".node-vol-val");
    if (slEl) {
      new FlowSlider(
        slEl,
        (v) => {
          model.volume = v / 100;
          if (valEl) valEl.textContent = `${Math.round(v)}%`;
          pushPatchbay();
        }
      );
    }

    // Port wiring drag
    if (isSource) {
      const outPort = card.querySelector(".port-dot.out");
      outPort.addEventListener("pointerdown", (e) => {
        e.stopPropagation();
        e.preventDefault();
        wiringFromSourceId = model.id;
        const canvasRect = $("patchbayCanvas").getBoundingClientRect();
        tempWireMouse = { x: e.clientX - canvasRect.left, y: e.clientY - canvasRect.top };
        const inTargets = [];
        nodeCache.forEach((entry, id) => {
          if (!entry.isSource) {
            const port = entry.card.querySelector(".port-dot.in");
            if (port) {
              inTargets.push({
                id, port,
                cx: canvasRect.left + entry.model.x,
                cy: canvasRect.top + entry.model.y + entry.height * 0.5
              });
            }
          }
        });

        const onMove = (mv) => {
          tempWireMouse = { x: mv.clientX - canvasRect.left, y: mv.clientY - canvasRect.top };
          for (let i = 0; i < inTargets.length; i++) {
            const t = inTargets[i];
            t.port.classList.toggle("snap", Math.hypot(mv.clientX - t.cx, mv.clientY - t.cy) < 26);
          }
          scheduleWires();
        };

        const onUp = (up) => {
          window.removeEventListener("pointermove", onMove);
          window.removeEventListener("pointerup", onUp);
          let targetOutId = null;
          for (let i = 0; i < inTargets.length; i++) {
            const t = inTargets[i];
            t.port.classList.remove("snap");
            if (Math.hypot(up.clientX - t.cx, up.clientY - t.cy) < 30) targetOutId = t.id;
          }

          if (targetOutId && wiringFromSourceId) {
            const srcObj = patchbay.sources.find((s) => s.id === wiringFromSourceId);
            if (srcObj && !srcObj.connections.includes(targetOutId)) {
              srcObj.connections.push(targetOutId);
              renderRecorderScreen();
              pushPatchbay();
            }
          }
          wiringFromSourceId = null;
          tempWireMouse = null;
          scheduleWires();
        };

        window.addEventListener("pointermove", onMove);
        window.addEventListener("pointerup", onUp);
      });
    }
  }

  function getPortCenter(nodeId, isOut) {
    const entry = nodeCache.get(nodeId);
    if (!entry) return null;
    return {
      x: entry.model.x + (isOut ? 264 : 0),
      y: entry.model.y + (entry.height * 0.5)
    };
  }

  function makeBezier(p1, p2) {
    const dx = Math.max(55, Math.abs(p2.x - p1.x) * 0.48);
    return `M ${p1.x} ${p1.y} C ${p1.x + dx} ${p1.y}, ${p2.x - dx} ${p2.y}, ${p2.x} ${p2.y}`;
  }

  function drawWires() {
    if (!patchbay) return;
    let svgHtml = "";

    patchbay.sources.forEach((src) => {
      const p1 = getPortCenter(src.id, true);
      if (!p1) return;
      const color = src.accent || "#00f5d4";

      (src.connections || []).forEach((outId) => {
        const p2 = getPortCenter(outId, false);
        if (!p2) return;
        const d = makeBezier(p1, p2);
        svgHtml += `
          <g data-src="${src.id}" data-out="${outId}">
            <path class="wire-hit" d="${d}" />
            <path class="wire-glow" d="${d}" stroke="${color}" />
            <path class="wire-path" d="${d}" stroke="${src.muted ? '#475569' : color}" />
            <path class="wire-flow" d="${d}" stroke="${src.muted ? '#64748b' : '#ffffff'}" />
          </g>
        `;
      });
    });

    if (wiringFromSourceId && tempWireMouse) {
      const p1 = getPortCenter(wiringFromSourceId, true);
      if (p1) {
        const d = makeBezier(p1, tempWireMouse);
        svgHtml += `<path class="wire-path" d="${d}" stroke="#00f5d4" stroke-dasharray="6 6" />`;
      }
    }

    wireLayer.innerHTML = svgHtml;
    wireLayer.querySelectorAll(".wire-hit").forEach((hit) => {
      hit.addEventListener("click", (e) => {
        e.stopPropagation();
        const g = hit.parentElement;
        const sId = g.dataset.src, oId = g.dataset.out;
        const src = patchbay.sources.find((x) => x.id === sId);
        if (src) {
          src.connections = src.connections.filter((c) => c !== oId);
          scheduleWires();
          renderRecorderScreen();
          pushPatchbay();
        }
      });
    });
  }

  window.addEventListener("resize", scheduleWires);

  // ========================================================
  // SOUND & EQ SCREEN + L/R SPATIAL PANNING
  // ========================================================
  let spatialTargetId = "master";

  function sourceIconHtml(src) {
    const matched = src.kind === 0
      ? sessions.find((x) => (x.processName || "").toLowerCase() === (src.processName || "").toLowerCase())
      : null;
    const url = src.iconDataUrl || matched?.iconDataUrl || "";
    if (url) return `<img src="${url}" alt="" />`;
    if (src.kind === 3) {
      return `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="${src.accent || "#f59e0b"}" stroke-width="2.2"><path d="M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3Z"/><path d="M19 10v2a7 7 0 0 1-14 0v-2"/></svg>`;
    }
    if (src.kind === 1) {
      return `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="${src.accent || "#00f5d4"}" stroke-width="2.2"><rect x="2" y="3" width="20" height="14" rx="2"/><line x1="8" y1="21" x2="16" y2="21"/><line x1="12" y1="17" x2="12" y2="21"/></svg>`;
    }
    return `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="${src.accent || "#38bdf8"}" stroke-width="2.2"><polygon points="12 2 2 7 12 12 22 7 12 2"/><polyline points="2 17 12 22 22 17"/></svg>`;
  }

  function updatePresetHighlight() {
    if (!patchbay) return;
    const d = patchbay.dsp;
    const midDb = d.midDb ?? 0;
    const clarDb = d.clarityDb ?? 0;
    const wPct = Math.round((d.stereoWidth ?? 1.0) * 100);
    const lPct = Math.round((d.loudness || 0) * 100);
    const aPct = Math.round((d.ambience || 0) * 100);
    const sPct = Math.round((d.surround || 0) * 100);
    const ePct = Math.round((d.extremeLoudness || 0) * 100);
    document.querySelectorAll(".preset-btn").forEach((btn) => {
      const [b, m, cl, t, l, amb, surr, extL, w] = btn.dataset.preset.split(",").map(Number);
      const match = Math.abs(d.bassDb - b) < 0.3 && Math.abs(midDb - m) < 0.3 && Math.abs(clarDb - cl) < 0.3 &&
                    Math.abs(d.trebleDb - t) < 0.3 && Math.abs(lPct - l) <= 2 && Math.abs(aPct - amb) <= 2 &&
                    Math.abs(sPct - surr) <= 2 && Math.abs(ePct - extL) <= 2 && Math.abs(wPct - (w ?? 100)) <= 3;
      btn.classList.toggle("active", match);
    });
  }

  function formatPanReadout(panVal) {
    const p = Math.max(-1, Math.min(1, panVal || 0));
    const lPct = p <= 0 ? 100 : Math.round(Math.pow(1 - p, 1.35) * 100);
    const rPct = p >= 0 ? 100 : Math.round(Math.pow(1 + p, 1.35) * 100);
    if (Math.abs(p) < 0.03) return `CENTER (L 100% | R 100%)`;
    if (p < 0) return `${Math.round(-p * 100)}% LEFT (L ${lPct}% | R ${rPct}%)`;
    return `${Math.round(p * 100)}% RIGHT (L ${lPct}% | R ${rPct}%)`;
  }

  const slBass = new FlowSlider($("bassSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.bassDb = v;
    $("bassVal").textContent = `${v > 0 ? "+" : ""}${v} dB`;
    updatePresetHighlight();
    drawEqCurve();
    pushPatchbay();
  });

  const slMid = new FlowSlider($("midSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.midDb = v;
    $("midVal").textContent = `${v > 0 ? "+" : ""}${v} dB`;
    updatePresetHighlight();
    drawEqCurve();
    pushPatchbay();
  });

  const slClarity = new FlowSlider($("claritySlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.clarityDb = v;
    $("clarityVal").textContent = `${v > 0 ? "+" : ""}${v} dB`;
    updatePresetHighlight();
    drawEqCurve();
    pushPatchbay();
  });

  const slTreble = new FlowSlider($("trebleSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.trebleDb = v;
    $("trebleVal").textContent = `${v > 0 ? "+" : ""}${v} dB`;
    updatePresetHighlight();
    drawEqCurve();
    pushPatchbay();
  });

  const slLoudness = new FlowSlider($("loudnessSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.loudness = v / 100;
    $("loudnessVal").textContent = `${Math.round(v)}%`;
    updatePresetHighlight();
    drawEqCurve();
    pushPatchbay();
  });

  const slAmbience = new FlowSlider($("ambienceSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.ambience = v / 100;
    $("ambienceVal").textContent = `${Math.round(v)}%`;
    updatePresetHighlight();
    pushPatchbay();
  });

  const slSurround = new FlowSlider($("surroundSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.surround = v / 100;
    $("surroundVal").textContent = `${Math.round(v)}%`;
    updatePresetHighlight();
    pushPatchbay();
  });

  const slExtLoud = new FlowSlider($("extLoudSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.extremeLoudness = v / 100;
    $("extLoudVal").textContent = `${Math.round(v)}%`;
    updatePresetHighlight();
    pushPatchbay();
  });

  function updateWidthSnapHighlight(wPct) {
    document.querySelectorAll(".stage-snap").forEach((b) => {
      b.classList.toggle("active", Math.abs(Number(b.dataset.width) - wPct) <= 4);
    });
  }

  const slWidth = new FlowSlider($("widthSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.stereoWidth = v / 100;
    $("widthVal").textContent = `${Math.round(v)}%`;
    updateWidthSnapHighlight(v);
    updatePresetHighlight();
    pushPatchbay();
  });

  document.querySelectorAll(".stage-snap").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (!patchbay) return;
      const w = Number(btn.dataset.width ?? 100);
      patchbay.dsp.stereoWidth = w / 100;
      slWidth.setValue(w);
      $("widthVal").textContent = `${Math.round(w)}%`;
      updateWidthSnapHighlight(w);
      updatePresetHighlight();
      pushPatchbay();
    });
  });

  $("eqBypassBtn").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.dsp.eqBypass = !patchbay.dsp.eqBypass;
    syncSoundControls();
    pushPatchbay();
  });

  $("swapLrBtn").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.dsp.swapLR = !patchbay.dsp.swapLR;
    syncSoundControls();
    pushPatchbay();
  });

  $("monoSumBtn").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.dsp.monoSum = !patchbay.dsp.monoSum;
    syncSoundControls();
    pushPatchbay();
  });

  function getMonView() {
    const mv = patchbay?.dsp?.monitorView;
    if (mv === "speakers") return "speakers";
    if (mv === "listener") return "listener";
    return "both";
  }

  function sendHwBalance() {
    if (!patchbay) return;
    send({
      type: "setHwBalance",
      deviceId: patchbay.dsp.hwMonitorDeviceId || "",
      pan: hwSpeakerPan,
      soloMode: 0,
      hwMuted: false,
    });
  }

  setupFlowDropdown("lrSourceDd", "lrSourceMenu");
  setupFlowDropdown("lrDestDd", "lrDestMenu");

  const LR_DEST_OPTIONS = [
    {
      val: "both",
      label: "Both (Listeners + Me)",
      sub: "DEFAULT",
      ico: `<svg width="12" height="12" viewBox="0 0 24 24" fill="none" stroke="#00f5d4" stroke-width="2.2"><path d="M3 18v-6a9 9 0 0 1 18 0v6"/><path d="M21 19a2 2 0 0 1-2 2h-1a2 2 0 0 1-2-2v-3a2 2 0 0 1 2-2h3z"/><path d="M3 19a2 2 0 0 0 2 2h1a2 2 0 0 0 2-2v-3a2 2 0 0 0-2-2H3z"/></svg>`
    },
    {
      val: "listener",
      label: "Listeners Only",
      sub: "VIRTUAL MIC",
      ico: `<svg width="12" height="12" viewBox="0 0 24 24" fill="none" stroke="#8b5cf6" stroke-width="2.2"><path d="M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3Z"/><path d="M19 10v2a7 7 0 0 1-14 0v-2"/></svg>`
    },
    {
      val: "speakers",
      label: "My Speakers Only",
      sub: "HARDWARE",
      ico: `<svg width="12" height="12" viewBox="0 0 24 24" fill="none" stroke="#38bdf8" stroke-width="2.2"><polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5"/><path d="M15.54 8.46a5 5 0 0 1 0 7.07"/></svg>`
    },
  ];

  function renderLrDropdowns() {
    if (!patchbay) return;
    const view = getMonView();

    // Apply-To dropdown with Icons
    const destMenu = $("lrDestMenu");
    destMenu.innerHTML = "";
    LR_DEST_OPTIONS.forEach((opt) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "flow-dd-opt" + (view === opt.val ? " active" : "");
      btn.innerHTML = `<span class="flow-dd-opt-main"><span class="dd-ico">${opt.ico}</span><span>${escapeHtml(opt.label)}</span></span><span class="flow-dd-opt-sub">${escapeHtml(opt.sub)}</span>`;
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        closeAllFlowDropdowns();
        patchbay.dsp.monitorView = opt.val;
        if (opt.val === "both" && spatialTargetId === "master") {
          hwSpeakerPan = patchbay.dsp.masterPan || 0;
          sendHwBalance();
        }
        syncSoundControls();
        pushPatchbay();
      });
      destMenu.appendChild(btn);
    });
    const matchedDest = LR_DEST_OPTIONS.find((o) => o.val === view) || LR_DEST_OPTIONS[0];
    $("lrDestIco").innerHTML = matchedDest.ico;
    $("lrDestLabel").textContent = matchedDest.label;

    // Source dropdown with Icons on menu items & trigger
    if (spatialTargetId !== "master" && !patchbay.sources.some((s) => s.id === spatialTargetId)) {
      spatialTargetId = "master";
    }
    const srcMenu = $("lrSourceMenu");
    srcMenu.innerHTML = "";

    const addSrcOpt = (id, iconHtml, title, sub) => {
      const btn = document.createElement("button");
      btn.type = "button";
      const isActive = view !== "speakers" && spatialTargetId === id;
      btn.className = "flow-dd-opt" + (isActive ? " active" : "");
      btn.innerHTML = `<span class="flow-dd-opt-main"><span class="dd-ico">${iconHtml}</span><span>${escapeHtml(title)}</span></span><span class="flow-dd-opt-sub">${escapeHtml(sub)}</span>`;
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        closeAllFlowDropdowns();
        spatialTargetId = id;
        if (view === "speakers") patchbay.dsp.monitorView = "both";
        syncSoundControls();
        pushPatchbay();
      });
      srcMenu.appendChild(btn);
    };

    const masterIco = `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="#00f5d4" stroke-width="2.2"><circle cx="12" cy="12" r="9"/><path d="M8 12h8"/><path d="M12 8v8"/></svg>`;
    const spkIco = `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="#38bdf8" stroke-width="2.2"><polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5"/><path d="M15.54 8.46a5 5 0 0 1 0 7.07"/></svg>`;
    addSrcOpt("master", masterIco, "Entire Mix", "ALL AUDIO");
    patchbay.sources.forEach((src) => addSrcOpt(src.id, sourceIconHtml(src), src.title, src.kind === 3 ? "MIC" : "SOURCE"));

    if (view === "speakers") {
      $("lrSourceIco").innerHTML = spkIco;
      $("lrSourceLabel").textContent = "Physical Speakers";
    } else if (spatialTargetId === "master") {
      $("lrSourceIco").innerHTML = masterIco;
      $("lrSourceLabel").textContent = "Entire Mix";
    } else {
      const s = patchbay.sources.find((x) => x.id === spatialTargetId);
      $("lrSourceIco").innerHTML = s ? sourceIconHtml(s) : masterIco;
      $("lrSourceLabel").textContent = s ? s.title : "Entire Mix";
    }
  }

  function updateLrSideHighlight(pan) {
    const p = Math.max(-1, Math.min(1, pan || 0));
    const activeVal = p <= -0.35 ? "-100" : p >= 0.35 ? "100" : "0";
    document.querySelectorAll("#lrSideGroup .lr-side-btn").forEach((b) => {
      b.classList.toggle("active", b.dataset.pan === activeVal);
    });
  }

  let testToneTimer = null;
  function triggerChannelTest(channel, btnEl, defaultText, activeText) {
    $("testLeftBtn").classList.remove("testing");
    $("testRightBtn").classList.remove("testing");
    $("testLeftBtn").textContent = "Test L";
    $("testRightBtn").textContent = "Test R";
    if (testToneTimer) clearTimeout(testToneTimer);

    btnEl.classList.add("testing");
    btnEl.textContent = activeText;
    send({ type: "playTestTone", deviceId: patchbay?.dsp?.hwMonitorDeviceId || "", channel });
    testToneTimer = setTimeout(() => {
      btnEl.classList.remove("testing");
      btnEl.textContent = defaultText;
    }, 1450);
  }

  $("testLeftBtn").addEventListener("click", () => {
    triggerChannelTest(0, $("testLeftBtn"), "Test L", "Playing L...");
  });

  $("testRightBtn").addEventListener("click", () => {
    triggerChannelTest(1, $("testRightBtn"), "Test R", "Playing R...");
  });

  function applyMonPan(pan) {
    if (!patchbay) return;
    const view = getMonView();
    if (view === "speakers") {
      hwSpeakerPan = pan;
      sendHwBalance();
    } else if (view === "both") {
      if (spatialTargetId === "master") {
        patchbay.dsp.masterPan = pan;
        hwSpeakerPan = pan;
      } else {
        const src = patchbay.sources.find((s) => s.id === spatialTargetId);
        if (src) src.pan = pan;
        hwSpeakerPan = pan;
      }
      sendHwBalance();
      pushPatchbay();
    } else {
      if (spatialTargetId === "master") {
        patchbay.dsp.masterPan = pan;
      } else {
        const src = patchbay.sources.find((s) => s.id === spatialTargetId);
        if (src) src.pan = pan;
      }
      pushPatchbay();
    }
    updateLrSideHighlight(pan);
    $("panReadout").textContent = formatPanReadout(pan);
  }

  const slSpatialPan = new FlowSlider($("spatialPanSlider"), (v) => {
    applyMonPan(v / 100);
  });

  const slTargetGain = new FlowSlider($("targetGainSlider"), (v) => {
    if (!patchbay || spatialTargetId === "master") return;
    const src = patchbay.sources.find((s) => s.id === spatialTargetId);
    if (!src) return;
    src.volume = v / 100;
    $("targetGainVal").textContent = `${Math.round(v)}%`;
    const card = document.querySelector(`.node-card[data-node-id="${src.id}"]`);
    if (card) {
      const valEl = card.querySelector(".node-vol-val");
      if (valEl) valEl.textContent = `${Math.round(v)}%`;
    }
    pushPatchbay();
  });

  $("targetMuteBtn").addEventListener("click", () => {
    if (!patchbay || spatialTargetId === "master") return;
    const src = patchbay.sources.find((s) => s.id === spatialTargetId);
    if (!src) return;
    src.muted = !src.muted;
    $("targetMuteBtn").classList.toggle("danger", src.muted);
    $("targetMuteBtn").textContent = src.muted ? "Muted" : "Mute";
    renderPatchbay();
    pushPatchbay();
  });

  document.querySelectorAll("#lrSideGroup .lr-side-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      const v = Number(btn.dataset.pan || 0);
      slSpatialPan.setValue(v);
      applyMonPan(v / 100);
    });
  });

  $("eqResetBtn").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.dsp.bassDb = 0;
    patchbay.dsp.midDb = 0;
    patchbay.dsp.clarityDb = 0;
    patchbay.dsp.trebleDb = 0;
    patchbay.dsp.loudness = 0;
    patchbay.dsp.ambience = 0;
    patchbay.dsp.surround = 0;
    patchbay.dsp.extremeLoudness = 0;
    patchbay.dsp.stereoWidth = 1.0;
    patchbay.dsp.eqBypass = false;
    patchbay.dsp.swapLR = false;
    patchbay.dsp.monoSum = false;
    patchbay.dsp.masterPan = 0;
    patchbay.dsp.virtualSoloMode = 0;
    patchbay.dsp.hwSoloMode = 0;
    patchbay.dsp.hwMuted = false;
    hwSpeakerPan = 0;
    syncSoundControls();
    sendHwBalance();
    pushPatchbay();
  });

  $("limiterBtn").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.dsp.limiterEnabled = !patchbay.dsp.limiterEnabled;
    $("limiterBtn").classList.toggle("active", patchbay.dsp.limiterEnabled);
    $("limiterLabel").textContent = patchbay.dsp.limiterEnabled ? "Anti-Clip" : "Limiter OFF";
    if (!patchbay.dsp.limiterEnabled) {
      $("limiterGrBadge").textContent = "OFF";
      $("limiterGrBadge").classList.remove("reducing");
    }
    pushPatchbay();
  });

  document.querySelectorAll(".preset-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (!patchbay) return;
      const [b, m, cl, t, l, amb, surr, extL, w] = btn.dataset.preset.split(",").map(Number);
      patchbay.dsp.bassDb = b;
      patchbay.dsp.midDb = m;
      patchbay.dsp.clarityDb = cl;
      patchbay.dsp.trebleDb = t;
      patchbay.dsp.loudness = l / 100;
      patchbay.dsp.ambience = (amb || 0) / 100;
      patchbay.dsp.surround = (surr || 0) / 100;
      patchbay.dsp.extremeLoudness = (extL || 0) / 100;
      patchbay.dsp.stereoWidth = (w ?? 100) / 100;
      patchbay.dsp.eqBypass = false;
      syncSoundControls();
      pushPatchbay();
    });
  });

  // ========================================================
  // DEDICATED MIC STUDIO SCREEN (INPUT, VISUALIZER, VOICE EQ & DYNAMICS)
  // ========================================================
  function getMicNode() {
    return patchbay?.sources?.find((s) => s.kind === 3) || null;
  }

  function ensureMicNode() {
    if (!patchbay) return null;
    let mic = getMicNode();
    if (!mic) {
      const defMic = captureDevices.find((d) => !d.isVirtualCable && d.isDefault) ||
                     captureDevices.find((d) => !d.isVirtualCable) ||
                     captureDevices[0];
      const outVc = patchbay.outputs.find((o) => !o.isRecorder);
      const outRec = patchbay.outputs.find((o) => o.isRecorder);
      const conns = [];
      if (outVc) conns.push(outVc.id);
      if (outRec) conns.push(outRec.id);
      mic = {
        id: "src-mic-" + Date.now(),
        kind: 3,
        title: defMic ? defMic.name : "Microphone",
        subtitle: "Microphone Input",
        processName: "",
        deviceId: defMic ? defMic.id : "",
        excludeExe: "",
        volume: 1.0,
        pan: 0.0,
        muted: false,
        accent: "#f59e0b",
        iconDataUrl: "",
        x: 40,
        y: 280,
        connections: conns,
      };
      patchbay.sources.push(mic);
      renderPatchbay();
    }
    return mic;
  }

  setupFlowDropdown("micDeviceDd", "micDeviceMenu");

  function renderMicDeviceDropdown() {
    const menu = $("micDeviceMenu");
    menu.innerHTML = "";
    const mic = getMicNode();
    const curDevId = mic ? (mic.deviceId || "") : "";
    const mics = captureDevices.filter((d) => !d.isVirtualCable);

    const micSvg = (col) => `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="${col}" stroke-width="2.2"><path d="M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3Z"/><path d="M19 10v2a7 7 0 0 1-14 0v-2"/></svg>`;

    const addOpt = (id, title, sub, col) => {
      const btn = document.createElement("button");
      btn.type = "button";
      const isAct = mic && (curDevId === id);
      btn.className = "flow-dd-opt" + (isAct ? " active" : "");
      btn.innerHTML = `<span class="flow-dd-opt-main"><span class="dd-ico">${micSvg(col)}</span><span>${escapeHtml(title)}</span></span><span class="flow-dd-opt-sub">${escapeHtml(sub)}</span>`;
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        closeAllFlowDropdowns();
        const node = ensureMicNode();
        if (!node) return;
        node.deviceId = id;
        node.title = id ? title : "Default Microphone";
        renderPatchbay();
        syncMicControls();
        pushPatchbay();
      });
      menu.appendChild(btn);
    };

    addOpt("", "Windows Default Microphone", "AUTO", "#00f5d4");
    if (mics.length > 0) {
      const grp = document.createElement("div");
      grp.className = "flow-dd-group";
      grp.textContent = "Physical Microphones";
      menu.appendChild(grp);
      mics.forEach((d) => addOpt(d.id, d.name, d.isDefault ? "DEFAULT" : "MIC", d.isDefault ? "#fbbf24" : "#38bdf8"));
    }

    $("micDeviceIco").innerHTML = micSvg("#fbbf24");
    if (!mic) {
      $("micDeviceLabel").textContent = mics[0] ? mics[0].name : "No Microphone Active (Click to Add)";
    } else if (!curDevId) {
      const def = mics.find((d) => d.isDefault);
      $("micDeviceLabel").textContent = def ? `Default (${def.name})` : "Windows Default Microphone";
    } else {
      const match = captureDevices.find((d) => d.id === curDevId);
      $("micDeviceLabel").textContent = match ? match.name : mic.title || "Selected Microphone";
    }
  }

  $("refreshMicBtn").addEventListener("click", () => send({ type: "refreshDevices" }));

  $("micMuteBtn").addEventListener("click", () => {
    const mic = ensureMicNode();
    if (!mic) return;
    mic.muted = !mic.muted;
    renderPatchbay();
    syncMicControls();
    pushPatchbay();
  });

  $("micMonitorBtn").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.dsp.micMonitorSelf = !patchbay.dsp.micMonitorSelf;
    syncMicControls();
    pushPatchbay();
  });

  $("micBypassBtn").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.dsp.micBypass = !patchbay.dsp.micBypass;
    syncMicControls();
    pushPatchbay();
  });

  const slMicGain = new FlowSlider($("micGainSlider"), (v) => {
    const mic = ensureMicNode();
    if (!mic) return;
    mic.volume = v / 100;
    $("micGainVal").textContent = `${Math.round(v)}%`;
    const card = document.querySelector(`.node-card[data-node-id="${mic.id}"]`);
    if (card) {
      const valEl = card.querySelector(".node-vol-val");
      if (valEl) valEl.textContent = `${Math.round(v)}%`;
    }
    pushPatchbay();
  });

  document.querySelectorAll("#micPanGroup .seg-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      const mic = ensureMicNode();
      if (!mic) return;
      mic.pan = Number(btn.dataset.mpan || 0) / 100;
      syncMicControls();
      pushPatchbay();
    });
  });

  function toggleMicOutputRoute(outIdxOrRec) {
    const mic = ensureMicNode();
    if (!mic) return;
    let targetOut = null;
    if (outIdxOrRec === "rec") {
      targetOut = patchbay.outputs.find((o) => o.isRecorder);
    } else {
      const nonRec = patchbay.outputs.filter((o) => !o.isRecorder);
      targetOut = nonRec[outIdxOrRec] || null;
    }
    if (!targetOut) return;
    mic.connections = mic.connections || [];
    if (mic.connections.includes(targetOut.id)) {
      mic.connections = mic.connections.filter((id) => id !== targetOut.id);
    } else {
      mic.connections.push(targetOut.id);
    }
    scheduleWires();
    syncMicControls();
    renderRecorderScreen();
    pushPatchbay();
  }

  $("micRouteCallsBtn").addEventListener("click", () => toggleMicOutputRoute(0));
  $("micRouteSpkBtn").addEventListener("click", () => toggleMicOutputRoute(1));
  $("micRouteRecBtn").addEventListener("click", () => toggleMicOutputRoute("rec"));

  const slMicWarmth = new FlowSlider($("micWarmthSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.micWarmthDb = v;
    $("micWarmthVal").textContent = `${v > 0 ? "+" : ""}${v} dB`;
    updateMicPresetHighlight();
    drawMicEqCurve();
    pushPatchbay();
  });

  const slPresence = new FlowSlider($("presenceSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.micPresenceDb = v;
    $("presenceVal").textContent = `${v > 0 ? "+" : ""}${v} dB`;
    updateMicPresetHighlight();
    drawMicEqCurve();
    pushPatchbay();
  });

  const slMicClarity = new FlowSlider($("micClaritySlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.micClarityDb = v;
    $("micClarityVal").textContent = `${v > 0 ? "+" : ""}${v} dB`;
    updateMicPresetHighlight();
    drawMicEqCurve();
    pushPatchbay();
  });

  const slMicAir = new FlowSlider($("micAirSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.micAirDb = v;
    $("micAirVal").textContent = `${v > 0 ? "+" : ""}${v} dB`;
    updateMicPresetHighlight();
    drawMicEqCurve();
    pushPatchbay();
  });

  const slMicNs = new FlowSlider($("micNsSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.micNoiseSuppress = v / 100;
    $("micNsVal").textContent = `${Math.round(v)}%`;
    updateMicPresetHighlight();
    pushPatchbay();
  });

  const slMicSat = new FlowSlider($("micSatSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.micSaturation = v / 100;
    $("micSatVal").textContent = `${Math.round(v)}%`;
    updateMicPresetHighlight();
    pushPatchbay();
  });

  document.querySelectorAll("#hpfGroup .seg-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (!patchbay) return;
      patchbay.dsp.voiceHpfHz = Number(btn.dataset.hpf || 0);
      syncMicControls();
      pushPatchbay();
    });
  });

  const slGate = new FlowSlider($("gateSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.micNoiseGateDb = v;
    $("gateDbVal").textContent = v <= -79 ? "OFF" : `${Math.round(v)} dB`;
    updateGateSnapHighlight(v);
    updateMicPresetHighlight();
    pushPatchbay();
  });

  function updateGateSnapHighlight(v) {
    document.querySelectorAll(".gate-snap").forEach((b) => {
      b.classList.toggle("active", Math.abs(Number(b.dataset.gate) - v) <= 1.5);
    });
  }

  document.querySelectorAll(".gate-snap").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (!patchbay) return;
      const g = Number(btn.dataset.gate ?? -54);
      patchbay.dsp.micNoiseGateDb = g;
      slGate.setValue(g);
      $("gateDbVal").textContent = g <= -79 ? "OFF" : `${Math.round(g)} dB`;
      updateGateSnapHighlight(g);
      updateMicPresetHighlight();
      pushPatchbay();
    });
  });

  const slMicComp = new FlowSlider($("micCompSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.micCompAmount = v / 100;
    $("micCompVal").textContent = `${Math.round(v)}%`;
    updateMicPresetHighlight();
    pushPatchbay();
  });

  const slMicDeEss = new FlowSlider($("micDeEssSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.micDeEssAmount = v / 100;
    $("micDeEssVal").textContent = `${Math.round(v)}%`;
    updateMicPresetHighlight();
    pushPatchbay();
  });

  const slDuck = new FlowSlider($("duckAmountSlider"), (v) => {
    if (!patchbay) return;
    patchbay.dsp.autoDuckAmount = v / 100;
    $("duckValReadout").textContent = `${Math.round(v)}%`;
    pushPatchbay();
  });

  $("autoDuckToggle").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.dsp.autoDuckEnabled = !patchbay.dsp.autoDuckEnabled;
    $("autoDuckToggle").classList.toggle("on", patchbay.dsp.autoDuckEnabled);
    pushPatchbay();
  });

  function updateMicPresetHighlight() {
    if (!patchbay) return;
    const d = patchbay.dsp;
    const w = d.micWarmthDb ?? 1.5;
    const p = d.micPresenceDb ?? 2.0;
    const cl = d.micClarityDb ?? 1.5;
    const a = d.micAirDb ?? 1.5;
    const h = Math.round(d.voiceHpfHz || 0);
    const ns = Math.round((d.micNoiseSuppress ?? 0.35) * 100);
    const c = Math.round((d.micCompAmount ?? 0.3) * 100);
    const de = Math.round((d.micDeEssAmount ?? 0.25) * 100);
    const sat = Math.round((d.micSaturation ?? 0.1) * 100);
    const g = Math.round(d.micNoiseGateDb ?? -54);
    document.querySelectorAll(".mic-preset-btn").forEach((btn) => {
      const [pw, pp, pcl, pa, ph, pns, pc, pde, psat, pg] = btn.dataset.mpreset.split(",").map(Number);
      const match = Math.abs(w - pw) < 0.3 && Math.abs(p - pp) < 0.3 && Math.abs(cl - pcl) < 0.3 && Math.abs(a - pa) < 0.3 &&
                    h === ph && Math.abs(ns - pns) <= 3 && Math.abs(c - pc) <= 3 && Math.abs(de - pde) <= 3 &&
                    Math.abs(sat - psat) <= 3 && Math.abs(g - pg) <= 2;
      btn.classList.toggle("active", match);
    });
  }

  document.querySelectorAll(".mic-preset-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (!patchbay) return;
      const [pw, pp, pcl, pa, ph, pns, pc, pde, psat, pg] = btn.dataset.mpreset.split(",").map(Number);
      patchbay.dsp.micWarmthDb = pw;
      patchbay.dsp.micPresenceDb = pp;
      patchbay.dsp.micClarityDb = pcl;
      patchbay.dsp.micAirDb = pa;
      patchbay.dsp.voiceHpfHz = ph;
      patchbay.dsp.micNoiseSuppress = pns / 100;
      patchbay.dsp.micCompAmount = pc / 100;
      patchbay.dsp.micDeEssAmount = pde / 100;
      patchbay.dsp.micSaturation = psat / 100;
      patchbay.dsp.micNoiseGateDb = pg;
      patchbay.dsp.micBypass = false;
      syncMicControls();
      pushPatchbay();
    });
  });

  $("micResetBtn").addEventListener("click", () => {
    if (!patchbay) return;
    patchbay.dsp.micWarmthDb = 0;
    patchbay.dsp.micPresenceDb = 0;
    patchbay.dsp.micClarityDb = 0;
    patchbay.dsp.micAirDb = 0;
    patchbay.dsp.voiceHpfHz = 0;
    patchbay.dsp.micNoiseSuppress = 0;
    patchbay.dsp.micCompAmount = 0;
    patchbay.dsp.micDeEssAmount = 0;
    patchbay.dsp.micSaturation = 0;
    patchbay.dsp.micNoiseGateDb = -80;
    patchbay.dsp.micBypass = false;
    patchbay.dsp.micMonitorSelf = false;
    const mic = getMicNode();
    if (mic) { mic.volume = 1.0; mic.pan = 0.0; mic.muted = false; }
    renderPatchbay();
    syncMicControls();
    pushPatchbay();
  });

  function syncSpatialBalanceUi() {
    if (!patchbay) return;
    renderLrDropdowns();
    const view = getMonView();
    $("leftChLabel").textContent = view === "speakers" ? "SPEAKER LEFT (L)" : view === "both" ? "STEREO LEFT (L)" : "LISTENER LEFT (L)";
    $("rightChLabel").textContent = view === "speakers" ? "SPEAKER RIGHT (R)" : view === "both" ? "STEREO RIGHT (R)" : "LISTENER RIGHT (R)";

    let curPan = patchbay.dsp.masterPan || 0;
    if (view === "speakers") {
      $("targetGainRow").classList.add("hidden");
      curPan = hwSpeakerPan;
    } else if (spatialTargetId === "master") {
      $("targetGainRow").classList.add("hidden");
      curPan = patchbay.dsp.masterPan || 0;
    } else {
      const src = patchbay.sources.find((s) => s.id === spatialTargetId);
      if (src) {
        curPan = src.pan || 0;
        $("targetGainRow").classList.remove("hidden");
        $("targetGainLabel").textContent = `${src.title} Vol`;
        slTargetGain.setValue(Math.round((src.volume ?? 1) * 100));
        $("targetGainVal").textContent = `${Math.round((src.volume ?? 1) * 100)}%`;
        $("targetMuteBtn").classList.toggle("danger", !!src.muted);
        $("targetMuteBtn").textContent = src.muted ? "Muted" : "Mute";
      } else {
        $("targetGainRow").classList.add("hidden");
      }
    }
    slSpatialPan.setValue(Math.round(curPan * 100));
    updateLrSideHighlight(curPan);
    $("panReadout").textContent = formatPanReadout(curPan);
  }

  function syncMicControls() {
    if (!patchbay) return;
    const d = patchbay.dsp;
    const mic = getMicNode();
    renderMicDeviceDropdown();

    const bypassed = !!d.micBypass;
    $("micBypassBtn").classList.toggle("active", !bypassed);
    $("micBypassLabel").textContent = bypassed ? "BYPASSED" : "DSP ON";

    const muted = mic ? !!mic.muted : true;
    $("micMuteBtn").classList.toggle("muted", muted);
    $("micMuteLabel").textContent = muted ? "Muted" : "Live";
    $("micMonitorBtn").classList.toggle("active", !!d.micMonitorSelf);
    syncTopMuteButtons();

    const gPct = mic ? Math.round((mic.volume ?? 1) * 100) : 100;
    slMicGain.setValue(gPct);
    $("micGainVal").textContent = `${gPct}%`;

    const mPan = mic ? (mic.pan || 0) : 0;
    const panKey = mPan <= -0.35 ? "-100" : mPan >= 0.35 ? "100" : "0";
    document.querySelectorAll("#micPanGroup .seg-btn").forEach((b) => {
      b.classList.toggle("active", b.dataset.mpan === panKey);
    });

    const nonRec = patchbay.outputs.filter((o) => !o.isRecorder);
    const outRec = patchbay.outputs.find((o) => o.isRecorder);
    const conns = mic?.connections || [];
    $("micRouteCallsBtn").classList.toggle("active", !!(nonRec[0] && conns.includes(nonRec[0].id)));
    $("micRouteSpkBtn").classList.toggle("active", !!(nonRec[1] && conns.includes(nonRec[1].id)));
    $("micRouteRecBtn").classList.toggle("active", !!(outRec && conns.includes(outRec.id)));

    const wDb = d.micWarmthDb ?? 1.5;
    const pDb = d.micPresenceDb ?? 2.0;
    const clDb = d.micClarityDb ?? 1.5;
    const aDb = d.micAirDb ?? 1.5;
    slMicWarmth.setValue(wDb);
    $("micWarmthVal").textContent = `${wDb > 0 ? "+" : ""}${wDb} dB`;
    slPresence.setValue(pDb);
    $("presenceVal").textContent = `${pDb > 0 ? "+" : ""}${pDb} dB`;
    slMicClarity.setValue(clDb);
    $("micClarityVal").textContent = `${clDb > 0 ? "+" : ""}${clDb} dB`;
    slMicAir.setValue(aDb);
    $("micAirVal").textContent = `${aDb > 0 ? "+" : ""}${aDb} dB`;

    const hpf = Math.round(d.voiceHpfHz || 0);
    document.querySelectorAll("#hpfGroup .seg-btn").forEach((b) => {
      b.classList.toggle("active", Number(b.dataset.hpf || 0) === hpf);
    });

    const nsPct = Math.round((d.micNoiseSuppress ?? 0.35) * 100);
    slMicNs.setValue(nsPct);
    $("micNsVal").textContent = `${nsPct}%`;

    slGate.setValue(d.micNoiseGateDb);
    $("gateDbVal").textContent = d.micNoiseGateDb <= -79 ? "OFF" : `${Math.round(d.micNoiseGateDb)} dB`;
    updateGateSnapHighlight(d.micNoiseGateDb);

    const cPct = Math.round((d.micCompAmount ?? 0.3) * 100);
    slMicComp.setValue(cPct);
    $("micCompVal").textContent = `${cPct}%`;

    const dePct = Math.round((d.micDeEssAmount ?? 0.25) * 100);
    slMicDeEss.setValue(dePct);
    $("micDeEssVal").textContent = `${dePct}%`;

    const satPct = Math.round((d.micSaturation ?? 0.1) * 100);
    slMicSat.setValue(satPct);
    $("micSatVal").textContent = `${satPct}%`;

    $("autoDuckToggle").classList.toggle("on", d.autoDuckEnabled);
    slDuck.setValue(Math.round(d.autoDuckAmount * 100));
    $("duckValReadout").textContent = `${Math.round(d.autoDuckAmount * 100)}%`;

    syncTopMuteButtons();
    updateMicPresetHighlight();
    drawMicEqCurve();
  }

  function drawMicEqCurve() {
    const c = $("micEqCanvas");
    if (!c || !patchbay) return;
    const gctx = c.getContext("2d");
    const w = c.width, h = c.height;
    gctx.clearRect(0, 0, w, h);

    gctx.strokeStyle = "rgba(255,255,255,0.06)";
    gctx.lineWidth = 1;
    for (let i = 1; i < 6; i++) {
      const gx = (w / 6) * i;
      gctx.beginPath(); gctx.moveTo(gx, 0); gctx.lineTo(gx, h); gctx.stroke();
    }
    gctx.strokeStyle = "rgba(255,255,255,0.10)";
    gctx.beginPath(); gctx.moveTo(0, h / 2); gctx.lineTo(w, h / 2); gctx.stroke();

    const d = patchbay.dsp;
    const bypassed = !!d.micBypass;
    const warm = d.micWarmthDb ?? 1.5;
    const pres = d.micPresenceDb ?? 2.0;
    const clar = d.micClarityDb ?? 1.5;
    const air = d.micAirDb ?? 1.5;
    const hpf = d.voiceHpfHz || 0;

    const pts = [];
    for (let x = 0; x <= w; x += 4) {
      const t = x / w;
      let db = 0;
      if (!bypassed) {
        const ww = 1 / (1 + Math.exp((t - 0.25) * 14));
        const pw = Math.exp(-Math.pow((t - 0.48) / 0.15, 2));
        const cw = Math.exp(-Math.pow((t - 0.65) / 0.13, 2));
        const aw = 1 / (1 + Math.exp((0.79 - t) * 14));
        const hpfCut = hpf > 0 ? Math.min(0, -14 * Math.exp(-t / (hpf / 650))) : 0;
        db = warm * ww + pres * pw + clar * cw + air * aw + hpfCut;
      }
      const y = Math.max(5, Math.min(h - 5, h / 2 - (db / 15) * (h * 0.43)));
      pts.push([x, y]);
    }

    const areaGrad = gctx.createLinearGradient(0, 0, 0, h);
    areaGrad.addColorStop(0, bypassed ? "rgba(148, 163, 184, 0.10)" : "rgba(245, 158, 11, 0.24)");
    areaGrad.addColorStop(1, "rgba(0, 245, 212, 0.02)");
    gctx.beginPath();
    pts.forEach(([x, y], i) => (i === 0 ? gctx.moveTo(x, y) : gctx.lineTo(x, y)));
    gctx.lineTo(w, h);
    gctx.lineTo(0, h);
    gctx.closePath();
    gctx.fillStyle = areaGrad;
    gctx.fill();

    const grad = gctx.createLinearGradient(0, 0, w, 0);
    if (bypassed) {
      grad.addColorStop(0, "rgba(148,163,184,0.45)");
      grad.addColorStop(1, "rgba(148,163,184,0.45)");
    } else {
      grad.addColorStop(0, "#f59e0b");
      grad.addColorStop(0.55, "#00f5d4");
      grad.addColorStop(1, "#8b5cf6");
    }
    gctx.beginPath();
    pts.forEach(([x, y], i) => (i === 0 ? gctx.moveTo(x, y) : gctx.lineTo(x, y)));
    gctx.strokeStyle = grad;
    gctx.lineWidth = bypassed ? 1.6 : 2.3;
    gctx.stroke();
  }

  function syncSoundControls() {
    if (!patchbay) return;
    const d = patchbay.dsp;
    const midDb = d.midDb ?? 0;
    const clarDb = d.clarityDb ?? 0;
    const ambPct = Math.round((d.ambience || 0) * 100);
    const surrPct = Math.round((d.surround || 0) * 100);
    const extPct = Math.round((d.extremeLoudness || 0) * 100);
    const bypassed = !!d.eqBypass;
    $("eqBypassBtn").classList.toggle("active", !bypassed);
    $("eqBypassLabel").textContent = bypassed ? "BYPASSED" : "EQ ON";

    slBass.setValue(d.bassDb);
    $("bassVal").textContent = `${d.bassDb > 0 ? "+" : ""}${d.bassDb} dB`;
    slMid.setValue(midDb);
    $("midVal").textContent = `${midDb > 0 ? "+" : ""}${midDb} dB`;
    slClarity.setValue(clarDb);
    $("clarityVal").textContent = `${clarDb > 0 ? "+" : ""}${clarDb} dB`;
    slTreble.setValue(d.trebleDb);
    $("trebleVal").textContent = `${d.trebleDb > 0 ? "+" : ""}${d.trebleDb} dB`;
    slLoudness.setValue(Math.round(d.loudness * 100));
    $("loudnessVal").textContent = `${Math.round(d.loudness * 100)}%`;
    slAmbience.setValue(ambPct);
    $("ambienceVal").textContent = `${ambPct}%`;
    slSurround.setValue(surrPct);
    $("surroundVal").textContent = `${surrPct}%`;
    slExtLoud.setValue(extPct);
    $("extLoudVal").textContent = `${extPct}%`;

    const wPct = Math.round((d.stereoWidth ?? 1.0) * 100);
    slWidth.setValue(wPct);
    $("widthVal").textContent = `${wPct}%`;
    updateWidthSnapHighlight(wPct);

    $("swapLrBtn").classList.toggle("active", !!d.swapLR);
    $("monoSumBtn").classList.toggle("active", !!d.monoSum);

    syncSpatialBalanceUi();
    syncTopMuteButtons();

    $("limiterBtn").classList.toggle("active", d.limiterEnabled);
    $("limiterLabel").textContent = d.limiterEnabled ? "Anti-Clip" : "Limiter OFF";
    updatePresetHighlight();
    drawEqCurve();
  }

  function drawEqCurve() {
    const c = $("eqCurveCanvas");
    if (!c || !patchbay) return;
    const gctx = c.getContext("2d");
    const w = c.width, h = c.height;
    gctx.clearRect(0, 0, w, h);

    // Gridlines
    gctx.strokeStyle = "rgba(255,255,255,0.06)";
    gctx.lineWidth = 1;
    for (let i = 1; i < 6; i++) {
      const gx = (w / 6) * i;
      gctx.beginPath(); gctx.moveTo(gx, 0); gctx.lineTo(gx, h); gctx.stroke();
    }
    gctx.strokeStyle = "rgba(255,255,255,0.10)";
    gctx.beginPath();
    gctx.moveTo(0, h / 2);
    gctx.lineTo(w, h / 2);
    gctx.stroke();

    const bypassed = !!patchbay.dsp.eqBypass;
    const { bassDb, trebleDb, loudness } = patchbay.dsp;
    const midDb = patchbay.dsp.midDb ?? 0;
    const clarDb = patchbay.dsp.clarityDb ?? 0;
    const lift = loudness * 3.2 + (patchbay.dsp.extremeLoudness || 0) * 4.5;

    const pts = [];
    for (let x = 0; x <= w; x += 4) {
      const t = x / w;
      let db = 0;
      if (!bypassed) {
        const bw = 1 / (1 + Math.exp((t - 0.22) * 14));
        const mw = Math.exp(-Math.pow((t - 0.44) / 0.15, 2));
        const cw = Math.exp(-Math.pow((t - 0.62) / 0.13, 2));
        const tw = 1 / (1 + Math.exp((0.77 - t) * 14));
        db = bassDb * bw + midDb * mw + clarDb * cw + trebleDb * tw + lift;
      }
      const y = Math.max(5, Math.min(h - 5, h / 2 - (db / 17) * (h * 0.44)));
      pts.push([x, y]);
    }

    const areaGrad = gctx.createLinearGradient(0, 0, 0, h);
    areaGrad.addColorStop(0, bypassed ? "rgba(148, 163, 184, 0.12)" : "rgba(0, 245, 212, 0.22)");
    areaGrad.addColorStop(1, "rgba(139, 92, 246, 0.02)");
    gctx.beginPath();
    pts.forEach(([x, y], i) => (i === 0 ? gctx.moveTo(x, y) : gctx.lineTo(x, y)));
    gctx.lineTo(w, h);
    gctx.lineTo(0, h);
    gctx.closePath();
    gctx.fillStyle = areaGrad;
    gctx.fill();

    const grad = gctx.createLinearGradient(0, 0, w, 0);
    if (bypassed) {
      grad.addColorStop(0, "rgba(148, 163, 184, 0.45)");
      grad.addColorStop(1, "rgba(148, 163, 184, 0.45)");
    } else {
      grad.addColorStop(0, "#00f5d4");
      grad.addColorStop(0.45, "#f59e0b");
      grad.addColorStop(0.75, "#8b5cf6");
      grad.addColorStop(1, "#f43f8e");
    }
    gctx.beginPath();
    pts.forEach(([x, y], i) => (i === 0 ? gctx.moveTo(x, y) : gctx.lineTo(x, y)));
    gctx.strokeStyle = grad;
    gctx.lineWidth = bypassed ? 1.8 : 2.6;
    gctx.stroke();
  }

  const toneWaveState = {
    bass: new Array(28).fill(0.04),
    mid: new Array(28).fill(0.04),
    clarity: new Array(28).fill(0.04),
    treble: new Array(28).fill(0.04),
    loudness: new Array(28).fill(0.04),
    ambience: new Array(28).fill(0.04),
    surround: new Array(28).fill(0.04),
    extLoud: new Array(28).fill(0.04),
  };

  function drawBandWaveCanvas(canvasId, smoothArr, targetArr, c1, c2) {
    const cv = $(canvasId);
    if (!cv) return;
    const ctx = cv.getContext("2d");
    const w = cv.width, h = cv.height;
    ctx.clearRect(0, 0, w, h);

    ctx.fillStyle = "rgba(255,255,255,0.06)";
    ctx.fillRect(0, h / 2 - 0.5, w, 1);

    const n = smoothArr.length;
    const gap = 2.5;
    const barW = (w - gap * (n - 1)) / n;
    const grad = ctx.createLinearGradient(0, 0, 0, h);
    grad.addColorStop(0, c1);
    grad.addColorStop(0.5, c2);
    grad.addColorStop(1, c1);
    ctx.fillStyle = grad;

    for (let i = 0; i < n; i++) {
      const tgt = Math.max(0.04, Math.min(1, targetArr[i] || 0.04));
      smoothArr[i] += (tgt - smoothArr[i]) * (tgt > smoothArr[i] ? 0.65 : 0.30);
      const bh = Math.max(2, smoothArr[i] * (h - 4));
      const x = i * (barW + gap);
      const y = (h - bh) * 0.5;
      ctx.beginPath();
      ctx.roundRect(x, y, barW, bh, 1.5);
      ctx.fill();
    }
  }

  function drawLiveToneWaves() {
    if (!patchbay) return;
    const d = patchbay.dsp;
    const bypassed = !!d.eqBypass;
    const n = 28;
    const bMult = bypassed ? 1.0 : Math.max(0.35, 1.0 + d.bassDb / 16);
    const mMult = bypassed ? 1.0 : Math.max(0.35, 1.0 + (d.midDb ?? 0) / 16);
    const cMult = bypassed ? 1.0 : Math.max(0.35, 1.0 + (d.clarityDb ?? 0) / 16);
    const tMult = bypassed ? 1.0 : Math.max(0.35, 1.0 + d.trebleDb / 16);
    const lMult = bypassed ? 0.75 : 0.75 + (d.loudness || 0) * 0.85;
    const ambMult = 0.65 + (d.ambience || 0) * 1.15;
    const surrMult = 0.65 + (d.surround || 0) * 1.15;
    const extMult = 0.70 + (d.extremeLoudness || 0) * 1.45;

    const sampleRange = (startBin, endBin, mult, fallbackWave, spreadMode = false) => {
      const out = new Array(n);
      const span = endBin - startBin;
      for (let i = 0; i < n; i++) {
        const pos = startBin + (i / (n - 1)) * span;
        const lo = Math.floor(pos), hi = Math.min(31, lo + 1);
        const frac = pos - lo;
        const binVal = (specSmooth[lo] || 0) * (1 - frac) + (specSmooth[hi] || 0) * frac;
        const lVal = targetLeftWave[Math.min(31, i)] || 0;
        const rVal = targetRightWave[Math.min(31, i)] || 0;
        const stereoDiff = spreadMode ? Math.max(binVal * 0.5, Math.abs(lVal - rVal) * 1.4 + (lVal + rVal) * 0.35) : 0;
        const waveVal = fallbackWave ? ((lVal + rVal) * 0.5) : 0;
        const val = spreadMode ? stereoDiff : fallbackWave ? Math.max(binVal * 0.55, waveVal) : binVal;
        out[i] = running ? Math.max(0.04, Math.min(1, val * mult)) : 0.04;
      }
      return out;
    };

    const dim1 = "#475569", dim2 = "#64748b";
    drawBandWaveCanvas("bassMiniGraph", toneWaveState.bass, sampleRange(0, 7, bMult, false), bypassed ? dim1 : "#00f5d4", bypassed ? dim2 : "#38bdf8");
    drawBandWaveCanvas("midMiniGraph", toneWaveState.mid, sampleRange(7, 15, mMult, false), bypassed ? dim1 : "#f59e0b", bypassed ? dim2 : "#fbbf24");
    drawBandWaveCanvas("clarityMiniGraph", toneWaveState.clarity, sampleRange(14, 23, cMult, false), bypassed ? dim1 : "#38bdf8", bypassed ? dim2 : "#00f5d4");
    drawBandWaveCanvas("trebleMiniGraph", toneWaveState.treble, sampleRange(22, 31, tMult, false), bypassed ? dim1 : "#8b5cf6", bypassed ? dim2 : "#c084fc");
    drawBandWaveCanvas("loudnessMiniGraph", toneWaveState.loudness, sampleRange(0, 31, lMult, true), bypassed ? dim1 : "#f43f8e", bypassed ? dim2 : "#fb7185");
    drawBandWaveCanvas("ambienceMiniGraph", toneWaveState.ambience, sampleRange(4, 26, ambMult, false, true), "#10b981", "#34d399");
    drawBandWaveCanvas("surroundMiniGraph", toneWaveState.surround, sampleRange(2, 29, surrMult, false, true), "#a855f7", "#38bdf8");
    drawBandWaveCanvas("extLoudMiniGraph", toneWaveState.extLoud, sampleRange(0, 31, extMult, true), "#fb7185", "#f59e0b");
  }

  // ========================================================
  // RECORDER SCREEN, LIVE PREVIEW & IN-APP STUDIO PLAYER (MP4 + WAV)
  // ========================================================
  const audioEl = $("recAudioEl");
  const videoEl = $("recVideoEl");
  const wfContainer = $("playerWaveform");
  const waveformCache = new Map();
  const SPEEDS = [1.0, 1.25, 1.5, 2.0, 0.75];
  let speedIdx = 0;
  let playingPath = "";
  let playingIsVideo = false;
  let wfBars = [];

  for (let i = 0; i < 72; i++) {
    const bar = document.createElement("div");
    bar.className = "wf-bar";
    bar.style.transform = `scaleY(0.18)`;
    wfContainer.appendChild(bar);
    wfBars.push(bar);
  }

  function activeMediaEl() {
    return playingIsVideo ? videoEl : audioEl;
  }

  const slPlayerVol = new FlowSlider($("playerVolSlider"), (v) => {
    const vol = Math.max(0, Math.min(1, v / 100));
    audioEl.volume = vol;
    videoEl.volume = vol;
  });
  audioEl.volume = 0.9;
  videoEl.volume = 0.9;

  function fmtDur(sec) {
    if (!isFinite(sec) || sec < 0) sec = 0;
    const m = Math.floor(sec / 60);
    const s = Math.floor(sec % 60);
    return `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
  }

  function paintWaveformPeaks(peaks) {
    for (let i = 0; i < 72; i++) {
      const p = (peaks && peaks[i] != null) ? Math.max(12, Math.min(100, peaks[i])) / 100 : 0.18;
      wfBars[i].style.transform = `scaleY(${p.toFixed(2)})`;
    }
  }

  function updatePlayerProgress() {
    const media = activeMediaEl();
    const dur = media.duration || 0;
    const cur = media.currentTime || 0;
    $("playerTimecode").textContent = `${fmtDur(cur)} / ${fmtDur(dur)}`;
    const ratio = dur > 0 ? Math.max(0, Math.min(1, cur / dur)) : 0;
    const playedCount = Math.floor(ratio * 72);
    for (let i = 0; i < 72; i++) {
      wfBars[i].classList.toggle("played", i < playedCount);
    }
  }

  function syncPlayerPlayState() {
    const media = activeMediaEl();
    const playing = !media.paused && !media.ended && !!playingPath;
    $("playerArtIcon").classList.toggle("playing", playing);
    $("playerPlaySvg").innerHTML = playing
      ? `<rect x="6" y="4" width="4" height="16"/><rect x="14" y="4" width="4" height="16"/>`
      : `<polygon points="6 4 20 12 6 20 6 4"/>`;
    document.querySelectorAll(".rec-file-row").forEach((r) => {
      const active = r.dataset.path === playingPath;
      r.classList.toggle("playing", active);
      const pbtn = r.querySelector(".play-btn");
      if (pbtn) pbtn.textContent = (active && playing) ? "Pause" : "Play";
    });
  }

  $("closeVideoBtn").addEventListener("click", () => {
    videoEl.pause();
    $("playerVideoWrap").classList.add("hidden");
  });

  function loadAndPlayRecording(recFile) {
    if (!recFile) return;
    if (playingPath === recFile.fullPath) {
      const curEl = activeMediaEl();
      if (playingIsVideo) $("playerVideoWrap").classList.remove("hidden");
      if (curEl.paused) curEl.play().catch(() => {});
      else curEl.pause();
      syncPlayerPlayState();
      return;
    }

    audioEl.pause();
    videoEl.pause();

    playingPath = recFile.fullPath;
    playingIsVideo = !!recFile.isVideo || recFile.fileName.toLowerCase().endsWith(".mp4");
    const url = `https://flowmixer.recordings/${encodeURIComponent(recFile.fileName)}?v=${recFile.sizeBytes}`;

    $("playerVideoWrap").classList.toggle("hidden", !playingIsVideo);
    const media = activeMediaEl();
    media.src = url;
    media.playbackRate = SPEEDS[speedIdx];
    media.loop = $("playerLoopBtn").classList.contains("active");

    $("playerTitle").textContent = recFile.fileName;
    const mb = (recFile.sizeBytes / (1024 * 1024)).toFixed(2);
    $("playerSub").textContent = playingIsVideo
      ? `${recFile.createdAt} \u2022 ${mb} MB \u2022 H.264 MP4 + AAC`
      : `${recFile.createdAt} \u2022 ${mb} MB \u2022 48 kHz / 24-bit WAV`;

    if (playingIsVideo) {
      const vidBars = Array.from({ length: 72 }, (_, i) => Math.round(30 + 38 * Math.abs(Math.sin(i * 0.27))));
      paintWaveformPeaks(vidBars);
    } else if (waveformCache.has(recFile.fullPath)) {
      paintWaveformPeaks(waveformCache.get(recFile.fullPath));
    } else {
      paintWaveformPeaks(null);
      send({ type: "getRecordingWaveform", path: recFile.fullPath });
    }

    media.play().catch(() => showToast(`Could not play ${playingIsVideo ? "MP4" : "WAV"} file`, "error"));
    syncPlayerPlayState();
  }

  [audioEl, videoEl].forEach((el) => {
    el.addEventListener("timeupdate", () => { if (el === activeMediaEl()) updatePlayerProgress(); });
    el.addEventListener("loadedmetadata", () => { if (el === activeMediaEl()) updatePlayerProgress(); });
    el.addEventListener("play", () => { if (el === activeMediaEl()) syncPlayerPlayState(); });
    el.addEventListener("pause", () => { if (el === activeMediaEl()) syncPlayerPlayState(); });
    el.addEventListener("ended", () => {
      if (el === activeMediaEl()) { syncPlayerPlayState(); updatePlayerProgress(); }
    });
  });

  let wfScrubbing = false;
  const scrubAt = (clientX) => {
    const media = activeMediaEl();
    if (!media.duration || !playingPath) return;
    const rect = wfContainer.getBoundingClientRect();
    const t = Math.max(0, Math.min(1, (clientX - rect.left) / rect.width));
    media.currentTime = t * media.duration;
    updatePlayerProgress();
  };
  wfContainer.addEventListener("pointerdown", (e) => {
    wfScrubbing = true;
    wfContainer.setPointerCapture(e.pointerId);
    scrubAt(e.clientX);
  });
  wfContainer.addEventListener("pointermove", (e) => { if (wfScrubbing) scrubAt(e.clientX); });
  wfContainer.addEventListener("pointerup", () => { wfScrubbing = false; });

  $("playerPlayBtn").addEventListener("click", () => {
    if (!playingPath) {
      if (recordings && recordings.length > 0) loadAndPlayRecording(recordings[0]);
      return;
    }
    const media = activeMediaEl();
    if (media.paused) media.play().catch(() => {});
    else media.pause();
  });
  $("playerBack5Btn").addEventListener("click", () => {
    const media = activeMediaEl();
    if (playingPath) { media.currentTime = Math.max(0, media.currentTime - 5); updatePlayerProgress(); }
  });
  $("playerFwd5Btn").addEventListener("click", () => {
    const media = activeMediaEl();
    if (playingPath && media.duration) { media.currentTime = Math.min(media.duration, media.currentTime + 5); updatePlayerProgress(); }
  });
  $("playerPrevBtn").addEventListener("click", () => {
    if (!recordings || recordings.length === 0) return;
    const i = recordings.findIndex((r) => r.fullPath === playingPath);
    const next = i > 0 ? recordings[i - 1] : recordings[recordings.length - 1];
    loadAndPlayRecording(next);
  });
  $("playerNextBtn").addEventListener("click", () => {
    if (!recordings || recordings.length === 0) return;
    const i = recordings.findIndex((r) => r.fullPath === playingPath);
    const next = i >= 0 && i < recordings.length - 1 ? recordings[i + 1] : recordings[0];
    loadAndPlayRecording(next);
  });
  $("playerLoopBtn").addEventListener("click", () => {
    const next = !$("playerLoopBtn").classList.contains("active");
    audioEl.loop = next;
    videoEl.loop = next;
    $("playerLoopBtn").classList.toggle("active", next);
  });
  $("playerSpeedBtn").addEventListener("click", () => {
    speedIdx = (speedIdx + 1) % SPEEDS.length;
    audioEl.playbackRate = SPEEDS[speedIdx];
    videoEl.playbackRate = SPEEDS[speedIdx];
    $("playerSpeedBtn").textContent = `${SPEEDS[speedIdx]}x`;
  });

  $("recToggleBtn").addEventListener("click", () => {
    send({ type: recordingActive ? "stopRecording" : "startRecording" });
  });
  $("browseFolderBtn").addEventListener("click", () => send({ type: "browseRecordingFolder" }));
  $("openFolderBtn").addEventListener("click", () => send({ type: "openRecordingFolder" }));
  $("refreshRecBtn").addEventListener("click", () => send({ type: "refreshDevices" }));
  $("refreshTargetsBtn").addEventListener("click", () => send({ type: "refreshCaptureTargets" }));

  function ensureRecordConfig() {
    if (!patchbay) return null;
    if (!patchbay.record) {
      patchbay.record = {
        mode: "audio",
        targetHandle: "0",
        resolution: "1080p",
        fps: 60,
        videoBitrateKbps: 15000,
        audioBitrateKbps: 256,
      };
    }
    return patchbay.record;
  }

  function closeAllFlowDropdowns(exceptId = "") {
    document.querySelectorAll(".flow-dd").forEach((dd) => {
      if (dd.id !== exceptId) {
        dd.classList.remove("open");
        const menu = dd.querySelector(".flow-dd-menu");
        if (menu) menu.classList.add("hidden");
      }
    });
  }
  document.addEventListener("click", (e) => {
    if (!e.target.closest(".flow-dd")) closeAllFlowDropdowns();
  });

  function setupFlowDropdown(ddId, menuId) {
    const dd = $(ddId);
    const trigger = dd.querySelector(".flow-dd-trigger");
    trigger.addEventListener("click", (e) => {
      e.stopPropagation();
      const willOpen = !dd.classList.contains("open");
      closeAllFlowDropdowns(willOpen ? ddId : "");
      dd.classList.toggle("open", willOpen);
      $(menuId).classList.toggle("hidden", !willOpen);
    });
  }

  [
    ["capTargetDd", "capTargetMenu"],
    ["resDd", "resDdMenu"],
    ["fpsDd", "fpsDdMenu"],
    ["vbrDd", "vbrDdMenu"],
    ["abrDd", "abrDdMenu"],
  ].forEach(([ddId, menuId]) => setupFlowDropdown(ddId, menuId));

  // Clean alias fix: map exact menu IDs explicitly (with icons inside both trigger and options)
  function bindStaticDropdown(ddId, labelId, menuId, options, getVal, onSelect, icoId) {
    const menu = $(menuId);
    menu.innerHTML = "";
    options.forEach((opt) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "flow-dd-opt";
      btn.dataset.val = String(opt.val);
      const icoSpan = opt.ico ? `<span class="dd-ico">${opt.ico}</span>` : "";
      btn.innerHTML = `<span class="flow-dd-opt-main">${icoSpan}<span>${escapeHtml(opt.label)}</span></span><span class="flow-dd-opt-sub">${escapeHtml(opt.sub || "")}</span>`;
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        closeAllFlowDropdowns();
        if (recordingActive) return;
        onSelect(opt.val);
        renderRecorderScreen();
        pushPatchbay();
      });
      menu.appendChild(btn);
    });
    return () => {
      const cur = String(getVal());
      const matched = options.find((o) => String(o.val) === cur) || options[0];
      $(labelId).textContent = matched.label;
      if (icoId && $(icoId)) $(icoId).innerHTML = matched.ico || "";
      menu.querySelectorAll(".flow-dd-opt").forEach((b) => b.classList.toggle("active", b.dataset.val === String(matched.val)));
    };
  }

  const icoResQhd = `<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="#00f5d4" stroke-width="2.2"><rect x="2" y="3" width="20" height="14" rx="2"/><polyline points="16 7 19 7 19 10"/></svg>`;
  const icoResFhd = `<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="#38bdf8" stroke-width="2.2"><rect x="2" y="4" width="20" height="14" rx="2"/><line x1="8" y1="21" x2="16" y2="21"/></svg>`;
  const icoResHd = `<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="#94a3b8" stroke-width="2.2"><rect x="3" y="5" width="18" height="12" rx="2"/><line x1="9" y1="20" x2="15" y2="20"/></svg>`;
  const icoFpsFast = `<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="#00f5d4" stroke-width="2.2"><polygon points="13 2 3 14 12 14 11 22 21 10 12 10 13 2"/></svg>`;
  const icoFpsStd = `<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="#38bdf8" stroke-width="2.2"><circle cx="12" cy="12" r="9"/><polyline points="12 7 12 12 15.5 14"/></svg>`;
  const icoBitHi = `<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="#f43f8e" stroke-width="2.2"><path d="M12 2l3 7h7l-5.5 4.2L18.5 21 12 16.5 5.5 21l2-7.8L2 9h7z"/></svg>`;
  const icoBitMid = `<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="#f59e0b" stroke-width="2.2"><path d="M4 18h4V6H4z"/><path d="M10 18h4v-8h-4z"/><path d="M16 18h4v-4h-4z"/></svg>`;
  const icoAud = `<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="#8b5cf6" stroke-width="2.2"><path d="M9 18V5l12-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="18" cy="16" r="3"/></svg>`;

  const syncResDd = bindStaticDropdown("resDd", "resDdLabel", "resDdMenu", [
    { val: "native", label: "Native Source", sub: "1:1", ico: icoResQhd },
    { val: "1440p", label: "1440p QHD", sub: "2560x1440", ico: icoResQhd },
    { val: "1080p", label: "1080p FHD", sub: "1920x1080", ico: icoResFhd },
    { val: "720p", label: "720p HD", sub: "1280x720", ico: icoResHd },
  ], () => patchbay?.record?.resolution || "1080p", (v) => {
    const rec = ensureRecordConfig();
    rec.resolution = v;
    if (v === "1440p" && (rec.videoBitrateKbps || 15000) < 80000) {
      rec.videoBitrateKbps = 120000;
    }
  }, "resDdIco");

  const syncFpsDd = bindStaticDropdown("fpsDd", "fpsDdLabel", "fpsDdMenu", [
    { val: 60, label: "60 FPS Smooth", sub: "ULTRA", ico: icoFpsFast },
    { val: 30, label: "30 FPS Standard", sub: "BALANCED", ico: icoFpsStd },
    { val: 24, label: "24 FPS Cinema", sub: "LIGHT", ico: icoFpsStd },
  ], () => patchbay?.record?.fps || 60, (v) => { ensureRecordConfig().fps = Number(v); }, "fpsDdIco");

  const syncVbrDd = bindStaticDropdown("vbrDd", "vbrDdLabel", "vbrDdMenu", [
    { val: 200000, label: "200 Mbps Master", sub: "INSANE", ico: icoBitHi },
    { val: 160000, label: "160 Mbps Studio", sub: "RAW+", ico: icoBitHi },
    { val: 120000, label: "120 Mbps Extreme", sub: "PRO+", ico: icoBitHi },
    { val: 80000, label: "80 Mbps Ultra", sub: "CRISP+", ico: icoBitHi },
    { val: 50000, label: "50 Mbps High", sub: "SHARP+", ico: icoBitMid },
    { val: 40000, label: "40 Mbps Studio", sub: "QHD", ico: icoBitMid },
    { val: 25000, label: "25 Mbps Sharp", sub: "FHD", ico: icoBitMid },
    { val: 15000, label: "15 Mbps Crisp", sub: "DEFAULT", ico: icoBitMid },
    { val: 8000, label: "8 Mbps Web", sub: "COMPACT", ico: icoBitMid },
  ], () => patchbay?.record?.videoBitrateKbps || 25000, (v) => { ensureRecordConfig().videoBitrateKbps = Number(v); }, "vbrDdIco");

  const syncAbrDd = bindStaticDropdown("abrDd", "abrDdLabel", "abrDdMenu", [
    { val: 320, label: "320 kbps Master", sub: "AAC", ico: icoAud },
    { val: 256, label: "256 kbps Studio", sub: "AAC", ico: icoAud },
    { val: 192, label: "192 kbps Standard", sub: "AAC", ico: icoAud },
  ], () => patchbay?.record?.audioBitrateKbps || 320, (v) => { ensureRecordConfig().audioBitrateKbps = Number(v); }, "abrDdIco");

  document.querySelectorAll(".rec-prof-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (!patchbay || recordingActive) return;
      const rec = ensureRecordConfig();
      const prof = btn.dataset.prof;
      if (prof === "wav") {
        rec.mode = "audio";
        rec.targetHandle = "0";
      } else {
        if ((rec.mode || "audio") === "audio") {
          const mon = captureTargets.find((t) => t.isMonitor);
          if (mon) {
            rec.mode = "screen";
            rec.targetHandle = mon.handle;
          }
        }
        if (prof === "qhd") {
          rec.resolution = "1440p";
          rec.fps = 60;
          rec.videoBitrateKbps = 120000;
          rec.audioBitrateKbps = 320;
        } else {
          rec.resolution = "1080p";
          rec.fps = 60;
          rec.videoBitrateKbps = 80000;
          rec.audioBitrateKbps = 320;
        }
      }
      renderRecorderScreen();
      pushPatchbay();
    });
  });

  function detectRecMode() {
    if (!patchbay) return "custom";
    const recNode = patchbay.outputs.find((o) => o.isRecorder);
    if (!recNode) return "custom";
    const nonMics = patchbay.sources.filter((s) => s.kind !== 3);
    const mics = patchbay.sources.filter((s) => s.kind === 3);
    const wiredNonMics = nonMics.filter((s) => (s.connections || []).includes(recNode.id));
    const wiredMics = mics.filter((s) => (s.connections || []).includes(recNode.id));
    if (wiredNonMics.length === nonMics.length && nonMics.length > 0 && wiredMics.length === 0) return "system";
    if (wiredMics.length === mics.length && mics.length > 0 && wiredNonMics.length === 0) return "mic";
    if (wiredNonMics.length === nonMics.length && wiredMics.length === mics.length && patchbay.sources.length > 0) return "both";
    return "custom";
  }

  document.querySelectorAll(".rec-mode-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (!patchbay) return;
      const recNode = patchbay.outputs.find((o) => o.isRecorder);
      if (!recNode) return;
      const mode = btn.dataset.mode;
      if (mode !== "custom") {
        patchbay.sources.forEach((src) => {
          const isMic = src.kind === 3;
          const want = (mode === "both") || (mode === "system" && !isMic) || (mode === "mic" && isMic);
          src.connections = (src.connections || []).filter((id) => id !== recNode.id);
          if (want) src.connections.push(recNode.id);
        });
        renderRecorderScreen();
        scheduleWires();
        pushPatchbay();
      } else {
        document.querySelectorAll(".rec-mode-btn").forEach((b) => b.classList.toggle("active", b.dataset.mode === "custom"));
        $("recModeReadout").textContent = "Custom Mix";
      }
    });
  });

  function renderRecorderScreen() {
    if (!patchbay) return;
    const recCfg = ensureRecordConfig();
    const capMode = recCfg?.mode || "audio";
    const isVideoMode = capMode === "screen" || capMode === "window";

    $("qualityGrid").classList.toggle("dimmed", !isVideoMode);
    $("recFormatBadge").textContent = isVideoMode
      ? `${(recCfg.resolution || "1080p").toUpperCase()} \u2022 ${recCfg.fps || 60} FPS \u2022 MP4`
      : "48 kHz \u2022 WAV";

    if (!recordingActive) {
      $("recBtnLabel").textContent = isVideoMode
        ? (capMode === "window" ? "Record Window" : "Record Screen")
        : "Start Recording";
    }

    document.querySelectorAll(".rec-prof-btn").forEach((b) => {
      const isQhd = b.dataset.prof === "qhd" && isVideoMode && recCfg.resolution === "1440p";
      const isFhd = b.dataset.prof === "fhd" && isVideoMode && recCfg.resolution === "1080p" && recCfg.fps === 60;
      const isWav = b.dataset.prof === "wav" && !isVideoMode;
      b.classList.toggle("active", isQhd || isFhd || isWav);
    });

    const resMap = { native: "Native 1:1", "1440p": "2560x1440", "1080p": "1920x1080", "720p": "1280x720" };
    $("recStatRes").textContent = isVideoMode ? (resMap[recCfg.resolution] || "1920x1080") : "48 kHz WAV";
    if (!recordingActive) {
      $("recStatFps").textContent = isVideoMode ? `${recCfg.fps || 60} FPS` : "Stereo";
      $("recStatDrops").textContent = "0 Drops";
      $("recStatDrops").classList.remove("warn");
    }
    $("recStatEnc").textContent = isVideoMode ? `H.264 ${Math.round((recCfg.videoBitrateKbps || 15000) / 1000)}M` : "PCM 24-bit";

    // Sync Custom Quality Dropdowns
    syncResDd();
    syncFpsDd();
    syncVbrDd();
    syncAbrDd();

    // Build Custom Capture Target Dropdown (Audio Only + Displays + Open Windows)
    const menuEl = $("capTargetMenu");
    menuEl.innerHTML = "";
    const addOpt = (modeVal, handleVal, iconHtml, title, subText, active) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "flow-dd-opt" + (active ? " active" : "");
      btn.innerHTML = `<span class="flow-dd-opt-main">${iconHtml}<span>${escapeHtml(title)}</span></span><span class="flow-dd-opt-sub">${escapeHtml(subText || "")}</span>`;
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        closeAllFlowDropdowns();
        if (recordingActive) return;
        recCfg.mode = modeVal;
        recCfg.targetHandle = handleVal;
        renderRecorderScreen();
        pushPatchbay();
      });
      menuEl.appendChild(btn);
    };

    const audioIco = `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="#00f5d4" stroke-width="2.2"><path d="M9 18V5l12-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="18" cy="16" r="3"/></svg>`;
    addOpt("audio", "0", audioIco, "Audio Only (.WAV)", "48 kHz WAV", !isVideoMode);

    let activeTargetTitle = "Audio Only (.WAV)";
    let activeTriggerHtml = `${audioIco}<span>Audio Only (.WAV)</span>`;

    const mons = captureTargets.filter((t) => t.isMonitor);
    if (mons.length > 0) {
      const lbl = document.createElement("div");
      lbl.className = "flow-dd-group";
      lbl.textContent = "Displays / Entire Screen";
      menuEl.appendChild(lbl);
      mons.forEach((t) => {
        const isSel = isVideoMode && capMode === "screen" && t.handle === recCfg.targetHandle;
        const ico = `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="#38bdf8" stroke-width="2.2"><rect x="2" y="3" width="20" height="14" rx="2"/><line x1="8" y1="21" x2="16" y2="21"/></svg>`;
        if (isSel) {
          activeTargetTitle = t.title || "Primary Display";
          activeTriggerHtml = `${ico}<span>${escapeHtml(activeTargetTitle)}</span>`;
        }
        addOpt("screen", t.handle, ico, t.title, `${t.width}x${t.height}`, isSel);
      });
    }

    const wins = captureTargets.filter((t) => !t.isMonitor);
    if (wins.length > 0) {
      const lbl = document.createElement("div");
      lbl.className = "flow-dd-group";
      lbl.textContent = `Application Windows (${wins.length})`;
      menuEl.appendChild(lbl);
      wins.forEach((t) => {
        const isSel = isVideoMode && capMode === "window" && t.handle === recCfg.targetHandle;
        const ico = t.iconDataUrl
          ? `<img src="${t.iconDataUrl}" alt="" />`
          : `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="#f43f8e" stroke-width="2.2"><rect x="3" y="4" width="18" height="16" rx="2"/><line x1="3" y1="9" x2="21" y2="9"/></svg>`;
        if (isSel) {
          activeTargetTitle = t.title || t.processName || "Window";
          activeTriggerHtml = `${ico}<span>${escapeHtml(activeTargetTitle)}</span>`;
        }
        addOpt("window", t.handle, ico, t.title, t.processName || `${t.width}x${t.height}`, isSel);
      });
    }
    $("capTargetLabel").innerHTML = activeTriggerHtml;

    // Update Live Preview HUD (keep canvas always visible for video preview or live audio oscilloscope)
    $("recPreviewCanvas").classList.remove("hidden");
    $("previewAudioHero").classList.add("hidden");
    if (!isVideoMode) {
      $("hudTargetPill").textContent = "AUDIO MIX";
      $("hudQualPill").textContent = "48 kHz \u2022 24-bit WAV";
      $("previewFpsPill").textContent = "AUDIO WAV";
    } else {
      $("hudTargetPill").textContent = activeTargetTitle.slice(0, 36);
      const mbps = Math.round((recCfg.videoBitrateKbps || 15000) / 1000);
      $("hudQualPill").textContent = `${(recCfg.resolution || "1080p").toUpperCase()} \u2022 ${recCfg.fps || 60} FPS \u2022 ${mbps}M + ${recCfg.audioBitrateKbps || 256}k`;
    }

    $("recordingFolderText").textContent = patchbay.recordingFolder || "";
    const recNode = patchbay.outputs.find((o) => o.isRecorder);
    const chipsEl = $("recSourceChips");
    chipsEl.innerHTML = "";

    const curMode = detectRecMode();
    const modeLabels = { system: "System / Default Audio", mic: "Microphone Only", both: "System + Mic (Both)", custom: "Custom Multi-Select" };
    $("recModeReadout").textContent = modeLabels[curMode] || "Custom";
    document.querySelectorAll(".rec-mode-btn").forEach((b) => b.classList.toggle("active", b.dataset.mode === curMode));

    patchbay.sources.forEach((src) => {
      const isWired = recNode && (src.connections || []).includes(recNode.id);
      const chip = document.createElement("button");
      chip.className = "rec-chip" + (isWired ? " active" : "");
      chip.innerHTML = `
        <div class="rec-chip-left">
          <div class="rec-chip-ico">${sourceIconHtml(src)}</div>
          <div class="rec-chip-text">
            <div class="rec-chip-title">${escapeHtml(src.title)}</div>
            <div class="rec-chip-sub">${escapeHtml(src.subtitle || (src.kind === 3 ? "Microphone" : "Audio Source"))}</div>
          </div>
        </div>
        <div class="rec-chip-check">${isWired ? "\u2713" : ""}</div>
      `;
      chip.addEventListener("click", () => {
        if (!recNode) return;
        if ((src.connections || []).includes(recNode.id)) {
          src.connections = src.connections.filter((id) => id !== recNode.id);
        } else {
          src.connections = [...(src.connections || []), recNode.id];
        }
        renderRecorderScreen();
        scheduleWires();
        pushPatchbay();
      });
      chipsEl.appendChild(chip);
    });

    const listEl = $("recordingsList");
    listEl.innerHTML = "";
    if (!recordings || recordings.length === 0) {
      listEl.innerHTML = `<div class="rec-file-row"><div class="rec-file-info"><div class="rec-file-name">No recordings yet</div><div class="rec-file-meta">Choose Audio, Screen, or App Window and press Start Recording</div></div></div>`;
      return;
    }

    recordings.forEach((f) => {
      const row = document.createElement("div");
      const isCur = f.fullPath === playingPath;
      const curEl = activeMediaEl();
      const isPlaying = isCur && !curEl.paused;
      const isVid = !!f.isVideo || f.fileName.toLowerCase().endsWith(".mp4");
      row.className = "rec-file-row" + (isCur ? " playing" : "");
      row.dataset.path = f.fullPath;
      const mb = (f.sizeBytes / (1024 * 1024)).toFixed(2);
      const durTxt = f.durationSeconds > 0 ? `${fmtDur(f.durationSeconds)} \u2022 ` : "";
      const badgeSvg = isVid
        ? `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="#f43f8e" stroke-width="2.2"><polygon points="23 7 16 12 23 17 23 7"/><rect x="1" y="5" width="15" height="14" rx="2"/></svg>`
        : `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2"><path d="M9 18V5l12-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="18" cy="16" r="3"/></svg>`;
      row.innerHTML = `
        <div class="rec-file-badge">${badgeSvg}</div>
        <div class="rec-file-info">
          <div class="rec-file-name">${escapeHtml(f.fileName)}</div>
          <div class="rec-file-meta">${isVid ? "MP4 Video \u2022 " : "WAV \u2022 "}${durTxt}${mb} MB \u2022 ${escapeHtml(f.createdAt)}</div>
        </div>
        <div class="rec-file-actions">
          <button class="btn-mini play-btn">${isPlaying ? "Pause" : "Play"}</button>
          <button class="btn-mini rev-btn" data-tip="Show in Explorer">
            <svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2"><path d="M22 19a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2z"/></svg>
          </button>
          <button class="btn-mini danger del-btn" data-tip="Delete Recording">
            <svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2"><polyline points="3 6 5 6 21 6"/><path d="M19 6v14a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V6m3 0V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2"/></svg>
          </button>
        </div>
      `;
      row.querySelector(".play-btn").addEventListener("click", () => loadAndPlayRecording(f));
      row.querySelector(".rev-btn").addEventListener("click", () => send({ type: "revealRecording", path: f.fullPath }));
      row.querySelector(".del-btn").addEventListener("click", () => {
        if (playingPath === f.fullPath) {
          audioEl.pause();
          videoEl.pause();
          audioEl.removeAttribute("src");
          videoEl.removeAttribute("src");
          $("playerVideoWrap").classList.add("hidden");
          playingPath = "";
          playingIsVideo = false;
          $("playerTitle").textContent = "Select a recording below to play";
          $("playerSub").textContent = "Inline Playback \u2022 MP4 Video & Lossless WAV";
          paintWaveformPeaks(null);
          updatePlayerProgress();
        }
        send({ type: "deleteRecording", path: f.fullPath });
      });
      listEl.appendChild(row);
    });
  }

  // ========================================================
  // TELEMETRY, STACKED L/R OSCILLOSCOPES & SPECTRUM (60 FPS)
  // ========================================================
  function drawWaveformBars(canvas, smoothArr, targetArr, cTop, cBot, attack = 0.65, release = 0.3) {
    if (!canvas) return;
    const ctx = canvas.getContext("2d");
    const w = canvas.width, h = canvas.height;
    ctx.clearRect(0, 0, w, h);

    // Subtle horizontal centerline
    ctx.fillStyle = "rgba(255,255,255,0.06)";
    ctx.fillRect(0, h / 2 - 0.5, w, 1);

    const n = smoothArr.length;
    const gap = 3.5;
    const barW = (w - gap * (n - 1)) / n;
    const grad = ctx.createLinearGradient(0, 0, 0, h);
    grad.addColorStop(0, cTop);
    grad.addColorStop(0.5, cBot);
    grad.addColorStop(1, cTop);
    ctx.fillStyle = grad;

    for (let i = 0; i < n; i++) {
      const tgt = Math.max(0.03, targetArr[i] || 0);
      const alpha = tgt > smoothArr[i] ? attack : release;
      smoothArr[i] += (tgt - smoothArr[i]) * alpha;
      const bh = Math.max(2.5, smoothArr[i] * (h - 6));
      const x = i * (barW + gap);
      const y = (h - bh) * 0.5;
      ctx.beginPath();
      ctx.roundRect(x, y, barW, bh, 2);
      ctx.fill();
    }
  }

  const specCanvas = $("spectrumCanvas");
  const specCtx = specCanvas.getContext("2d");
  const specSmooth = new Array(32).fill(0);
  const specPeakHold = new Array(32).fill(0);
  let targetSpectrum = new Array(32).fill(0);
  let targetLeftPeak = 0, targetRightPeak = 0;
  let smoothLeftPeak = 0, smoothRightPeak = 0;

  const specGrad = specCtx.createLinearGradient(0, specCanvas.height, specCanvas.width, 0);
  specGrad.addColorStop(0, "#00f5d4");
  specGrad.addColorStop(0.5, "#8b5cf6");
  specGrad.addColorStop(1, "#f43f8e");

  function fmtPeakDb(lin) {
    if (lin <= 0.0005) return "-\u221e dB";
    const db = Math.max(-60, Math.min(0, 20 * Math.log10(lin)));
    return `${db.toFixed(1)} dB`;
  }

  let specLoopActive = false;
  function startSpectrumLoop() {
    if (specLoopActive) return;
    specLoopActive = true;
    const step = () => {
      if ($("screenSound").classList.contains("hidden")) {
        specLoopActive = false;
        return;
      }
      const w = specCanvas.width, h = specCanvas.height;
      specCtx.clearRect(0, 0, w, h);
      const gap = 4.5, barW = (w - gap * 31) / 32;
      for (let i = 0; i < 32; i++) {
        const tgt = running ? Math.max(0.03, targetSpectrum[i] || 0) : 0.03;
        const alpha = tgt > specSmooth[i] ? 0.62 : 0.28;
        specSmooth[i] += (tgt - specSmooth[i]) * alpha;
        if (specSmooth[i] >= specPeakHold[i]) specPeakHold[i] = specSmooth[i];
        else specPeakHold[i] = Math.max(specSmooth[i], specPeakHold[i] - 0.008);

        const x = i * (barW + gap);
        const bh = specSmooth[i] * (h - 8);
        specCtx.fillStyle = specGrad;
        specCtx.beginPath();
        specCtx.roundRect(x, h - bh, barW, bh, 3);
        specCtx.fill();

        const py = h - specPeakHold[i] * (h - 8) - 3;
        specCtx.fillStyle = "rgba(255,255,255,0.65)";
        specCtx.fillRect(x, Math.max(1, py), barW, 2);
      }

      drawWaveformBars($("leftWaveCanvas"), smoothLeftWave, targetLeftWave, "#00f5d4", "#38bdf8");
      drawWaveformBars($("rightWaveCanvas"), smoothRightWave, targetRightWave, "#f43f8e", "#8b5cf6");
      drawLiveToneWaves();

      // True hardware peak smoothing (runs whether matrix engine is running or paused)
      smoothLeftPeak += (targetLeftPeak - smoothLeftPeak) * (targetLeftPeak > smoothLeftPeak ? 0.65 : 0.26);
      smoothRightPeak += (targetRightPeak - smoothRightPeak) * (targetRightPeak > smoothRightPeak ? 0.65 : 0.26);
      const lDb = smoothLeftPeak > 0.0005 ? Math.max(0, Math.min(1, (20 * Math.log10(smoothLeftPeak) + 54) / 54)) : 0;
      const rDb = smoothRightPeak > 0.0005 ? Math.max(0, Math.min(1, (20 * Math.log10(smoothRightPeak) + 54) / 54)) : 0;
      $("leftSpkMeter").style.transform = `scaleX(${lDb.toFixed(3)})`;
      $("rightSpkMeter").style.transform = `scaleX(${rDb.toFixed(3)})`;
      $("leftDbTag").textContent = fmtPeakDb(smoothLeftPeak);
      $("rightDbTag").textContent = fmtPeakDb(smoothRightPeak);

      requestAnimationFrame(step);
    };
    requestAnimationFrame(step);
  }

  const micBandWaveState = {
    warm: new Array(28).fill(0.04),
    pres: new Array(28).fill(0.04),
    clar: new Array(28).fill(0.04),
    air: new Array(28).fill(0.04),
  };

  function drawMicToneWaves() {
    if (!patchbay) return;
    const d = patchbay.dsp;
    const b = !!d.micBypass;
    const n = 28;
    const mk = (s, e, gainDb) => {
      const mult = b ? 1.0 : Math.max(0.35, 1.0 + gainDb / 16);
      const out = new Array(n);
      for (let i = 0; i < n; i++) {
        const pos = s + (i / (n - 1)) * (e - s);
        const lo = Math.floor(pos), hi = Math.min(15, lo + 1);
        const v = (smoothMicSpec[lo] || 0) * (1 - (pos - lo)) + (smoothMicSpec[hi] || 0) * (pos - lo);
        out[i] = running ? Math.max(0.04, Math.min(1, v * mult)) : 0.04;
      }
      return out;
    };
    const d1 = "#475569", d2 = "#64748b";
    drawBandWaveCanvas("micWarmthWave", micBandWaveState.warm, mk(0, 4, d.micWarmthDb ?? 1.5), b ? d1 : "#f59e0b", b ? d2 : "#fbbf24");
    drawBandWaveCanvas("micPresenceWave", micBandWaveState.pres, mk(4, 9, d.micPresenceDb ?? 2.0), b ? d1 : "#00f5d4", b ? d2 : "#38bdf8");
    drawBandWaveCanvas("micClarityWave", micBandWaveState.clar, mk(8, 12, d.micClarityDb ?? 1.5), b ? d1 : "#38bdf8", b ? d2 : "#00f5d4");
    drawBandWaveCanvas("micAirWave", micBandWaveState.air, mk(11, 15, d.micAirDb ?? 1.5), b ? d1 : "#8b5cf6", b ? d2 : "#c084fc");
  }

  let micLoopActive = false;
  function startMicLoop() {
    if (micLoopActive) return;
    micLoopActive = true;
    const msCanvas = $("micSpectrumCanvas");
    const msCtx = msCanvas.getContext("2d");
    const msGrad = msCtx.createLinearGradient(0, msCanvas.height, msCanvas.width, 0);
    msGrad.addColorStop(0, "#f59e0b");
    msGrad.addColorStop(0.55, "#00f5d4");
    msGrad.addColorStop(1, "#8b5cf6");

    const step = () => {
      if ($("screenMic").classList.contains("hidden")) {
        micLoopActive = false;
        return;
      }

      drawWaveformBars($("micWaveCanvas"), smoothMicWave, targetMicWave, "#f59e0b", "#00f5d4");
      drawMicToneWaves();

      const w = msCanvas.width, h = msCanvas.height;
      msCtx.clearRect(0, 0, w, h);
      const gap = 5, barW = (w - gap * 15) / 16;
      for (let i = 0; i < 16; i++) {
        const tgt = running ? Math.max(0.03, targetMicSpec[i] || 0) : 0.03;
        const alpha = tgt > smoothMicSpec[i] ? 0.62 : 0.28;
        smoothMicSpec[i] += (tgt - smoothMicSpec[i]) * alpha;
        if (smoothMicSpec[i] >= micSpecPeakHold[i]) micSpecPeakHold[i] = smoothMicSpec[i];
        else micSpecPeakHold[i] = Math.max(smoothMicSpec[i], micSpecPeakHold[i] - 0.008);

        const x = i * (barW + gap);
        const bh = smoothMicSpec[i] * (h - 8);
        msCtx.fillStyle = msGrad;
        msCtx.beginPath();
        msCtx.roundRect(x, h - bh, barW, bh, 3);
        msCtx.fill();

        const py = h - micSpecPeakHold[i] * (h - 8) - 3;
        msCtx.fillStyle = "rgba(255,255,255,0.65)";
        msCtx.fillRect(x, Math.max(1, py), barW, 2);
      }

      smoothMicRawPeak += (targetMicRawPeak - smoothMicRawPeak) * (targetMicRawPeak > smoothMicRawPeak ? 0.68 : 0.28);
      smoothMicOutPeak += (targetMicOutPeak - smoothMicOutPeak) * (targetMicOutPeak > smoothMicOutPeak ? 0.68 : 0.28);
      const rawPct = smoothMicRawPeak > 0.0005 ? Math.max(0, Math.min(1, (20 * Math.log10(smoothMicRawPeak) + 54) / 54)) : 0;
      const outPct = smoothMicOutPeak > 0.0005 ? Math.max(0, Math.min(1, (20 * Math.log10(smoothMicOutPeak) + 54) / 54)) : 0;
      $("micRawMeter").style.transform = `scaleX(${rawPct.toFixed(3)})`;
      $("micOutMeter").style.transform = `scaleX(${outPct.toFixed(3)})`;
      const rawDbStr = fmtPeakDb(smoothMicRawPeak);
      const outDbStr = fmtPeakDb(smoothMicOutPeak);
      $("micRawDb").textContent = rawDbStr;
      $("micOutDb").textContent = outDbStr;
      $("micPeakReadout").textContent = `RAW ${rawDbStr} \u2022 OUT ${outDbStr}`;

      requestAnimationFrame(step);
    };
    requestAnimationFrame(step);
  }

  let recWaveLoopActive = false;
  function startRecWaveLoop() {
    if (recWaveLoopActive) return;
    recWaveLoopActive = true;
    const step = () => {
      if ($("screenRecorder").classList.contains("hidden")) {
        recWaveLoopActive = false;
        return;
      }
      drawWaveformBars($("recLiveWaveCanvas"), smoothRecWave, targetRecWave, "#f43f8e", "#00f5d4");

      const capMode = patchbay?.record?.mode || "audio";
      if (capMode === "audio") {
        const pv = $("recPreviewCanvas");
        if (pv) {
          if (pv.width !== 640 || pv.height !== 360) {
            pv.width = 640;
            pv.height = 360;
            cachedImgData = null;
          }
          const ctx = pv.getContext("2d", { alpha: false });
          const w = pv.width, h = pv.height;
          ctx.fillStyle = "#060914";
          ctx.fillRect(0, 0, w, h);

          ctx.strokeStyle = "rgba(255,255,255,0.05)";
          ctx.lineWidth = 1;
          for (let g = 1; g < 6; g++) {
            const y = (h / 6) * g;
            ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
          }

          const n = 22;
          const gap = 8;
          const barW = (w - 40 - gap * (n - 1)) / n;
          const gr = ctx.createLinearGradient(0, 20, 0, h - 20);
          gr.addColorStop(0, "#00f5d4");
          gr.addColorStop(0.5, "#8b5cf6");
          gr.addColorStop(1, "#f43f8e");
          ctx.fillStyle = gr;
          for (let i = 0; i < n; i++) {
            const amp = Math.max(0.05, smoothRecWave[i] || 0);
            const bh = amp * (h - 76);
            const x = 20 + i * (barW + gap);
            const y = (h - bh) * 0.5;
            ctx.beginPath();
            ctx.roundRect(x, y, barW, bh, 4);
            ctx.fill();
          }
          ctx.fillStyle = "rgba(180,196,230,0.55)";
          ctx.font = "600 12px 'JetBrains Mono', monospace";
          ctx.textAlign = "center";
          ctx.fillText(recordingActive ? "RECORDING 24-BIT STEREO WAV" : "READY \u2022 SELECT A DISPLAY / APP WINDOW OR RECORD AUDIO MIX", w / 2, h - 18);
        }
      }
      requestAnimationFrame(step);
    };
    requestAnimationFrame(step);
  }

  let waveLoopActive = false;
  function startWaveLoop() {
    if (waveLoopActive) return;
    waveLoopActive = true;
    const step = () => {
      if ($("screenPatchbay").classList.contains("hidden")) {
        waveLoopActive = false;
        return;
      }
      nodeCache.forEach((entry) => {
        if (!entry.hasActivity && entry.idle) return;
        const bars = entry.bars;
        const smooth = entry.waveSmooth;
        const target = entry.waveTarget;
        const rendered = entry.waveRendered;
        let allSettled = !entry.hasActivity;

        for (let i = 0; i < 22; i++) {
          const tgt = 0.14 + target[i] * 0.86;
          const alpha = tgt > smooth[i] ? 0.68 : 0.28;
          const next = smooth[i] + (tgt - smooth[i]) * alpha;
          smooth[i] = next;
          if (allSettled && next > 0.145) allSettled = false;

          if (Math.abs(next - rendered[i]) > 0.005) {
            rendered[i] = next;
            bars[i].style.transform = `scaleY(${next.toFixed(3)})`;
          }
        }

        if (allSettled) {
          for (let i = 0; i < 22; i++) {
            smooth[i] = 0.14;
            if (rendered[i] !== 0.14) {
              rendered[i] = 0.14;
              bars[i].style.transform = "scaleY(0.14)";
            }
          }
          entry.idle = true;
        } else {
          entry.idle = false;
        }
      });
      requestAnimationFrame(step);
    };
    requestAnimationFrame(step);
  }

  function applyNodeWaveTarget(entry, flatArr, offset) {
    if (!entry) return;
    let active = false;
    const target = entry.waveTarget;
    if (flatArr && flatArr.length >= offset + 22) {
      for (let i = 0; i < 22; i++) {
        const v = (flatArr[offset + i] || 0) * 0.01;
        target[i] = v;
        if (v > 0.01) active = true;
      }
    } else {
      target.fill(0);
    }
    entry.hasActivity = active;
    if (active) entry.idle = false;
  }

  function fmtClock(sec) {
    const m = Math.floor(sec / 60);
    const s = Math.floor(sec % 60);
    const d = Math.floor((sec * 10) % 10);
    return `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}.${d}`;
  }

  function updateTelemetry(t) {
    running = t.running;
    recordingActive = t.recordingActive;
    $("engineToggleBtn").classList.toggle("active", running);
    $("engineToggleText").textContent = running ? "LIVE" : "PAUSED";
    $("installDriverPill").classList.toggle("hidden", t.virtualCableFound);

    if (!$("screenPatchbay").classList.contains("hidden")) {
      const wirePeakBySrc = new Map();
      nodeCache.forEach((entry) => {
        if (entry.isSource) {
          applyNodeWaveTarget(entry, t.sourceWaves, entry.slotIdx * 22);
          const peak = (t.sourcePeaks && t.sourcePeaks[entry.slotIdx]) || 0;
          wirePeakBySrc.set(entry.model.id, entry.model.muted ? 0 : peak);
        } else if (entry.model.isRecorder) {
          applyNodeWaveTarget(entry, t.recorderWave, 0);
          if (entry.recBtn) entry.recBtn.classList.toggle("rec-on", recordingActive);
          if (entry.recClock) entry.recClock.textContent = recordingActive ? fmtClock(t.recordingSeconds || 0).slice(0, 5) : "READY";
        } else {
          applyNodeWaveTarget(entry, t.outputWaves, entry.slotIdx * 22);
        }
      });

      wireLayer.querySelectorAll("g[data-src]").forEach((g) => {
        const pk = running ? (wirePeakBySrc.get(g.dataset.src) || 0) : 0;
        const outObj = patchbay?.outputs?.find((o) => o.id === g.dataset.out);
        const flowing = pk > 0.008 && !(outObj && outObj.muted);
        g.classList.toggle("flowing", flowing);
        const glow = g.querySelector(".wire-glow");
        if (glow) glow.style.opacity = flowing ? String(Math.min(0.9, 0.25 + pk * 1.45).toFixed(2)) : "0.14";
      });
    }

    if (!$("screenRecorder").classList.contains("hidden")) {
      const capMode = patchbay?.record?.mode || "audio";
      const isVidRec = !!t.videoRecordingActive || (recordingActive && capMode !== "audio");
      $("recHeroDot").classList.toggle("active", recordingActive);
      $("recToggleBtn").classList.toggle("recording", recordingActive);
      $("recBtnLabel").textContent = recordingActive
        ? (isVidRec ? "Stop & Save MP4" : "Stop & Save WAV")
        : (capMode === "window" ? "Record Window" : capMode === "screen" ? "Record Screen" : "Start Recording");
      $("recClock").textContent = fmtClock(t.recordingSeconds || 0);
      $("recSize").textContent = `${((t.recordingBytes || 0) / (1024 * 1024)).toFixed(2)} MB recorded`;
      const rPct = (t.recorderPeak || 0) > 0.0005
        ? Math.max(0, Math.min(1, ((20 * Math.log10(t.recorderPeak) + 54) / 54)))
        : 0;
      $("recScreenMeter").style.transform = `scaleX(${rPct.toFixed(4)})`;
      $("recLeftMeter").style.transform = `scaleX(${rPct.toFixed(4)})`;
      $("recRightMeter").style.transform = `scaleX(${Math.min(1, rPct * 0.96).toFixed(4)})`;
      $("recPeakDbTag").textContent = fmtPeakDb(t.recorderPeak || 0);

      if (t.videoRecordingActive) {
        const dropCount = t.droppedFrames || 0;
        const dropTxt = dropCount > 0 ? ` \u2022 ${dropCount} drop` : "";
        $("recStatsTag").textContent = `${Math.round(t.actualVideoFps || 0)} FPS LIVE${dropTxt}`;
        $("recStatFps").textContent = `${(t.actualVideoFps || 0).toFixed(1)} FPS`;
        $("recStatDrops").textContent = `${dropCount} Drops`;
        $("recStatDrops").classList.toggle("warn", dropCount > 0);
      } else {
        $("recStatsTag").textContent = recordingActive ? "WAV LIVE" : "READY";
      }
      if (t.recorderWave) {
        for (let i = 0; i < 22; i++) targetRecWave[i] = (t.recorderWave[i] || 0) * 0.01;
      }
    }

    const mic = getMicNode();
    $("gateLed").classList.toggle("open", t.gateOpen);
    $("gateLed").textContent = t.gateOpen ? "GATE OPEN" : "GATE CLOSED";
    $("micLiveDot").classList.toggle("muted", !!(mic && mic.muted));
    $("micLiveDot").classList.toggle("active", !!(running && mic && !mic.muted && (t.micProcessedPeak || 0) > 0.005));

    targetMicRawPeak = t.micRawPeak || 0;
    targetMicOutPeak = t.micProcessedPeak || 0;
    if (t.micWave) {
      for (let i = 0; i < 32; i++) targetMicWave[i] = (t.micWave[i] || 0) * 0.01;
    }
    if (t.micSpectrum) {
      for (let i = 0; i < 16; i++) targetMicSpec[i] = (t.micSpectrum[i] || 0) * 0.01;
    }

    const nGr = typeof t.micNoiseGrDb === "number" ? t.micNoiseGrDb : 0;
    $("micNsGrBadge").textContent = `${nGr <= -0.1 ? nGr.toFixed(1) : "0.0"} dB`;
    $("micNsGrBadge").classList.toggle("reducing", nGr <= -0.4);

    const cGr = typeof t.micCompGrDb === "number" ? t.micCompGrDb : 0;
    $("micCompGrBadge").textContent = `${cGr <= -0.1 ? cGr.toFixed(1) : "0.0"} dB`;
    $("micCompGrBadge").classList.toggle("reducing", cGr <= -0.4);

    const dGr = typeof t.micDeEssGrDb === "number" ? t.micDeEssGrDb : 0;
    $("micDeEssGrBadge").textContent = `${dGr <= -0.1 ? dGr.toFixed(1) : "0.0"} dB`;
    $("micDeEssGrBadge").classList.toggle("reducing", dGr <= -0.4);

    const duckPct = Math.round((1 - Math.max(0.1, Math.min(1, t.duckGain ?? 1))) * 100);
    $("duckGrBadge").textContent = duckPct >= 2 ? `-${duckPct}%` : "0%";
    $("duckGrBadge").classList.toggle("reducing", duckPct >= 3);

    const view = getMonView();

    if (view === "speakers") {
      targetLeftPeak = t.hwLeftPeak ?? t.leftPeak ?? 0;
      targetRightPeak = t.hwRightPeak ?? t.rightPeak ?? 0;
      if (typeof t.hwLeftVol === "number") {
        $("leftGainTag").textContent = `HW ${Math.round(t.hwLeftVol * 100)}%`;
        $("rightGainTag").textContent = `HW ${Math.round(t.hwRightVol * 100)}%`;
      }
      if (t.leftWave) {
        for (let i = 0; i < 32; i++) targetLeftWave[i] = (t.leftWave[i] || 0) * 0.01;
      }
      if (t.rightWave) {
        for (let i = 0; i < 32; i++) targetRightWave[i] = (t.rightWave[i] || 0) * 0.01;
      }
    } else {
      targetLeftPeak = t.vcLeftPeak || 0;
      targetRightPeak = t.vcRightPeak || 0;
      const d = patchbay?.dsp;
      if (d) {
        let p = Math.max(-1, Math.min(1, d.masterPan || 0));
        let lPct = p <= 0 ? 100 : Math.round(Math.pow(1 - p, 1.35) * 100);
        let rPct = p >= 0 ? 100 : Math.round(Math.pow(1 + p, 1.35) * 100);
        if (d.swapLR) [lPct, rPct] = [rPct, lPct];
        $("leftGainTag").textContent = `${lPct}%`;
        $("rightGainTag").textContent = `${rPct}%`;
      }
      if (t.vcLeftWave) {
        for (let i = 0; i < 32; i++) targetLeftWave[i] = (t.vcLeftWave[i] || 0) * 0.01;
      }
      if (t.vcRightWave) {
        for (let i = 0; i < 32; i++) targetRightWave[i] = (t.vcRightWave[i] || 0) * 0.01;
      }
    }

    if (patchbay?.dsp?.limiterEnabled) {
      const gr = typeof t.limiterGrDb === "number" ? t.limiterGrDb : 0;
      $("limiterGrBadge").textContent = `${gr <= -0.1 ? gr.toFixed(1) : "0.0"} dB`;
      $("limiterGrBadge").classList.toggle("reducing", gr <= -0.3);
    }

    if (t.spectrum) {
      for (let i = 0; i < 32; i++) targetSpectrum[i] = (t.spectrum[i] || 0) * 0.01;
    }
  }

  function showToast(text, level = "info") {
    const container = $("toastContainer");
    while (container.children.length >= 3) {
      container.firstElementChild.remove();
    }
    const lvl = level === "error" || level === "success" ? level : "info";
    const icons = {
      info: `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2"><circle cx="12" cy="12" r="10"/><line x1="12" y1="16" x2="12" y2="12"/><line x1="12" y1="8" x2="12.01" y2="8"/></svg>`,
      success: `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.4"><polyline points="20 6 9 17 4 12"/></svg>`,
      error: `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.4"><circle cx="12" cy="12" r="10"/><line x1="15" y1="9" x2="9" y2="15"/><line x1="9" y1="9" x2="15" y2="15"/></svg>`
    };
    const el = document.createElement("div");
    el.className = `toast ${lvl}`;
    el.innerHTML = `
      <div class="toast-ico">${icons[lvl]}</div>
      <div class="toast-msg">${escapeHtml(text)}</div>
      <button class="toast-close" data-tip="Dismiss">&times;</button>
      <div class="toast-bar"></div>
    `;
    const timer = setTimeout(() => el.remove(), 3900);
    el.querySelector(".toast-close").addEventListener("click", () => {
      clearTimeout(timer);
      el.remove();
    });
    container.appendChild(el);
  }

  function escapeHtml(str) {
    return String(str || "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  if (window.chrome && window.chrome.webview) {
    window.chrome.webview.addEventListener("sharedbufferreceived", (e) => {
      try {
        const buf = e.getBuffer();
        if (buf) {
          previewSharedView = new Uint8ClampedArray(buf);
          cachedImgData = null;
        }
      } catch {}
    });

    window.chrome.webview.addEventListener("message", (event) => {
      const msg = event.data;
      if (!msg || !msg.type) return;

      if (msg.type === "state") {
        patchbay = msg.patchbay;
        renderDevices = msg.renderDevices || [];
        captureDevices = msg.captureDevices || [];
        sessions = msg.sessions || [];
        recordings = msg.recordings || [];
        captureTargets = msg.captureTargets || [];
        virtualCableInstalled = !!msg.virtualCableInstalled;

        $("installDriverPill").classList.toggle("hidden", virtualCableInstalled);
        $("trayToggle").classList.toggle("on", !!patchbay.minimizeToTray);
        $("pinBtn").classList.toggle("active", !!patchbay.alwaysOnTop);

        renderPatchbay();
        syncSoundControls();
        syncMicControls();
        renderRecorderScreen();
        if (getMonView() === "both") {
          hwSpeakerPan = patchbay?.dsp?.masterPan || 0;
          sendHwBalance();
        }
      } else if (msg.type === "pinState") {
        if (patchbay) patchbay.alwaysOnTop = !!msg.pinned;
        $("pinBtn").classList.toggle("active", !!msg.pinned);
      } else if (msg.type === "windowState") {
        isWindowMaximized = !!msg.maximized;
        if (isWindowMaximized) document.body.style.cursor = "";
      } else if (msg.type === "sessions") {
        sessions = msg.sessions || [];
      } else if (msg.type === "captureTargets") {
        captureTargets = msg.captureTargets || [];
        if (!$("screenRecorder").classList.contains("hidden")) {
          renderRecorderScreen();
        }
      } else if (msg.type === "previewTick") {
        if (previewSharedView && msg.w > 0 && msg.h > 0 &&
            (patchbay?.record?.mode || "audio") !== "audio" &&
            !$("screenRecorder").classList.contains("hidden")) {
          const cv = $("recPreviewCanvas");
          if (cv.width !== msg.w || cv.height !== msg.h) {
            cv.width = msg.w;
            cv.height = msg.h;
            cachedImgData = null;
          }
          const ctx = cv.getContext("2d", { alpha: false });
          if (!cachedImgData) cachedImgData = ctx.createImageData(msg.w, msg.h);
          const byteLen = msg.w * msg.h * 4;
          if (byteLen <= previewSharedView.length) {
            cachedImgData.data.set(previewSharedView.subarray(0, byteLen));
            ctx.putImageData(cachedImgData, 0, 0);
            cv.classList.remove("hidden");
            $("previewAudioHero").classList.add("hidden");

            pvFrameCount++;
            const now = performance.now();
            if (now - pvFpsTimer >= 500) {
              const fpsVal = Math.round((pvFrameCount * 1000) / (now - pvFpsTimer));
              $("previewFpsPill").textContent = `${fpsVal} FPS GPU`;
              pvFrameCount = 0;
              pvFpsTimer = now;
            }
          }
        }
      } else if (msg.type === "recordings") {
        recordings = msg.recordings || [];
        renderRecorderScreen();
      } else if (msg.type === "recordingWaveform") {
        if (msg.path && msg.peaks) {
          waveformCache.set(msg.path, msg.peaks);
          if (msg.path === playingPath) {
            paintWaveformPeaks(msg.peaks);
            if (msg.sampleRate) {
              const srKhz = (msg.sampleRate / 1000).toFixed(1).replace(/\.0$/, "");
              const chTxt = msg.channels === 1 ? "Mono" : "Stereo";
              const curFile = recordings.find((r) => r.fullPath === msg.path);
              const mb = curFile ? (curFile.sizeBytes / (1024 * 1024)).toFixed(2) : "";
              $("playerSub").textContent = `${srKhz} kHz \u2022 ${chTxt}${mb ? ` \u2022 ${mb} MB` : ""}`;
            }
          }
        }
      } else if (msg.type === "telemetry") {
        updateTelemetry(msg);
      } else if (msg.type === "toast") {
        showToast(msg.text, msg.level);
      }
    });
  }

  // ========================================================
  // CUSTOM GLASS TOOLTIPS (REPLACES ALL NATIVE BROWSER TOOLTIPS)
  // ========================================================
  (function initCustomTooltips() {
    const tipEl = $("flowTooltip");
    if (!tipEl) return;

    const harvestNativeTitles = (root) => {
      if (!root || root.nodeType !== 1) return;
      if (root.hasAttribute && root.hasAttribute("title")) {
        const val = root.getAttribute("title");
        if (val && !root.dataset.tip) root.dataset.tip = val;
        root.removeAttribute("title");
      }
      root.querySelectorAll?.("[title]").forEach((el) => {
        const val = el.getAttribute("title");
        if (val && !el.dataset.tip) el.dataset.tip = val;
        el.removeAttribute("title");
      });
    };

    harvestNativeTitles(document.body);
    const mo = new MutationObserver((muts) => {
      muts.forEach((m) => m.addedNodes.forEach(harvestNativeTitles));
    });
    mo.observe(document.body, { childList: true, subtree: true });

    let activeTarget = null;
    let showTimer = null;
    let lastHideAt = 0;

    const positionTooltip = (target) => {
      const rect = target.getBoundingClientRect();
      if (rect.width <= 0 || rect.height <= 0) return false;
      const vw = window.innerWidth;
      const vh = window.innerHeight;
      const tw = tipEl.offsetWidth;
      const th = tipEl.offsetHeight;
      const gap = 9;

      const preferBottom = rect.top < (th + gap + 14) || rect.top < 70;
      const placeBottom = preferBottom && (rect.bottom + th + gap + 8 <= vh);
      let top = placeBottom ? (rect.bottom + gap) : (rect.top - th - gap);
      top = Math.max(8, Math.min(vh - th - 8, top));

      const cx = rect.left + rect.width * 0.5;
      let left = cx - tw * 0.5;
      left = Math.max(8, Math.min(vw - tw - 8, left));

      const arrowX = Math.max(12, Math.min(tw - 12, cx - left));
      tipEl.style.left = `${Math.round(left)}px`;
      tipEl.style.top = `${Math.round(top)}px`;
      tipEl.style.setProperty("--tip-arrow-x", `${Math.round(arrowX)}px`);
      tipEl.classList.toggle("place-bottom", placeBottom);
      tipEl.classList.toggle("place-top", !placeBottom);
      return true;
    };

    const showTipNow = (target) => {
      if (!target || !document.contains(target)) return hideTip();
      const text = (target.dataset?.tip || "").trim();
      if (!text) return hideTip();
      tipEl.textContent = text;
      tipEl.classList.remove("visible");
      if (!positionTooltip(target)) return hideTip();
      tipEl.setAttribute("aria-hidden", "false");
      tipEl.classList.add("visible");
    };

    const hideTip = () => {
      clearTimeout(showTimer);
      showTimer = null;
      if (tipEl.classList.contains("visible")) lastHideAt = performance.now();
      activeTarget = null;
      tipEl.classList.remove("visible");
      tipEl.setAttribute("aria-hidden", "true");
    };

    document.addEventListener("mouseover", (e) => {
      const candidate = e.target?.closest?.("[data-tip], [title]");
      if (!candidate) {
        if (activeTarget) hideTip();
        return;
      }
      if (candidate.hasAttribute("title")) harvestNativeTitles(candidate);
      if (candidate === activeTarget) return;
      clearTimeout(showTimer);
      activeTarget = candidate;
      const warm = (performance.now() - lastHideAt) < 220;
      showTimer = setTimeout(() => showTipNow(candidate), warm ? 30 : 170);
    });

    document.addEventListener("mouseout", (e) => {
      if (!activeTarget) return;
      const next = e.relatedTarget?.closest?.("[data-tip]");
      if (next !== activeTarget && !activeTarget.contains(e.relatedTarget)) {
        hideTip();
      }
    });

    document.addEventListener("mousedown", hideTip, true);
    document.addEventListener("wheel", hideTip, { passive: true });
    document.addEventListener("keydown", (e) => { if (e.key === "Escape") hideTip(); });
    window.addEventListener("blur", hideTip);
  })();
})();
