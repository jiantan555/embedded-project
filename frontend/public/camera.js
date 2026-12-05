import { FaceDetector, FilesetResolver } from "https://cdn.jsdelivr.net/npm/@mediapipe/tasks-vision@0.10.22-rc.20250304/vision_bundle.mjs";

// The camera page is a stand-in for the camera that will live on the box.
// It has no login and no buttons: the board tells the relay when a PIN entry
// starts, the relay exposes that timestamp, and this page turns the stream on.
// When the board reports the physical unlock, the page turns the stream off
// again. The PIN itself never passes through here.
const state = {
  stream: null, detector: null, lastVideoTime: -1, lastSent: null, lastSentAt: 0,
  lastUpload: 0, uploading: false, facePresent: false, running: false,
  raf: 0, pinBaseline: null, unlockBaseline: null,
};
const video = document.querySelector("#preview");
const overlay = document.querySelector("#face-overlay");
const faceState = document.querySelector("#face-state");
const status = document.querySelector("#status");
const gate = document.querySelector("#gate");
const gateError = document.querySelector("#gate-error");
const relayBase = (new URLSearchParams(window.location.search).get("relay_api") || "/relay-api").replace(/\/$/, "");

function setStatus(message, kind = "") { status.textContent = message; status.className = `status ${kind}`.trim(); }
function setFaceState(message, kind = "") { faceState.textContent = message; faceState.className = `face-state ${kind}`.trim(); }

async function sendFaceResult(facePresent, force = false) {
  const now = Date.now();
  // The relay only honours a fresh verdict, so keep heartbeating while the
  // state is unchanged; 3 s sits well inside the 10 s window.
  if (!force && state.lastSent === facePresent && now - state.lastSentAt < 3000) return;
  state.lastSent = facePresent;
  state.lastSentAt = now;
  try {
    await fetch(`${relayBase}/v1/face-result`, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ face_present: facePresent }) });
  } catch { /* best effort */ }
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
    if (blob) await fetch(`${relayBase}/v1/camera/frame`, { method: "POST", headers: { "Content-Type": "image/jpeg" }, body: blob });
  } catch { /* Snapshot upload is best effort; face checking remains fail closed. */ }
  state.uploading = false;
}

function drawFaces(detections) {
  const ctx = overlay.getContext("2d");
  overlay.width = video.videoWidth || 640; overlay.height = video.videoHeight || 480;
  ctx.clearRect(0, 0, overlay.width, overlay.height); ctx.lineWidth = Math.max(4, overlay.width / 160); ctx.strokeStyle = "#61f2c0";
  for (const detection of detections) { const box = detection.boundingBox; if (box) ctx.strokeRect(box.originX, box.originY, box.width, box.height); }
}

let detectorPromise = null;
function getDetector() {
  if (!detectorPromise) {
    detectorPromise = (async () => {
      const vision = await FilesetResolver.forVisionTasks("https://cdn.jsdelivr.net/npm/@mediapipe/tasks-vision@0.10.22-rc.20250304/wasm");
      return FaceDetector.createFromOptions(vision, { baseOptions: { modelAssetPath: "https://storage.googleapis.com/mediapipe-models/face_detector/blaze_face_short_range/float16/1/blaze_face_short_range.tflite", delegate: "GPU" }, runningMode: "VIDEO", minDetectionConfidence: 0.6 });
    })();
  }
  return detectorPromise;
}

function stopCamera(message) {
  state.running = false;
  cancelAnimationFrame(state.raf);
  state.stream?.getTracks().forEach((track) => track.stop());
  state.stream = null;
  video.srcObject = null;
  state.facePresent = false;
  state.lastSent = false;
  state.lastSentAt = Date.now();
  // Fail closed: the board must not keep a "face present" after the stream dies.
  try {
    navigator.sendBeacon(`${relayBase}/v1/face-result`, new Blob([JSON.stringify({ face_present: false })], { type: "application/json" }));
  } catch { /* best effort */ }
  setFaceState("กล้องปิด", "");
  if (message) setStatus(message, "");
}

function showPanel(message = "") {
  gate.hidden = false;
  gateError.textContent = message;
}

function hidePanel() { gate.hidden = true; gateError.textContent = ""; }

async function pollState() {
  try {
    const response = await fetch(`${relayBase}/v1/camera/state`, { cache: "no-store" });
    if (!response.ok) return;
    const body = await response.json();
    const pinAt = Number(body?.pin_entry_at) || 0;
    const unlockAt = Number(body?.unlocked_at) || 0;
    if (state.pinBaseline === null) {
      state.pinBaseline = pinAt;
      state.unlockBaseline = unlockAt;
      // A late page load during an entry still gets the camera up.
      if (pinAt > 0 && pinAt > unlockAt) start();
      return;
    }
    if (unlockAt > state.unlockBaseline) {
      state.unlockBaseline = unlockAt;
      state.pinBaseline = pinAt;
      stopCamera("เปิดตู้แล้ว · กล้องปิด");
      showPanel("ปลดล็อกแล้ว — กล้องปิด รอ PIN ครั้งต่อไป");
      setStatus("เปิดตู้แล้ว · กล้องปิด", "ok");
      return;
    }
    if (pinAt > state.pinBaseline && !state.running) {
      state.pinBaseline = pinAt;
      showPanel("");
      start();
    }
  } catch { /* the next poll retries */ }
}

async function start() {
  if (state.running) return;
  try {
    if (!window.isSecureContext) throw new Error("HTTPS_REQUIRED");
    if (!navigator.mediaDevices?.getUserMedia) throw new Error("CAMERA_UNAVAILABLE");
    state.detector = state.detector || await getDetector();
    state.stream = await navigator.mediaDevices.getUserMedia({ audio: false, video: { facingMode: "user", width: { ideal: 640 }, height: { ideal: 480 } } });
    video.srcObject = state.stream; await video.play();
    hidePanel();
    state.running = true;
    state.lastVideoTime = -1;
    setStatus("สแกนใบหน้าให้ค้างไว้ แล้วพิมพ์ PIN ที่แป้นของตู้");
    requestAnimationFrame(scan);
  } catch (error) {
    stopCamera();
    gate.hidden = false;
    gateError.textContent = error.message === "HTTPS_REQUIRED" ? "กล้องต้องเปิดผ่าน HTTPS หรือ localhost" : "ไม่สามารถเริ่มกล้องได้";
    setFaceState("เปิดกล้องไม่ได้", "bad");
    setStatus("กล้องไม่ทำงาน", "bad");
  }
}

function scan() {
  if (!state.running) return;
  if (!state.detector || video.readyState < 2) { state.raf = requestAnimationFrame(scan); return; }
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
  state.raf = requestAnimationFrame(scan);
}

window.addEventListener("pagehide", () => {
  state.stream?.getTracks().forEach((track) => track.stop());
  try {
    navigator.sendBeacon(`${relayBase}/v1/face-result`, new Blob([JSON.stringify({ face_present: false })], { type: "application/json" }));
  } catch { /* best effort */ }
});

// Warm the detector so the stream can start quickly when the PIN entry begins.
getDetector().catch(() => { detectorPromise = null; });
showPanel("");
pollState();
setInterval(pollState, 1000);
