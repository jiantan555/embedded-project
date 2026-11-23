import { FaceDetector, FilesetResolver } from "https://cdn.jsdelivr.net/npm/@mediapipe/tasks-vision@0.10.22-rc.20250304/vision_bundle.mjs";

const state = { stream: null, detector: null, lastVideoTime: -1, lastSent: null, lastUpload: 0, uploading: false };
const video = document.querySelector("#preview");
const overlay = document.querySelector("#face-overlay");
const faceState = document.querySelector("#face-state");
const status = document.querySelector("#status");
const relayBase = new URLSearchParams(window.location.search).get("relay_api") || "/relay-api";

function setStatus(message) { status.textContent = message; }
function setFaceState(message, kind = "") { faceState.textContent = message; faceState.className = `face-state ${kind}`; }
async function sendFaceResult(facePresent) {
  if (state.lastSent === facePresent) return;
  state.lastSent = facePresent;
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
function drawFaces(detections) {
  const ctx = overlay.getContext("2d");
  overlay.width = video.videoWidth || 640; overlay.height = video.videoHeight || 480;
  ctx.clearRect(0, 0, overlay.width, overlay.height); ctx.lineWidth = Math.max(4, overlay.width / 160); ctx.strokeStyle = "#61f2c0";
  for (const detection of detections) { const box = detection.boundingBox; if (box) ctx.strokeRect(box.originX, box.originY, box.width, box.height); }
}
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
    setFaceState("เปิดกล้องหรือตัวตรวจจับไม่ได้", "bad");
    setStatus(error.message === "HTTPS_REQUIRED" ? "กล้องต้องเปิดผ่าน HTTPS หรือ localhost" : "ไม่สามารถเริ่มกล้องได้"); await sendFaceResult(false);
  }
}
function scan() {
  if (!state.detector || video.readyState < 2) return requestAnimationFrame(scan);
  if (video.currentTime !== state.lastVideoTime) { state.lastVideoTime = video.currentTime; const result = state.detector.detectForVideo(video, performance.now()); const present = result.detections.length > 0; drawFaces(result.detections); setFaceState(present ? "พบใบหน้า" : "ไม่พบใบหน้า", present ? "ready" : "bad"); sendFaceResult(present); if (Date.now() - state.lastUpload >= 2000) { state.lastUpload = Date.now(); uploadFrame(); } }
  requestAnimationFrame(scan);
}
window.addEventListener("pagehide", () => state.stream?.getTracks().forEach((track) => track.stop()));
start();
