# Runbook — Smart Parcel Box (Node.js)

คู่มือนี้ใช้ Node.js เป็น backend เพียงตัวเดียว ไม่มี Python runtime หรือ
Python package ใน repository

## 1. สิ่งที่ต้องมี

- Node.js 22+
- PlatformIO Core สำหรับ ESP32
- cloudflared สำหรับ HTTPS ให้หน้าโทรศัพท์เข้าถึงกล้อง
- Telegram bot และ admin chat id หากใช้การแจ้งเตือนจริง
- ESP32, relay module, solenoid และ flyback diode

## 2. ตั้งค่า secrets

```powershell
Copy-Item .env.example .env
```

ตั้งค่าอย่างน้อย:

```dotenv
PORT=8012
DEVICE_ID=device01
ADMIN_TOKEN=<long-random-admin-token>
DEVICE_TOKEN=<long-random-device-token>
ALLOW_EMERGENCY_OPEN=false
```

อุปกรณ์ใดก็ตามที่เป็น adapter ต้องใช้ `DEVICE_TOKEN` และ `DEVICE_ID` เดียวกัน
กับ Node API Hub ส่วนวิธีที่ adapter ติดต่อภายในไม่อยู่ในขอบเขตของ Hub

## 3. รัน Node API Hub

```powershell
cd server
npm install
npm run dev
```

ตรวจ health ที่ port 8012:

```powershell
Invoke-RestMethod http://localhost:8012/healthz
```

สถานะ runtime ถูกเก็บที่ `data/node-relay.sqlite` ซึ่งอยู่ใน `.gitignore` โดย relay จะ migrate จาก `data/node-relay.json` เดิมให้อัตโนมัติเมื่อเริ่มครั้งแรก
และต้องไม่มี PIN หรือ token อยู่ในไฟล์นี้

## 4. รัน Next.js dashboard

เปิด terminal ใหม่:

```powershell
cd frontend
npm install
npm.cmd run dev -- -p 8011
```

เปิด `http://localhost:8011` แล้วใช้ `ADMIN_TOKEN` เข้าสู่ระบบ หน้า dashboard
เรียก Node relay ผ่าน `/relay-api` proxy

## 5. จำลองบอร์ด

```powershell
$env:DEVICE_TOKEN = "<same-device-token>"
node scripts/fake_box.mjs --device-id device01 --base-url http://localhost:8012 --device-token $env:DEVICE_TOKEN --show-pin
```

ตัวจำลองรองรับ PIN lifecycle, lockout, expiry, command ack, unlock และ telemetry

## 6. API มาตรฐานสำหรับอุปกรณ์

อุปกรณ์หรือ adapter ต้องส่ง `X-Device-Token` ทุก request:

```text
GET  /api/v1/devices/{device_id}/commands?wait=20
POST /api/v1/devices/{device_id}/ack
POST /api/v1/devices/{device_id}/telemetry
```

Telemetry ต้องเป็นข้อมูล PIN-free เช่น `uptime_s`, `rssi`, `free_heap`,
`door_open`, `lock_engaged`, `temperature_c`, `firmware_version` และ `locked_out`;
เมื่อ sensor node online จะมี `node_online`, `node_humidity`, `node_motion`,
`node_seq`, `node_delivery_pct` เพิ่ม (allowlist ฝั่ง relay รองรับแล้ว)

## 7. Firmware

โปรเจกต์นี้เป็น demo: `pio run -d firmware` build **testbench image** เป็น
ค่าเริ่มต้น (เมนู + keypad + LCD + live mode บน ESP32-S3 N16R8, `/dev/ttyACM0`)
ถ้าต้องการ headless image ให้เติม `-e esp32s3` (S3) หรือ
`-e esp32doit-devkit-v1` (DevKit V1)

หลังแก้ static terminal:

```powershell
node scripts/build_web_assets.mjs
pio run -d firmware
pio run -d firmware -t upload
pio device monitor -b 115200
```

ตรวจ asset header โดยไม่เขียนไฟล์:

```powershell
node scripts/build_web_assets.mjs --check
```

### LCD (ไม่บังคับ)

