# Sistema de Seguridad Perimetral Distribuido (ESP32)

**Un sistema de seguridad perimetral simétrico y tolerante a fallos, basado en nodos ESP32.**

[Read this in English](README.md)

El diseño utiliza comunicación directa mediante **ESP-NOW** en la capa de enlace de datos, descubrimiento de pares, elección determinista de roles basada en las direcciones MAC de hardware del ESP32 y degradación gradual cuando un par deja de estar disponible. Cada nodo puede funcionar de forma independiente, sin depender de un servidor central.

> **Estado de la implementación:** El firmware implementa el descubrimiento de pares, la elección de líder por MAC, los latidos con timeout y el control del láser. Consulta [Firmware actual y diferencias con el diseño](#firmware-actual-y-diferencias-con-el-diseño) para ver los detalles.

## Características principales

- **Topología simétrica:** Ambos nodos usan el mismo firmware y no necesitan un servidor central.
- **Descubrimiento dinámico:** Los nodos pueden detectar un par después del arranque o de una reconexión.
- **Roles deterministas:** Se comparan las direcciones MAC de hardware; el nodo con la dirección mayor asume el rol de líder.
- **Degradación gradual:**
  - **Modo colaborativo (barrera óptica):** Cuando los nodos están enlazados, el líder emite un haz láser y el seguidor lo supervisa con una fotorresistencia LDR.
  - **Modo autónomo (detección volumétrica):** Si no se encuentra un par o los latidos expiran después de más de 3,5 segundos, el nodo vigila la proximidad con un sensor ultrasónico (distancia menor que 80 cm).
- **Interfaz local:** Una pantalla OLED SSD1306 por I2C muestra el modo operativo, las lecturas de sensores y el estado de alarma.
- **Monitorización por MQTT:** El líder publica el estado de todos los nodos en un broker MQTT y acepta comandos. Permite recibir avisos de alarma en el móvil.
- **Lectura analógica compatible con la radio:** La LDR se lee en un pin ADC1 (GPIO 34), evitando el conflicto entre ADC2 y Wi-Fi descrito más abajo.

## Hardware y asignación de pines

| Componente | Señal | GPIO ESP32 | Protocolo / detalles |
|---|---|---:|---|
| Pantalla OLED SSD1306 | SDA | 21 | I2C |
| Pantalla OLED SSD1306 | SCL | 22 | I2C |
| Pantalla OLED SSD1306 | VCC / GND | 3V3 / GND | Lógica de 3,3 V |
| Divisor de tensión de la LDR (10 kΩ) | Señal | 34 | Entrada analógica ADC1 (solo entrada) |
| Buzzer activo | `+` / `-` | 15 / GND | Salida digital; control directo por nivel lógico |
| Sensor ultrasónico HC-SR04 | TRIG | 19 | Pulso de disparo de 10 µs |
| Sensor ultrasónico HC-SR04 | ECHO | 23 | Medición del ancho del pulso |
| Botón de búsqueda | Señal | 12 | `INPUT_PULLUP`; conectar a GND al pulsar |
| Diodo láser (emisor) | Control | 18 | Salida digital; orientado hacia el nodo par |

**Notas importantes sobre el hardware**

- **La LDR debe ir en un pin ADC1.** Los pines ADC2 (como GPIO 4, usado en versiones anteriores) no se pueden leer mientras Wi-Fi/ESP-NOW está activo. El firmware usa GPIO 34; si cambias el cableado, actualiza `PIN_LDR` en `Sensores.h`.
- La salida `ECHO` del HC-SR04 normalmente es de 5 V. Usa un divisor de tensión o un conversor de nivel para que el GPIO del ESP32 no reciba más de 3,3 V.
- Evita pulsar el botón de búsqueda durante el arranque del ESP32.
- Usa circuitos adecuados de limitación de corriente o controladores para el diodo láser y el buzzer; no alimentes cargas directamente desde un GPIO del ESP32 salvo que sus requisitos eléctricos lo permitan.

## Operación distribuida

```mermaid
flowchart TD
    A[Encendido] --> B[Búsqueda durante 3000 ms]
    B -->|Par detectado| C[Modo colaborativo]
    B -->|Fin del tiempo de búsqueda| D[Modo autónomo]
    C -->|Sin latidos durante más de 3500 ms| D
    D -->|Botón de búsqueda en GPIO 12| B
```

1. **Descubrimiento:** Al arrancar (o al pulsar el botón) el nodo transmite tramas `MSG_DESCUBRIMIENTO` por broadcast a `FF:FF:FF:FF:FF:FF` durante tres segundos. El enlace usa un saludo en tres pasos:
   1. El nodo A envía `MSG_DESCUBRIMIENTO` por broadcast.
   2. Un nodo B que lo recibe, aunque esté en modo autónomo, se ofrece con `MSG_RESPUESTA`, pero **todavía no se enlaza**.
   3. A acepta la primera respuesta que le llega y envía a B su primer `MSG_HEARTBEAT`; al recibirlo, B se enlaza.

   Si responden varios nodos, solo se enlaza el aceptado. Los demás siguen en su modo sin cambios y su oferta caduca a los 2500 ms; mientras tanto ignoran a cualquier otro nodo.
2. **Convergencia y elección de rol:** Después de detectar un par, los nodos comparan sus direcciones MAC:

   `Líder = max(MAC_A, MAC_B)`

3. **Operación colaborativa:** El líder mantiene encendido el láser y el seguidor supervisa la LDR. Ambos envían `MSG_HEARTBEAT` cada 1000 ms; el seguidor incluye su estado de alarma y lo envía al instante cuando cambia, de modo que el buzzer suena en los dos nodos.
4. **Gestión de fallos:** Si no llega ningún latido durante más de 3500 ms, el nodo declara que su par no está disponible, apaga el láser y cambia a la vigilancia ultrasónica autónoma. Esto aplica tanto al líder como al seguidor.
5. **Operación autónoma:** Un objeto a menos de 80 cm activa la alarma. El botón de GPIO 12 permite iniciar una nueva búsqueda.

## Monitorización por MQTT

El estado del sistema se publica en un broker MQTT, por defecto el público `broker.hivemq.com:1883`. La publicación está centralizada en el **líder**:

- **Dos nodos enlazados:** el seguidor envía su estado (alarma y lectura de la LDR) al líder en cada latido, y solo el líder publica. El mensaje incluye los dos nodos.
- **Un nodo solo** (modo autónomo o buscando par): publica su propio estado.

Si el líder cae, el seguidor pasa a modo autónomo y empieza a publicar él.

### Configuración

Copia `DetectorLaser/secretos.example.h` como `DetectorLaser/secretos.h` y rellena:

| Constante | Significado |
|---|---|
| `WIFI_SSID`, `WIFI_CLAVE` | Red Wi-Fi con internet. Los dos nodos deben usar la misma, porque ESP-NOW funciona en el canal del router. Con `WIFI_SSID ""` no se usa router ni MQTT, y ESP-NOW usa el canal 1. |
| `MQTT_BROKER`, `MQTT_PUERTO` | Broker MQTT. |
| `MQTT_PREFIJO` | Prefijo de todos los temas. En un broker público cualquiera que lo conozca puede leer y enviar comandos, así que debe ser largo y aleatorio. |

`secretos.h` está en `.gitignore` y no se sube al repositorio.

### Temas

| Tema | Contenido |
|---|---|
| `<prefijo>/estado` | JSON con el modo del sistema, la alarma global y un objeto por nodo (rol, MAC, sensor, lectura, láser y tiempo desde el último latido). Retenido; se publica cada segundo y al cambiar la alarma. |
| `<prefijo>/alarma` | `1` o `0`. Retenido; se publica al cambiar. Pensado para notificaciones. |
| `<prefijo>/nodo/<MAC>/online` | `1` al conectar. Si el nodo se cae, el broker publica `0` (último deseo o LWT). |
| `<prefijo>/cmd` | Comandos hacia el sistema. `buscar` inicia una búsqueda de par, igual que el botón. |

Para recibir avisos en el móvil, suscríbete a `<prefijo>/alarma` con una app MQTT (por ejemplo, IoT MQTT Panel o MQTT Dash) y configura una notificación cuando el valor sea `1`. Desde el PC puedes probarlo con `mosquitto_sub -h broker.hivemq.com -t '<prefijo>/#' -v`.

El trabajo de red se hace en una tarea propia de FreeRTOS, de modo que una conexión lenta con el broker no retrasa los latidos ni la lectura de sensores.

## Dependencias de software

Instala estas bibliotecas desde el Gestor de Bibliotecas de Arduino IDE:

- **Adafruit SSD1306** 2.5.x o superior
- **Adafruit GFX Library** 1.11.x o superior
- **PubSubClient** (Nick O'Leary) 2.8 o superior
- **Paquete de placas ESP32 de Espressif Systems** 2.0.x o superior

## Estructura del proyecto

```text
DetectorLaser/
├── DetectorLaser.ino   # Bucle principal, modos, descubrimiento, elección de líder y latidos
├── ClusterProtocol.h    # Tramas ESP-NOW, tiempos del clúster y regla de elección
├── Pantalla.h           # Interfaz de pantalla SSD1306
├── Sensores.h           # LDR, láser, HC-SR04 y buzzer activo
├── MqttEstado.h         # Publicación del estado por MQTT (tarea FreeRTOS)
├── secretos.example.h   # Plantilla de credenciales Wi-Fi y MQTT
└── secretos.h           # Tus credenciales (no se sube al repositorio)
```

La lógica del clúster vive en `DetectorLaser.ino`; el diseño original contemplaba separarla en `ClusterManager.h`/`.cpp`.

## Firmware actual y diferencias con el diseño

El firmware implementa el flujo descrito arriba. Diferencias y limitaciones conocidas:

- Ambos nodos envían latidos (no solo el líder), así que los dos detectan la caída del otro.
- Un clúster se forma solo entre dos nodos; los descubrimientos de terceros se ignoran mientras hay un par enlazado.
- Tras caer a modo autónomo, el nodo vuelve a colaborativo en cuanto el otro nodo inicia una búsqueda (por reinicio o botón).

## Puesta en marcha

1. Conecta los componentes según la tabla de pines y las notas de hardware.
2. Abre `DetectorLaser.ino` en la carpeta `DetectorLaser` con Arduino IDE.
3. Selecciona la placa adecuada, por ejemplo **ESP32 Dev Module**.
4. Instala las dependencias de software indicadas arriba y crea `secretos.h` a partir de `secretos.example.h` (ver [Monitorización por MQTT](#monitorización-por-mqtt)).
5. Sube el firmware al nodo o a los nodos ESP32.
6. Abre el monitor serie a **115200 baudios**. El monitor serie muestra la conexión al router (IP y canal) y al broker MQTT.
7. Al arrancar, el nodo busca un par durante tres segundos. Si lo encuentra pasa a modo colaborativo (el monitor serie muestra el rol LIDER o SEGUIDOR); si no, pasa a modo autónomo. Pulsa el botón de GPIO 12 para repetir la búsqueda.
