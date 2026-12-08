import http from "node:http";
import crypto from "node:crypto";
import fs from "node:fs/promises";
import { DatabaseSync } from "node:sqlite";
import path from "node:path";
import { fileURLToPath } from "node:url";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const PORT = Number(process.env.PORT || 8012);
const DEVICE_ID = process.env.DEVICE_ID || process.env.BOX_ID || "device01";
const ADMIN_TOKEN = process.env.ADMIN_TOKEN || "change-me-admin-token";
const DEVICE_TOKEN = process.env.DEVICE_TOKEN || "change-me-device-token";
const ONLINE_WINDOW_S = Number(process.env.ONLINE_WINDOW_S || 60);
const COMMAND_TTL_S = Number(process.env.COMMAND_TTL_S || 60);
// The XG-07E finishes its stroke ~1250 ms after energising; 2000 ms keeps the
// margin the field measurement showed without holding a 500 ms-rated coil for 5 s.
const UNLOCK_REQUEST_MS = Number(process.env.UNLOCK_REQUEST_MS || 2000);
// How long a camera verdict stays usable. The page refreshes it every few
// seconds while a face is visible, so this only has to cover one heartbeat.
const FACE_FRESH_S = Number(process.env.FACE_FRESH_S || 10);
const TELEGRAM_TIMEOUT_MS = Number(process.env.TELEGRAM_TIMEOUT_MS || 10000);
// Cloud mirror (ThingSpeak). Raw telemetry only; the PIN is never part of a
// telemetry payload, so it cannot reach this path.
const THINGSPEAK_API_KEY = process.env.THINGSPEAK_API_KEY || "";
const THINGSPEAK_URL = process.env.THINGSPEAK_URL || "https://api.thingspeak.com/update";
const THINGSPEAK_TIMEOUT_MS = Number(process.env.THINGSPEAK_TIMEOUT_MS || 5000);
// Free ThingSpeak channels accept one update per 15 s. Drop the rest instead
// of queueing: the local SQLite copy is the source of truth.
const THINGSPEAK_MIN_INTERVAL_MS = Number(process.env.THINGSPEAK_MIN_INTERVAL_MS || 15000);
const EMERGENCY_WINDOW_S = 15 * 60;
const EMERGENCY_MAX_REQUESTS = 3;
const DB_FILE = process.env.NODE_DB_FILE || path.join(ROOT, "data", "node-relay.sqlite");
const LEGACY_DB_FILE = path.join(ROOT, "data", "node-relay.json");

const sessions = new Map();
const pendingAcks = new Map();
const commandTypes = new Map();
const emergencyAttempts = new Map();
let commandQueue = [];
let commandWaiters = [];
let db;

function transaction(work) {
  db.exec("BEGIN");
  try { const result = work(); db.exec("COMMIT"); return result; }
  catch (error) { db.exec("ROLLBACK"); throw error; }
}

const emptyState = () => ({
  events: [],
  telemetry: null,
  lastSeen: null,
  lastStatus: null,
  commands: [],
  acks: {},
});
let state = emptyState();
// Monotonic event row id. It must never be derived from the array length: the
// list is capped at 500, so a length-based id starts repeating and the SQLite
// primary key rejects the save.
let eventSeq = 0;
let saveTimer;
let cameraFrame = null;
// Set when the board reports a successful local PIN verify (physical unlock).
// The camera page uses it to stop the stream; it is a timestamp, no PIN data.
let lastUnlockTs = 0;
// Set when the board starts a PIN entry; the camera page turns the stream on.
let lastPinEntryTs = 0;
// Latest face verdict from the camera page. Short-lived by design: the board
// only accepts a verdict that is fresh, so a stale "face present" cannot be
// replayed later to open the box.
let faceState = { present: null, ts: 0 };
// Result of the last cloud mirror attempt. Exposed on /healthz so a demo can
// show that the raw data actually left the laptop.
let cloudState = { configured: Boolean(THINGSPEAK_API_KEY), last_ok: null, last_ts: null, last_status: null, last_error: null };
let lastCloudAt = 0;

