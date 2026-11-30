import { FaceDetector, FilesetResolver } from "https://cdn.jsdelivr.net/npm/@mediapipe/tasks-vision@0.10.22-rc.20250304/vision_bundle.mjs";

const PIN_LENGTH = 6;
const state = { stream: null, detector: null, lastVideoTime: -1, lastSent: null, lastSentAt: 0, lastUpload: 0, uploading: false, pin: "", facePresent: false, submitting: false };
const video = document.querySelector("#preview");
const overlay = document.querySelector("#face-overlay");
const faceState = document.querySelector("#face-state");
const status = document.querySelector("#status");
const pinDisplay = document.querySelector("#pin-display");
const keypad = document.querySelector("#keypad");
const relayBase = new URLSearchParams(window.location.search).get("relay_api") || "/relay-api";

const REASONS = {
  PIN_INVALID: "PIN ไม่ถูกต้องหรือหมดอายุ",
  LOCKED_OUT: "ใส่ PIN ผิดหลายครั้ง ระบบล็อกเอาต์ชั่วคราว",
  NO_FACE: "ไม่พบใบหน้า — ตู้ไม่เปิด",
  BOX_OFFLINE: "ตู้ออฟไลน์อยู่ ลองใหม่อีกครั้ง",
  ACK_TIMEOUT: "ตู้ไม่ตอบกลับ สถานะไม่แน่ชัด — อย่าถือว่าเปิดแล้ว",
  UNLOCK_FAILED: "คำสั่งปลดล็อกล้มเหลว",
  BAD_REQUEST: "คำขอไม่ถูกต้อง ลองสแกนใหม่",
};

function setStatus(message, kind = "") { status.textContent = message; status.className = `status ${kind}`.trim(); }
function setFaceState(message, kind = "") { faceState.textContent = message; faceState.className = `face-state ${kind}`.trim(); }
function renderPin() { pinDisplay.textContent = "●".repeat(state.pin.length).padEnd(PIN_LENGTH, "○"); }

async function sendFaceResult(facePresent, force = false) {
  const now = Date.now();
  // The relay only honours a fresh verdict, so keep heartbeating while the
  // state is unchanged; 3 s sits well inside the 10 s window.
  if (!force && state.lastSent === facePresent && now - state.lastSentAt < 3000) return;
  state.lastSent = facePresent;
  state.lastSentAt = now;
  try {
    await fetch(`${relayBase.replace(/\/$/, "")}/v1/face-result`, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ face_present: facePresent }) });
  } catch { setStatus("ส่งผลไป Backend ไม่สำเร็จ"); }
}

async function uploadFrame() {
  if (state.uploading || !video.videoWidth || !video.videoHeight) return;
  state.uploading = true;
  const canvas = document.createElement("canvas");
  canvas.width = Math.min(video.videoWidth, 640);
  canvas.height = Math.round(canvas.width * video.videoHeight / video.videoWidth);
  canvas.getContext("2d").drawImage(video, 0, 0, canvas.width, canvas.height);
  try {
    const blob = await new Promise((resolve) => canvas.toBlob(resolve, "image/jpeg", 0.72));
    if (blob) await fetch(`${relayBase.replace(/\/$/, "")}/v1/camera/frame`, { method: "POST", headers: { "Content-Type": "image/jpeg" }, body: blob });
  } catch { /* Snapshot upload is best effort; face checking remains fail closed. */ }
  state.uploading = false;
}

function stopCamera() {
  if (state.stream) { state.stream.getTracks().forEach((track) => track.stop()); state.stream = null; video.srcObject = null; }
  state.facePresent = false;
}

function drawFaces(detections) {
  const ctx = overlay.getContext("2d");
  overlay.width = video.videoWidth || 640; overlay.height = video.videoHeight || 480;
  ctx.clearRect(0, 0, overlay.width, overlay.height); ctx.lineWidth = Math.max(4, overlay.width / 160); ctx.strokeStyle = "#61f2c0";
  for (const detection of detections) { const box = detection.boundingBox; if (box) ctx.strokeRect(box.originX, box.originY, box.width, box.height); }
}

