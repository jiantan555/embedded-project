# Video script — 3–5 minutes

Target 4:10. Record at 1080p, 30 fps. Two cameras or one phone on a tripod for
the box, screen recording for the dashboard, and a phone screen capture for the
camera page. No PIN may appear in any frame — blur the Telegram message or use
a test PIN and cut before it is readable.

## Do we have to appear on camera?

The document (VI, Video — Content, 2 points) requires the video to
"identify team members and university affiliation". It does **not** require
faces. A title card with each member's name, student ID and role, plus the
university, is compliant. The safe reading is a 10–15 s intro where each
member says their name and role — on camera, or as a photo/name card with
their recorded voice. Do that; it costs 15 seconds and removes the ambiguity.

The **live presentation** is different: the examiner may choose any member to
present and to answer Q&A (Section V). Everyone must be ready for that part.

## Shot list and narration

### 0:00–0:20 — Title

**On screen:** "Smart Parcel Box — Embedded System (CEDT) Final Project 2026",
the four names, student IDs and roles, Chulalongkorn University.

**Shot:** one 2–3 s beat per member — face or a photo/name card — with the
member saying "name, student ID, role" (or a voice-over over the card).

**Narration:** "We built a parcel box that a courier can open once with a PIN
delivered through Telegram, gated by a fresh face check, with an audit trail for
the owner."

### 0:20–0:50 — Problem

**Shot:** a parcel left at a door / the box closed; cut to the dashboard.

**Narration:** "The last metre is unguarded. Couriers leave parcels in lobbies,
and the owner has no proof of who opened the box. Shared mailrooms solve the
address, not the handover."

### 0:50–1:20 — Architecture

**Shot:** the system diagram (slide 3), then point at the two boards.

**Narration:** "A sensor node sends temperature and motion to the gateway over
UART. The gateway owns the PIN, the sensors, the relay and the lock. It talks
to a small Node relay over HTTPS long-poll, and the relay forwards the PIN to
Telegram once and mirrors raw telemetry to ThingSpeak. The dashboard is the
owner console."

### 1:20–2:40 — Live demo

**Shot:** dashboard → issue PIN; phone Telegram; phone camera page; keypad or
phone terminal; bolt moves; dashboard ack; tamper.

1. Dashboard: click **Issue PIN**. "The board creates the PIN; the dashboard
   never sees it."
2. Telegram: a message arrives. Blur the digits. "One transient hop."
3. Phone: open `/camera`, show a face. "The verdict is a boolean, refreshed
   every few seconds; the frames stay on the phone."
4. Enter the PIN on the keypad (or phone terminal). "The board verifies the
   hash locally, checks that the verdict is fresh, and pulses the relay."
5. The bolt opens. "The ack carries the real duration, 1.4 seconds."
6. Tilt the box. "The MPU6050 raises tamper: siren, event, Telegram. The relay
   never fires on tamper."

### 2:40–3:30 — Reliability and security

**Shot:** serial log with `[lock] edge`, `[telemetry] queued/flushed`; stop the
relay and show the dashboard offline, then restart.

**Narration:** "Commands have an id, a TTL and an ack; the board dedupes by id,
so a retry cannot fire the lock twice. Duration is clamped on both sides. If
the relay is down, the board keeps polling and buffered telemetry flushes when
it returns. A missing or stale face fails closed and the PIN is not consumed."

### 3:30–4:10 — Results

**Shot:** the metrics slide / test-plan table.

**Narration:** "Control-path latency measured at 11.7 milliseconds mean over
eight runs on the simulated device. The soak ran 23.8 hours with 652 samples,
100 percent of requests answered and no uptime resets, but the laptop slept
during it, so we report it as an interrupted run, not a clean 24 hours. The
lock stroke was measured on the bench: about 900 milliseconds to open and 1.35
seconds to re-latch."

### 4:10–4:40 — Limits and next

**Shot:** the box, the boards.

**Narration:** "Limits: one box, the sensor node is fitted but its UART link
is not verified yet, the face
model runs on the phone rather than the MCU, and the relay runs on a laptop.
Next: verify the node link, re-run the same metrics on hardware, and move the
relay to an always-on gateway."

### 4:40–4:50 — Close

**Shot:** repository URL and the report title.

**Narration:** "Source, report, test plan and the measured data are in the
repository."

## Capture checklist

- [ ] Team names + student IDs + university in the first 20 seconds (§VI)
- [ ] Each member identified (face, photo or name card) with name + ID + role
- [ ] System visibly working end to end (not slides only)
- [ ] Key components explained: board, relay, dashboard, camera
- [ ] No PIN readable in any frame (blur or cut)
- [ ] Public or unlisted upload; link in the report and on MyCourseVille
- [ ] Duration 3–5 minutes (hard requirement)
- [ ] Audio clear; record narration separately if the room is noisy

## One-take fallback

If the live demo fails on the day, the same sequence can be recorded in advance
with the fake board (`scripts/fake_box.mjs`) and the real box shown separately.
State clearly in the video which part is simulated.
