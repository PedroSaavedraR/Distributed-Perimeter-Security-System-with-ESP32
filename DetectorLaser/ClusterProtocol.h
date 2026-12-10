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
} Mensaje;

// Temporización del clúster
const unsigned long TIMEOUT_BUSQUEDA_MS = 3000;
const unsigned long PERIODO_LATIDO_MS   = 1000;
const unsigned long TIMEOUT_LATIDO_MS   = 3500;
// Tiempo que un nodo espera confirmación tras ofrecerse. Supera el periodo de latido
// para que, si se pierde el primer latido, el siguiente aún confirme el enlace.
const unsigned long TIMEOUT_OFERTA_MS   = 2500;

// Red: ESP-NOW usa el canal del router. Sin router configurado, todos usan este canal fijo.
const uint8_t       CANAL_SIN_ROUTER    = 1;
const unsigned long TIMEOUT_WIFI_MS     = 10000;  // espera máxima al router en el arranque

// Elección determinista: Líder = max(MAC_A, MAC_B).
// memcmp compara byte a byte desde el más significativo, igual que el valor numérico de la MAC.
inline bool esLider(const uint8_t* macPropia, const uint8_t* macPar) {
  return memcmp(macPropia, macPar, 6) > 0;
}
