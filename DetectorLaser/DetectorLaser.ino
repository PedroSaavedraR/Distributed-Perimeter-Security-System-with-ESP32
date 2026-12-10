#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include "ClusterProtocol.h"
#include "Pantalla.h"
#include "Sensores.h"
#include "MqttEstado.h"

// Hardware e instancias
GestorPantalla pantalla;
GestorSensores sensores;
GestorMqtt mqtt;

const int PIN_BOTON = 12;

// Estados
enum ModoOperacion { BUSCANDO, COLABORATIVO, AUTONOMO };
ModoOperacion modoActual = BUSCANDO;

// Red
uint8_t macPropia[6];
uint8_t broadcastAddress[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
bool soyLider = false;

// Tiempos y estado del bucle principal
unsigned long tInicioBusqueda = 0;
unsigned long tUltimoLatidoEnviado = 0;
bool alarmaLocalAnterior = false;
int estadoBotonAnterior = HIGH;

// Última lectura, para publicarla por MQTT
bool alarmaActual = false;
int valorSensorActual = 0;

// Oferta pendiente: nos hemos ofrecido a un nodo (MSG_RESPUESTA) y esperamos su latido.
// Solo se usa desde loop(), no necesita mutex.
bool hayOferta = false;
uint8_t macOferta[6];
unsigned long tOferta = 0;

// Estado compartido con el callback de recepción (se ejecuta en la tarea Wi-Fi).
// Todo acceso va protegido por muxRx.
portMUX_TYPE muxRx = portMUX_INITIALIZER_UNLOCKED;
uint8_t macPar[6];
bool parValido = false;
unsigned long tUltimoLatidoRecibido = 0;
bool alarmaRemota = false;
int valorRemoto = 0;  // Lectura del sensor del par (la LDR del seguidor, para la web del líder)
bool candidatoPendiente = false;
uint8_t candidatoTipo = 0;
uint8_t macCandidato[6];

void alRecibirDatos(const esp_now_recv_info_t *info, const uint8_t *datos, int len) {
  if (len != sizeof(Mensaje)) return;
  Mensaje msg;
  memcpy(&msg, datos, sizeof(Mensaje));
  const uint8_t *origen = info->src_addr;

  portENTER_CRITICAL(&muxRx);
  bool esDelPar = parValido && memcmp(origen, macPar, 6) == 0;
  // Cualquier trama del par enlazado cuenta como señal de vida
  if (esDelPar) {
    tUltimoLatidoRecibido = millis();
    if (msg.tipo == MSG_HEARTBEAT) {
      alarmaRemota = (msg.alarma != 0);
      valorRemoto = msg.valor;
    }
  }
  // Lo relacionado con el enlace se procesa en loop() (aquí no se puede registrar peers ni enviar).
  // Los latidos del par ya enlazado no hace falta pasarlos.
  if (!candidatoPendiente && !(esDelPar && msg.tipo == MSG_HEARTBEAT)) {
    memcpy(macCandidato, origen, 6);
    candidatoTipo = msg.tipo;
    candidatoPendiente = true;
  }
  portEXIT_CRITICAL(&muxRx);
}

void registrarPeer(const uint8_t* mac) {
  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, mac, 6);
  peerInfo.channel = 0;
  peerInfo.encrypt = false;
  if (!esp_now_is_peer_exist(mac)) {
    esp_now_add_peer(&peerInfo);
  }
}

void enviarMensaje(const uint8_t* destino, TipoMensaje tipo, bool alarma, int valor = 0) {
  Mensaje msg;
  msg.tipo = tipo;
  msg.alarma = alarma ? 1 : 0;
  msg.valor = (int16_t)valor;
  esp_now_send(destino, (uint8_t*)&msg, sizeof(Mensaje));
}

