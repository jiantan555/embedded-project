import http from "node:http";
import crypto from "node:crypto";
import fs from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const PORT = Number(process.env.PORT || 8001);
const DEVICE_ID = process.env.DEVICE_ID || process.env.BOX_ID || "device01";
const ADMIN_TOKEN = process.env.ADMIN_TOKEN || "change-me-admin-token";
const DEVICE_TOKEN = process.env.DEVICE_TOKEN || "change-me-device-token";
const ONLINE_WINDOW_S = Number(process.env.ONLINE_WINDOW_S || 60);
const COMMAND_TTL_S = Number(process.env.COMMAND_TTL_S || 60);
const DB_FILE = process.env.NODE_DB_FILE || path.join(ROOT, "data", "node-relay.json");

const sessions = new Map();
const pendingAcks = new Map();
const commandTypes = new Map();
let commandQueue = [];
let commandWaiters = [];

const emptyState = () => ({
  events: [],
  telemetry: null,
  lastSeen: null,
  lastStatus: null,
  commands: [],
  acks: {},
});
let state = emptyState();
let saveTimer;

async function loadState() {
  try { state = JSON.parse(await fs.readFile(DB_FILE, "utf8")); }
  catch { state = emptyState(); }
  commandQueue = Array.isArray(state.commands) ? state.commands : [];
}

function persistSoon() {
  clearTimeout(saveTimer);
  saveTimer = setTimeout(async () => {
    state.commands = commandQueue;
    await fs.mkdir(path.dirname(DB_FILE), { recursive: true });
    await fs.writeFile(DB_FILE, JSON.stringify(state, null, 2), "utf8");
  }, 40);
}

function now() { return Math.floor(Date.now() / 1000); }
function id(prefix) { return `${prefix}_${crypto.randomUUID().replaceAll("-", "")}`; }
function safeEqual(a, b) {
  const left = Buffer.from(String(a)); const right = Buffer.from(String(b));
  return left.length === right.length && crypto.timingSafeEqual(left, right);
}
function json(res, status, body, headers = {}) {
  const payload = JSON.stringify(body);
  res.writeHead(status, { "Content-Type": "application/json; charset=utf-8", ...headers });
  res.end(payload);
}
function parseCookies(req) {
  return Object.fromEntries((req.headers.cookie || "").split(";").filter(Boolean).map((item) => {
    const index = item.indexOf("="); return [item.slice(0, index).trim(), decodeURIComponent(item.slice(index + 1).trim())];
  }));
}
async function body(req) {
  const chunks = [];
  for await (const chunk of req) chunks.push(chunk);
  if (!chunks.length) return {};
  try { return JSON.parse(Buffer.concat(chunks).toString("utf8")); }
  catch { return null; }
}
function event(type, detail = {}) {
  state.events.unshift({ id: state.events.length + 1, ts: now(), type, device_id: DEVICE_ID, detail });
  state.events = state.events.slice(0, 500);
  persistSoon();
}
function online() { return Boolean(state.lastSeen && now() - state.lastSeen <= ONLINE_WINDOW_S); }
function deviceAuth(req, deviceId) {
  return deviceId === DEVICE_ID && safeEqual(req.headers["x-device-token"] || "", DEVICE_TOKEN);
}
function adminSession(req) {
  const token = parseCookies(req).box_admin_session;
  return token ? sessions.get(token) : null;
}
function adminAuth(req, csrf = false) {
  const authorization = req.headers.authorization || "";
  if (authorization.startsWith("Bearer ") && safeEqual(authorization.slice(7).trim(), ADMIN_TOKEN)) return { session: { csrf: null, bearer: true } };
  const session = adminSession(req);
  if (!session) return { error: [401, { detail: "authentication required" }] };
  if (csrf && req.method !== "GET" && !session.bearer && !safeEqual(req.headers["x-csrf-token"] || "", session.csrf)) return { error: [403, { detail: "invalid csrf token" }] };
  return { session };
}
function command(type, payload = {}) {
  const item = { id: id("c"), type, payload, ts: now() };
  commandTypes.set(item.id, type);
  commandQueue.push(item);
  persistSoon();
  const waiter = commandWaiters.shift();
  if (waiter) waiter(item);
  return item;
}
function waitCommand(seconds) {
  const fresh = commandQueue.find((item) => now() - item.ts <= COMMAND_TTL_S);
  if (fresh) { commandQueue = commandQueue.filter((item) => item.id !== fresh.id); return Promise.resolve(fresh); }
  return new Promise((resolve) => {
    const timer = setTimeout(() => {
      commandWaiters = commandWaiters.filter((waiter) => waiter !== resolve);
      resolve(null);
    }, Math.max(0, seconds) * 1000);
    commandWaiters.push((item) => { clearTimeout(timer); commandQueue = commandQueue.filter((queued) => queued.id !== item.id); resolve(item); });
  });
}
function enqueueAndWait(type, payload, timeout = 15000) {
  const item = command(type, payload);
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => { pendingAcks.delete(item.id); reject(new Error("BOX_OFFLINE")); }, timeout);
    pendingAcks.set(item.id, (ack) => { clearTimeout(timer); pendingAcks.delete(item.id); resolve({ command_id: item.id, ...ack }); });
  });
}
function resultError(res, reason, status = 200) { return json(res, status, { success: false, reason, message: reason }); }

