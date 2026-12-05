#!/usr/bin/env node
// Control-path latency: time from "admin command queued" to "device ack".
//
// Uses /api/v1/admin/status, which queues a `status` command and waits for the
// board's ack. It changes no state, so it is safe to run against the demo box.
//
// Usage:
//   node --env-file=.env scripts/metrics.mjs --samples 20
//
// Env: ADMIN_TOKEN, BASE_URL (default localhost:8012).

import fs from "node:fs";
import path from "node:path";

const args = process.argv.slice(2);
const option = (name, fallback) => {
  const index = args.indexOf(name);
  return index >= 0 ? args[index + 1] : fallback;
};

const baseUrl = (option("--base-url", process.env.BASE_URL || "http://localhost:8012")).replace(/\/$/, "");
const adminToken = option("--admin-token", process.env.ADMIN_TOKEN || "");
const samples = Math.max(1, Number(option("--samples", 20)));
const intervalMs = Math.max(0, Number(option("--interval-ms", 1500)));
const timeoutMs = Number(option("--timeout-ms", 8000));
const out = option("--out", "data/metrics-control.json");

if (!adminToken) {
  console.error("ADMIN_TOKEN is not set. Run with --env-file=.env or pass --admin-token.");
  process.exit(1);
}

async function once() {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeoutMs);
  const t0 = performance.now();
  try {
    const response = await fetch(`${baseUrl}/api/v1/admin/status`, {
      headers: { Authorization: `Bearer ${adminToken}` },
      signal: controller.signal,
    });
    const text = await response.text();
    const payload = (() => { try { return JSON.parse(text); } catch { return null; } })();
    return { ok: response.ok && payload?.success !== false, ms: performance.now() - t0, status: response.status, reason: payload?.reason || payload?.detail || null };
  } catch (error) {
    return { ok: false, ms: performance.now() - t0, status: 0, reason: error?.name === "AbortError" ? "timeout" : String(error?.message || error) };
  } finally {
    clearTimeout(timer);
  }
}

function stats(values) {
  if (!values.length) return { n: 0 };
  const sorted = [...values].sort((a, b) => a - b);
  const mean = values.reduce((a, b) => a + b, 0) / values.length;
  return {
    n: values.length,
    mean_ms: Number(mean.toFixed(1)),
    min_ms: Number(sorted[0].toFixed(1)),
    max_ms: Number(sorted.at(-1).toFixed(1)),
    p95_ms: Number(sorted[Math.min(sorted.length - 1, Math.floor(0.95 * sorted.length))].toFixed(1)),
  };
}

const runs = [];
for (let index = 0; index < samples; index++) {
  const result = await once();
  runs.push(result);
  console.log(`[metrics] ${index + 1}/${samples} ok=${result.ok} ${result.ms.toFixed(1)}ms ${result.reason || ""}`);
  if (index < samples - 1 && intervalMs) await new Promise((resolve) => setTimeout(resolve, intervalMs));
}

const okRuns = runs.filter((run) => run.ok);
const summary = {
  measured_at: new Date().toISOString(),
  base_url: baseUrl,
  path: "/api/v1/admin/status",
  note: "Command queued -> device ack. Includes relay queue, poll, board handling and ack.",
  samples: runs.length,
  success: okRuns.length,
  success_pct: Number(((okRuns.length / runs.length) * 100).toFixed(2)),
  ...stats(okRuns.map((run) => run.ms)),
  failures: runs.filter((run) => !run.ok).map((run) => ({ ms: Number(run.ms.toFixed(1)), status: run.status, reason: run.reason })),
};
fs.mkdirSync(path.dirname(out), { recursive: true });
fs.writeFileSync(out, JSON.stringify(summary, null, 2) + "\n");
console.log("\n[metrics] summary");
console.log(JSON.stringify(summary, null, 2));
console.log(`[metrics] written to ${out}`);
