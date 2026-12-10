#pragma once
#include <WiFi.h>
#include <PubSubClient.h>

#if __has_include("secretos.h")
#include "secretos.h"
#else
#error "Falta secretos.h: copia secretos.example.h como secretos.h y rellena tus datos"
#endif

// Publicación centralizada: solo el LÍDER (o un nodo que esté solo) se conecta al broker.
// El seguidor envía su estado al líder en los latidos y no usa MQTT.
//
// Temas (MQTT_PREFIJO en secretos.h):
//   <prefijo>/estado              JSON con el sistema y sus nodos. Retenido; cada 1 s y al cambiar.
//   <prefijo>/alarma              "1" o "0". Retenido; se publica al cambiar. Para notificaciones.
//   <prefijo>/nodo/<MAC>/online   "1" al conectar; "0" lo publica el broker si el nodo se cae (LWT).
//   <prefijo>/cmd                 Comandos hacia el sistema: "buscar" inicia una búsqueda de par.
//
// Todo el trabajo de red va en una tarea de FreeRTOS propia: conectar con el broker puede
// bloquear varios segundos y eso no debe retrasar los latidos ni los sensores del loop().

const unsigned long PERIODO_ESTADO_MS     = 1000;
const unsigned long REINTENTO_CONEXION_MS = 5000;
const size_t        TAM_JSON              = 640;

class GestorMqtt {
public:
  // Prepara los temas y arranca la tarea de red
  void begin(const uint8_t* mac) {
    if (strlen(WIFI_SSID) == 0) return;  // sin router no hay MQTT
    snprintf(_idCliente, sizeof(_idCliente), "perimetro-%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(_temaEstado, sizeof(_temaEstado), "%s/estado", MQTT_PREFIJO);
    snprintf(_temaAlarma, sizeof(_temaAlarma), "%s/alarma", MQTT_PREFIJO);
    snprintf(_temaCmd, sizeof(_temaCmd), "%s/cmd", MQTT_PREFIJO);
    snprintf(_temaOnline, sizeof(_temaOnline), "%s/nodo/%02X%02X%02X%02X%02X%02X/online",
             MQTT_PREFIJO, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    Serial.printf("[MQTT] Broker %s:%d, temas %s/...\n", MQTT_BROKER, MQTT_PUERTO, MQTT_PREFIJO);
    xTaskCreatePinnedToCore(tarea, "mqtt", 6144, this, 1, nullptr, 0);
  }

  // Desde loop(): último estado y si este nodo debe publicarlo (líder o nodo solo)
  void actualizar(const char* json, bool alarma, bool publicar) {
    portENTER_CRITICAL(&_mux);
    strncpy(_json, json, TAM_JSON - 1);
    _json[TAM_JSON - 1] = '\0';
    _alarma = alarma;
    _publicar = publicar;
    portEXIT_CRITICAL(&_mux);
  }

  // Desde loop(): devuelve true una vez por cada comando "buscar" recibido
  bool comandoBuscar() {
    portENTER_CRITICAL(&_mux);
    bool pedido = _buscar;
    _buscar = false;
    portEXIT_CRITICAL(&_mux);
    return pedido;
  }

private:
  portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
  char _json[TAM_JSON] = "";
  bool _alarma = false;
  bool _publicar = false;
  bool _buscar = false;

  char _idCliente[32];
  char _temaEstado[64], _temaAlarma[64], _temaCmd[64], _temaOnline[96];

  static void tarea(void* arg) { static_cast<GestorMqtt*>(arg)->ejecutar(); }

  void alRecibir(char* tema, uint8_t* datos, unsigned int len) {
    if (strcmp(tema, _temaCmd) != 0) return;
    if (len == 6 && memcmp(datos, "buscar", 6) == 0) {
      portENTER_CRITICAL(&_mux);
      _buscar = true;
      portEXIT_CRITICAL(&_mux);
      Serial.println("[MQTT] Comando recibido: buscar");
    }
  }

  void ejecutar() {
    WiFiClient red;
    PubSubClient mqtt(red);
    mqtt.setServer(MQTT_BROKER, MQTT_PUERTO);
    mqtt.setBufferSize(TAM_JSON + 128);
    mqtt.setKeepAlive(15);
    mqtt.setSocketTimeout(5);
    mqtt.setCallback([this](char* t, uint8_t* d, unsigned int l) { alRecibir(t, d, l); });

    char json[TAM_JSON];
    bool alarma, publicar;
    bool alarmaPublicada = false;
    bool recienConectado = false;
    unsigned long tIntento = 0, tPublicado = 0;
    bool primerIntento = true;

    for (;;) {
      portENTER_CRITICAL(&_mux);
      memcpy(json, _json, TAM_JSON);
      alarma = _alarma;
      publicar = _publicar;
      portEXIT_CRITICAL(&_mux);

      if (!publicar || WiFi.status() != WL_CONNECTED) {
        // Seguidor o sin Wi-Fi: no publica. Una desconexión limpia no dispara el LWT.
        if (mqtt.connected()) {
          mqtt.disconnect();
          Serial.println("[MQTT] Desconectado: publica el lider");
        }
      } else if (!mqtt.connected()) {
        if (primerIntento || millis() - tIntento >= REINTENTO_CONEXION_MS) {
          primerIntento = false;
          tIntento = millis();
          if (mqtt.connect(_idCliente, nullptr, nullptr, _temaOnline, 1, true, "0")) {
            mqtt.publish(_temaOnline, "1", true);
            mqtt.subscribe(_temaCmd);
            recienConectado = true;
            Serial.println("[MQTT] Conectado al broker");
          } else {
            Serial.printf("[MQTT] No se pudo conectar (estado %d), reintento en 5 s\n", mqtt.state());
          }
        }
      } else {
        mqtt.loop();  // atiende comandos y el keepalive
        bool cambioAlarma = recienConectado || alarma != alarmaPublicada;
        if (cambioAlarma) {
          mqtt.publish(_temaAlarma, alarma ? "1" : "0", true);
          alarmaPublicada = alarma;
        }
        if (cambioAlarma || millis() - tPublicado >= PERIODO_ESTADO_MS) {
          mqtt.publish(_temaEstado, json, true);
          tPublicado = millis();
        }
        recienConectado = false;
      }
      vTaskDelay(pdMS_TO_TICKS(50));
    }
  }
};