บอร์ดตรวจ `0x27` ตอนบูต ถ้าไม่พบจะพิมพ์
`[lcd] not found at 0x27 (optional; serial still works)` และทุก draw ถูกข้าม
เมนูยังใช้ได้ทาง serial (กด `*` เพื่อเข้า live) และ PIN ยังกรอกจาก keypad ได้
แต่จะไม่มีข้อความบนจอ ทางที่แนะนำเมื่อไม่มี LCD คือใช้ terminal บนมือถือ:
`http://<board-ip>/?relay_api=http://<laptop-ip>:8012` (กด `#` ทาง serial หนึ่งครั้ง
เพื่อเริ่ม static server) และเปิด `/camera` ค้างไว้ก่อนกรอก PIN

การต่อวงจรต้องทดสอบ relay polarity, safe boot, แหล่งจ่าย solenoid แยก,
flyback diode และ power-loss ระหว่างช่วงปลดล็อก

### เซ็นเซอร์ฝาและกันขโมย (บอร์ด S3)

- LDR แบบ 2 ขา → GPIO1 (ADC1) + GND ใช้ pull-up ภายใน (ไม่ต้องใช้ตัวต้านทาน),
  MPU6050 → SDA 9 / SCL 10 (0x68), siren → GPIO12, PIN RGB 38/39/40,
  ไฟสถานะใบหน้า LED เดี่ยว 41
- RGB = ไฟสถานะทั้งกล่อง: เขียวหรี่=PIN พร้อมใช้, ขาวหรี่=ยังไม่มี PIN,
  เหลืองกะพริบช้า=PIN ใช้แล้ว/หมดอายุ, ม่วงหายใจ=live polling,
  เหลืองกะพริบเร็ว=ออฟไลน์, ฟ้า=กำลังกรอก (สว่างตามจำนวนหลัก),
  ฟ้าหายใจ=รอผลใบหน้า, เขียวสว่าง=PIN ผ่าน, แดงสว่าง=PIN ผิด,
  แดงกระพริบคู่=ล็อกเอาต์, แดงกระพริบ=alarm (ตารางเต็ม + วิธีทำให้เห็นแต่ละสถานะ:
  `docs/led-states.md`)
- แผนผังการต่อทั้งหมด: `docs/sensor-wiring.html`
- แผนผัง state machine ทั้งระบบ (firmware, PIN, alarm, queue, camera, online):
  `docs/fsm-diagram.html` — แก้ที่ `docs/fsm/*.dot` แล้วรัน
  `node scripts/build_fsm_diagrams.mjs`
- เมนูของ build เริ่มต้น (testbench): `C` ฝา/แสง, `G` gyro, `T` ทดสอบไซเรน,
  `V` ปิดเสียง/ล้าง alarm
- live mode (build เริ่มต้น) ใช้ poll window 1 s (`Protocol::setPollWait(1)`)
  ทำให้กด `S` ออกได้ภายใน ~1 วินาที; headless image ยังใช้ 20 s ตาม `POLL_WAIT_S`
- PIN ที่ถูกใช้หรือหมดอายุจะทำให้เบนช์กลับเข้า live เองใน 4 วินาที
  (`[menu] auto-live: waiting for the next PIN`) เพื่อรับ PIN ใหม่โดยไม่ต้องกด `*`
  กดปุ่มใดก็ได้ภายใน 4 วินาทีเพื่อยกเลิกและอยู่ในเมนูต่อ
- คาลิเบรต LDR ด้วย `C` (เปิด/ปิดฝาให้ครบ) แล้วตั้ง `BOARD_LDR_THRESHOLD`
  ให้อยู่กลางช่วง min/max; ถ้าค่าสองฝั่งชิดกันเกินไป ให้ใส่ 10k เป็น divider
  แล้วตั้ง `BOARD_LDR_USE_PULLUP` เป็น 0
- ผลทดสอบบนเบนช์ (ค่าที่อ่านได้จริง) และกับดักเรื่อง pull-up อยู่ที่
  `docs/sensors-plan.md` §6; ค่า 400 ในโค้ดเป็นค่าชั่วคราวสำหรับใช้ finger
  ต้องคาลิเบรตใหม่เมื่อประกอบกล่องจริง

### Sensor node (บอร์ดที่สอง) — UART2 ↔ UART1

