# Smart Parcel Box

ระบบ API Hub กลางสำหรับรับส่งข้อมูลอุปกรณ์และทำ dashboard เจ้าของ/แอดมิน โดย Node.js เป็นศูนย์กลาง และอุปกรณ์ปลายทางจะเป็น ESP32 หรือ adapter อื่นก็ได้

## สถาปัตยกรรม

- **Device adapter** — อุปกรณ์ปลายทางจะจัดการ PIN, sensor, lock และวิธีเชื่อมต่อภายในเอง
- **Node API Hub** — รับส่งคำสั่งผ่าน HTTPS long-poll, รับ ack/telemetry, ทำ authentication และเก็บ runtime state โดยไม่ผูกกับชนิดอุปกรณ์
- **Next.js** — dashboard โทน smart-home สำหรับดูสถานะตู้และสั่งงาน
- **Static terminal** — หน้าโทรศัพท์สำหรับคนส่งของใน `web/`; สร้าง asset สำหรับ ESP32 ด้วย Node script
- **Transport** — HTTPS long-poll + ack; ไม่มี MQTT

ข้อมูลลับของอุปกรณ์ไม่ถูกสร้างหรือเก็บบน Node API Hub และไม่แสดงใน dashboard

## เริ่มต้นใช้งาน

ต้องใช้ Node.js 22+ และ PlatformIO สำหรับ firmware (relay ใช้ `node:sqlite` ในตัว)

```powershell
Copy-Item .env.example .env

cd server
npm install
npm run dev
```

Node API Hub จะทำงานที่ `http://localhost:8012`

เปิด terminal อื่นเพื่อรัน dashboard:

```powershell
cd frontend
npm install
npm.cmd run dev -- -p 8011
```

เปิด `http://localhost:8011`

## จำลองบอร์ดโดยไม่ใช้ฮาร์ดแวร์

```powershell
node scripts/fake_box.mjs --device-id device01 --base-url http://localhost:8012 --device-token "$env:DEVICE_TOKEN" --show-pin
```

ตัวจำลองรองรับ issue/verify PIN, expiry, lockout, revoke, status, unlock,
telemetry และ ack เหมือน flow ของบอร์ดจริง

## Firmware

`pio run -d firmware` build testbench image เป็นค่าเริ่มต้น (เมนู + keypad +
LCD + live mode บน ESP32-S3 N16R8) เพราะโปรเจกต์นี้เป็น demo; headless image
ใช้ `-e esp32s3` หรือ `-e esp32doit-devkit-v1`

```powershell
node scripts/build_web_assets.mjs
pio run -d firmware
pio run -d firmware -t upload
pio device monitor -b 115200
```

หลังแก้ `web/index.html`, `web/app.js` หรือ `web/style.css` ต้องรัน
`node scripts/build_web_assets.mjs` ก่อน build firmware

## ตรวจสอบโค้ด

```powershell
node --check server/index.mjs
node scripts/build_web_assets.mjs --check
npm.cmd run lint --prefix frontend
npm.cmd run build --prefix frontend
```

ดูรายละเอียดการติดตั้งและการทดสอบได้ที่ [docs/runbook.md](docs/runbook.md) และ
[docs/demo-script.md](docs/demo-script.md)
แผนผัง state machine ของทั้งระบบ: [docs/fsm-diagram.html](docs/fsm-diagram.html)
(สร้างใหม่ด้วย `node scripts/build_fsm_diagrams.mjs`)
สีและความหมายของ RGB state light: [docs/led-states.md](docs/led-states.md)