void formatearMac(const uint8_t* mac, char* destino) {  // destino: al menos 18 bytes
  snprintf(destino, 18, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

void imprimirMac(const uint8_t* mac) {
  char texto[18];
  formatearMac(mac, texto);
  Serial.print(texto);
}

// ---------- Estado para la web ----------

const char* nombreModo() {
  switch (modoActual) {
    case BUSCANDO:     return "BUSCANDO";
    case COLABORATIVO: return soyLider ? "LIDER" : "SEGUIDOR";
    default:           return "AUTONOMO";
  }
}

// Escribe un nodo en formato JSON; devuelve los caracteres escritos
int nodoJson(char* destino, size_t tam, const char* mac, const char* rol, bool alarma,
             const char* sensor, int valor, bool laser, long latidoMs) {
  int n = snprintf(destino, tam,
                   "{\"mac\":\"%s\",\"rol\":\"%s\",\"alarma\":%s,\"sensor\":\"%s\","
                   "\"valor\":%d,\"laser\":%s,\"latidoMs\":%ld}",
                   mac, rol, alarma ? "true" : "false", sensor, valor, laser ? "true" : "false", latidoMs);
  return (n < 0 || (size_t)n >= tam) ? (int)tam - 1 : n;
}

// JSON que se publica en <prefijo>/estado: el estado del sistema y la lista de nodos.
// Con un par enlazado incluye los dos nodos; el del par llega en sus latidos.
void estadoJson(char* json, size_t tam) {
  bool enlazado, remota;
  int valorPar;
  unsigned long tUltimo;
  uint8_t mac[6];
  portENTER_CRITICAL(&muxRx);
  enlazado = parValido;
  remota = alarmaRemota;
  valorPar = valorRemoto;
  tUltimo = tUltimoLatidoRecibido;
  memcpy(mac, macPar, 6);
  portEXIT_CRITICAL(&muxRx);

  bool colaborativo = (modoActual == COLABORATIVO && enlazado);
  const char* modoSistema = modoActual == BUSCANDO ? "BUSCANDO" : colaborativo ? "COLABORATIVO" : "AUTONOMO";

  // Sensor propio: el seguidor usa la LDR, el nodo autónomo el ultrasonidos, el líder ninguno
  const char* sensorPropio = "";
  if (modoActual == AUTONOMO) sensorPropio = "Distancia";
  else if (colaborativo && !soyLider) sensorPropio = "LDR";
  bool alarmaPropia = sensorPropio[0] != '\0' && alarmaActual;

  char texto[18];
  size_t n = snprintf(json, tam, "{\"modo\":\"%s\",\"alarma\":%s,\"nodos\":[",
                      modoSistema, alarmaActual ? "true" : "false");

  formatearMac(macPropia, texto);
  n += nodoJson(json + n, tam - n, texto, nombreModo(), alarmaPropia,
                sensorPropio, valorSensorActual, colaborativo && soyLider, -1);

  if (colaborativo) {
    formatearMac(mac, texto);
    n += snprintf(json + n, tam - n, ",");
    n += nodoJson(json + n, tam - n, texto, soyLider ? "SEGUIDOR" : "LIDER", remota,
                  soyLider ? "LDR" : "", valorPar, !soyLider, (long)(millis() - tUltimo));
  }
  snprintf(json + n, tam - n, "]}");
}

// Conecta con el router. ESP-NOW pasa a usar el canal del router, así que los dos nodos
// deben conectarse a la misma red. Sin SSID se queda en CANAL_SIN_ROUTER y no hay MQTT.
void conectarWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // sin ahorro de energía: evita perder tramas ESP-NOW
  if (strlen(WIFI_SSID) == 0) {
    WiFi.disconnect();
    esp_wifi_set_channel(CANAL_SIN_ROUTER, WIFI_SECOND_CHAN_NONE);
    Serial.println("[WIFI] Sin router configurado: MQTT desactivado");
    return;
  }
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_CLAVE);
  Serial.printf("[WIFI] Conectando a \"%s\"", WIFI_SSID);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < TIMEOUT_WIFI_MS) {
    delay(250);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf(" OK, IP %s, canal %d\n", WiFi.localIP().toString().c_str(), (int)WiFi.channel());
  } else {
    Serial.println(" sin conexion; se reintentara en segundo plano");
  }
}