async function loadState() {
  await fs.mkdir(path.dirname(DB_FILE), { recursive: true });
  db = new DatabaseSync(DB_FILE);
  db.exec(`
    PRAGMA journal_mode = WAL;
    CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS events (id INTEGER PRIMARY KEY, ts INTEGER NOT NULL, type TEXT NOT NULL, device_id TEXT NOT NULL, detail TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS telemetry (id INTEGER PRIMARY KEY CHECK (id = 1), ts INTEGER NOT NULL, payload TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS commands (id TEXT PRIMARY KEY, type TEXT NOT NULL, payload TEXT NOT NULL, ts INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS acks (command_id TEXT PRIMARY KEY, payload TEXT NOT NULL, acked_at INTEGER NOT NULL);
  `);
  const stored = db.prepare("SELECT value FROM meta WHERE key = 'runtime'").get();
  if (stored) state = JSON.parse(stored.value);
  else {
    try { state = JSON.parse(await fs.readFile(LEGACY_DB_FILE, "utf8")); }
    catch { state = emptyState(); }
    const migrate = () => transaction(() => {
      db.prepare("DELETE FROM events").run();
      for (const item of state.events || []) db.prepare("INSERT INTO events (id, ts, type, device_id, detail) VALUES (?, ?, ?, ?, ?)").run(item.id, item.ts, item.type, item.device_id || DEVICE_ID, JSON.stringify(item.detail || {}));
      if (state.telemetry) db.prepare("INSERT OR REPLACE INTO telemetry (id, ts, payload) VALUES (1, ?, ?)").run(state.telemetry.ts, JSON.stringify(state.telemetry.payload || {}));
      db.prepare("DELETE FROM commands").run();
      for (const item of state.commands || []) if (!item.volatile) db.prepare("INSERT INTO commands (id, type, payload, ts) VALUES (?, ?, ?, ?)").run(item.id, item.type, JSON.stringify(item.payload || {}), item.ts);
      db.prepare("DELETE FROM acks").run();
      for (const [commandId, item] of Object.entries(state.acks || {})) db.prepare("INSERT INTO acks (command_id, payload, acked_at) VALUES (?, ?, ?)").run(commandId, JSON.stringify(item), item.acked_at || now());
      db.prepare("INSERT OR REPLACE INTO meta (key, value) VALUES ('runtime', ?)").run(JSON.stringify({ lastSeen: state.lastSeen || null, lastStatus: state.lastStatus || null, faceOverrideUntil: state.faceOverrideUntil || null }));
    });
    migrate();
  }
  const telemetry = db.prepare("SELECT ts, payload FROM telemetry WHERE id = 1").get();
  const events = db.prepare("SELECT id, ts, type, device_id, detail FROM events ORDER BY ts DESC, id DESC LIMIT 500").all();
  const commands = db.prepare("SELECT id, type, payload, ts FROM commands ORDER BY ts ASC").all();
  const acks = Object.fromEntries(db.prepare("SELECT command_id, payload, acked_at FROM acks").all().map((row) => [row.command_id, { ...JSON.parse(row.payload), acked_at: row.acked_at }]));
  const runtime = stored ? JSON.parse(stored.value) : state;
  state = { ...emptyState(), ...runtime, telemetry: telemetry ? { ts: telemetry.ts, payload: JSON.parse(telemetry.payload) } : state.telemetry || null, events: events.map((item) => ({ ...item, detail: JSON.parse(item.detail) })), commands, acks };
  eventSeq = state.events.reduce((max, item) => Math.max(max, Number(item.id) || 0), 0);
  commandQueue = commands;
}

