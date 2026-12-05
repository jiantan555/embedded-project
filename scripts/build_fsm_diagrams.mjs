// Generates docs/fsm/*.dot + .svg and the printable docs/fsm-diagram.html.
// Run from the repository root: node scripts/build_fsm_diagrams.mjs
import { execFileSync } from "node:child_process";
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const ROOT = join(dirname(fileURLToPath(import.meta.url)), "..");
const OUT = join(ROOT, "docs", "fsm");
mkdirSync(OUT, { recursive: true });

const STYLE = String.raw`
  graph [rankdir=LR, bgcolor="white", fontname="Helvetica", fontsize=10, nodesep=0.32, ranksep=0.55, pad=0.15];
  node [shape=box, style="rounded,filled", fillcolor="#eef7f4", color="#2f7d6d", fontcolor="#0f172a", fontname="Helvetica", fontsize=11, penwidth=1.2, margin="0.15,0.09"];
  edge [color="#64748b", fontname="Helvetica", fontsize=9, fontcolor="#334155", arrowsize=0.65, penwidth=1.0];
  start [shape=circle, label="", width=0.16, style=filled, fillcolor="#0f172a", color="#0f172a"];
`;

const diagrams = [
  {
    name: "firmware-prod",
    title: "Headless firmware",
    lede: "The headless image: no keypad or LCD, relay on GPIO18. The relay is forced inactive before anything else, the sensor task starts before Wi-Fi, and the long-poll loop never stops the actuation cutoff. The theft alarm is a parallel region, not a mode.",
    note: "Fail-closed points: relay off at boot · actuation clamped 1000–8000 ms · the wheel keeps turning while Wi-Fi is down. The alarm can fire in any state, never drives the relay, and reports a tamper event.",
    sources: "firmware/src/main.cpp · protocol.cpp · sensors.cpp",
    dot: String.raw`digraph prod {${STYLE}
  start -> boot;
  boot [label="BOOT\nrelay inactive first"];
  sensors [label="SENSORS\nLDR + MPU6050\nalarm task starts"];
  wifi [label="WIFI\nSTA, 3 resets"];
  online [label="ONLINE LOOP\nlong-poll 20 s\n+ static web server"];
  dispatch [label="DISPATCH\nissue_pin\nverify_pin / unlock"];
  act [label="ACTUATE\nclamp 1000-8000 ms\nack real duration"];
  tel [label="TELEMETRY\n60 s / door / tamper"];
  offline [label="OFFLINE\nbackoff + radio reset\nprotocol.tick still runs"];
  boot -> sensors [label="safe boot"];
  sensors -> wifi;
  wifi -> online [label="connected"];
  wifi -> wifi [label="retry"];
  online -> dispatch [label="command"];
  dispatch -> act [label="unlock"];
  dispatch -> online [label="ack"];
  act -> online [label="window ends"];
  online -> tel [label="timer / change"];
  tel -> online;
  online -> offline [label="beacon loss"];
  offline -> online [label="link back"];
  offline -> wifi [label="reset"];
  subgraph cluster_alarm {
    label="parallel · theft alarm (full machine: 05)";
    fontsize=9; fontcolor="#475569"; style="rounded,dashed"; color="#94a3b8";
    a_dis [label="DISARMED"];
    a_arm [label="ARMED"];
    a_alarm [label="ALARM\nsiren + LEDs\nrelay NEVER", fillcolor="#fdecec", color="#c53030"];
    a_dis -> a_arm [label="10 s quiet"];
    a_arm -> a_alarm [label="tilt / shock / forced"];
    a_alarm -> a_dis [label="V"];
  }
  sensors -> a_dis [style=dashed, label="lid + IMU"];
  a_alarm -> tel [style=dashed, label="tamper event"];
}`,
  },
  {
    name: "firmware-testbench",
    title: "Demo image (default)",
    lede: "The ESP32-S3 demo image, and the default build. The menu never leaves the relay energised, and live mode is the only mode that can fire the lock from the relay.",
    note: "PIN entry verifies against NVS and asks the relay for a fresh face verdict first; test mode is the only place where a pulse can exceed the production clamp. A spent or expired PIN returns the menu to live after four seconds (any key cancels) so the next issue_pin lands; pressing S from live does not re-arm it.",
    sources: "firmware/src/testbench_main.cpp",
    dot: String.raw`digraph tb {${STYLE}
  start -> boot -> menu;
  boot [label="BOOT\nrelay OFF\nbanner + self-test"];
  menu [label="MENU\nserial + 5x4 keypad"];
  pin [label="PIN ENTRY\nmasked digits\nface verdict first"];
  live [label="LIVE\nlong-poll\nrelay CAN fire"];
  keypad [label="KEYPAD\nmonitor"];
  test [label="TESTS\n1 3 4 5-0 K P Q A B U\nC G T #"];
  menu -> pin [label="N"];
  menu -> live [label="*"];
  menu -> live [label="PIN spent/expired\n4 s, any key cancels", style=dashed];
  menu -> keypad [label="2"];
  menu -> test [label="other keys"];
  pin -> pin [label="digit"];
  pin -> menu [label="S / done"];
  live -> menu [label="S"];
  keypad -> menu [label="S"];
  test -> menu [label="done"];
}`,
  },
  {
    name: "pin-lifecycle",
    title: "PIN lifecycle",
    lede: "The board is the only PIN authority. A PIN exists as a salted PBKDF2 hash in NVS; the plaintext leaves the board exactly once, in the pin-notification request.",
    note: "Single use always; expiry needs a synced clock, lockout does not. Re-issue overwrites with a new salt, so an old PIN can never come back.",
    sources: "firmware/src/pin_store.cpp · docs/project-overview.html",
    dot: String.raw`digraph pin {${STYLE}
  start -> empty;
  empty [label="EMPTY\nno hash"];
  active [label="ACTIVE\nhash + salt in NVS", fillcolor="#fef7e6", color="#b7791f"];
  used [label="USED\nsingle use", fillcolor="#fdecec", color="#c53030"];
  locked [label="LOCKED OUT\n5 min", fillcolor="#fdecec", color="#c53030"];
  expired [label="EXPIRED\nclock only", fillcolor="#fdecec", color="#c53030"];
  empty -> active [label="issue_pin\nTTL 1-1440 min"];
  active -> active [label="re-issue\nnew salt"];
  active -> used [label="verify ok"];
  active -> locked [label="3 wrong"];
  locked -> active [label="5 min / clear"];
  active -> expired [label="t > expires"];
  active -> empty [label="revoke"];
  used -> empty [label="revoke"];
  expired -> empty [label="revoke"];
  locked -> empty [label="revoke"];
}`,
  },
  {
    name: "alarm",
    title: "Theft alarm",
    lede: "A parallel state machine in the sensor task, independent of the relay. It never energises the lock; it only makes noise and light, and reports a tamper event.",
    note: "The arm timer is the box's quiet period after the lid closes. A commanded unlock excuses the next lid opening for 30 s, so a normal delivery is not a tamper.",
    sources: "firmware/src/sensors.cpp · board_pins.h",
    dot: String.raw`digraph alarm {${STYLE}
  start -> disarmed;
  disarmed [label="DISARMED\nlid open / unlock"];
  arming [label="ARMING\nquiet timer"];
  armed [label="ARMED\nbaseline pose"];
  alarm [label="ALARM\nsiren + LEDs\nrelay NEVER", fillcolor="#fdecec", color="#c53030"];
  disarmed -> arming [label="lid closed"];
  arming -> armed [label="10 s quiet"];
  arming -> disarmed [label="lid opens"];
  armed -> disarmed [label="unlock\n(grace 30 s)"];
  armed -> alarm [label="tilt >15 deg 1.5 s\nor 2 shocks >0.8 g / 600 ms\nor lid forced"];
  alarm -> alarm [label="siren 60 s cap\nLED keeps flashing"];
  alarm -> disarmed [label="V (silence)"];
}`,
  },
  {
    name: "camera-page",
    title: "Camera page",
    lede: "The webcam stand-in for the box camera. Off by default; the board's pin_entry telemetry turns it on, the unlock telemetry turns it off. No PIN and no login ever touch it.",
    note: "The verdict is a heartbeat, not a session: 3 s while visible, expiry after 10 s, pagehide beacons false. A hidden or closed tab cannot leave a yes behind.",
    sources: "frontend/public/camera.js · server/index.mjs",
    dot: String.raw`digraph cam {${STYLE}
  start -> warm;
  warm [label="WARMING\npreload MediaPipe"];
  wait [label="WAIT PIN\ncamera off"];
  req [label="REQUESTING\ngetUserMedia"];
  run [label="RUNNING\ndetect + heartbeat", fillcolor="#e7f6ee", color="#2f855a"];
  err [label="ERROR\nHTTPS / denied", fillcolor="#fdecec", color="#c53030"];
  off [label="OFF\nafter unlock"];
  warm -> wait [label="model ready"];
  wait -> req [label="pin_entry"];
  req -> run [label="granted"];
  req -> err [label="denied"];
  err -> wait [label="next entry"];
  run -> run [label="3 s verdict\n2 s snapshot"];
  run -> off [label="unlock event"];
  off -> wait [label="next entry"];
}`,
  },
  {
    name: "command-queue",
    title: "Relay command queue",
    lede: "Every actuator command is a request with an expiry and a single owner. The queue holds it for at most 60 s, the board dedupes ids, and only an ack resolves the caller.",
    note: "A closed socket re-queues the command instead of losing it; an undelivered command is cancelled rather than fired late.",
    sources: "server/index.mjs · firmware/src/protocol.cpp",
    dot: String.raw`digraph cmd {${STYLE}
  done [shape=doublecircle, label="", width=0.16, style=filled, fillcolor="#0f172a", color="#0f172a"];
  start -> queued;
  queued [label="QUEUED\nttl 60 s"];
  delivered [label="DELIVERED\nlong-poll"];
  acked [label="ACKED"];
  timeout [label="TIMEOUT\n15 s"];
  expired [label="EXPIRED"];
  queued -> delivered [label="GET /commands?wait=20"];
  queued -> expired [label="60 s"];
  delivered -> acked [label="POST /ack"];
  delivered -> timeout [label="no ack"];
  delivered -> queued [label="socket closed\n(requeue)"];
  acked -> done;
  timeout -> done;
  expired -> done;
}`,
  },
  {
    name: "device-online",
    title: "Device presence",
    lede: "The relay's only liveness signal is the device heartbeat: every authenticated hit refreshes lastSeen, and a 60 s gap makes the box offline for every admin action.",
    note: "Offline is a refusal state, not a queue: issue, verify and unlock all return BOX_OFFLINE rather than acting later.",
    sources: "server/index.mjs · ONLINE_WINDOW_S",
    small: true,
    dot: String.raw`digraph online {${STYLE}
  start -> offline;
  online [label="ONLINE\nlastSeen <= 60 s", fillcolor="#e7f6ee", color="#2f855a"];
  offline [label="OFFLINE\nlastSeen > 60 s", fillcolor="#fdecec", color="#c53030"];
  online -> offline [label="60 s without a poll"];
  offline -> online [label="authenticated poll"];
}`,
  },
];

