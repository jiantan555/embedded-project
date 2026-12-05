# 02 — Embedded Developer (Sensor Node)

**Owner:** munichPMN  **GitHub:** `munichPMN`  **Committed:** _fill date_
You own the second board: its sensors, its firmware, the UART link, and the
wiring documentation. It must not touch the PIN, the lock, Wi-Fi or the cloud.

## In my own words (5–8 sentences, write this yourself)

_TODO: what the node senses, how often, and why it is a separate board._

## What I own

- Node firmware (new file, e.g. `firmware/src/node_main.cpp` + a PlatformIO env)
- UART frame format and the gateway-side receiver (`Serial1` on GPIO13/14)
- `docs/sensor-wiring.html` — node section and pin table
- `firmware/include/testbench_pins.h` — node pins, if separate
- BOM and the M1 evidence: which sensor type is on which board

## What I must be able to point at

- The frame on the wire: `{"node_id":"node01","seq":42,"temp_c":27.4,"hum":61,"motion":0}`
- The node read loop (no `delay()` longer than the sample period)
- The gateway parser and the "node offline" timeout
- `seq` handling: what a gap means and how you compute delivery rate

## Questions I will be asked (prepare a 30-second answer each)

1. What does the node sense, at what rate, and why those quantities?
2. Show me one frame on the wire, byte for byte.
3. How does the gateway know the node is alive? What happens when it is unplugged?
4. What if a frame arrives partial or corrupted? What do you do with it?
5. Why UART instead of ESP-NOW or Wi-Fi?
6. What could block your loop, and how do you avoid it?
7. How do you measure packet delivery rate between node and gateway?
8. Which sensor **types** are on the node and which on the gateway? (M1)
9. What happens on the gateway if the node reboots mid-frame?
10. If the second board cannot be demoed, what is the honest fallback?

## Verification I ran (paste the command and the output)

- [ ] Node powered, 10 consecutive frames printed on the gateway serial
- [ ] Unplug the node → gateway prints `node offline` within the timeout
- [ ] Replug → frames resume without a gateway reboot
- [ ] 100-frame run: `seq` received / sent = delivery rate
- [ ] Photo or screenshot of the node wiring (for the report)

## If the board or sensors are not available by 6 Dec

Tell the Lead immediately. Pivot to: own the gateway sensor stack (LDR +
MPU6050) and the lock-sense ISR (E2), and document the node design as
"planned". Do **not** claim a sensor node that is not wired.

## Commit checklist

- [ ] name + GitHub handle at the top
- [ ] answers in my own words
- [ ] frame + delivery-rate output pasted
- [ ] only this file staged (`git add docs/ownership/02-sensor-node.md`)