function persistSoon() {
  clearTimeout(saveTimer);
  saveTimer = setTimeout(async () => {
    state.commands = commandQueue;
    const save = () => transaction(() => {
      db.prepare("INSERT OR REPLACE INTO meta (key, value) VALUES ('runtime', ?)").run(JSON.stringify({ lastSeen: state.lastSeen || null, lastStatus: state.lastStatus || null, faceOverrideUntil: state.faceOverrideUntil || null }));
      db.prepare("DELETE FROM events").run();
      for (const item of state.events.slice(0, 500)) db.prepare("INSERT INTO events (id, ts, type, device_id, detail) VALUES (?, ?, ?, ?, ?)").run(item.id, item.ts, item.type, item.device_id || DEVICE_ID, JSON.stringify(item.detail || {}));
      db.prepare("DELETE FROM telemetry").run();
      if (state.telemetry) db.prepare("INSERT INTO telemetry (id, ts, payload) VALUES (1, ?, ?)").run(state.telemetry.ts, JSON.stringify(state.telemetry.payload || {}));
      db.prepare("DELETE FROM commands").run();
      for (const item of commandQueue) if (!item.volatile) db.prepare("INSERT INTO commands (id, type, payload, ts) VALUES (?, ?, ?, ?)").run(item.id, item.type, JSON.stringify(item.payload || {}), item.ts);
      db.prepare("DELETE FROM acks").run();
      for (const [commandId, item] of Object.entries(state.acks || {})) db.prepare("INSERT INTO acks (command_id, payload, acked_at) VALUES (?, ?, ?)").run(commandId, JSON.stringify(item), item.acked_at || now());
    });
    save();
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
  res.writeHead(status, { "Content-Type": "application/json; charset=utf-8", "Access-Control-Allow-Origin": "*", ...headers });
  res.end(payload);
}
function parseCookies(req) {
  return Object.fromEntries((req.headers.cookie || "").split(";").filter(Boolean).map((item) => {
    const index = item.indexOf("="); return [item.slice(0, index).trim(), decodeURIComponent(item.slice(index + 1).trim())];
  }));
}
async function body(req, maxBytes = 1024 * 1024) {
  const chunks = [];
  let size = 0;
  for await (const chunk of req) {
    size += chunk.length;
    if (size > maxBytes) return null;
    chunks.push(chunk);
  }
  if (!chunks.length) return {};
  try { return JSON.parse(Buffer.concat(chunks).toString("utf8")); }
  catch { return null; }
}
async function rawBody(req, maxBytes = 768 * 1024) {
  const chunks = [];
  let size = 0;
  for await (const chunk of req) {
    size += chunk.length;
    if (size > maxBytes) return null;
    chunks.push(chunk);
  }
  return Buffer.concat(chunks);
}
function event(type, detail = {}) {
  state.events.unshift({ id: ++eventSeq, ts: now(), type, device_id: DEVICE_ID, detail });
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
function command(type, payload = {}, { volatile = false } = {}) {
  const item = { id: id("c"), type, payload, ts: now(), volatile };
  commandTypes.set(item.id, type);
  commandQueue.push(item);
  persistSoon();
  const waiter = commandWaiters.shift();
  if (waiter) waiter(item);
  return item;
}
function waitCommand(seconds, res) {
  const fresh = commandQueue.find((item) => now() - item.ts <= COMMAND_TTL_S);
  if (fresh) { commandQueue = commandQueue.filter((item) => item.id !== fresh.id); return Promise.resolve(fresh); }
  return new Promise((resolve) => {
    let settled = false;
    function finish(item) {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      // Drop the waiter by identity. Comparing against `resolve` never matched
      // the queued closure, so every timeout leaked a dead waiter and the next
      // command was handed to a settled promise and silently discarded.
      commandWaiters = commandWaiters.filter((waiter) => waiter !== deliver);
      if (res) res.off("close", onClose);
      if (item) commandQueue = commandQueue.filter((queued) => queued.id !== item.id);
      resolve(item);
    }
    // A closed socket must not keep a waiter alive: delivering to it would
    // drop the command into a dead connection.
    function onClose() { if (!res?.writableEnded) finish(null); }
    const deliver = (item) => finish(item);
    const timer = setTimeout(() => finish(null), Math.max(0, seconds) * 1000);
    if (res) res.on("close", onClose);
    commandWaiters.push(deliver);
  });
}
function cancelCommand(commandId) {
  const before = commandQueue.length;
  commandQueue = commandQueue.filter((queued) => queued.id !== commandId);
  commandTypes.delete(commandId);
  if (commandQueue.length !== before) persistSoon();
}

function enqueueAndWait(type, payload, timeout = 15000, options = {}) {
  const item = command(type, payload, options);
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      pendingAcks.delete(item.id);
      // An undelivered command must not fire later: the caller is being told it
      // failed, and a stale issue_pin or unlock is a real action, not a no-op.
      const delivered = !commandQueue.some((queued) => queued.id === item.id);
      if (!delivered) cancelCommand(item.id);
      reject(new Error(delivered ? "ACK_TIMEOUT" : "BOX_OFFLINE"));
    }, timeout);
    pendingAcks.set(item.id, (ack) => { clearTimeout(timer); pendingAcks.delete(item.id); resolve({ command_id: item.id, ...ack }); });
  });
}
function resultError(res, reason, status = 200) { return json(res, status, { success: false, reason, message: reason }); }
function emergencyAllowed(req) {
  const key = req.socket.remoteAddress || "unknown";
  const current = now();
  const recent = (emergencyAttempts.get(key) || []).filter((ts) => current - ts < EMERGENCY_WINDOW_S);
  if (recent.length >= EMERGENCY_MAX_REQUESTS) return false;
  recent.push(current);
  emergencyAttempts.set(key, recent);
  return true;
}
async function sendEmergencyAlert(reason) {
  const alertUrl = process.env.EMERGENCY_ALERT_URL;
  if (!alertUrl) return false;
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 3000);
  try {
    const response = await fetch(alertUrl, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ event: "emergency_open", device_id: DEVICE_ID, reason, ts: now() }), signal: controller.signal });
    return response.ok;
  } catch {
    return false;
  } finally {
    clearTimeout(timer);
  }
}

