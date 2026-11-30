# Distributed Perimeter Security System (ESP32)

**A symmetric, fault-tolerant perimeter security system built with ESP32 nodes.**

[Leer en español](README.es.md)

The design uses direct **ESP-NOW** communication at the data-link layer, peer discovery, deterministic role selection based on the ESP32 hardware MAC addresses, and graceful degradation when a peer is unavailable. Each node can operate independently, so the system does not depend on a central server.

> **Implementation status:** The firmware implements peer discovery, MAC-based leader election, heartbeats with timeout, and laser control. See [Current firmware and design gaps](#current-firmware-and-design-gaps) for details.

## Key Features

- **Symmetric topology:** Both nodes use the same firmware; neither requires a central server.
- **Dynamic discovery:** Nodes can discover a peer after startup or after a reconnection.
- **Deterministic roles:** The two hardware MAC addresses are compared; the node with the higher address becomes the leader.
- **Graceful degradation:**
  - **Collaborative mode (optical barrier):** When paired, the leader emits a laser beam and the follower monitors it with an LDR.
  - **Autonomous mode (volumetric detection):** If no peer is found or heartbeats time out after more than 3.5 seconds, the node monitors proximity with an ultrasonic sensor (distance below 80 cm).
- **Local interface:** An SSD1306 OLED over I2C displays the operating mode, sensor readings, and alarm state.
- **Radio-aware analog sensing:** The LDR is read on an ADC1 pin (GPIO 34), avoiding the ESP32 ADC2/Wi-Fi contention described below.

## Hardware and Pinout

| Component | Signal | ESP32 GPIO | Protocol / details |
|---|---|---:|---|
| SSD1306 OLED | SDA | 21 | I2C |
| SSD1306 OLED | SCL | 22 | I2C |
| SSD1306 OLED | VCC / GND | 3V3 / GND | 3.3 V logic |
| LDR voltage divider (10 kΩ) | Signal | 34 | ADC1 analog input (input-only) |
| Active buzzer | `+` / `-` | 15 / GND | Digital output; direct logic-level control |
| HC-SR04 ultrasonic sensor | TRIG | 19 | 10 µs trigger pulse |
| HC-SR04 ultrasonic sensor | ECHO | 23 | Pulse-width measurement |
| Search button | Signal | 12 | `INPUT_PULLUP`; connect to GND when pressed |
| Laser diode (emitter) | Control | 18 | Digital output; points toward the peer node |

**Important hardware notes**

- **The LDR must use an ADC1 pin.** ADC2 pins (such as GPIO 4, used in earlier versions) cannot be read while Wi-Fi/ESP-NOW is active. The firmware uses GPIO 34; if you rewire it, update `PIN_LDR` in `Sensores.h`.
- The HC-SR04 `ECHO` output is typically 5 V. Use a voltage divider or level shifter so the ESP32 GPIO receives no more than 3.3 V.
- Avoid pressing the search button during ESP32 startup.
- Provide suitable current limiting/driver circuitry for the laser diode and buzzer; do not power loads directly from an ESP32 GPIO unless their electrical requirements allow it.

## Distributed Operation

```mermaid
flowchart TD
    A[Power on] --> B[Search for 3000 ms]
    B -->|Peer discovered| C[Collaborative mode]
    B -->|Search timeout| D[Autonomous mode]
    C -->|Heartbeat timeout over 3500 ms| D
    D -->|Search button on GPIO 12| B
```

1. **Discovery:** On startup (or when the button is pressed) a node broadcasts `MSG_DESCUBRIMIENTO` frames to `FF:FF:FF:FF:FF:FF` for three seconds. Pairing uses a three-way handshake:
   1. Node A broadcasts `MSG_DESCUBRIMIENTO`.
   2. A node B that receives it, even in autonomous mode, offers itself with `MSG_RESPUESTA` but **does not pair yet**.
   3. A accepts the first response that arrives and sends B its first `MSG_HEARTBEAT`; when B receives it, B pairs.

   If several nodes respond, only the accepted one pairs. The others stay in their current mode and their offer expires after 2500 ms; until then they ignore any other node.
2. **Convergence and role selection:** After discovering a peer, nodes compare their MAC addresses:

   `Leader = max(MAC_A, MAC_B)`

3. **Collaborative operation:** The leader keeps the laser on and the follower monitors the LDR. Both send `MSG_HEARTBEAT` every 1000 ms; the follower includes its alarm state and sends it immediately when it changes, so the buzzer sounds on both nodes.
4. **Failure handling:** If no heartbeat arrives for more than 3500 ms, the node declares its peer unavailable, turns the laser off, and switches to autonomous ultrasonic monitoring. This applies to both leader and follower.
5. **Autonomous operation:** An object closer than 80 cm triggers an alarm. A new search can be started with the GPIO 12 button.

## Software Dependencies

Install these libraries using the Arduino IDE Library Manager:

- **Adafruit SSD1306** 2.5.x or later
- **Adafruit GFX Library** 1.11.x or later
- **ESP32 board package by Espressif Systems** 2.0.x or later

## Project Structure

```text
DetectorLaser/
├── DetectorLaser.ino   # Main loop, modes, discovery, leader election, and heartbeats
├── ClusterProtocol.h    # ESP-NOW frames, cluster timing, and election rule
├── Pantalla.h           # SSD1306 display interface
└── Sensores.h           # LDR, laser, HC-SR04, and active buzzer
```

The cluster logic lives in `DetectorLaser.ino`; the original design anticipated splitting it into `ClusterManager.h`/`.cpp`.

## Current Firmware and Design Gaps

The firmware implements the flow described above. Known differences and limitations:

- Both nodes send heartbeats (not only the leader), so each one detects the loss of the other.
- A cluster is formed by two nodes only; discovery frames from third nodes are ignored while a peer is paired.
- After falling back to autonomous mode, a node returns to collaborative mode as soon as the other node starts a search (after a reboot or a button press).

## Getting Started

1. Connect the components according to the pinout and hardware notes.
2. Open `DetectorLaser.ino` in the `DetectorLaser` folder with the Arduino IDE.
3. Select the appropriate board, such as **ESP32 Dev Module**.
4. Install the software dependencies listed above.
5. Upload the firmware to the ESP32 node or nodes.
6. Open the Serial Monitor at **115200 baud**.
7. On startup the node searches for a peer for three seconds. If one is found it enters collaborative mode (the Serial Monitor shows the LIDER or SEGUIDOR role); otherwise it enters autonomous mode. Press the GPIO 12 button to search again.