const pages = [];
for (const d of diagrams) {
  const dotPath = join(OUT, `${d.name}.dot`);
  writeFileSync(dotPath, `${d.dot}\n`);
  const svgPath = join(OUT, `${d.name}.svg`);
  execFileSync("dot", ["-Tsvg", dotPath, "-o", svgPath]);
  let svg = readFileSync(svgPath, "utf8");
  svg = svg.replace(/<\?xml[^>]*\?>/g, "").replace(/<!DOCTYPE[^>]*>/g, "").replace(/<!--[\s\S]*?-->/g, "").trim();
  pages.push({ ...d, svg });
}

const esc = (s) => s.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;");

const sections = pages
  .map((p, i) => {
    const no = String(i + 2).padStart(2, "0");
    const total = String(pages.length + 1).padStart(2, "0");
    return `<section class="s">
  <div class="top"><span class="sec">Finite state machines</span><span class="no">${no} / ${total}</span></div>
  <div class="body">
    <h2>${esc(p.title)}</h2>
    <p class="lede">${esc(p.lede)}</p>
    <div class="dgm${p.small ? " half" : ""}">${p.svg}</div>
    <p class="note"><b>What it guarantees.</b> ${esc(p.note)}</p>
  </div>
  <div class="foot"><span>Sources: <span class="mono">${esc(p.sources)}</span></span><span class="mono">docs/fsm/${p.name}.dot</span></div>
</section>`;
  })
  .join("\n");

