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
PORT=8001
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

ตรวจ health ที่ port 8001:

```powershell
Invoke-RestMethod http://localhost:8001/healthz
```

สถานะ runtime ถูกเก็บที่ `data/node-relay.sqlite` ซึ่งอยู่ใน `.gitignore` โดย relay จะ migrate จาก `data/node-relay.json` เดิมให้อัตโนมัติเมื่อเริ่มครั้งแรก
และต้องไม่มี PIN หรือ token อยู่ในไฟล์นี้

## 4. รัน Next.js dashboard

เปิด terminal ใหม่:

```powershell
cd frontend
npm install
npm run dev
```

เปิด `http://localhost:3000` แล้วใช้ `ADMIN_TOKEN` เข้าสู่ระบบ หน้า dashboard
เรียก Node relay ผ่าน `/relay-api` proxy

## 5. จำลองบอร์ด

```powershell
$env:DEVICE_TOKEN = "<same-device-token>"
node scripts/fake_box.mjs --device-id device01 --base-url http://localhost:8001 --device-token $env:DEVICE_TOKEN --show-pin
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
`door_open`, `lock_engaged`, `temperature_c`, `firmware_version` และ `locked_out`

## 7. Firmware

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

การต่อวงจรต้องทดสอบ relay polarity, safe boot, แหล่งจ่าย solenoid แยก,
flyback diode และ power-loss ระหว่างช่วงปลดล็อก

## 8. HTTPS สำหรับหน้าโทรศัพท์

หน้าเว็บที่ใช้กล้อง (`/camera` ของ Next.js) ต้องเปิดผ่าน HTTPS:

```powershell
cloudflared tunnel --url http://localhost:3000
```

เปิด `<tunnel-url>/camera` บนโทรศัพท์ ไม่ใช้ LAN HTTP เพราะ browser จะไม่อนุญาตกล้อง
หน้าเว็บเรียก relay ผ่าน `/relay-api` (rewrite ไปที่พอร์ต 8001) จึงไม่ต้องเปิด tunnel ที่ 8001

## 9. Checklist การสาธิต

- [ ] Node API Hub ทำงานที่ port 8001
- [ ] Next.js dashboard เปิดที่ port 3000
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
node scripts/build_web_assets.mjs --check
npm.cmd run lint --prefix frontend
npm.cmd run build --prefix frontend
```

## Quick start: รันระบบทุกครั้ง

เปิด 3 terminals จากโฟลเดอร์ root ของ repository

Terminal 1 — Backend relay (`8001`):

```powershell
cd server
npm install
npm run dev
```

Terminal 2 — Fake board:

```powershell
$env:DEVICE_TOKEN = "<same-device-token>"
node scripts/fake_box.mjs --device-id device01 --base-url http://localhost:8001 --device-token $env:DEVICE_TOKEN --show-pin
```

Terminal 3 — Next.js (`8002`):

```powershell
cd frontend
npm install
npm.cmd run dev -- -p 8002
```

เปิดกล้องที่:

```text
http://localhost:8002/camera
```

Backend ใช้ `8001` และ Next.js ใช้ `8002` เสมอ
