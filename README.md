# Smart Parcel Box

Demo smart parcel box: a phone browser terminal, a cloud relay, and an ESP32 security core.

- **Design / source of truth:** [`smart_parcel_box_plan_v2.md`](smart_parcel_box_plan_v2.md)
- **Rules for contributors and coding agents:** [`AGENTS.md`](AGENTS.md)
- **Original request:** [`initial_request.txt`](initial_request.txt)

## Shape

- **ESP32** — generates/hashes/validates the rotating delivery PIN, enforces attempts/lockout/expiry/single-use, sends the PIN to Telegram, actuates the lock.
- **Relay (FastAPI)** — serves the HTTPS phone terminal, performs face-presence detection via a cloud vision API, carries photo alerts, and hosts the `/admin` dashboard.
- **Phone terminal** — HTTPS page with live camera preview and keypad; posts PIN + frame to the relay.
- **Transport** — HTTPS long-poll with acks; no MQTT.

Status: **specification-first**. Implementation follows the phases in plan §11.