async function submitPin() {
  if (state.submitting) return;
  if (state.pin.length !== PIN_LENGTH) { setStatus("กรอก PIN ให้ครบ 6 หลัก", "warn"); return; }
  if (!state.detector) { setStatus("ตัวตรวจจับใบหน้ายังไม่พร้อม — ตู้ไม่เปิด", "bad"); return; }
  if (!state.facePresent) { setStatus("ไม่พบใบหน้า — ตู้ไม่เปิด", "bad"); return; }
  state.submitting = true;
  const pin = state.pin;
  state.pin = ""; renderPin();
  setStatus("กำลังตรวจสอบ PIN และใบหน้า…");
  try {
    const response = await fetch(`${relayBase.replace(/\/$/, "")}/v1/unlock-request`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ pin, face_present: true }),
    });
    const body = await response.json().catch(() => null);
    if (body && body.success && body.box_acked) {
      setStatus("เปิดตู้สำเร็จ", "ok");
      setFaceState("เปิดตู้แล้ว", "ready");
      stopCamera();
    } else {
      const reason = body && body.reason ? body.reason : "BAD_REQUEST";
      setStatus(REASONS[reason] || "เปิดไม่สำเร็จ ลองใหม่", "bad");
    }
  } catch {
    setStatus("เชื่อมต่อ relay ไม่ได้", "bad");
  } finally {
    state.submitting = false;
  }
}

function pressKey(key) {
  if (state.submitting) return;
  if (/^\d$/.test(key)) {
    if (state.pin.length < PIN_LENGTH) { state.pin += key; renderPin(); }
    return;
  }
  if (key === "del") { state.pin = state.pin.slice(0, -1); renderPin(); return; }
  if (key === "ok") submitPin();
}

keypad.addEventListener("click", (event) => {
  const button = event.target.closest("button[data-key]");
  if (button) pressKey(button.dataset.key);
});

async function start() {
  try {
    if (!window.isSecureContext) throw new Error("HTTPS_REQUIRED");
    if (!navigator.mediaDevices?.getUserMedia) throw new Error("CAMERA_UNAVAILABLE");
    state.stream = await navigator.mediaDevices.getUserMedia({ audio: false, video: { facingMode: "user", width: { ideal: 640 }, height: { ideal: 480 } } });
    video.srcObject = state.stream; await video.play();
    const vision = await FilesetResolver.forVisionTasks("https://cdn.jsdelivr.net/npm/@mediapipe/tasks-vision@0.10.22-rc.20250304/wasm");
    state.detector = await FaceDetector.createFromOptions(vision, { baseOptions: { modelAssetPath: "https://storage.googleapis.com/mediapipe-models/face_detector/blaze_face_short_range/float16/1/blaze_face_short_range.tflite", delegate: "GPU" }, runningMode: "VIDEO", minDetectionConfidence: 0.6 });
    setStatus("กำลังตรวจจับใบหน้าแบบเรียลไทม์"); requestAnimationFrame(scan);
  } catch (error) {
    state.facePresent = false;
    setFaceState("เปิดกล้องหรือตัวตรวจจับไม่ได้", "bad");
    setStatus(error.message === "HTTPS_REQUIRED" ? "กล้องต้องเปิดผ่าน HTTPS หรือ localhost" : "ไม่สามารถเริ่มกล้องได้", "bad");
    await sendFaceResult(false);
  }
}

function scan() {
  if (!state.detector || video.readyState < 2) return requestAnimationFrame(scan);
  if (video.currentTime !== state.lastVideoTime) {
    state.lastVideoTime = video.currentTime;
    const result = state.detector.detectForVideo(video, performance.now());
    const present = result.detections.length > 0;
    state.facePresent = present;
    drawFaces(result.detections);
    setFaceState(present ? "พบใบหน้า" : "ไม่พบใบหน้า", present ? "ready" : "bad");
    sendFaceResult(present);
    if (Date.now() - state.lastUpload >= 2000) { state.lastUpload = Date.now(); uploadFrame(); }
  }
  requestAnimationFrame(scan);
}

window.addEventListener("pagehide", () => {
  state.stream?.getTracks().forEach((track) => track.stop());
  // Fail closed the moment the page goes away: the board must not unlock on a
  // verdict left behind by a closed tab.
  try {
    navigator.sendBeacon(`${relayBase.replace(/\/$/, "")}/v1/face-result`, new Blob([JSON.stringify({ face_present: false })], { type: "application/json" }));
  } catch { /* best effort */ }
});
renderPin();
start();
