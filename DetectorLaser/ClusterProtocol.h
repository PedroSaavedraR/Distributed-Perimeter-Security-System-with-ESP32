#pragma once
#include <stdint.h>
#include <string.h>

// Tipos de trama ESP-NOW. El enlace usa un saludo en tres pasos:
//   1. A -> broadcast MSG_DESCUBRIMIENTO
//   2. B -> A MSG_RESPUESTA   (B se ofrece, pero todavía NO se enlaza)
//   3. A -> B MSG_HEARTBEAT   (A acepta a B; al recibirlo B se enlaza)
// Si responden varios nodos, A acepta solo al primero y los demás no llegan a enlazarse.
enum TipoMensaje : uint8_t {
  MSG_DESCUBRIMIENTO = 0,  // Broadcast: "estoy buscando par"
  MSG_RESPUESTA      = 1,  // Unicast: oferta en respuesta a un descubrimiento
  MSG_HEARTBEAT      = 2   // Unicast: latido periódico; el primero confirma el enlace
};

// Trama de red. La MAC de origen se toma de la cabecera ESP-NOW (src_addr).
// En los latidos el seguidor envía su estado al líder, que lo publica por MQTT.
typedef struct __attribute__((packed)) {
  uint8_t tipo;    // TipoMensaje
  uint8_t alarma;  // 1 si el emisor detecta intrusión (solo lo usa el seguidor)
  int16_t valor;   // Lectura del sensor del emisor (LDR en el seguidor; 0 en el líder)
  uint32_t uptime; // millis() del emisor al enviar: su antigüedad, para elegir líder
} Mensaje;

// Temporización del clúster
const unsigned long TIMEOUT_BUSQUEDA_MS = 3000;
const unsigned long PERIODO_LATIDO_MS   = 1000;
const unsigned long TIMEOUT_LATIDO_MS   = 3500;
// Tiempo que un nodo espera confirmación tras ofrecerse. Supera el periodo de latido
// para que, si se pierde el primer latido, el siguiente aún confirme el enlace.
const unsigned long TIMEOUT_OFERTA_MS   = 2500;
// En modo autónomo se envía un descubrimiento cada este tiempo para reenlazar solos
// si el enlace se perdió sin reinicios (interferencias, cambio de canal, etc.).
const unsigned long PERIODO_REBUSQUEDA_MS = 5000;

// Red: ESP-NOW usa el canal del router. Sin router configurado, todos usan este canal fijo.
const uint8_t       CANAL_SIN_ROUTER    = 1;
const unsigned long TIMEOUT_WIFI_MS     = 10000;  // espera máxima al router en el arranque

// Elección de líder titular ("sticky leader"): lidera el nodo que lleva MÁS TIEMPO encendido.
// Con dos nodos equivale a "el líder actual sigue siéndolo": el líder solo pierde el puesto si se
// reinicia (o se apaga), y entonces el otro pasa a ser el más antiguo. Si al volver se reenlazan,
// el que se reinició entra como seguidor.
// Si arrancaron casi a la vez (diferencia menor que el margen) desempata la MAC mayor.
// Los tiempos se comparan "ahora": el del par se extrapola desde su última trama.
const unsigned long MARGEN_ANTIGUEDAD_MS = 2000;

inline bool esLider(uint32_t uptimePropio, const uint8_t* macPropia,
                    uint32_t uptimePar, const uint8_t* macPar) {
  uint32_t diferencia = uptimePropio > uptimePar ? uptimePropio - uptimePar : uptimePar - uptimePropio;
  if (diferencia > MARGEN_ANTIGUEDAD_MS) return uptimePropio > uptimePar;
  // memcmp compara byte a byte desde el más significativo, igual que el valor numérico de la MAC
  return memcmp(macPropia, macPar, 6) > 0;
}