บอร์ด node เป็นอุปกรณ์เสริม: gateway ต้องบูตและเดโมได้เหมือนเดิมเมื่อไม่มี node
สถานะ 6–7 ธ.ค. 2026: **ลิงก์ผ่านการทดสอบแล้ว** ด้วย link-test sender (8/8 เฟรม,
ACK ทุกเฟรม, seq ต่อเนื่อง, 0 retry) และตอนนี้มี **DHT11 จริงบน GPIO4** ส่ง
26.2 °C / 42.0 % RH ถึง gateway ได้ทุกเฟรม วันที่ 7 ธ.ค. gateway ต่อ Wi-Fi
`SPJFMJ_2.4G` ได้ IP `192.168.1.112` และส่งต่อไปยัง relay
`http://192.168.1.125:8012` โดย `/healthz` ตอบ `cloud_ok: true`
โมดูล PIR (HC-SR501) เสียจากไฟย้อนขั้ว จึงไม่ติดตั้งและไม่เคลมค่าการเคลื่อนไหว

```text
node G17 (UART2 TX) -> gateway GPIO13 (RX1)   J1 pin 19
node G16 (UART2 RX) <- gateway GPIO14 (TX1)   J1 pin 20
node GND            -- gateway GND            (GND เท่านั้น)
115200 8N1

DHT11: VCC -> 3V3, GND -> GND, DATA -> GPIO4
       (ถ้าเป็นเซนเซอร์เปล่า 4 ขา ต้องมี 10k pull-up จาก DATA ไป 3V3)
PIR (optional): VCC -> VIN/5V, GND -> GND, OUT -> GPIO27
```

**กับดักที่เจอจริงบนเบนช์:** ขา `TX`/`RX`/`TXD`/`RXD` ทั้งหมดบน gateway คือ UART0
(GPIO43/44) ห้ามใช้กับ node; ต้องใช้ขาตัวเลข **13** และ **14** เท่านั้น
ส่วนบอร์ด node DevKit V1 (30 ขา) ขา UART2 พิมพ์ว่า **G17/G16** ไม่ใช่ TX2/RX2
และห้ามใช้ `TXD`/`RXD` ของ node (เป็น UART0 คอนโซล USB)

เฟรม: `N,<seq>,<temp>,<hum>,<motion>,<crc8>` (CRC-8/ATM poly 0x07 ของทุกตัวอักษร
ก่อน comma ตัวสุดท้าย) gateway ตอบ `A,<seq>,<crc8>`; seq ซ้ำ = ACK ซ้ำแต่ไม่นับ
delivery, seq หาย = นับเป็น gap

- เมนู `X` ฟัง 10 วินาที พิมพ์ `ONLINE/OFFLINE`, frames/dup/corrupt/gaps/delivery
- เมนู `X` แล้วกด `T` = ส่งเฟรมทดสอบ (ต้อง jumper GPIO14→GPIO13 เพื่อเห็นมันกลับมา)
- เมื่อ node online, telemetry จะแนบ `temperature_c`, `node_humidity`,
  `node_motion`, `node_seq`, `node_delivery_pct` (relay allowlist รองรับแล้ว)
- สายไฟและตาราง pin: `docs/sensor-wiring.html` §4

#### แฟลชบอร์ด node

```bash
pio run -d firmware -e node -t upload
pio device monitor -d firmware -e node -b 115200
```

ถ้า esptool ขึ้น `Wrong boot mode` หรือ `Invalid head of packet`:

1. **ถอดสาย data 2 เส้น** ระหว่าง node กับ gateway ออกก่อน (เหลือ GND ได้)
   เพราะถ้าสายไปแตะ UART0 จะรบกวนการแฟลช
2. กด **BOOT (IO0)** ค้างไว้ กด **EN** หนึ่งครั้ง แล้วปล่อย EN (ยังกด BOOT)
3. สั่ง upload แล้วค่อยปล่อย BOOT เมื่อขึ้น `Chip is ESP32...`
4. ต่อสายกลับ: node **G17 → gateway 13**, node **G16 → gateway 14**, GND-GND

#### เปลี่ยน Wi-Fi / IP ของ relay โดยไม่ต้องแฟลชใหม่ (เมนู `W`)

ย้ายโต๊ะแล้ว SSID, รหัสผ่าน และ IP ของโน้ตบุ๊กเปลี่ยน — ค่าเหล่านี้เก็บใน NVS
ได้จากเมนู `W` ทาง serial (ค่าเริ่มต้นยังมาจาก `secrets.h`):

