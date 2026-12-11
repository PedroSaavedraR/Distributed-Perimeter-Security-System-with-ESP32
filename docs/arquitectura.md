# Arquitectura del sistema

Este documento resume cómo se organiza el detector perimetral distribuido: los nodos ESP32, la comunicación directa entre ellos por ESP-NOW y la monitorización por MQTT.

## 1. Vista general

```mermaid
flowchart LR
    subgraph L["Nodo líder (ESP32)"]
        direction TB
        L_LASER["Láser<br/>GPIO 18: ENCENDIDO"]
        L_LOGIC["loop()<br/>lógica del clúster<br/>núcleo 1"]
        L_MQTT["Tarea MQTT<br/>núcleo 0"]
        L_LOGIC --> L_LASER
        L_LOGIC -- "JSON de estado" --> L_MQTT
    end

    subgraph S["Nodo seguidor (ESP32)"]
        direction TB
        S_LDR["LDR<br/>GPIO 34 (ADC1)"]
        S_LOGIC["loop()<br/>lógica del clúster<br/>núcleo 1"]
        S_LDR --> S_LOGIC
    end

    L_LASER -. "haz láser" .-> S_LDR

    L_LOGIC <== "ESP-NOW<br/>latidos cada 1 s<br/>alarma + lectura LDR" ==> S_LOGIC

    AP(("Hotspot Wi-Fi<br/>canal compartido<br/>con ESP-NOW"))
    L_MQTT -- "Wi-Fi STA" --> AP

    BROKER[("Broker MQTT<br/>broker.hivemq.com:1883")]
    AP -- "Internet<br/>TCP 1883" --> BROKER

    subgraph C["Clientes"]
        direction TB
        APP["IoT MQTT Panel<br/>(móvil)"]
        MON["monitor_mqtt.py<br/>(PC)"]
    end

    BROKER -- "estado / alarma / online" --> APP
    BROKER -- "estado / alarma / online" --> MON
    APP -- "cmd: buscar" --> BROKER
    MON -- "cmd: buscar" --> BROKER
```

- **Entre nodos no hay router ni servidor:** se comunican directamente por **ESP-NOW**, en el mismo canal que el hotspot.
- **La publicación está centralizada:** solo publica el **líder**, o un nodo que esté solo en modo autónomo. El seguidor le envía su alarma y su lectura en cada latido, y mantiene cerrada su conexión MQTT.
- Si se cae el hotspot o el broker, la detección y los buzzers **siguen funcionando**: solo se pierde la monitorización remota.

## 2. Componentes de cada nodo

Las dos placas llevan el mismo firmware y el mismo hardware. El rol de cada una (líder, seguidor o autónomo) se decide en tiempo de ejecución.

```mermaid
flowchart TB
    subgraph ESP32["ESP32 (mismo firmware en los dos nodos)"]
        direction TB
        RX["Callback de recepción ESP-NOW<br/>(tarea Wi-Fi)"]
        MUX{{"Sección crítica<br/>muxRx"}}
        LOOP["loop() en núcleo 1<br/>modos, elección, latidos,<br/>sensores, pantalla"]
        MQ["Tarea MQTT en núcleo 0<br/>PubSubClient"]
        NVS[("NVS (flash)<br/>umbral de la LDR")]
        RX --> MUX --> LOOP
        LOOP --> MQ
        LOOP <--> NVS
    end

    LDR["LDR + 10 kΩ<br/>GPIO 34"] --> LOOP
    US["HC-SR04<br/>TRIG 19 / ECHO 23"] --> LOOP
    BTN["Botón de calibración<br/>GPIO 12"] --> LOOP
    LOOP --> LASER["Láser<br/>GPIO 18"]
    LOOP --> BUZ["Buzzer<br/>GPIO 15"]
    LOOP --> OLED["OLED SSD1306<br/>I2C SDA 21 / SCL 22"]
```

| Sensor o actuador | Cuándo se usa |
|---|---|
| Láser | Lo enciende el **líder** en modo colaborativo, y **cualquier nodo** en modo calibración |
| LDR | La vigila el **seguidor** en modo colaborativo; también se mide al calibrar |
| HC-SR04 | Lo usa un nodo en **modo autónomo** (alarma a menos de 80 cm) |
| Buzzer | Suena en **los dos nodos** cuando hay alarma |
| OLED | Muestra el modo, el estado y la lectura; en calibración, la lectura y una barra de alineación |
| Botón | Entra en **modo calibración** y avanza sus fases |

## 3. Comunicación entre nodos (ESP-NOW)

### Formato de la trama

Todas las tramas tienen el mismo formato de 8 bytes. La MAC del emisor no va en la trama: se toma de la cabecera de ESP-NOW.

| Campo | Tipo | Significado |
|---|---|---|
| `tipo` | `uint8_t` | `0` DESCUBRIMIENTO, `1` RESPUESTA, `2` HEARTBEAT |
| `alarma` | `uint8_t` | `1` si el emisor detecta intrusión (lo usa el seguidor) |
| `valor` | `int16_t` | Lectura de la LDR del emisor (`0` en el líder) |
| `uptime` | `uint32_t` | Tiempo que lleva encendido el emisor, en ms; sirve para elegir líder |

### Enlace, elección de líder y funcionamiento normal