const total = String(pages.length + 1).padStart(2, "0");
const html = `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>Smart Parcel Box — state machines</title>
<style>
  :root{--ink:#0f172a;--muted:#475569;--faint:#94a3b8;--teal:#0f766e;--teal-soft:#eef7f4;--line:#dbe2ea;--paper:#fff;--mono:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace}
  *{box-sizing:border-box}
  @page{size:A4 landscape;margin:0}
  html,body{margin:0;background:#eef1f5;color:var(--ink);font-family:system-ui,-apple-system,"Segoe UI",sans-serif;-webkit-print-color-adjust:exact;print-color-adjust:exact}
  .s{position:relative;width:297mm;height:210mm;overflow:hidden;background:var(--paper);padding:12mm 14mm 11mm;display:flex;flex-direction:column;box-shadow:0 2px 10px #0f172a24;margin:0 auto 8mm}
  @media print{.s{box-shadow:none;margin:0;page-break-after:always;break-after:page}}
  .s:last-child{page-break-after:auto;break-after:auto}
  .top{display:flex;justify-content:space-between;align-items:baseline;border-bottom:1px solid var(--line);padding-bottom:2.2mm;margin-bottom:5mm;flex:0 0 auto}
  .top .sec{font-size:8pt;letter-spacing:.16em;text-transform:uppercase;color:var(--faint);font-weight:600}
  .top .no{font-family:var(--mono);font-size:8.5pt;color:var(--faint)}
  .body{flex:1 1 auto;display:flex;flex-direction:column;min-height:0}
  h1{font-size:34pt;line-height:1.05;margin:0 0 4mm;letter-spacing:-.02em}
  h2{font-size:21pt;line-height:1.15;margin:0 0 2.5mm;letter-spacing:-.012em}
  .lede{font-size:12pt;color:var(--muted);line-height:1.4;max-width:245mm;margin:0 0 3mm}
  .note{font-size:9.2pt;color:var(--muted);line-height:1.45;margin:3mm 0 0}
  .note b{color:var(--ink)}
  .dgm{flex:1 1 auto;min-height:0;display:flex;align-items:center;justify-content:center;padding:2mm 0}
  .dgm svg{width:100%;height:auto;max-height:132mm}
  .dgm.half svg{max-height:64mm}
  .foot{flex:0 0 auto;display:flex;justify-content:space-between;gap:6mm;border-top:1px solid var(--line);padding-top:2mm;margin-top:4mm;font-size:7.5pt;color:var(--faint)}
  .mono{font-family:var(--mono);font-size:.94em}
  table{border-collapse:collapse;width:100%;font-size:10pt}
  th,td{text-align:left;padding:2mm 3mm;border-bottom:1px solid var(--line)}
  th{font-size:8pt;letter-spacing:.1em;text-transform:uppercase;color:var(--faint)}
  .k{font-family:var(--mono);font-size:9pt;color:var(--teal)}
  .legend{display:flex;gap:8mm;align-items:center;margin:5mm 0;font-size:9.5pt;color:var(--muted)}
  .key{display:inline-flex;align-items:center;gap:2mm}
  .sw{width:26mm;height:9mm;border-radius:2mm;border:1.2px solid #2f7d6d;background:#eef7f4;display:inline-block}
  .sw.warn{border-color:#b7791f;background:#fef7e6}
  .sw.bad{border-color:#c53030;background:#fdecec}
  .dotm{width:8mm;height:8mm;border-radius:50%;background:#0f172a;display:inline-block}
  .arrow{font-family:var(--mono);color:var(--faint)}
</style>
</head>
<body>
<section class="s">
  <div class="top"><span class="sec">Smart Parcel Box · system walkthrough</span><span class="no">01 / ${total}</span></div>
  <div class="body">
    <p class="eyebrow" style="font-size:8pt;letter-spacing:.18em;text-transform:uppercase;color:var(--teal);font-weight:650;margin:0 0 3mm">Finite state machines</p>
    <h1>What can be true,<br>and what moves it</h1>
    <p class="lede">Seven machines run the box: two firmware images, the PIN store, the theft alarm, the
      command queue, device presence, and the camera page. Each one is small on its own; the
      guarantees come from where they meet.</p>

    <div class="legend">
      <span class="key"><span class="sw"></span> stable state</span>
      <span class="key"><span class="sw warn"></span> active / armed</span>
      <span class="key"><span class="sw bad"></span> refusal / alarm</span>
      <span class="key"><span class="dotm"></span> start</span>
      <span class="key"><span class="arrow">→</span> transition + trigger</span>
    </div>

    <table style="margin-top:2mm">
      <thead><tr><th style="width:34%">Machine</th><th style="width:20%">Owned by</th><th>Hard rule it enforces</th></tr></thead>
      <tbody>
        <tr><td class="k">firmware-prod</td><td>ESP32</td><td>Relay inactive before anything else; actuation clamped; polling never blinds the alarm.</td></tr>
        <tr><td class="k">firmware-testbench</td><td>ESP32-S3 demo</td><td>Only live mode can fire the lock from the relay; the menu always leaves it off.</td></tr>
        <tr><td class="k">pin-lifecycle</td><td>ESP32 NVS</td><td>One salted hash, single use, board-side lockout; the relay stores nothing.</td></tr>
        <tr><td class="k">alarm</td><td>sensor task</td><td>Arm only after 10 s quiet; an unlock excuses the lid; the siren never drives the relay.</td></tr>
        <tr><td class="k">camera-page</td><td>browser</td><td>Off until a PIN entry; verdict expires in 10 s; a closed tab cannot leave a yes.</td></tr>
        <tr><td class="k">command-queue</td><td>Node relay</td><td>Every command has an id, a TTL and an ack; nothing is assumed done.</td></tr>
        <tr><td class="k">device-online</td><td>Node relay</td><td>60 s without a heartbeat means offline, and offline means refuse.</td></tr>
      </tbody>
    </table>

    <p class="note" style="margin-top:auto">Generated from <span class="mono">docs/fsm/*.dot</span> by
      <span class="mono">node scripts/build_fsm_diagrams.mjs</span>. Edit the .dot sources, not the SVGs.</p>
  </div>
  <div class="foot"><span>Sources: <span class="mono">firmware/ · server/ · frontend/</span></span><span class="mono">docs/fsm-diagram.html</span></div>
</section>
${sections}
</body>
</html>
`;

writeFileSync(join(ROOT, "docs", "fsm-diagram.html"), html);
console.log(`wrote ${pages.length} diagrams -> docs/fsm/*.dot + .svg, docs/fsm-diagram.html (${pages.length + 1} pages)`);
