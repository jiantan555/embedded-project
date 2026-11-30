"use client";

import { useEffect } from "react";

const KEYS = ["1", "2", "3", "4", "5", "6", "7", "8", "9", "del", "0", "ok"];

export default function CameraPage() {
  useEffect(() => {
    const script = document.createElement("script");
    script.src = "/camera.js";
    script.type = "module";
    script.async = true;
    document.body.appendChild(script);
    return () => script.remove();
  }, []);

  return (
    <main className="camera-app">
      <link rel="stylesheet" href="/camera.css" />
      <section className="preview-card" aria-label="กล้องตรวจจับใบหน้า">
        <video id="preview" autoPlay playsInline muted />
        <canvas id="face-overlay" aria-hidden="true" />
        <div id="face-state" className="face-state">กำลังเตรียมตัวตรวจจับใบหน้า…</div>
      </section>
      <section className="pin-card" aria-label="กรอก PIN">
        <div id="status" className="status" role="status" aria-live="polite">กำลังเริ่มกล้อง…</div>
        <div id="pin-display" className="pin-display" aria-live="polite">○○○○○○</div>
        <div id="keypad" className="keypad">
          {KEYS.map((key) => (
            <button
              key={key}
              type="button"
              data-key={key}
              aria-label={key === "del" ? "ลบหลักสุดท้าย" : key === "ok" ? "ยืนยัน PIN" : key}
            >
              {key === "del" ? "⌫" : key === "ok" ? "✓" : key}
            </button>
          ))}
        </div>
      </section>
    </main>
  );
}