async function sendTelegramPin(pin, ttlMin) {
  const token = process.env.TELEGRAM_BOT_TOKEN;
  const chatId = process.env.TELEGRAM_ADMIN_CHAT_ID;
  if (!token || !chatId) return false;
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), TELEGRAM_TIMEOUT_MS);
  try {
    const response = await fetch(`https://api.telegram.org/bot${token}/sendMessage`, {
      method: "POST",
      headers: { "Content-Type": "application/x-www-form-urlencoded" },
      body: new URLSearchParams({
        chat_id: chatId,
        text: `Parcel box ${DEVICE_ID}: delivery PIN ${pin} (valid ${ttlMin} min, single use).`,
      }),
      signal: controller.signal,
    });
    return response.ok;
  } catch {
    return false;
  } finally {
    clearTimeout(timer);
  }
}

function thingField(value) {
  if (value === true) return 1;
  if (value === false) return 0;
  if (value === undefined || value === null) return "";
  return String(value);
}

// Mirror the latest telemetry to ThingSpeak. Fire-and-forget: a cloud outage
// must never delay a device response or lose local state. Fields are fixed so
// the channel can be created once, before the demo.
async function uploadTelemetryToCloud(payload) {
  if (!THINGSPEAK_API_KEY) return;
  const nowMs = Date.now();
  if (nowMs - lastCloudAt < THINGSPEAK_MIN_INTERVAL_MS) return;
  lastCloudAt = nowMs;
  const params = new URLSearchParams({
    api_key: THINGSPEAK_API_KEY,
    field1: thingField(payload.temperature_c),
    field2: thingField(payload.door_open),
    field3: thingField(payload.lock_engaged),
    field4: thingField(payload.rssi),
    field5: thingField(payload.free_heap),
    field6: thingField(payload.uptime_s),
    field7: thingField(payload.pin_active),
    field8: thingField(payload.locked_out),
    // ThingSpeak fields are numeric; the event text belongs in `status`.
    status: payload.event || "telemetry",
  });
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), THINGSPEAK_TIMEOUT_MS);
  try {
    const response = await fetch(THINGSPEAK_URL, {
      method: "POST",
      headers: { "Content-Type": "application/x-www-form-urlencoded" },
      body: params,
      signal: controller.signal,
    });
    const text = (await response.text()).trim();
    // ThingSpeak answers "0" when it rejects an update (rate limit, bad key).
    const ok = response.ok && text !== "0" && text !== "";
    cloudState = {
      ...cloudState,
      last_ok: ok,
      last_ts: now(),
      last_status: response.status,
      last_error: ok ? null : (text || `HTTP ${response.status}`),
    };
  } catch (error) {
    cloudState = {
      ...cloudState,
      last_ok: false,
      last_ts: now(),
      last_status: null,
      last_error: error?.name === "AbortError" ? "timeout" : String(error?.message || error),
    };
  } finally {
    clearTimeout(timer);
  }
}

