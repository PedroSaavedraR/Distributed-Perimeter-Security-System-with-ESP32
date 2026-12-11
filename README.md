# Distributed Perimeter Security System (ESP32)

**A symmetric, fault-tolerant perimeter security system built with ESP32 nodes.**

[Leer en español](README.es.md)

The design uses direct **ESP-NOW** communication at the data-link layer, peer discovery, sticky leader election (the node that has been powered on longest leads, with the MAC address as a tiebreaker), and graceful degradation when a peer is unavailable. Each node can operate independently, so the system does not depend on a central server.

> **Implementation status:** The firmware implements peer discovery, sticky leader election, heartbeats with timeout, and laser control. See [Current firmware and design gaps](#current-firmware-and-design-gaps) for details.

> **Diagrams:** the architecture, node-to-node communication, operating modes and MQTT are diagrammed in [docs/arquitectura.md](docs/arquitectura.md) (in Spanish).

## Key Features

- **Symmetric topology:** Both nodes use the same firmware; neither requires a central server.
- **Dynamic discovery:** Nodes can discover a peer after startup or after a reconnection.
- **Sticky leader:** The node that has been powered on longest leads. A node that reboots and comes back joins as a follower without taking over from the current leader. If both started at almost the same time, the higher MAC address wins.
- **Graceful degradation:**
  - **Collaborative mode (optical barrier):** When paired, the leader emits a laser beam and the follower monitors it with an LDR.
  - **Autonomous mode (volumetric detection):** If no peer is found or heartbeats time out after more than 3.5 seconds, the node monitors proximity with an ultrasonic sensor (distance below 80 cm).
- **Local interface:** An SSD1306 OLED over I2C displays the operating mode, sensor readings, and alarm state.
- **MQTT monitoring:** The leader publishes the state of every node to an MQTT broker and accepts commands. It can drive alarm notifications on a phone.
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
| Calibration button | Signal | 12 | `INPUT_PULLUP`; connect to GND when pressed |
| Laser diode (emitter) | Control | 18 | Digital output; points toward the peer node |

**Important hardware notes**

- **The LDR must use an ADC1 pin.** ADC2 pins (such as GPIO 4, used in earlier versions) cannot be read while Wi-Fi/ESP-NOW is active. The firmware uses GPIO 34; if you rewire it, update `PIN_LDR` in `Sensores.h`.
- The HC-SR04 `ECHO` output is typically 5 V. Use a voltage divider or level shifter so the ESP32 GPIO receives no more than 3.3 V.
- Avoid pressing the calibration button during ESP32 startup.
- Provide suitable current limiting/driver circuitry for the laser diode and buzzer; do not power loads directly from an ESP32 GPIO unless their electrical requirements allow it.

## Distributed Operation

```mermaid
flowchart TD
    A[Power on] --> B[Search for 3000 ms]
    B -->|Peer discovered| C[Collaborative mode]
    B -->|Search timeout| D[Autonomous mode]
    C -->|Heartbeat timeout over 3500 ms| D
    C -->|Button on GPIO 12| E[Calibration]
    D -->|Button on GPIO 12| E
    E -->|Calibration finished| B
    D -->|Discovery every 5 s answered by a peer| C
```

1. **Discovery:** On startup (and after a calibration or a `buscar` command) a node broadcasts `MSG_DESCUBRIMIENTO` frames to `FF:FF:FF:FF:FF:FF` for three seconds. Pairing uses a three-way handshake:
   1. Node A broadcasts `MSG_DESCUBRIMIENTO`.
   2. A node B that receives it, even in autonomous mode, offers itself with `MSG_RESPUESTA` but **does not pair yet**.
   3. A accepts the first response that arrives and sends B its first `MSG_HEARTBEAT`; when B receives it, B pairs.

   If several nodes respond, only the accepted one pairs. The others stay in their current mode and their offer expires after 2500 ms; until then they ignore any other node.
2. **Convergence and role selection (sticky leader):** Every frame carries how long its sender has been powered on (`uptime`). The oldest node leads:

   `Leader = the node with the higher uptime; if they differ by less than 2000 ms, max(MAC_A, MAC_B)`

   With two nodes this means the current leader keeps its role: it only loses it if it reboots or powers off, because the other node then becomes the oldest. The role is re-checked on every heartbeat, so it is also corrected if the peer reboots and pairs again before the timeout fires. Because the leader drives the laser and the follower watches the LDR, **both beams must be aligned** (each node's laser pointing at the other node's LDR).

3. **Collaborative operation:** The leader keeps the laser on and the follower monitors the LDR. Both send `MSG_HEARTBEAT` every 1000 ms; the follower includes its alarm state and sends it immediately when it changes, so the buzzer sounds on both nodes.
4. **Failure handling:** If no heartbeat arrives for more than 3500 ms, the node declares its peer unavailable, turns the laser off, and switches to autonomous ultrasonic monitoring. This applies to both leader and follower.
5. **Autonomous operation:** An object closer than 80 cm triggers an alarm.

## Calibration and alignment

The GPIO 12 button puts the node into **calibration mode**. It is used to measure each node's LDR and to align the beams:

1. **Press the button on both nodes.** Each one leaves the cluster and turns its laser on, so both beams are on at the same time.
2. **Step 1/2 (beam received):** the display shows the LDR reading in large digits and a bar with a mark at the current threshold. Move the other node's laser until the reading peaks, then press the button.
3. **Step 2/2 (beam blocked):** block the beam and press the button.
4. The node sets the threshold halfway between the two readings and **stores it in flash** (NVS), so it survives reboots. If the difference is below 300, it shows `ERROR` and keeps the previous threshold.
5. After 4 s (or another press) it searches for a peer again.

While calibrating, the node ignores other nodes and does not publish over MQTT. If it has never been calibrated, it uses the default threshold of 2900.

## MQTT Monitoring

The system state is published to an MQTT broker, by default the public `broker.hivemq.com:1883`. Publishing is centralized on the **leader**:

- **Two paired nodes:** the follower sends its state (alarm and LDR reading) to the leader in every heartbeat, and only the leader publishes. The message includes both nodes.
- **A single node** (autonomous mode or searching for a peer): it publishes its own state.

If the leader goes down, the follower switches to autonomous mode and starts publishing.

### Configuration

Copy `DetectorLaser/secretos.example.h` to `DetectorLaser/secretos.h` and fill in:

| Constant | Meaning |
|---|---|
| `WIFI_SSID`, `WIFI_CLAVE` | Wi-Fi network with internet access. Both nodes must use the same one, because ESP-NOW runs on the router's channel. With `WIFI_SSID ""` no router or MQTT is used, and ESP-NOW uses channel 1. |
| `MQTT_BROKER`, `MQTT_PUERTO` | MQTT broker. |
| `MQTT_PREFIJO` | Prefix for every topic. On a public broker anyone who knows it can read messages and send commands, so it should be long and random. |

`secretos.h` is listed in `.gitignore` and is not committed.

### Topics

| Topic | Content |
|---|---|
| `<prefix>/estado` | JSON with the system mode, the overall alarm, and one object per node (role, MAC, sensor, reading, laser, and time since the last heartbeat). Retained; published every second and when the alarm changes. |
| `<prefix>/alarma` | `1` or `0`. Retained; published when it changes. Intended for notifications. |
| `<prefix>/nodo/<MAC>/online` | `1` on connect. If the node goes down, the broker publishes `0` (Last Will and Testament). |
| `<prefix>/cmd` | Commands to the system. `buscar` starts a peer search (it also leaves calibration mode). |

To get phone notifications, subscribe to `<prefix>/alarma` with an MQTT app (for example, IoT MQTT Panel or MQTT Dash) and set a notification for the value `1`. From a PC you can test it with `mosquitto_sub -h broker.hivemq.com -t '<prefix>/#' -v`.

Network work runs in its own FreeRTOS task, so a slow broker connection does not delay heartbeats or sensor readings.

## Software Dependencies

Install these libraries using the Arduino IDE Library Manager:

- **Adafruit SSD1306** 2.5.x or later
- **Adafruit GFX Library** 1.11.x or later
- **PubSubClient** (Nick O'Leary) 2.8 or later
- **ESP32 board package by Espressif Systems** 2.0.x or later

## Project Structure

```text
DetectorLaser/
├── DetectorLaser.ino   # Main loop, modes, discovery, leader election, and heartbeats
├── ClusterProtocol.h    # ESP-NOW frames, cluster timing, and election rule
├── Pantalla.h           # SSD1306 display interface
├── Sensores.h           # LDR, laser, HC-SR04, and active buzzer
├── MqttEstado.h         # MQTT state publishing (FreeRTOS task)
├── secretos.example.h   # Wi-Fi and MQTT credentials template
└── secretos.h           # Your credentials (not committed)
```

The cluster logic lives in `DetectorLaser.ino`; the original design anticipated splitting it into `ClusterManager.h`/`.cpp`.

## Current Firmware and Design Gaps

The firmware implements the flow described above. Known differences and limitations:

- Both nodes send heartbeats (not only the leader), so each one detects the loss of the other.
- A cluster is formed by two nodes only; discovery frames from third nodes are ignored while a peer is paired.
- In autonomous mode, a node broadcasts a discovery frame every 5 s (`PERIODO_REBUSQUEDA_MS`). If the link is lost without either node rebooting, for example because of interference, both nodes pair again on their own within seconds, with no button press.

## Getting Started

1. Connect the components according to the pinout and hardware notes.
2. Open `DetectorLaser.ino` in the `DetectorLaser` folder with the Arduino IDE.
3. Select the appropriate board, such as **ESP32 Dev Module**.
4. Install the software dependencies listed above and create `secretos.h` from `secretos.example.h` (see [MQTT Monitoring](#mqtt-monitoring)).
5. Upload the firmware to the ESP32 node or nodes.
6. Open the Serial Monitor at **115200 baud**. The Serial Monitor shows the router connection (IP and channel) and the MQTT broker connection.
7. On startup the node searches for a peer for three seconds. If one is found it enters collaborative mode (the Serial Monitor shows the LIDER or SEGUIDOR role); otherwise it enters autonomous mode. To search again, send `buscar` over MQTT or reboot the node.
8. Calibrate each node's LDR and align the beams (see [Calibration and alignment](#calibration-and-alignment)).
