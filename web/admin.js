(() => {
  "use strict";

  const state = {
    csrf: null,
    allowEmergency: false,
    online: false,
    statusBusy: false,
    capturesBefore: null,
    eventsBefore: null,
    refreshTimer: null,
  };

  const $ = (selector) => document.querySelector(selector);
  const loginView = $("#login-view");
  const dashboardView = $("#dashboard-view");
  const loginForm = $("#login-form");
  const loginError = $("#login-error");
  const tokenInput = $("#token");
  const actionResultEl = $("#action-result");
  const emergencyDialog = $("#emergency-dialog");
  const emergencyError = $("#emergency-error");

  function errorText(data, fallback) {
    if (!data) return fallback;
    if (typeof data.message === "string") return data.message;
    if (typeof data.reason === "string") return data.reason;
    if (typeof data.detail === "string") return data.detail;
    if (Array.isArray(data.detail)) return data.detail.map((d) => d.msg || "bad request").join("; ");
    return fallback;
  }

  async function api(path, options = {}) {
    const method = options.method || "GET";
    const body = options.body === undefined ? null : options.body;
    const headers = {};
    if (body !== null) headers["Content-Type"] = "application/json";
    if (state.csrf) headers["X-CSRF-Token"] = state.csrf;
    const response = await fetch(path, {
      method,
      headers,
      credentials: "same-origin",
      body: body === null ? undefined : JSON.stringify(body),
    });
    let data = null;
    try {
      data = await response.json();
    } catch (_) {
      data = null;
    }
    if (response.status === 401 && !path.endsWith("/login")) {
      showLogin();
      throw new Error("Session expired. Sign in again.");
    }
    if (!response.ok) {
      const error = new Error(errorText(data, "Request failed (" + response.status + ")"));
      error.status = response.status;
      error.data = data;
      throw error;
    }
    return data;
  }

  function showLogin() {
    if (state.refreshTimer) {
      clearInterval(state.refreshTimer);
      state.refreshTimer = null;
    }
    state.csrf = null;
    dashboardView.hidden = true;
    loginView.hidden = false;
    tokenInput.focus();
  }

  function showDashboard() {
    loginView.hidden = true;
    dashboardView.hidden = false;
    if (!state.refreshTimer) {
      state.refreshTimer = setInterval(() => {
        if (document.visibilityState === "visible" && !dashboardView.hidden) {
          loadStats().catch(() => {});
          loadStatus().catch(() => {});
        }
      }, 15000);
    }
  }

  function fmtTime(ts) {
    if (!ts) return "—";
    return new Date(ts * 1000).toLocaleString([], {
      month: "short",
      day: "numeric",
      hour: "2-digit",
      minute: "2-digit",
    });
  }

  function fmtRelative(ts) {
    if (!ts) return "never";
    const seconds = Math.max(0, Math.floor(Date.now() / 1000 - ts));
    if (seconds < 10) return "just now";
    if (seconds < 60) return seconds + "s ago";
    if (seconds < 3600) return Math.floor(seconds / 60) + "m ago";
    if (seconds < 86400) return Math.floor(seconds / 3600) + "h ago";
    return Math.floor(seconds / 86400) + "d ago";
  }

  function fmtUptime(seconds) {
    if (seconds === undefined || seconds === null) return "—";
    const s = Math.max(0, Number(seconds));
    if (s < 60) return s + "s";
    if (s < 3600) return Math.floor(s / 60) + "m";
    if (s < 86400) return Math.floor(s / 3600) + "h " + Math.floor((s % 3600) / 60) + "m";
    return Math.floor(s / 86400) + "d " + Math.floor((s % 86400) / 3600) + "h";
  }

  function setActionResult(text, kind = "") {
    actionResultEl.textContent = text;
    actionResultEl.className = "action-result" + (kind ? " " + kind : "");
  }

  function makeElement(tag, className, text) {
    const element = document.createElement(tag);
    if (className) element.className = className;
    if (text !== undefined) element.textContent = text;
    return element;
  }

  /* ---------- login ---------- */

  loginForm.addEventListener("submit", async (event) => {
    event.preventDefault();
    loginError.textContent = "";
    const token = tokenInput.value;
    if (!token) return;
    const button = loginForm.querySelector("button[type=submit]");
    button.disabled = true;
    button.textContent = "Signing in…";
    try {
      const data = await api("/api/v1/admin/login", { method: "POST", body: { token } });
      state.csrf = data.csrf;
      state.allowEmergency = !!data.allow_emergency_open;
      tokenInput.value = "";
      $("#box-id").textContent = data.box_id;
      showDashboard();
      await loadAll();
    } catch (error) {
      loginError.textContent = error.status === 429
        ? "Too many attempts. Wait a few minutes."
        : error.message;
    } finally {
      button.disabled = false;
      button.textContent = "Sign in";
    }
  });

  $("#logout").addEventListener("click", async () => {
    try {
      await api("/api/v1/admin/logout", { method: "POST", body: {} });
    } catch (_) {
      // ignore: the cookie is cleared locally either way on the next login view
    }
    showLogin();
    setActionResult("");
  });

  /* ---------- loaders ---------- */

  async function loadStats() {
    const data = await api("/api/v1/admin/stats");
    const stats = data.stats;
    $("#chart-meta").textContent = "timezone: " + stats.timezone;
    renderKpis(stats);
    renderChart(stats.series);
  }

  function renderKpis(stats) {
    const container = $("#kpis");
    container.innerHTML = "";
    const cards = [
      { label: "Opens today", value: stats.opens_today, sub: "since local midnight" },
      { label: "Opens this week", value: stats.opens_week, sub: "since Monday" },
      { label: "Failed attempts", value: stats.failed_7d, sub: "wrong PIN + lockouts · 7d" },
      { label: "No-face rejections", value: stats.no_face_7d, sub: "last 7 days" },
      { label: "Emergency opens", value: stats.emergency_total, sub: "all time" },
      { label: "Last unlock", value: stats.last_unlock_ts ? fmtRelative(stats.last_unlock_ts) : "—", sub: stats.last_unlock_ts ? fmtTime(stats.last_unlock_ts) : "no opens yet" },
    ];
    for (const card of cards) {
      const element = makeElement("div", "kpi");
      element.appendChild(makeElement("div", "label", card.label));
      element.appendChild(makeElement("div", "value", String(card.value)));
      element.appendChild(makeElement("div", "sub", card.sub));
      container.appendChild(element);
    }
  }

  function renderChart(series) {
    const container = $("#chart");
    container.innerHTML = "";
    if (!series || !series.length) {
      container.appendChild(makeElement("div", "empty", "No data yet."));
      return;
    }
    const width = 560;
    const height = 190;
    const padLeft = 28;
    const padRight = 8;
    const padTop = 18;
    const padBottom = 28;
    const max = Math.max(1, ...series.map((item) => item.opens));
    const slot = (width - padLeft - padRight) / series.length;
    const ns = "http://www.w3.org/2000/svg";
    const svg = document.createElementNS(ns, "svg");
    svg.setAttribute("viewBox", "0 0 " + width + " " + height);
    svg.setAttribute("role", "img");
    svg.setAttribute("aria-label", "Opens per day for the last 14 days");

    const defs = document.createElementNS(ns, "defs");
    const gradient = document.createElementNS(ns, "linearGradient");
    gradient.setAttribute("id", "barGradient");
    gradient.setAttribute("x1", "0");
    gradient.setAttribute("y1", "0");
    gradient.setAttribute("x2", "0");
    gradient.setAttribute("y2", "1");
    const stop1 = document.createElementNS(ns, "stop");
    stop1.setAttribute("offset", "0%");
    stop1.setAttribute("stop-color", "#55e6a4");
    const stop2 = document.createElementNS(ns, "stop");
    stop2.setAttribute("offset", "100%");
    stop2.setAttribute("stop-color", "#1f9e6b");
    gradient.appendChild(stop1);
    gradient.appendChild(stop2);
    defs.appendChild(gradient);
    svg.appendChild(defs);

    const baseline = document.createElementNS(ns, "line");
    baseline.setAttribute("x1", padLeft);
    baseline.setAttribute("x2", width - padRight);
    baseline.setAttribute("y1", height - padBottom);
    baseline.setAttribute("y2", height - padBottom);
    baseline.setAttribute("stroke", "#243651");
    svg.appendChild(baseline);

    series.forEach((item, index) => {
      const x = padLeft + index * slot + slot * 0.18;
      const barWidth = slot * 0.64;
      const usable = height - padTop - padBottom;
      const barHeight = item.opens > 0 ? Math.max(3, (item.opens / max) * usable) : 2;
      const y = height - padBottom - barHeight;
      const rect = document.createElementNS(ns, "rect");
      rect.setAttribute("x", x);
      rect.setAttribute("y", y);
      rect.setAttribute("width", barWidth);
      rect.setAttribute("height", barHeight);
      rect.setAttribute("rx", "3");
      rect.setAttribute("class", item.opens > 0 ? "bar" : "bar-empty");
      const title = document.createElementNS(ns, "title");
      title.textContent = item.date + ": " + item.opens + " open" + (item.opens === 1 ? "" : "s");
      rect.appendChild(title);
      svg.appendChild(rect);

      if (item.opens > 0) {
        const count = document.createElementNS(ns, "text");
        count.setAttribute("x", x + barWidth / 2);
        count.setAttribute("y", y - 5);
        count.setAttribute("text-anchor", "middle");
        count.textContent = String(item.opens);
        svg.appendChild(count);
      }

      if (index % 2 === 0 || series.length <= 8) {
        const label = document.createElementNS(ns, "text");
        label.setAttribute("x", x + barWidth / 2);
        label.setAttribute("y", height - 9);
        label.setAttribute("text-anchor", "middle");
        label.textContent = item.date.slice(5);
        svg.appendChild(label);
      }
    });

    container.appendChild(svg);
  }

  async function loadStatus() {
    if (state.statusBusy) return;
    state.statusBusy = true;
    try {
      const data = await api("/api/v1/admin/status");
      state.online = !!data.online;
      state.allowEmergency = !!data.allow_emergency_open;
      renderStatus(data);
    } finally {
      state.statusBusy = false;
    }
  }

  function renderStatus(data) {
    const status = data.status || data.last_known || {};
    const online = !!data.online;
    const pill = $("#online-pill");
    pill.textContent = online ? "Online" : "Offline";
    pill.className = "pill " + (online ? "online" : "offline");
    $("#offline-note").hidden = online;

    const pinState = status.used ? "used" : status.expired ? "expired" : status.pin_active ? "active" : "none";
    const pinClass = pinState === "active" ? "good" : pinState === "used" || pinState === "expired" ? "warn" : "";
    const lockout = status.locked_out ? "locked" : "clear";
    const lockoutClass = status.locked_out ? "bad" : "good";

    const overrideUntil = data.face_override_until;
    const overrideActive = overrideUntil && overrideUntil * 1000 > Date.now();
    $("#override-label").textContent = overrideActive
      ? "Face check skipped until " + fmtTime(overrideUntil)
      : "Face check required";

    const strip = $("#status-strip");
    strip.innerHTML = "";
    const chips = [
      ["Connection", online ? "Online" : "Offline", online ? "good" : "bad"],
      ["Last seen", fmtRelative(data.last_seen), ""],
      ["PIN", pinState, pinClass],
      ["Lockout", lockout, lockoutClass],
      ["Firmware uptime", fmtUptime(status.uptime_s), ""],
      ["Wi-Fi", status.rssi !== undefined && status.rssi !== null ? status.rssi + " dBm" : "—", ""],
      ["Live status", data.status ? "live" : "last known", data.status ? "good" : "warn"],
    ];
    for (const [label, value, kind] of chips) {
      const chip = makeElement("div", "status-chip");
      chip.appendChild(makeElement("div", "label", label));
      chip.appendChild(makeElement("div", "value" + (kind ? " " + kind : ""), String(value)));
      strip.appendChild(chip);
    }

    const disabled = !online;
    for (const action of ["issue", "revoke", "clear-lockout", "face-on", "face-off", "emergency"]) {
      const button = document.querySelector('[data-action="' + action + '"]');
      if (!button) continue;
      button.disabled = disabled;
      if (action === "emergency") {
        button.disabled = disabled || !state.allowEmergency;
        button.title = state.allowEmergency ? "" : "Disabled by ALLOW_EMERGENCY_OPEN";
      }
    }
  }

  async function loadCaptures(reset) {
    const params = new URLSearchParams({ limit: "24" });
    if (!reset && state.capturesBefore) params.set("before", String(state.capturesBefore));
    const outcome = $("#capture-filter").value;
    if (outcome) params.set("outcome", outcome);
    const data = await api("/api/v1/admin/evidence?" + params.toString());
    const gallery = $("#gallery");
    if (reset) {
      gallery.innerHTML = "";
      state.capturesBefore = null;
    }
    if (reset && !data.evidence.length) {
      gallery.appendChild(makeElement("div", "empty", "No captures saved yet."));
    }
    for (const item of data.evidence) {
      const card = makeElement("div", "capture");
      const link = document.createElement("a");
      link.href = item.url;
      link.target = "_blank";
      link.rel = "noopener";
      const image = document.createElement("img");
      image.src = item.url;
      image.alt = "Capture from " + fmtTime(item.ts);
      image.loading = "lazy";
      link.appendChild(image);
      card.appendChild(link);
      const meta = makeElement("div", "meta");
      meta.appendChild(makeElement("span", "badge " + item.outcome, item.outcome.replace(/_/g, " ")));
      meta.appendChild(makeElement("div", "time", fmtTime(item.ts)));
      card.appendChild(meta);
      gallery.appendChild(card);
    }
    state.capturesBefore = data.next_before;
    $("#more-captures").hidden = !data.next_before;
  }

  async function loadEvents(reset) {
    const params = new URLSearchParams({ limit: "50" });
    if (!reset && state.eventsBefore) params.set("before", String(state.eventsBefore));
    const type = $("#event-filter").value.trim();
    if (type) params.set("type", type);
    const data = await api("/api/v1/admin/events?" + params.toString());
    const tbody = $("#events-table tbody");
    if (reset) {
      tbody.innerHTML = "";
      state.eventsBefore = null;
    }
    if (reset && !data.events.length) {
      const row = document.createElement("tr");
      const cell = makeElement("td", "detail", "No events yet.");
      cell.colSpan = 3;
      row.appendChild(cell);
      tbody.appendChild(row);
    }
    for (const event of data.events) {
      const row = document.createElement("tr");
      row.appendChild(makeElement("td", "", fmtTime(event.ts)));
      row.appendChild(makeElement("td", "type", event.type));
      const detail = event.detail ? JSON.stringify(event.detail) : "—";
      row.appendChild(makeElement("td", "detail", detail));
      tbody.appendChild(row);
    }
    state.eventsBefore = data.next_before;
    $("#more-events").hidden = !data.next_before;
  }

  async function loadAll() {
    await Promise.allSettled([
      loadStats(),
      loadStatus(),
      loadCaptures(true),
      loadEvents(true),
    ]);
  }

  /* ---------- actions ---------- */

  async function doAction(name) {
    let path = "";
    let body = {};
    let confirmation = "";
    switch (name) {
      case "issue":
        path = "/api/v1/admin/issue-pin";
        confirmation = "Issue a new PIN? The old PIN is revoked immediately and the new one is sent to Telegram.";
        break;
      case "revoke":
        path = "/api/v1/admin/revoke-pin";
        confirmation = "Revoke the current PIN? The box will reject it immediately.";
        break;
      case "clear-lockout":
        path = "/api/v1/admin/clear-lockout";
        confirmation = "Clear the board lockout?";
        break;
      case "face-on":
        path = "/api/v1/admin/face-override";
        body = { enabled: true, minutes: 15 };
        break;
      case "face-off":
        path = "/api/v1/admin/face-override";
        body = { enabled: false };
        break;
      default:
        return;
    }
    if (confirmation && !window.confirm(confirmation)) return;
    setActionResult("Working…");
    try {
      const data = await api(path, { method: "POST", body });
      if (name === "issue") {
        setActionResult("New PIN issued. The board sent it to the admin Telegram chat.", "ok");
      } else if (name === "revoke") {
        setActionResult("PIN revoked.", "ok");
      } else if (name === "clear-lockout") {
        setActionResult("Lockout cleared.", "ok");
      } else if (name === "face-on") {
        setActionResult("Face check skipped for 15 minutes. PIN still required.", "warn");
      } else {
        setActionResult("Face check re-enabled.", "ok");
      }
      await Promise.allSettled([loadStats(), loadStatus(), loadEvents(true)]);
    } catch (error) {
      setActionResult(error.message, "bad");
    }
  }

  document.querySelectorAll("[data-action]").forEach((button) => {
    button.addEventListener("click", () => {
      const action = button.dataset.action;
      if (action === "emergency") {
        emergencyError.textContent = "";
        $("#emergency-reason").value = "";
        $("#emergency-confirm").value = "";
        if (typeof emergencyDialog.showModal === "function") {
          emergencyDialog.showModal();
        } else {
          const reason = window.prompt("Emergency open reason:");
          if (reason) submitEmergency(reason, "OPEN");
        }
        return;
      }
      doAction(action);
    });
  });

  async function submitEmergency(reason, confirmation) {
    if (!reason || !reason.trim()) {
      emergencyError.textContent = "A reason is required.";
      return;
    }
    if (confirmation !== "OPEN") {
      emergencyError.textContent = 'Type OPEN exactly to confirm.';
      return;
    }
    const submit = $("#emergency-submit");
    submit.disabled = true;
    emergencyError.textContent = "";
    try {
      await api("/api/v1/admin/emergency-open", {
        method: "POST",
        body: { confirm: confirmation, reason: reason.trim() },
      });
      if (emergencyDialog.open) emergencyDialog.close();
      setActionResult("EMERGENCY OPEN sent and acknowledged. Event logged and alerted.", "warn");
      await Promise.allSettled([loadStats(), loadStatus(), loadEvents(true)]);
    } catch (error) {
      emergencyError.textContent = error.message;
    } finally {
      submit.disabled = false;
    }
  }

  $("#emergency-submit").addEventListener("click", () => {
    submitEmergency($("#emergency-reason").value, $("#emergency-confirm").value);
  });
  $("#emergency-cancel").addEventListener("click", () => emergencyDialog.close());

  /* ---------- filters, tabs, refresh ---------- */

  $("#capture-filter").addEventListener("change", () => loadCaptures(true).catch(() => {}));
  $("#captures-refresh").addEventListener("click", () => loadCaptures(true).catch(() => {}));
  $("#more-captures").addEventListener("click", () => loadCaptures(false).catch(() => {}));
  $("#events-refresh").addEventListener("click", () => loadEvents(true).catch(() => {}));
  $("#more-events").addEventListener("click", () => loadEvents(false).catch(() => {}));
  $("#event-filter").addEventListener("keydown", (event) => {
    if (event.key === "Enter") loadEvents(true).catch(() => {});
  });
  $("#refresh").addEventListener("click", () => loadAll());

  document.querySelectorAll("[data-tab]").forEach((button) => {
    button.addEventListener("click", () => {
      document.querySelectorAll("[data-tab]").forEach((item) => {
        const active = item === button;
        item.classList.toggle("active", active);
        item.setAttribute("aria-selected", active ? "true" : "false");
      });
      const captures = button.dataset.tab === "captures";
      $("#captures-panel").hidden = !captures;
      $("#events-panel").hidden = captures;
      if (!captures) loadEvents(true).catch(() => {});
    });
  });

  document.addEventListener("visibilitychange", () => {
    if (document.visibilityState === "visible" && !dashboardView.hidden) {
      loadStats().catch(() => {});
      loadStatus().catch(() => {});
    }
  });

  /* ---------- boot ---------- */

  (async () => {
    try {
      const session = await fetch("/api/v1/admin/session", { credentials: "same-origin" }).then((r) => r.json());
      if (session.authenticated) {
        state.csrf = session.csrf;
        state.allowEmergency = !!session.allow_emergency_open;
        $("#box-id").textContent = session.box_id || "box";
        showDashboard();
        await loadAll();
      } else {
        showLogin();
      }
    } catch (_) {
      showLogin();
      loginError.textContent = "Relay unreachable. Start the backend and retry.";
    }
  })();
})();