```text
W
SSID: <new-ssid>            (Enter = คงค่าเดิม)
Password (Enter keeps): **** (ซ่อน, Enter = คงค่าเดิม)
Relay URL (http://ip:8012): http://192.168.x.y:8012
Connect now? [y/N]: y
```

บันทึกแล้ว `[net] saved: ...`; `U` แสดงสถานะ, `5` ทดสอบ Wi-Fi + SNTP
ESP32 รับเฉพาะ **2.4 GHz** — ถ้า AP เป็น 5 GHz อย่างเดียวจะสแกนไม่เห็น
`W` ไม่พิมพ์รหัสผ่าน และไม่เก็บรหัสผ่านลง git
ถ้าตั้งค่าผิดจนต่อไม่ได้ กด `Z` เพื่อล้างค่าใน NVS กลับไปใช้ `secrets.h`

## 8. HTTPS สำหรับหน้าโทรศัพท์

หน้าเว็บที่ใช้กล้อง (`/camera` ของ Next.js) ต้องเปิดผ่าน HTTPS:

```powershell
cloudflared tunnel --url http://localhost:8011
```

เปิด `<tunnel-url>/camera` บนโทรศัพท์ ไม่ใช้ LAN HTTP เพราะ browser จะไม่อนุญาตกล้อง
หน้าเว็บเรียก relay ผ่าน `/relay-api` (rewrite ไปที่พอร์ต 8012) จึงไม่ต้องเปิด tunnel ที่ 8012

หน้านี้เป็นเพียงตัวส่งผล "พบใบหน้า/ไม่พบใบหน้า" — ไม่มีแป้น PIN. ให้พิมพ์ PIN ที่แป้นของตู้
แล้วบอร์ดจะถาม verdict จาก relay เองก่อนใช้ PIN

กล้องจะเปิดเองเมื่อเริ่มกรอก PIN ที่แป้นของตู้ และปิดเองเมื่อบอร์ดปลดล็อกสำเร็จ
(relay รับ `event: pin_entry` / `event: unlock` จากบอร์ดเป็น timestamp ให้หน้าเว็บ polling)

## 9. Checklist การสาธิต

- [ ] Node API Hub ทำงานที่ port 8012
- [ ] Next.js dashboard เปิดที่ port 8011
- [ ] บอร์ดหรือ fake box polling อยู่
- [ ] dashboard แสดง online และ telemetry ล่าสุด
- [ ] PIN ถูกส่งจากบอร์ดผ่าน relay ส่วนกลางไป Telegram โดยไม่เข้า Node state/UI
- [ ] wrong PIN ทำให้เกิด lockout บนบอร์ด
- [ ] mobile MediaPipe no-face/camera/network failure fail closed
- [ ] unlock สำเร็จต้องรอ ack จากบอร์ด
- [ ] emergency unlock ปิดไว้เป็นค่าเริ่มต้น
- [ ] ไม่มี `.env`, `secrets.h`, PIN หรือ evidence binary ใน git

## 10. ตรวจสอบก่อนส่งมอบ

```powershell
node --check server/index.mjs
node --check scripts/soak_test.mjs
node --check scripts/metrics.mjs
node scripts/build_web_assets.mjs --check
npm.cmd run lint --prefix frontend
npm.cmd run build --prefix frontend
```

## 11. Cloud mirror (ThingSpeak)

1. สร้าง channel ที่ thingspeak.com เปิด 8 fields ตามลำดับ:
   temperature, door, lock, rssi, heap, uptime, pin_active, locked_out
   (ข้อความ event ใช้ `status` ของ ThingSpeak ไม่ใช่ field)
2. ใส่ `THINGSPEAK_API_KEY` ใน `.env` (ถ้าใช้ endpoint อื่นให้ตั้ง `THINGSPEAK_URL`)
3. restart relay แล้วดู `GET /api/v1/healthz` → `cloud_configured: true`,
   `cloud_ok: true`, `cloud_last_ts` ใหม่ขึ้น
4. telemetry ทุกครั้ง (heartbeat ทุก 60 s จากบอร์ด) จะถูก mirror;
   free channel รับได้ทุก 15 s ส่วนที่เกินถูก drop — local SQLite ยังเป็น source of truth
5. ข้อมูลเป็น raw telemetry และ **ไม่มี PIN**: device route reject field ที่ไม่อยู่
   ใน allowlist ก่อนถึง mirror