// ---------- Transiciones de estado ----------

void entrarBusqueda() {
  portENTER_CRITICAL(&muxRx);
  parValido = false;
  candidatoPendiente = false;
  portEXIT_CRITICAL(&muxRx);

  hayOferta = false;
  sensores.setLaser(false);
  sensores.setBuzzer(false);
  tInicioBusqueda = millis();
  modoActual = BUSCANDO;
  Serial.println("[CLUSTER] Buscando par...");
}

void entrarAutonomo() {
  portENTER_CRITICAL(&muxRx);
  parValido = false;
  portEXIT_CRITICAL(&muxRx);

  sensores.setLaser(false);
  modoActual = AUTONOMO;
  Serial.println("[CLUSTER] Modo AUTONOMO");
}

void entrarColaborativo(const uint8_t* mac) {
  portENTER_CRITICAL(&muxRx);
  memcpy(macPar, mac, 6);
  parValido = true;
  tUltimoLatidoRecibido = millis();
  alarmaRemota = false;
  portEXIT_CRITICAL(&muxRx);

  hayOferta = false;
  soyLider = esLider(macPropia, mac);
  sensores.setLaser(soyLider);
  sensores.setBuzzer(false);
  alarmaLocalAnterior = false;
  modoActual = COLABORATIVO;

  enviarMensaje(mac, MSG_HEARTBEAT, false);
  tUltimoLatidoEnviado = millis();

  Serial.print("[CLUSTER] Enlazado con ");
  imprimirMac(mac);
  Serial.println(soyLider ? " -> rol LIDER (laser ON)" : " -> rol SEGUIDOR (vigila LDR)");
}

// Atiende una trama de enlace apuntada por el callback (saludo en tres pasos, ver ClusterProtocol.h)
void procesarCandidato() {
  uint8_t mac[6];
  uint8_t tipo;

  portENTER_CRITICAL(&muxRx);
  if (!candidatoPendiente) {
    portEXIT_CRITICAL(&muxRx);
    return;
  }
  memcpy(mac, macCandidato, 6);
  tipo = candidatoTipo;
  candidatoPendiente = false;
  portEXIT_CRITICAL(&muxRx);

  if (modoActual == COLABORATIVO) {
    // Ya enlazados: solo se atiende al propio par si se ha reiniciado y vuelve a buscar.
    // No se crea oferta: al recibir nuestra respuesta, él se enlaza y nos envía latidos.
    if (tipo == MSG_DESCUBRIMIENTO && memcmp(mac, macPar, 6) == 0) {
      enviarMensaje(mac, MSG_RESPUESTA, false);
    }
    return;
  }

  bool ofertaVigente = hayOferta && (millis() - tOferta < TIMEOUT_OFERTA_MS);
  bool esMiOferta = ofertaVigente && memcmp(mac, macOferta, 6) == 0;

  // Comprometidos con un nodo: ignorar a los demás hasta que la oferta caduque
  if (ofertaVigente && !esMiOferta) return;

  switch (tipo) {
    case MSG_DESCUBRIMIENTO:
      // Paso 2: ofrecerse SIN enlazar todavía (no se toca el modo ni el láser)
      registrarPeer(mac);
      enviarMensaje(mac, MSG_RESPUESTA, false);
      memcpy(macOferta, mac, 6);
      hayOferta = true;
      tOferta = millis();
      break;

    case MSG_RESPUESTA:
      // Paso 3: aceptar al primero que responde. entrarColaborativo() envía
      // de inmediato el latido que le confirma el enlace.
      registrarPeer(mac);
      entrarColaborativo(mac);
      break;

    case MSG_HEARTBEAT:
      // Paso 4: el nodo al que nos ofrecimos nos ha aceptado
      if (esMiOferta) entrarColaborativo(mac);
      break;
  }
}

// ---------- Programa principal ----------

