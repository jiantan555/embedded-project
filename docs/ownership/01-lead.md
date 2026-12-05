# 01 — System Architect & Integration + PM & Test Lead

**Owner:** kanompangt  **GitHub:** `kanompangt`  **Committed:** _fill date_
This file merges course roles 1 and 5. Everything below must be answered in
your own words before you commit.

## In my own words (5–8 sentences, write this yourself)

_TODO: what the system is, what the four parts are, and why they are split
this way._

## What I own

- `smart_parcel_box_plan_v2.md` — behavior source of truth
- `docs/project-overview.html` — 17-page system deck (A4 landscape)
- `docs/fsm-diagram.html` — state machines
- `AGENTS.md` — invariants and commands
- `docs/ownership/README.md` — central decisions for the group
- Report, slides, video, schedule, peer evaluation, 24 h run, metrics

## What I must be able to point at

- `server/index.mjs` — `deviceAuth()`, the device routes, telemetry allowlist
- `firmware/include/config.h` — `POLL_WAIT_S`, clamp bounds, command TTL
- `firmware/src/protocol.cpp` — long-poll, dispatch, ack, dedupe
- `docs/ownership/README.md` — the twelve central decisions
- `docs/bench-lock-session.md` — measured lock timing and open risks
- `docs/demo-script.md` — the demonstrated flow

## Questions I will be asked (prepare a 30-second answer each)

1. Draw the path from "courier types a PIN" to "the bolt moves". Where is the AI?
2. Why long-poll instead of MQTT?
3. Who owns the PIN, and what does the relay actually see?
4. What happens if Wi-Fi drops between PIN entry and unlock?
5. What is the message format between board and relay, and where is it defined?
6. Where is state persisted, and what is deliberately **not** stored?
7. What are the trust boundaries (device, admin, camera verdict)?
8. What is the biggest weakness of this design?
9. Which three metrics did you measure, with what method, and what were the numbers?
10. Show the failure tests: relay down, Wi-Fi loss, power loss, node unplug.
11. Who owns which part, and how does the commit history show it?
12. What would you change with one more month?

## Verification I ran (paste the command and the output)

- [ ] `node --check server/index.mjs`
- [ ] `curl -s http://localhost:8012/api/v1/healthz`
- [ ] `google-chrome --headless=new --print-to-pdf=/tmp/overview.pdf docs/project-overview.html && pdfinfo /tmp/overview.pdf | grep Pages` → 17
- [ ] 24 h run log with timestamps and the uptime number
- [ ] metrics table (latency, delivery rate, AI accuracy) with mean/min/max

## If it breaks in the demo, I say

_TODO: the fallback order (video, fake board, phone terminal, headless image)._

## Commit checklist

- [ ] name + GitHub handle at the top
- [ ] "In my own words" written by me
- [ ] every answer points to a file/function or a command I ran
- [ ] verification output pasted
- [ ] only this file staged (`git add docs/ownership/01-lead.md`)
