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
        <div id="face-state" className="face-state">กำลังเตรียมตัวตรวจจับใบหน้า…</div>
        <div id="status" className="status" role="status" aria-live="polite">กำลังเริ่มกล้อง…</div>
      </section>
    </main>
  );
}