async function handle(req, res) {
  const url = new URL(req.url, `http://${req.headers.host || "localhost"}`);
  const parts = url.pathname.split("/").filter(Boolean);
  if (url.pathname === "/healthz" || url.pathname === "/api/v1/healthz") return json(res, 200, { status: "ok", device_online: online(), box_online: online(), device_id: DEVICE_ID, pin_active: Boolean(state.lastStatus?.pin_active) });

  if (parts[0] !== "api" || parts[1] !== "v1") return json(res, 404, { detail: "not found" });
  if (parts[2] === "devices" || parts[2] === "box") {
    const deviceId = parts[3];
    if (!deviceAuth(req, deviceId)) return json(res, deviceId !== DEVICE_ID ? 404 : 401, { detail: "invalid device token" });
    state.lastSeen = now(); persistSoon();
    if (parts[4] === "commands" && req.method === "GET") return json(res, 200, { server_time: now(), command: await waitCommand(Number(url.searchParams.get("wait") || 20)) });
    if (parts[4] === "telemetry" && req.method === "POST") {
      const payload = await body(req);
      const allowed = ["uptime_s", "rssi", "free_heap", "temperature_c", "door_open", "lock_engaged", "relay_active", "wifi_connected", "time_synced", "pin_active", "pin_used", "pin_expired", "locked_out", "firmware_version", "event"];
      if (!payload || Object.keys(payload).some((key) => !allowed.includes(key))) return json(res, 422, { detail: "telemetry contains an unsupported field" });
      state.telemetry = { ts: now(), payload }; state.lastSeen = now(); state.lastStatus = { ...(state.lastStatus || {}), ...payload }; persistSoon();
      if (payload.event) event(`device_${payload.event}`, { source: "telemetry" });
      return json(res, 200, { ok: true, server_time: now() });
    }
    if (parts[4] === "ack" && req.method === "POST") {
      const payload = await body(req);
      if (!payload?.command_id || !["ok", "error"].includes(payload.status)) return json(res, 422, { detail: "invalid ack" });
      const duplicate = Boolean(state.acks[payload.command_id]); state.acks[payload.command_id] ||= { ...payload, acked_at: now() }; state.lastSeen = now();
      if (payload.result && commandTypes.get(payload.command_id) === "status") state.lastStatus = payload.result;
      persistSoon();
      const resolve = pendingAcks.get(payload.command_id); if (resolve) resolve(payload);
      return json(res, 200, { ok: true, duplicate, resolved: Boolean(resolve) });
    }
  }

  if (parts[2] !== "admin") return json(res, 404, { detail: "not found" });
  const route = parts.slice(3).join("/");
  if (route === "login" && req.method === "POST") {
    const payload = await body(req);
    if (!payload?.token || !safeEqual(payload.token, ADMIN_TOKEN)) return json(res, 401, { detail: "invalid token" });
    const sessionId = crypto.randomBytes(32).toString("hex"); const csrf = crypto.randomBytes(24).toString("hex");
    sessions.set(sessionId, { csrf, created: now() });
    return json(res, 200, { success: true, authenticated: true, csrf, device_id: DEVICE_ID, box_id: DEVICE_ID, allow_emergency_open: process.env.ALLOW_EMERGENCY_OPEN === "true" }, { "Set-Cookie": `box_admin_session=${sessionId}; HttpOnly; SameSite=Lax; Path=/; Max-Age=43200` });
  }
  if (route === "session" && req.method === "GET") {
    const session = adminSession(req); return json(res, 200, session ? { authenticated: true, csrf: session.csrf, device_id: DEVICE_ID, box_id: DEVICE_ID, allow_emergency_open: process.env.ALLOW_EMERGENCY_OPEN === "true" } : { authenticated: false, device_id: DEVICE_ID, box_id: DEVICE_ID });
  }
  const auth = adminAuth(req, req.method !== "GET"); if (auth.error) return json(res, ...auth.error);
  if (route === "logout" && req.method === "POST") { sessions.delete(parseCookies(req).box_admin_session); return json(res, 200, { success: true }, { "Set-Cookie": "box_admin_session=; HttpOnly; SameSite=Lax; Path=/; Max-Age=0" }); }
  if (route === "telemetry" && req.method === "GET") return json(res, 200, { success: true, device_id: DEVICE_ID, box_id: DEVICE_ID, online: online(), last_seen: state.lastSeen, latest: state.telemetry });
  if (route === "status" && req.method === "GET") {
    let live = state.lastStatus;
    if (online()) { try { const ack = await enqueueAndWait("status", {}, 5000); if (ack.status === "ok") { live = ack.result; state.lastStatus = live; persistSoon(); } } catch {} }
    return json(res, 200, { success: true, online: online(), last_seen: state.lastSeen, status: live, last_known: state.lastStatus, face_override_until: state.faceOverrideUntil || null, allow_emergency_open: process.env.ALLOW_EMERGENCY_OPEN === "true", device_id: DEVICE_ID, box_id: DEVICE_ID });
  }
  if (route === "events" && req.method === "GET") return json(res, 200, { success: true, events: state.events.slice(0, Number(url.searchParams.get("limit") || 50)), next_before: null });
  if (route === "stats" && req.method === "GET") {
    const since = now() - 7 * 86400; const recent = state.events.filter((item) => item.ts >= since); const opens = state.events.filter((item) => ["unlock_success", "emergency_open"].includes(item.type));
    return json(res, 200, { success: true, stats: { device_id: DEVICE_ID, box_id: DEVICE_ID, timezone: "Asia/Bangkok", generated_at: now(), opens_today: opens.filter((item) => item.ts >= now() - 86400).length, opens_week: opens.filter((item) => item.ts >= since).length, failed_7d: recent.filter((item) => ["pin_invalid", "pin_locked_out"].includes(item.type)).length, no_face_7d: recent.filter((item) => item.type === "no_face").length, last_unlock_ts: opens[0]?.ts || null } });
  }
  if (["issue-pin", "revoke-pin", "clear-lockout", "face-override", "emergency-open"].includes(route) && req.method === "POST") {
    if (!online()) return resultError(res, "BOX_OFFLINE");
    if (route === "emergency-open" && process.env.ALLOW_EMERGENCY_OPEN !== "true") return resultError(res, "EMERGENCY_DISABLED", 403);
    const payload = await body(req);
    if (route === "face-override") {
      state.faceOverrideUntil = payload?.enabled === false ? null : now() + Number(payload?.minutes || 15) * 60;
      event(payload?.enabled === false ? "face_override_off" : "face_override_on", { source: "admin" });
      return json(res, 200, { success: true, result: { enabled: Boolean(state.faceOverrideUntil), until: state.faceOverrideUntil } });
    }
    const map = { "issue-pin": ["issue_pin", { ttl_min: payload?.ttl_min || 120 }], "revoke-pin": ["revoke_pin", {}], "clear-lockout": ["clear_lockout", {}], "emergency-open": ["emergency_unlock", { duration_ms: 5000 }] };
    try { const ack = await enqueueAndWait(map[route][0], map[route][1]); event(route.replaceAll("-", "_"), { command_id: ack.command_id }); return json(res, 200, { success: ack.status === "ok", result: ack.result || {} }); }
    catch { return resultError(res, "BOX_OFFLINE"); }
  }
  return json(res, 404, { detail: "not found" });
}

await loadState();
const server = http.createServer((req, res) => {
  res.setHeader("X-Content-Type-Options", "nosniff");
  handle(req, res).catch((error) => { console.error(error); if (!res.headersSent) json(res, 500, { detail: "internal server error" }); });
});
server.on("error", (error) => {
  if (error.code === "EADDRINUSE") console.error(`Port ${PORT} is already in use. Stop the existing API Hub or set PORT to another value.`);
  else console.error(error);
  process.exitCode = 1;
});
for (const signal of ["SIGINT", "SIGTERM"]) {
  process.on(signal, () => server.close(() => process.exit(0)));
}
server.listen(PORT, "0.0.0.0", () => console.log(`Node API hub listening on http://127.0.0.1:${PORT} for device ${DEVICE_ID}`));
