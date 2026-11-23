(() => {
  "use strict";

  const PIN_LENGTH = 6;
  const state = {
    pin: "",
    busy: false,
    stream: null,
    cameraReady: false,
  };

  const video = document.getElementById("preview");
  const canvas = document.getElementById("capture");
  const pinDisplay = document.getElementById("pin-display");
  const statusEl = document.getElementById("status");
  const cameraMessage = document.getElementById("camera-message");
  const cameraText = document.getElementById("camera-text");
  const cameraRetry = document.getElementById("camera-retry");
  const keypad = document.getElementById("keypad");
  const keyButtons = Array.from(keypad.querySelectorAll("button"));

  const REASONS = {
    INVALID_PIN: "Wrong or expired PIN. Check the message from the owner.",
    LOCKED_OUT: "Too many attempts. Wait for the cooldown, then try again.",
    NO_FACE: "No face detected. Look straight at the camera and try again.",
    VISION_UNAVAILABLE: "Face check is unavailable. The box stays locked for safety.",
    BOX_OFFLINE: "The box is offline right now. Try again in a moment.",
    BAD_REQUEST: "Camera or PIN problem. Retry the scan.",
  };

  function renderPin() {
    pinDisplay.textContent = "●".repeat(state.pin.length).padEnd(PIN_LENGTH, "○");
  }

  function setStatus(text, kind = "") {
    statusEl.textContent = text;
    statusEl.className = "status" + (kind ? " " + kind : "");
  }

  function setBusy(busy) {
    state.busy = busy;
    keyButtons.forEach((button) => {
      button.disabled = busy;
    });
  }

  function showCameraMessage(text) {
    cameraText.textContent = text;
    cameraMessage.hidden = false;
  }

  function hideCameraMessage() {
    cameraMessage.hidden = true;
  }

  async function startCamera() {
    if (!window.isSecureContext) {
      showCameraMessage("Camera needs HTTPS. Open the tunnel URL, not the board's LAN address.");
      setStatus("Open this page through the HTTPS tunnel to use the camera.", "warn");
      return;
    }
    if (state.stream) {
      state.cameraReady = true;
      hideCameraMessage();
      return;
    }
    if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
      showCameraMessage("Camera needs a secure HTTPS page in this browser.");
      setStatus("Camera unavailable — the box will stay locked.", "warn");
      return;
    }
    showCameraMessage("Starting camera…");
    try {
      const stream = await navigator.mediaDevices.getUserMedia({
        audio: false,
        video: {
          facingMode: "user",
          width: { ideal: 640 },
          height: { ideal: 480 },
        },
      });
      state.stream = stream;
      video.srcObject = stream;
      await video.play().catch(() => {});
      state.cameraReady = true;
      hideCameraMessage();
    } catch (error) {
      state.cameraReady = false;
      const name = error && error.name ? error.name : "CameraError";
      if (name === "NotAllowedError") {
        showCameraMessage("Camera permission was denied. Allow camera access, then retry.");
      } else if (name === "NotFoundError") {
        showCameraMessage("No camera found on this device.");
      } else {
        showCameraMessage("Camera could not start (" + name + "). Retry or use another device.");
      }
    }
  }

  function stopCamera() {
    if (state.stream) {
      state.stream.getTracks().forEach((track) => track.stop());
      state.stream = null;
      video.srcObject = null;
    }
    state.cameraReady = false;
  }

  function drawPlaceholder() {
    const ctx = canvas.getContext("2d");
    canvas.width = 640;
    canvas.height = 480;
    ctx.fillStyle = "#050a12";
    ctx.fillRect(0, 0, canvas.width, canvas.height);
    ctx.fillStyle = "#93a4c0";
    ctx.font = "20px system-ui, sans-serif";
    ctx.textAlign = "center";
    ctx.fillText("Camera unavailable", 320, 230);
    ctx.font = "14px system-ui, sans-serif";
    ctx.fillText("The relay will fail closed unless face check is overridden.", 320, 260);
  }

  function captureFrame() {
    return new Promise((resolve) => {
      if (video.readyState >= 2 && video.videoWidth > 0 && video.videoHeight > 0) {
        canvas.width = video.videoWidth;
        canvas.height = video.videoHeight;
        const ctx = canvas.getContext("2d");
        ctx.drawImage(video, 0, 0, canvas.width, canvas.height);
      } else {
        drawPlaceholder();
      }
      canvas.toBlob(
        (blob) => resolve(blob),
        "image/jpeg",
        0.85
      );
    });
  }

  async function submit() {
    if (state.busy) return;
    if (state.pin.length !== PIN_LENGTH) {
      setStatus("Enter all 6 digits.", "warn");
      return;
    }
    if (!state.stream) {
      await startCamera();
    }
    setBusy(true);
    setStatus("Checking PIN and face…");
    try {
      const blob = await captureFrame();
      if (!blob) {
        setStatus("Could not capture a frame. Try again.", "bad");
        return;
      }
      const form = new FormData();
      form.append("pin", state.pin);
      form.append("image", blob, "frame.jpg");

      const relayBase = new URLSearchParams(window.location.search).get("relay_api") || "";
      const response = await fetch(`${relayBase.replace(/\/$/, "")}/api/v1/unlock-request`, { method: "POST", body: form });
      let body = null;
      try {
        body = await response.json();
      } catch (_) {
        body = null;
      }

      if (body && body.success && body.box_acked) {
        setStatus("Unlocked — you can open the box.", "ok");
        stopCamera();
      } else {
        const reason = body && body.reason ? body.reason : "BAD_REQUEST";
        setStatus(REASONS[reason] || "Request failed. Try again.", "bad");
      }
    } catch (_) {
      setStatus("Network error. Check the connection and try again.", "bad");
    } finally {
      state.pin = "";
      renderPin();
      setBusy(false);
    }
  }

  function handleKey(key) {
    if (state.busy) return;
    if (key === "clear") {
      state.pin = "";
      renderPin();
      setStatus("Enter your delivery PIN");
      if (!state.stream) startCamera();
      return;
    }
    if (key === "ok") {
      submit();
      return;
    }
    if (!/^\d$/.test(key)) return;
    if (state.pin.length >= PIN_LENGTH) return;
    state.pin += key;
    renderPin();
    if (state.pin.length === PIN_LENGTH) {
      setStatus("Ready — tap OK to scan.");
    }
    if (!state.stream) startCamera();
  }

  keypad.addEventListener("click", (event) => {
    const button = event.target.closest("button[data-key]");
    if (!button) return;
    handleKey(button.dataset.key);
  });

  document.addEventListener("keydown", (event) => {
    if (state.busy) return;
    if (/^\d$/.test(event.key)) {
      handleKey(event.key);
    } else if (event.key === "Backspace") {
      event.preventDefault();
      state.pin = state.pin.slice(0, -1);
      renderPin();
    } else if (event.key === "Enter") {
      event.preventDefault();
      submit();
    } else if (event.key === "Escape") {
      state.pin = "";
      renderPin();
    }
  });

  cameraRetry.addEventListener("click", () => startCamera());
  window.addEventListener("pagehide", stopCamera);
  document.addEventListener("visibilitychange", () => {
    if (document.visibilityState === "visible" && !state.stream) {
      startCamera();
    }
  });

  renderPin();
  startCamera();
})();