ถ้ายังไม่มี key จริง ทดสอบได้ด้วย mock endpoint ภายในเครื่อง:

```powershell
$env:THINGSPEAK_URL="http://127.0.0.1:9099/update"
$env:THINGSPEAK_API_KEY="test"
```

## 12. Soak test และ metrics

รัน 3 terminal (relay + fake box + sampler) แล้วปล่อย 24 ชั่วโมง:

```powershell
node --env-file=.env server/index.mjs
node --env-file=.env scripts/fake_box.mjs --base-url http://localhost:8012
node --env-file=.env scripts/soak_test.mjs --hours 24 --interval 30 --out data/soak-24h.csv
```

วัด control-path latency (command → ack, ไม่เปลี่ยน state):

```powershell
node --env-file=.env scripts/metrics.mjs --samples 20
```

ผลลัพธ์: `data/soak-24h.csv`, `data/soak-24h.summary.json`,
`data/metrics-control.json` — ใช้ตัวเลขเหล่านี้ใน report §5 และ self-assessment
อย่าปล่อยให้ laptop sleep ระหว่าง soak (จะเกิดช่องว่างใน CSV)

## 13. Artifacts สำหรับส่ง

- Report: `docs/report.md` → PDF ≤10 หน้า (ไม่รวม cover/TOC/references)
- Slides: `docs/slides.html` (16:9, กด `P` เพื่อ print เป็น PDF)
- Video: `docs/video-script.md` (3–5 นาที, public หรือ unlisted)
- Test plan: `docs/test-plan.md`
- Ownership / Q&A: `docs/ownership/`
- Repository: public, ทุกคนมี commit ของตัวเอง

## Quick start: รันระบบทุกครั้ง

เปิด 3 terminals จากโฟลเดอร์ root ของ repository

Terminal 1 — Backend relay (`8012`):

```powershell
cd server
npm install
npm run dev
```

Terminal 2 — Fake board:

```powershell
$env:DEVICE_TOKEN = "<same-device-token>"
node scripts/fake_box.mjs --device-id device01 --base-url http://localhost:8012 --device-token $env:DEVICE_TOKEN --show-pin
```

Terminal 3 — Next.js (`8011`):

```powershell
cd frontend
npm install
npm.cmd run dev -- -p 8011
```

เปิดกล้องที่:

```text
http://localhost:8011/camera
```

Backend ใช้ `8012` และ Next.js ใช้ `8011` เสมอ

## Local end-to-end test: central Telegram delivery

For the current local test, open three PowerShell terminals from the repository
root. The flow is:

```text
Dashboard -> Node relay (8012) -> fake board -> Node relay -> Telegram
```

### Terminal 1 — Backend relay (`8012`)

```powershell
cd server
npm.cmd run dev
```

Check readiness:

```powershell
Invoke-RestMethod http://127.0.0.1:8012/healthz
```

If port `8012` is already in use, the relay is already running. Do not start a
second copy.

### Terminal 2 — Fake board

```powershell
cd C:\Users\pongp\Downloads\ebpj
$env:DEVICE_TOKEN = (Get-Content .env | Where-Object { $_ -match '^DEVICE_TOKEN=' } | ForEach-Object { $_.Split('=', 2)[1] })
node scripts/fake_box.mjs --device-id device01 --base-url http://localhost:8012 --device-token $env:DEVICE_TOKEN --show-pin
```

Keep this terminal open. The health response should show
`device_online: True` and `box_online: True`.

### Terminal 3 — Dashboard (`8011`)

```powershell
cd frontend
npm.cmd run dev -- -p 8011
```

Open `http://localhost:8011`, log in with `ADMIN_TOKEN` from the root `.env`,
then click `ออก PIN สำหรับส่งของ` on the Overview page and confirm.

The fake board prints a test PIN, the central relay sends it to Telegram, and
the command result should contain `telegram_ok: true`.

For the real ESP32, stop the fake board before connecting the real device. Do
not run two adapters for `device01` at the same time.

The camera page is `http://localhost:8011/camera`. It only publishes the face
verdict; there is no PIN field. Type the PIN on the box keypad — the board asks
the relay for a fresh verdict before it uses the PIN. Phone camera access normally
requires HTTPS; use the cloudflared tunnel described in section 8.
