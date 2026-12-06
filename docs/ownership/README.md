# Ownership, roles and Q&A map

Created 2026-12-05. The repository is public and the four members below have
write access. History before today is AI-assisted and mixed across the group;
**we do not rewrite it**. From today, each member owns one part, studies it,
runs the verification, and commits **only their own file** under their own
GitHub identity.

## Members and parts (4 people, 5 course roles)

| Member | GitHub | Course role | File to own |
|---|---|---|---|
| kanompangt | `kanompangt` | System Architect & Integration **+** PM & Test Lead | `01-lead.md` |
| munichPMN | `munichPMN` | Embedded Developer (Sensor Node) | `02-sensor-node.md` |
| jiantan555 | `jiantan555` | Embedded Developer (Gateway & Cloud) | `03-gateway-cloud.md` |
| sirwichykay-beep | `sirwichykay-beep` | UI/UX & Dashboard Developer | `04-ui-ux.md` |

Swap names if the group agrees — edit the owner line in both files, commit
before the other person commits.

## Ground rules

1. No history rewrite, no force-push, no amending someone else's commit.
2. Stage only your file: `git add docs/ownership/0X-<yours>.md` — **never**
   `git add -A` (the working tree is shared).
3. Every claim points to a file path, a function name, or a command output you
   ran yourself.
4. AI tools are allowed and must be declared in the report (§4.6). You must be
   able to explain your part without the AI in Q&A.
5. The whole group gives the **same** answer to the central decisions below.

## Central decisions (one voice)

1. **Topology.** Sensor node → gateway (ESP32-S3) → relay (Node, port 8012) →
   dashboard (Next.js, port 8011). The phone camera is not a sensor node; it
   posts a face verdict to the relay.
2. **PIN authority.** The board creates, hashes and stores the PIN. The relay
   sees it only in transit (`pin-notification`, `verify_pin`) and never
   persists, logs or returns it. The dashboard never displays it.
3. **Unlock path.** PIN (keypad or phone terminal) → board verifies locally →
   board asks the relay for a fresh face verdict → fresh + present → clamped
   pulse → ack with the real duration.
4. **Fail closed.** No Wi-Fi, no verdict, stale verdict, timeout or unknown
   state → no unlock.
5. **Command contract.** Unique id, TTL, ack, board-side dedupe; duration
   clamped 1000–8000 ms on **both** relay and board.
6. **Transport.** HTTPS long-poll, no MQTT. Demo image uses a 1 s window
   (`Protocol::setPollWait(1)`); headless image uses 20 s (`POLL_WAIT_S`).
   Command latency is not the poll window: a held GET returns when a command
   is queued.
7. **Persistence.** Relay SQLite: commands, events, telemetry, acks. No PIN.
   Board NVS: the PIN hash only.
8. **Auth.** Device: `X-Device-Token`. Admin: session or `ADMIN_TOKEN` bearer,
   CSRF-protected cookie actions. Secrets in root `.env` and
   `firmware/include/secrets.h`; never committed.
9. **Notifications.** Telegram: PIN once on issue; unlock, failed attempts,
   tamper and emergency alerts.
10. **AI.** MediaPipe BlazeFace in `frontend/public/camera.js`, running in the
    phone browser. Its verdict gates PIN acceptance. It is **not** on the MCU,
    so E7 is not claimed.
11. **Demo image.** `testbench` is the default build (`pio run -d firmware`),
    with the menu/live flow. The LCD is optional: `initLcd()` probes `0x27`
    and `lcd_ok` gates every draw. Without it, the menu is on serial and `*`
    enters live; PIN entry works on the keypad (blind) or from the phone
    terminal.
12. **Scope honesty.** Single-device relay (no multi-node telemetry), raw
    telemetry mirrored to ThingSpeak (no PIN, no image), no OTA, no low-power
    mode.

## Claims we can defend