async function handle(req, res) {
  const url = new URL(req.url, `http://${req.headers.host || "localhost"}`);
  const parts = url.pathname.split("/").filter(Boolean);
  if (req.method === "OPTIONS") {
    res.writeHead(204, {
      "Access-Control-Allow-Origin": "*",
      "Access-Control-Allow-Methods": "POST, OPTIONS",
      "Access-Control-Allow-Headers": "Content-Type",
    });
    return res.end();
  }
  if (url.pathname === "/healthz" || url.pathname === "/api/v1/healthz") return json(res, 200, { status: "ok", device_online: online(), box_online: online(), device_id: DEVICE_ID, pin_active: Boolean(state.lastStatus?.pin_active), cloud_configured: cloudState.configured, cloud_ok: cloudState.last_ok, cloud_error: cloudState.last_error, cloud_last_ts: cloudState.last_ts });

  if (parts[0] !== "api" || parts[1] !== "v1") return json(res, 404, { detail: "not found" });
  if (url.pathname === "/api/v1/face-result" && req.method === "POST") {
    const payload = await body(req);
    if (typeof payload?.face_present !== "boolean") return resultError(res, "BAD_REQUEST", 422);
    faceState = { present: payload.face_present, ts: now() };
    event(payload.face_present ? "face_present" : "no_face", { source: "mobile_mediapipe" });
    return json(res, 200, { success: true, face_present: payload.face_present });
  }
  if (url.pathname === "/api/v1/camera/state" && req.method === "GET") {
    // Timestamps only, so the camera page can turn itself on at PIN entry and
    // off after the bolt moves. No PIN, no face data.
    return json(res, 200, { pin_entry_at: lastPinEntryTs, unlocked_at: lastUnlockTs, server_time: now() });
  }
  if (url.pathname === "/api/v1/camera/frame" && req.method === "POST") {
    const contentType = String(req.headers["content-type"] || "").split(";", 1)[0].toLowerCase();
    if (!["image/jpeg", "image/png", "image/webp"].includes(contentType)) return resultError(res, "UNSUPPORTED_IMAGE", 415);
    const image = await rawBody(req);
    if (!image?.length) return resultError(res, "BAD_REQUEST", 422);
    cameraFrame = { image, contentType, ts: now() };
    return json(res, 200, { success: true, captured_at: cameraFrame.ts });
  }
  if (parts[2] === "devices" || parts[2] === "box") {
    const deviceId = parts[3];
    if (!deviceAuth(req, deviceId)) return json(res, deviceId !== DEVICE_ID ? 404 : 401, { detail: "invalid device token" });
    state.lastSeen = now(); persistSoon();
    if (parts[4] === "commands" && req.method === "GET") {
      const command = await waitCommand(Number(url.searchParams.get("wait") || 20), res);
      // The client may have vanished mid-wait; keep the command for the next poll.
      if (command && (res.destroyed || res.writableEnded)) { commandQueue.unshift(command); persistSoon(); return; }
      return json(res, 200, { server_time: now(), command });
    }
    if (parts[4] === "face" && req.method === "GET") {
      // The board verifies the PIN locally and only asks for the camera verdict.
      // A verdict older than the window is treated as no face (fail closed).
      const age = faceState.ts ? now() - faceState.ts : null;
      return json(res, 200, { face_present: Boolean(faceState.present), age_s: age, fresh: Boolean(faceState.ts && now() - faceState.ts <= FACE_FRESH_S), window_s: FACE_FRESH_S });
    }
    if (parts[4] === "pin-notification" && req.method === "POST") {
      const payload = await body(req, 512);
      const pin = typeof payload?.pin === "string" ? payload.pin : "";
      const ttlMin = Number(payload?.ttl_min);
      if (!/^\d{6}$/.test(pin) || !Number.isInteger(ttlMin) || ttlMin < 1 || ttlMin > 1440) return resultError(res, "BAD_REQUEST", 422);
      // The PIN is intentionally used only in this request and is never put in
      // state, events, telemetry, logs, or an acknowledgement.
      const sent = await sendTelegramPin(pin, ttlMin);
      return json(res, sent ? 200 : 502, { ok: sent, telegram_ok: sent });
    }
    if (parts[4] === "telemetry" && req.method === "POST") {
      const payload = await body(req);
      const allowed = ["uptime_s", "rssi", "free_heap", "temperature_c", "door_open", "lock_engaged", "relay_active", "wifi_connected", "time_synced", "pin_active", "pin_used", "pin_expired", "locked_out", "firmware_version", "event", "node_online", "node_humidity", "node_motion", "node_sound", "node_seq", "node_delivery_pct"];
      if (!payload || Object.keys(payload).some((key) => !allowed.includes(key))) return json(res, 422, { detail: "telemetry contains an unsupported field" });
      state.telemetry = { ts: now(), payload }; state.lastSeen = now(); state.lastStatus = { ...(state.lastStatus || {}), ...payload }; persistSoon();
      if (payload.event === "unlock") lastUnlockTs = now();
      if (payload.event === "pin_entry") lastPinEntryTs = now();
      if (payload.event) event(`device_${payload.event}`, { source: "telemetry" });
      void uploadTelemetryToCloud(payload);
      return json(res, 200, { ok: true, server_time: now() });
    }
    if (parts[4] === "ack" && req.method === "POST") {
      const payload = await body(req);
      if (!payload?.command_id || !["ok", "error"].includes(payload.status)) return json(res, 422, { detail: "invalid ack" });
      const duplicate = Boolean(state.acks[payload.command_id]); state.acks[payload.command_id] ||= { ...payload, acked_at: now() }; state.lastSeen = now();
      if (payload.result && commandTypes.get(payload.command_id) === "status") state.lastStatus = { ...(state.lastStatus || {}), ...payload.result };
      persistSoon();
      const resolve = pendingAcks.get(payload.command_id); if (resolve) resolve(payload);
      return json(res, 200, { ok: true, duplicate, resolved: Boolean(resolve) });
    }
  }

  if (url.pathname === "/api/v1/unlock-request" && req.method === "POST") {
    if (!online()) return resultError(res, "BOX_OFFLINE");
    const payload = await body(req);
    const pin = typeof payload?.pin === "string" ? payload.pin : "";
    if (!/^\d{6}$/.test(pin) || payload?.face_present !== true) return resultError(res, payload?.face_present === false ? "NO_FACE" : "BAD_REQUEST", 422);
    const verifyPayload = { pin, request_id: id("r") };
    try {
      const verified = await enqueueAndWait("verify_pin", verifyPayload, 15000, { volatile: true });
      verifyPayload.pin = "";
      if (verified.status !== "ok" || !verified.result?.pin_ok) {
        event(verified.result?.locked_out ? "pin_locked_out" : "pin_invalid", { request_id: verifyPayload.request_id });
        return resultError(res, verified.result?.locked_out ? "LOCKED_OUT" : "PIN_INVALID");
      }
      const unlocked = await enqueueAndWait("unlock", { duration_ms: UNLOCK_REQUEST_MS }, 15000);
      if (unlocked.status !== "ok") return resultError(res, "UNLOCK_FAILED");
      event("unlock_success", { method: "mobile_mediapipe" });
      return json(res, 200, { success: true, box_acked: true });
    } catch (error) {
      verifyPayload.pin = "";
      // Distinguish "the box never got it" from "the box has it but did not
      // answer": the second one may still actuate, so the caller must not be
      // told the unlock simply failed.
      return resultError(res, error?.message === "ACK_TIMEOUT" ? "ACK_TIMEOUT" : "BOX_OFFLINE");
    }
  }

  if (parts[2] !== "admin") return json(res, 404, { detail: "not found" });
  const route = parts.slice(3).join("/");
  if (route === "login" && req.method === "POST") {
    const payload = await body(req);
    if (!payload?.token || !safeEqual(payload.token, ADMIN_TOKEN)) return json(res, 401, { detail: "invalid token" });
    const sessionId = crypto.randomBytes(32).toString("hex"); const csrf = crypto.randomBytes(24).toString("hex");
    sessions.set(sessionId, { csrf, created: now() });
    return json(res, 200, { success: true, authenticated: true, csrf, device_id: DEVICE_ID, box_id: DEVICE_ID, allow_emergency_open: process.env.ALLOW_EMERGENCY_OPEN === "true" }, { "Set-Cookie": `box_admin_session=${sessionId}; HttpOnly; SameSite=Lax; Path=/; Max-Age=43200${process.env.COOKIE_SECURE === "true" ? "; Secure" : ""}` });
  }
  if (route === "session" && req.method === "GET") {
    const session = adminSession(req); return json(res, 200, session ? { authenticated: true, csrf: session.csrf, device_id: DEVICE_ID, box_id: DEVICE_ID, allow_emergency_open: process.env.ALLOW_EMERGENCY_OPEN === "true" } : { authenticated: false, device_id: DEVICE_ID, box_id: DEVICE_ID });
  }
  const auth = adminAuth(req, req.method !== "GET"); if (auth.error) return json(res, ...auth.error);
  if (route === "logout" && req.method === "POST") { sessions.delete(parseCookies(req).box_admin_session); return json(res, 200, { success: true }, { "Set-Cookie": "box_admin_session=; HttpOnly; SameSite=Lax; Path=/; Max-Age=0" }); }
  if (route === "telemetry" && req.method === "GET") return json(res, 200, { success: true, device_id: DEVICE_ID, box_id: DEVICE_ID, online: online(), last_seen: state.lastSeen, latest: state.telemetry });
  if (route === "camera/latest" && req.method === "GET") {
    if (!cameraFrame || now() - cameraFrame.ts > 15) return resultError(res, "CAMERA_IMAGE_UNAVAILABLE", 404);
    res.writeHead(200, { "Content-Type": cameraFrame.contentType, "Content-Length": cameraFrame.image.length, "Cache-Control": "no-store", "X-Camera-Captured-At": String(cameraFrame.ts), "Access-Control-Allow-Origin": "*" });
    return res.end(cameraFrame.image);
  }
  if (route === "status" && req.method === "GET") {
    let live = state.lastStatus;
    if (online()) { try { const ack = await enqueueAndWait("status", {}, 5000); if (ack.status === "ok") { live = ack.result; state.lastStatus = { ...(state.lastStatus || {}), ...ack.result }; persistSoon(); } } catch {} }
    const snapshot = { ...(state.lastStatus || {}), ...(live || {}) };
    return json(res, 200, { success: true, online: online(), last_seen: state.lastSeen, status: snapshot, last_known: state.lastStatus, face_override_until: state.faceOverrideUntil || null, allow_emergency_open: process.env.ALLOW_EMERGENCY_OPEN === "true", device_id: DEVICE_ID, box_id: DEVICE_ID });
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
    if (route === "emergency-open") {
      if (!emergencyAllowed(req)) return resultError(res, "RATE_LIMITED", 429);
      if (payload?.confirm !== "OPEN" || typeof payload?.reason !== "string" || !payload.reason.trim() || payload.reason.length > 200) return resultError(res, "CONFIRMATION_REQUIRED", 422);
    }
    if (route === "face-override") {
      state.faceOverrideUntil = payload?.enabled === false ? null : now() + Number(payload?.minutes || 15) * 60;
      event(payload?.enabled === false ? "face_override_off" : "face_override_on", { source: "admin" });
      return json(res, 200, { success: true, result: { enabled: Boolean(state.faceOverrideUntil), until: state.faceOverrideUntil } });
    }
    const map = { "issue-pin": ["issue_pin", { ttl_min: payload?.ttl_min || 120 }], "revoke-pin": ["revoke_pin", {}], "clear-lockout": ["clear_lockout", {}], "emergency-open": ["emergency_unlock", { duration_ms: 5000 }] };
    try {
      const ack = await enqueueAndWait(map[route][0], map[route][1]);
      const detail = route === "emergency-open" ? { command_id: ack.command_id, reason: payload.reason.trim() } : { command_id: ack.command_id };
      event(route.replaceAll("-", "_"), detail);
      if (route === "emergency-open") event((await sendEmergencyAlert(payload.reason.trim())) ? "emergency_alert_sent" : "emergency_alert_failed", { source: "webhook" });
      return json(res, 200, { success: ack.status === "ok", result: ack.result || {} });
    }
    catch (error) { return resultError(res, error?.message === "ACK_TIMEOUT" ? "ACK_TIMEOUT" : "BOX_OFFLINE"); }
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
