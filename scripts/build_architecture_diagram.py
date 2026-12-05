#!/usr/bin/env python3
"""Render the system architecture diagram used in docs/report.md.

Writes docs/architecture.dot and docs/architecture.png (200 dpi). Re-run after
changing the topology. Requires graphviz (`dot`).
"""

from __future__ import annotations

import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DOT = ROOT / "docs" / "architecture.dot"
PNG = ROOT / "docs" / "architecture.png"

DOT_SOURCE = r"""
digraph architecture {
  rankdir=TB;
  graph [fontname="Sarabun", bgcolor="white", pad="0.18", nodesep="0.38", ranksep="0.42", splines=true];
  node  [fontname="Sarabun", fontsize=11, shape=box, style="rounded,filled",
         fillcolor="#f6faf9", color="#0f766e", penwidth=1.2, margin="0.14,0.09"];
  edge  [fontname="Sarabun", fontsize=9, color="#4b6b66", arrowsize=0.7];

  sensor [label="Sensor node (planned)\nESP32 · DHT22 · PIR"];
  gw     [label="Gateway · ESP32-S3\nLDR · MPU6050 · keypad\nrelay · XG-07E lock\nPIN store (NVS)"];
  relay  [label="Relay · Node.js :8012\ncommand queue · ack · SQLite\nTelegram · ThingSpeak mirror"];
  dash   [label="Dashboard · Next.js :8011\nowner console"];
  cam    [label="Phone camera\nface verdict",
          style="rounded,dashed", fillcolor="#fffdf5", color="#b45309"];
  cloud  [label="Telegram\nThingSpeak", shape=box, style="rounded,filled",
          fillcolor="#eef7f5", color="#0f766e"];

  sensor -> gw    [label="UART 115200"];
  gw     -> relay [label="HTTPS long-poll\ncommands · ack · telemetry"];
  relay  -> dash  [label="/relay-api"];
  cam    -> relay [label="face verdict", style=dashed, constraint=false];
  relay  -> cloud [label="PIN once\nraw data", style=dashed, constraint=false];

  { rank=same; cam; relay; cloud; }
}
"""


def main() -> int:
    DOT.write_text(DOT_SOURCE.strip() + "\n", encoding="utf-8")
    subprocess.run(
        ["dot", "-Tpng", "-Gdpi=200", str(DOT), "-o", str(PNG)],
        check=True,
    )
    print(f"wrote {DOT.relative_to(ROOT)} and {PNG.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