- PIN authority split; no PIN in relay state, logs or UI.
- Single-use PIN, lockout, expiry, PBKDF2-HMAC-SHA256.
- Ack + dedupe + TTL + clamp.
- Fail closed on face and network failures.
- TLS with CA pinning + device token (when demoed over the HTTPS tunnel).
- Telegram delivery.
- Raw telemetry mirrored to ThingSpeak (no PIN, no image).
- Theft alarm from LDR + MPU6050.
- Bench-measured lock timing.
- No secrets committed.

## Claims we cannot defend (do not say these)

- On-device AI (E7).
- An LCD user interface (not fitted).
- Multi-device scalability at the 2–3 point level.
- OTA or low-power (E3/E6).
- A gap-free 24 h run. The soak measured 23.8 h with four laptop-sleep gaps
  (18.4 h); present it as an interrupted run with 652 samples.
- Motion from the PIR. The HC-SR501 was damaged by reverse power; motion is
  not claimed. The fifth sensor type is the gateway's lock-state sensor, not
  motion.
- Five sensor types are claimed as **temperature + humidity** (DHT11 on the
  node) and **light + acceleration + lock state** (gateway). Do not add motion
  to that list.
- Node→gateway transport is demonstrated with real DHT11 frames (26.2 °C /
  42.0 % RH, ACK each, 0 gaps on 6 Dec), and E4's node ack/retry is
  implemented.

## Bench change 6–7 Dec 2026

The bench was rearranged to fit the second board and wire the UART link, which
ended the soak at 23.8 h. The link was verified first with a link-test sender
(UART2 G17/G16 → gateway GPIO13/14, 8/8 frames, ACK each), then with the real
DHT11 on GPIO4 (26.2 °C / 42.0 % RH, ACK each). On 7 Dec the gateway was put on
`SPJFMJ_2.4G` (`192.168.1.112`) and pointed at the relay
`http://192.168.1.125:8012`; the live heartbeat carried the node fields and
`/healthz` returned `cloud_ok: true`. Re-check the lock wiring (relay IN on
GPIO47, common ground, lock sense on GPIO11) and the clamp/lock-sense checks
before the demo.

Wiring pitfall found on the bench: on the gateway, every pin labelled
`TX`/`RX`/`TXD`/`RXD` is UART0 (GPIO43/44) and must not be used; the link is on
the numeric pins **13** and **14**. On this classic DevKit V1 node, the UART2
pins are labelled **G17/G16**, not TX2/RX2.

## Demo flow (LCD not fitted)

0. Start relay (`http://localhost:8012`) and frontend (`http://localhost:8011`);
   open the dashboard.
1. Flash the default image. Serial shows the menu; press `*` (keypad or serial)
   to enter live mode.
2. Press `#` once on serial to start the static terminal (until the gateway
   owner adds `web_server_start()` to `enterLive()`).
3. On the phone, open `/camera` over HTTPS and keep it open.
4. Dashboard: issue a PIN → Telegram delivers it.
5. Courier: phone terminal
   `http://<board-ip>/?relay_api=http://<laptop-ip>:8012` (or the keypad, blind).
6. Board: face fresh? → verify PIN → pulse the lock → ack.
7. Dashboard: unlocked + real duration; Telegram alert.
8. Tamper: tilt the box → siren + tamper event + Telegram.
9. Failure: stop the relay → dashboard goes offline, board keeps polling;
   restart → it recovers.

## Commit protocol

```bash
git config user.name  "Your Name"
git config user.email "the-email-on-your-github-account"
git add docs/ownership/0X-your-part.md
git commit -m "ownership(<part>): my notes + verification"
git push
```

Push straight to `main` (collaborators have write access). No branches, no
force-push, no `git add -A`.

## 72-hour schedule

| When | What |
|---|---|
| Sat 5 Dec | Public repo ✓; each member commits their file; ThingSpeak upload; start the 24 h run; node build |
| Sun 6 Dec | Bench change: fit the node + UART link; soak finalized at 23.8 h (gapped); report draft, slides |
| Mon 7 Dec | Video, self-assessment Q16–60 by 23:59, full rehearsal |
| Tue 8 Dec | Final presentation; submissions by 23:59 |
| Wed 9 Dec 06:00 | Peer evaluation (individual) |
