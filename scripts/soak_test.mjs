#!/usr/bin/env node
// 24 h soak test for the relay + device link.
//
// Samples the relay every `--interval` seconds and writes one CSV row per
// sample, then a summary with latency and online ratios. It never queues a
// command, so it does not disturb the PIN flow.
//
// Usage:
//   node --env-file=.env scripts/soak_test.mjs --hours 24
//   node --env-file=.env scripts/soak_test.mjs --seconds 60 --interval 2
//
// Env: ADMIN_TOKEN (admin telemetry read), BASE_URL (default localhost:8012).

import fs from "node:fs";
import path from "node:path";

const args = process.argv.slice(2);
const option = (name, fallback) => {
  const index = args.indexOf(name);
  return index >= 0 ? args[index + 1] : fallback;
};

const baseUrl = (option("--base-url", process.env.BASE_URL || "http://localhost:8012")).replace(/\/$/, "");
const adminToken = option("--admin-token", process.env.ADMIN_TOKEN || "");
const adminPath = option("--admin-path", "/api/v1/admin/telemetry");
const intervalS = Math.max(1, Number(option("--interval", process.env.SOAK_INTERVAL_S || 30)));
const hours = Number(option("--hours", 0));
const seconds = Number(option("--seconds", 0));
const durationS = seconds > 0 ? seconds : hours > 0 ? hours * 3600 : 24 * 3600;
const out = option("--out", `data/soak-${new Date().toISOString().replace(/[:.]/g, "-")}.csv`);
const summaryPath = out.replace(/\.csv$/, ".summary.json");
const timeoutMs = Number(option("--timeout-ms", 5000));

if (!adminToken) {
  console.error("ADMIN_TOKEN is not set. Run with --env-file=.env or pass --admin-token.");
  process.exit(1);
}

fs.mkdirSync(path.dirname(out), { recursive: true });
const stream = fs.createWriteStream(out, { flags: "w" });
stream.write("ts_iso,epoch_s,ok,health_ms,online,cloud_ok,cloud_error,telemetry_age_s,rssi,free_heap,door_open,lock_engaged,uptime_s,pin_active,event,error\n");

const samples = [];
const startedAt = Date.now();
const stopAt = startedAt + durationS * 1000;
let stopping = false;

function csv(value) {
  if (value === undefined || value === null) return "";
  return String(value).replaceAll(",", ";").replaceAll("\n", " ");
}

async function getJson(pathname, headers = {}) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeoutMs);
  const t0 = performance.now();
  try {
    const response = await fetch(`${baseUrl}${pathname}`, { headers, signal: controller.signal });
    const text = await response.text();
    let payload = null;
    try { payload = text ? JSON.parse(text) : null; } catch { payload = null; }
    return { ok: response.ok, status: response.status, payload, ms: performance.now() - t0 };
  } catch (error) {
    return { ok: false, status: 0, payload: null, ms: performance.now() - t0, error: error?.name === "AbortError" ? "timeout" : String(error?.message || error) };
  } finally {
    clearTimeout(timer);
  }
}

async function sample() {
  const health = await getJson("/api/v1/healthz");
  const telemetry = await getJson(adminPath, { Authorization: `Bearer ${adminToken}` });
  const latest = telemetry.payload?.latest || null;
  const data = latest?.payload || {};
  const age = latest?.ts ? Math.max(0, Math.round(Date.now() / 1000) - latest.ts) : "";
  const ok = health.ok && telemetry.ok;
  const row = {
    ts_iso: new Date().toISOString(),
    epoch_s: Math.round(Date.now() / 1000),
    ok: ok ? 1 : 0,
    health_ms: health.ms.toFixed(1),
    online: telemetry.payload?.online ?? health.payload?.box_online ?? "",
    cloud_ok: health.payload?.cloud_ok ?? "",
    cloud_error: health.payload?.cloud_error ?? "",
    telemetry_age_s: age,
    rssi: data.rssi ?? "",
    free_heap: data.free_heap ?? "",
    door_open: data.door_open ?? "",
    lock_engaged: data.lock_engaged ?? "",
    uptime_s: data.uptime_s ?? "",
    pin_active: data.pin_active ?? "",
    event: data.event ?? "",
    error: [health.error, telemetry.error].filter(Boolean).join(" | "),
  };
  samples.push({ ...row, ms: Number(row.health_ms), uptime: Number(row.uptime_s) || 0, online: Number(row.online) || 0, ok: Number(row.ok), age: Number(row.telemetry_age_s) || 0 });
  stream.write(Object.values(row).map(csv).join(",") + "\n");
  process.stdout.write(
    `[soak] ${row.ts_iso} ok=${row.ok} online=${row.online} rssi=${row.rssi} heap=${row.free_heap} ` +
    `age=${row.telemetry_age_s}s cloud=${row.cloud_ok} ${health.ms.toFixed(1)}ms\n`,
  );
}

function percentile(values, p) {
  if (!values.length) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.min(sorted.length - 1, Math.floor((p / 100) * sorted.length))];
}

function summarise() {
  const ms = samples.map((row) => row.ms);
  const online = samples.filter((row) => row.online).length;
  const ok = samples.filter((row) => row.ok).length;
  const ages = samples.map((row) => row.age).filter((value) => value > 0);
  const uptimes = samples.map((row) => row.uptime).filter((value) => value > 0);
  const resets = uptimes.reduce((count, value, index) => (index > 0 && value < uptimes[index - 1] ? count + 1 : count), 0);
  const summary = {
    started_at: new Date(startedAt).toISOString(),
    ended_at: new Date().toISOString(),
    duration_s: Math.round((Date.now() - startedAt) / 1000),
    samples: samples.length,
    request_ok_pct: samples.length ? Number(((ok / samples.length) * 100).toFixed(2)) : 0,
    online_pct: samples.length ? Number(((online / samples.length) * 100).toFixed(2)) : 0,
    health_ms: {
      mean: ms.length ? Number((ms.reduce((a, b) => a + b, 0) / ms.length).toFixed(1)) : 0,
      min: ms.length ? Number(Math.min(...ms).toFixed(1)) : 0,
      max: ms.length ? Number(Math.max(...ms).toFixed(1)) : 0,
      p95: Number(percentile(ms, 95).toFixed(1)),
    },
    telemetry_age_s_max: ages.length ? Math.max(...ages) : null,
    uptime_s_first: uptimes[0] ?? null,
    uptime_s_last: uptimes.at(-1) ?? null,
    uptime_resets: resets,
    cloud_ok_pct: samples.length
      ? Number(((samples.filter((row) => row.cloud_ok === true || row.cloud_ok === 1 || row.cloud_ok === "true").length / samples.length) * 100).toFixed(2))
      : 0,
  };
  fs.writeFileSync(summaryPath, JSON.stringify(summary, null, 2) + "\n");
  console.log("\n[soak] summary");
  console.log(JSON.stringify(summary, null, 2));
  console.log(`[soak] csv: ${out}\n[soak] summary: ${summaryPath}`);
}

async function finish() {
  if (stopping) return;
  stopping = true;
  summarise();
  stream.end();
  process.exit(0);
}

process.on("SIGINT", finish);
process.on("SIGTERM", finish);

console.log(`[soak] ${baseUrl}${adminPath} every ${intervalS}s for ${durationS}s -> ${out}`);
while (!stopping && Date.now() < stopAt) {
  const tick = Date.now();
  await sample();
  const wait = intervalS * 1000 - (Date.now() - tick);
  if (wait > 0) await new Promise((resolve) => setTimeout(resolve, wait));
}
await finish();