```mermaid
sequenceDiagram
    autonumber
    participant A as Nodo A (encendido hace 90 s)
    participant B as Nodo B (recién encendido)
    participant BR as Broker MQTT

    Note over B: Arranca y busca par durante 3 s
    B->>A: DESCUBRIMIENTO (broadcast, uptime 1 s)
    A->>B: RESPUESTA (oferta, uptime 90 s)
    Note over B: Compara uptimes: A es más antiguo,<br/>así que A lidera y B será seguidor
    B->>A: HEARTBEAT (confirma el enlace)
    Note over A: Recibe el latido del nodo al que se ofreció:<br/>se enlaza y calcula el mismo resultado
    Note over A,B: Saludo en tres pasos completado: A = LÍDER, B = SEGUIDOR

    A->>A: Enciende el láser
    loop Cada 1000 ms
        B->>A: HEARTBEAT (alarma = 0, LDR = 3600, uptime)
        A->>B: HEARTBEAT (uptime)
        A->>BR: estado (JSON con los dos nodos, retenido)
    end

    Note over B: Alguien corta el haz
    B->>A: HEARTBEAT inmediato (alarma = 1, LDR = 2000)
    Note over A,B: Suenan los buzzers de los dos nodos
    A->>BR: alarma = 1 (retenido) + estado
```

- **Saludo en tres pasos:** la RESPUESTA es solo una oferta; el enlace se confirma con el primer HEARTBEAT. Si responden varios nodos, solo se enlaza el primero aceptado y los demás descartan su oferta a los 2,5 s.
- **Líder titular:** lidera el nodo con mayor `uptime`. Si la diferencia es menor de 2 s, desempata la MAC mayor. Los dos nodos aplican la misma regla y llegan al mismo resultado sin votar.

### Caída del líder y recuperación

```mermaid
sequenceDiagram
    participant A as Nodo A (líder)
    participant B as Nodo B (seguidor)
    participant BR as Broker MQTT

    A-xB: Se apaga o se desenchufa
    Note over B: 3,5 s sin latidos: timeout
    Note over B: Modo AUTÓNOMO: vigila con el ultrasonidos
    B->>BR: Abre su conexión y publica estado (1 nodo)
    BR-->>BR: Publica online = 0 de A (último deseo, LWT)

    loop Cada 5 s
        B->>A: DESCUBRIMIENTO (broadcast, rebúsqueda)
    end

    Note over A: Vuelve a arrancar (uptime 0)
    A->>B: DESCUBRIMIENTO
    B->>A: RESPUESTA (uptime alto)
    A->>B: HEARTBEAT
    Note over A,B: B es ahora el más antiguo: B sigue de LÍDER y A entra de SEGUIDOR
    B->>BR: estado (2 nodos)
```

## 4. Modos de operación

```mermaid
stateDiagram-v2
    [*] --> BUSCANDO: encendido

    state "Búsqueda (3 s)" as BUSCANDO
    state "Colaborativo (líder o seguidor)" as COLABORATIVO
    state "Autónomo (ultrasonidos)" as AUTONOMO
    state "Calibración" as CALIBRANDO

    BUSCANDO --> COLABORATIVO: par enlazado
    BUSCANDO --> AUTONOMO: 3 s sin par
    COLABORATIVO --> AUTONOMO: 3,5 s sin latidos
    AUTONOMO --> COLABORATIVO: rebúsqueda cada 5 s con respuesta
    COLABORATIVO --> CALIBRANDO: botón
    AUTONOMO --> CALIBRANDO: botón
    CALIBRANDO --> BUSCANDO: fin (4 s tras el resultado)
    COLABORATIVO --> BUSCANDO: comando MQTT buscar
    AUTONOMO --> BUSCANDO: comando MQTT buscar
    CALIBRANDO --> BUSCANDO: comando MQTT buscar
```

En **calibración**, el nodo sale del clúster y enciende su láser. Si se calibran los dos nodos a la vez, los dos haces quedan encendidos y se pueden alinear.

## 5. MQTT

```mermaid
flowchart LR
    PUB["Nodo que publica<br/>(líder o nodo solo)"]
    BR[("Broker MQTT")]
    SUB["Clientes<br/>app / monitor"]

    PUB -- "prefijo/estado<br/>JSON, retenido, cada 1 s" --> BR
    PUB -- "prefijo/alarma<br/>1 o 0, retenido, al cambiar" --> BR
    PUB -- "prefijo/nodo/MAC/online<br/>1 al conectar, 0 por LWT" --> BR
    BR --> SUB
    SUB -- "prefijo/cmd<br/>buscar" --> BR
    BR -- "prefijo/cmd" --> PUB
```

| Tema | Dirección | Contenido |
|---|---|---|
| `<prefijo>/estado` | nodo → clientes | JSON con el modo del sistema, la alarma global y un objeto por nodo (MAC, rol, sensor, lectura, láser, tiempo desde el último latido). Retenido. |
| `<prefijo>/alarma` | nodo → clientes | `1` o `0`. Retenido; se publica al cambiar. |
| `<prefijo>/nodo/<MAC>/online` | nodo → clientes | `1` al conectar; el broker publica `0` si el nodo se cae (LWT). |
| `<prefijo>/cmd` | clientes → nodo | `buscar`: fuerza una búsqueda de par. |

El prefijo es aleatorio y se configura en `secretos.h`, porque el broker es público.
