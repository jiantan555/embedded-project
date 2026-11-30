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

1. เปิดหน้า `/camera` บนโทรศัพท์ (ต้องเป็น HTTPS หรือ localhost)
2. MediaPipe ตรวจใบหน้าในเบราว์เซอร์ แล้วใส่ PIN บนแป้นของหน้านั้น
3. หน้าเว็บส่ง `{ pin, face_present }` แบบ JSON ไปที่ relay — ไม่ได้อัปโหลดภาพไปกับคำขอ
   (ภาพ snapshot ยังอัปโหลดแยกทุก ~2 วินาทีเพื่อให้ dashboard ดูได้)
4. relay ขอ `verify_pin` จากบอร์ด
5. ส่ง `unlock` (2000 ms) และรอ ack
6. dashboard/event แสดงผลสำเร็จหลังบอร์ดตอบกลับเท่านั้น

## 4. Wrong PIN / lockout

ใส่ PIN ผิดสามครั้ง บอร์ดต้องเข้าสู่ lockout และ relay ต้องแสดงสถานะดังกล่าว
กด “ล้างล็อกเอาต์” เพื่อส่งคำสั่งกลับไปที่บอร์ด

## 5. Telemetry dashboard

ตรวจการ์ด “ตู้รับพัสดุ”, “การเชื่อมต่อ” และ “ประตูและกลอน” ว่าข้อมูลมาจาก
`POST /api/v1/devices/device01/telemetry` และอัปเดตเมื่อ adapter polling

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
