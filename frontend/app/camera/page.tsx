"use client";

import { useEffect } from "react";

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
        <div id="face-state" className="face-state">กล้องปิด</div>
        <div id="status" className="status" role="status" aria-live="polite">รอ PIN ที่แป้นของตู้</div>
      </section>
      <section id="gate" className="gate" aria-label="สถานะกล้อง">
        <h1>กล้องยืนยันใบหน้า</h1>
        <p className="gate-hint">กล้องจะเปิดเมื่อเริ่มกรอก PIN ที่แป้นของตู้<br />และปิดเองเมื่อปลดล็อกสำเร็จ</p>
        <p id="gate-error" className="gate-error" role="alert"></p>
      </section>
    </main>
  );
}
