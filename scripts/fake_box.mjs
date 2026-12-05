#!/usr/bin/env node
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";

const args = process.argv.slice(2);
const option = (name, fallback) => { const i = args.indexOf(name); return i >= 0 ? args[i + 1] : fallback; };
const deviceId = option("--device-id", option("--box-id", process.env.DEVICE_ID || process.env.BOX_ID || "device01"));
const baseUrl = (option("--base-url", process.env.BASE_URL || "http://localhost:8012")).replace(/\/$/, "");
const deviceToken = option("--device-token", process.env.DEVICE_TOKEN || "");
const stateFile = path.resolve(process.env.FAKE_BOX_STATE || `data/fake_device_${deviceId}.json`);
const showPin = args.includes("--show-pin");
const maxAttempts = 3;
const ttlMin = 120;
let state = { pinHash: "", salt: "", expires: 0, used: false, failures: 0, lockoutUntil: 0 };
if (fs.existsSync(stateFile)) { try { state = { ...state, ...JSON.parse(fs.readFileSync(stateFile, "utf8")) }; } catch {} }
const save = () => { fs.mkdirSync(path.dirname(stateFile), { recursive: true }); fs.writeFileSync(stateFile, JSON.stringify(state)); };
const hash = (pin, salt) => crypto.pbkdf2Sync(pin, salt, 10000, 32, "sha256").toString("hex");
const status = () => ({ pin_active: Boolean(state.pinHash) && !state.used && Date.now() / 1000 < state.expires, pin_used: state.used, pin_expired: Boolean(state.expires && Date.now() / 1000 >= state.expires), locked_out: Date.now() / 1000 < state.lockoutUntil, time_synced: true, uptime_s: Math.floor(process.uptime()), rssi: -55, firmware_version: "fake-box-node" });
async function post(pathname, payload) { const response = await fetch(`${baseUrl}${pathname}`, { method: "POST", headers: { "Content-Type": "application/json", "X-Device-Token": deviceToken }, body: JSON.stringify(payload) }); return response.json(); }
async function poll() {
  const response = await fetch(`${baseUrl}/api/v1/devices/${deviceId}/commands?wait=20`, { headers: { "X-Device-Token": deviceToken } });
  const data = await response.json();
  await post(`/api/v1/devices/${deviceId}/telemetry`, { ...status(), event: "heartbeat" });
  if (!data.command) return;
  const command = data.command; let result = {};
  if (command.type === "issue_pin") {
    const pin = String(crypto.randomInt(0, 1000000)).padStart(6, "0"); const salt = crypto.randomBytes(16);
    state = { ...state, pinHash: hash(pin, salt), salt: salt.toString("hex"), expires: Math.floor(Date.now() / 1000) + Number(command.payload.ttl_min || ttlMin) * 60, used: false, failures: 0, lockoutUntil: 0 }; save();
    if (showPin) console.log(`[fake-device] PIN ${pin}`);
    const notification = await post(`/api/v1/box/${deviceId}/pin-notification`, { pin, ttl_min: Number(command.payload.ttl_min || ttlMin), expires_at: state.expires });
    result = { issued: true, expires_at: state.expires, telegram_ok: notification.telegram_ok === true };
  } else if (command.type === "verify_pin") {
    const locked = Date.now() / 1000 < state.lockoutUntil; const expired = state.expires && Date.now() / 1000 >= state.expires;
    const candidate = String(command.payload.pin || ""); const valid = !locked && !expired && !state.used && state.pinHash && crypto.timingSafeEqual(Buffer.from(hash(candidate, Buffer.from(state.salt, "hex")), "hex"), Buffer.from(state.pinHash, "hex"));
    if (valid) { state.used = true; state.failures = 0; } else if (!locked) { state.failures += 1; if (state.failures >= maxAttempts) { state.failures = 0; state.lockoutUntil = Math.floor(Date.now() / 1000) + 300; } } save();
    result = { pin_ok: Boolean(valid), locked_out: Date.now() / 1000 < state.lockoutUntil, attempts_left: Math.max(0, maxAttempts - state.failures) };
  } else if (command.type === "revoke_pin") { state.pinHash = ""; state.salt = ""; state.used = false; save(); result = { revoked: true }; }
  else if (command.type === "clear_lockout") { state.failures = 0; state.lockoutUntil = 0; save(); result = { cleared: true }; }
  else if (command.type === "status") result = status();
  else if (command.type === "unlock" || command.type === "emergency_unlock") result = { actuated: true, duration_ms: Math.max(1000, Math.min(8000, Number(command.payload.duration_ms || 5000))) };
  else result = { duplicate: false };
  await post(`/api/v1/devices/${deviceId}/ack`, { command_id: command.id, status: "ok", result });
}
if (!deviceToken) { console.error("Set DEVICE_TOKEN or pass --device-token"); process.exit(1); }
console.log(`[fake-device] polling ${baseUrl} as ${deviceId}`);
while (true) { try { await poll(); } catch (error) { console.error(`[fake-device] ${error.message}`); await new Promise((resolve) => setTimeout(resolve, 2000)); } }