void setup() {
  Serial.begin(115200);

  pinMode(PIN_BOTON, INPUT_PULLUP);
  sensores.begin();
  pantalla.begin();

  // Primero el Wi-Fi: fija el canal que usará ESP-NOW
  conectarWifi();
  esp_wifi_get_mac(WIFI_IF_STA, macPropia);
  Serial.print("[CLUSTER] MAC propia: ");
  imprimirMac(macPropia);
  Serial.println();

  mqtt.begin(macPropia);

  if (esp_now_init() == ESP_OK) {
    registrarPeer(broadcastAddress);
    esp_now_register_recv_cb(alRecibirDatos);
  } else {
    Serial.println("[CLUSTER] Error iniciando ESP-NOW");
  }

  entrarBusqueda();
}

void loop() {
  // Flanco de bajada del botón, o comando "buscar" por MQTT: forzar nueva búsqueda
  int estadoBoton = digitalRead(PIN_BOTON);
  if ((estadoBoton == LOW && estadoBotonAnterior == HIGH) || mqtt.comandoBuscar()) {
    entrarBusqueda();
  }
  estadoBotonAnterior = estadoBoton;

  procesarCandidato();

  switch (modoActual) {
    case BUSCANDO: {
      enviarMensaje(broadcastAddress, MSG_DESCUBRIMIENTO, false);
      alarmaActual = false;
      valorSensorActual = 0;
      pantalla.mostrar("BUSCANDO", false, 0);
      if (millis() - tInicioBusqueda >= TIMEOUT_BUSQUEDA_MS) {
        entrarAutonomo();
      }
      delay(80);
      break;
    }

    case COLABORATIVO: {
      unsigned long tUltimo;
      bool remota;
      portENTER_CRITICAL(&muxRx);
      tUltimo = tUltimoLatidoRecibido;
      remota = alarmaRemota;
      portEXIT_CRITICAL(&muxRx);

      // Watchdog: el par ha dejado de responder
      if (millis() - tUltimo > TIMEOUT_LATIDO_MS) {
        Serial.println("[CLUSTER] Timeout de latidos: par no disponible");
        entrarAutonomo();
        break;
      }

      int lecturaLDR = 0;
      bool alarmaLocal = false;
      bool alarma;
      if (soyLider) {
        alarma = remota;  // El líder emite el láser y replica la alarma del seguidor
      } else {
        alarmaLocal = sensores.verificarCorteLaser(lecturaLDR);
        alarma = alarmaLocal;
      }

      // Latido periódico, o inmediato si cambia el estado de alarma local
      if (millis() - tUltimoLatidoEnviado >= PERIODO_LATIDO_MS || alarmaLocal != alarmaLocalAnterior) {
        enviarMensaje(macPar, MSG_HEARTBEAT, alarmaLocal, lecturaLDR);  // el seguidor informa al líder
        tUltimoLatidoEnviado = millis();
      }
      alarmaLocalAnterior = alarmaLocal;

      alarmaActual = alarma;
      valorSensorActual = lecturaLDR;
      sensores.setBuzzer(alarma);
      pantalla.mostrar(soyLider ? "LIDER" : "SEGUIDOR", alarma, lecturaLDR);
      delay(60);
      break;
    }

    case AUTONOMO: {
      long distancia = sensores.medirDistanciaUltrasonidos();
      bool alarma = (distancia < sensores.UMBRAL_DISTANCIA_CM);
      alarmaActual = alarma;
      valorSensorActual = (int)distancia;
      sensores.setBuzzer(alarma);
      pantalla.mostrar("AUTONOMO", alarma, (int)distancia);
      delay(80);
      break;
    }
  }

  // Publicación centralizada: publica el líder o un nodo solo; el seguidor no
  static char json[TAM_JSON];
  estadoJson(json, sizeof(json));
  bool publico = !(modoActual == COLABORATIVO && !soyLider);
  mqtt.actualizar(json, alarmaActual, publico);
}
