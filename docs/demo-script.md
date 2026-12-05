# Demo script — Smart Parcel Box

## Preflight

```powershell
cd server
npm run dev
```

เปิดอีกสอง terminal:

```powershell
cd frontend
npm run dev
```

```powershell
$env:DEVICE_TOKEN = "<same-device-token>"
node scripts/fake_box.mjs --device-id device01 --base-url http://localhost:8012 --device-token $env:DEVICE_TOKEN --show-pin
```

ตรวจ `http://localhost:8011` และให้ dashboard แสดงสถานะ Online

## 1. Safe boot และ heartbeat

แสดงว่า ESP32 เริ่มด้วย relay inactive และส่ง telemetry เช่น uptime, RSSI,
lock state และ firmware ไปยัง Node relay

## 2. Issue PIN

กด “สร้าง PIN สำหรับส่งของ” บน dashboard หรือใช้คำสั่ง admin API
บอร์ดเป็นผู้สร้าง PIN และส่งผ่าน relay ส่วนกลางไป Telegram; dashboard ต้องไม่แสดง PIN

## 3. Unlock flow

1. เปิดหน้า `/camera` บนโทรศัพท์ (ต้องเป็น HTTPS หรือ localhost) — กล้องจะเปิดเองเมื่อเริ่มกรอก PIN
   ที่แป้นของตู้; หน้านี้ไม่มีช่องกรอก PIN — ทำหน้าที่ส่งผล `{ face_present }` ไปที่ relay ทุก ~3 วินาที
   เมื่อบอร์ดปลดล็อก กล้องจะหยุดเองและรอ PIN ครั้งต่อไป
2. พิมพ์ PIN 6 หลักที่แป้นของตู้
3. บอร์ดถาม relay ว่า verdict ใบหน้ายังสดอยู่ไหม (`GET /api/v1/box/{id}/face`);
   ถ้าไม่สด บอร์ดไม่ใช้ PIN และไม่ปลดล็อก
4. บอร์ดตรวจ PIN ใน NVS เอง แล้วปลดล็อก (clamp 1000–8000 ms) และ ack
5. dashboard/event แสดงผลสำเร็จหลังบอร์ดตอบกลับเท่านั้น

> **ไม่มี LCD?** ใช้ terminal บนมือถือแทนแป้นของตู้:
> `http://<board-ip>/?relay_api=http://<laptop-ip>:8012`
> (กด `#` ทาง serial หนึ่งครั้งเพื่อเริ่ม static server) และ **เปิด `/camera` ค้างไว้ก่อน**
> เพราะ terminal ไม่ได้ส่ง event `pin_entry` ให้กล้องตื่น
> ถ้าใช้ keypad โดยไม่มี LCD จะพิมพ์แบบมองไม่เห็น แต่ flow เดิมยังทำงาน

PIN ไม่เคยผ่านเบราว์เซอร์หรือ relay ในเส้นทางนี้; ภาพ snapshot ยังอัปโหลดแยกทุก ~2 วินาที
เพื่อให้ dashboard ดูได้

## 4. Wrong PIN / lockout

ใส่ PIN ผิดสามครั้ง บอร์ดต้องเข้าสู่ lockout และ relay ต้องแสดงสถานะดังกล่าว
กด “ล้างล็อกเอาต์” เพื่อส่งคำสั่งกลับไปที่บอร์ด

## 5. Telemetry dashboard

ตรวจการ์ด “ตู้รับพัสดุ”, “การเชื่อมต่อ” และ “ประตูและกลอน” ว่าข้อมูลมาจาก
`POST /api/v1/devices/{id}/telemetry` (id ตาม `DEVICE_ID`/`BOX_ID` ใน `.env`)
และอัปเดตเมื่อ adapter polling

## 5.1 Cloud mirror

เปิด ThingSpeak channel แล้วแสดงแถว telemetry ล่าสุด (temperature, door, lock,
rssi, heap, uptime, pin_active, event) และ `GET /api/v1/healthz` ต้องมี
`cloud_configured: true`, `cloud_ok: true` — ยืนยันว่า raw data ออกจาก laptop
จริงและไม่มี PIN ในแถวนั้น

## 6. Fail closed

ทดสอบบอร์ดออฟไลน์, ack timeout, กล้องหรือ MediaPipe ใช้งานไม่ได้ และ no-face ทุกกรณีต้อง
ไม่ปลดล็อกตู้

## 7. Emergency open

ตั้ง `ALLOW_EMERGENCY_OPEN=true` เฉพาะตอนสาธิต กดปุ่มฉุกเฉิน ยืนยันเหตุผล
และตรวจ event/audit หลังทำงานเสร็จ จากนั้นปิดค่าเป็น `false`

## Acceptance checklist

- [ ] Node relay และ Next.js dashboard ทำงาน
- [ ] ESP32 เป็นเจ้าของ PIN
- [ ] Node state ไม่มี PIN/token
- [ ] Device authentication ใช้งานได้
- [ ] Telemetry แสดงใน dashboard
- [ ] Command TTL, ack และ dedupe ทำงาน
- [ ] Wrong PIN/lockout/expiry ทำงานบนบอร์ด
- [ ] ทุก failure fail closed
- [ ] Emergency action ปิดเป็นค่าเริ่มต้นและถูก audit
