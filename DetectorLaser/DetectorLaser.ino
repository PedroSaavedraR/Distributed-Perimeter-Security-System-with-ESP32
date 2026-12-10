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
enum ModoOperacion { BUSCANDO, COLABORATIVO, AUTONOMO, CALIBRANDO };
ModoOperacion modoActual = BUSCANDO;

// Red
uint8_t macPropia[6];
uint8_t broadcastAddress[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
bool soyLider = false;

// Tiempos y estado del bucle principal
unsigned long tInicioBusqueda = 0;
unsigned long tUltimaRebusqueda = 0;  // último descubrimiento enviado en modo autónomo
unsigned long tUltimoLatidoEnviado = 0;
bool alarmaLocalAnterior = false;
int estadoBotonAnterior = HIGH;
unsigned long tUltimaPulsacion = 0;
const unsigned long ANTIRREBOTE_MS = 250;

// Modo calibración (botón de GPIO 12). Fase 1: medir con el haz recibido; fase 2: con el haz
// cortado; fase 3: mostrar el resultado unos segundos y volver a buscar par.
int faseCalibracion = 1;
int luzCalibracion = 0;
unsigned long tResultadoCalibracion = 0;
const unsigned long DURACION_RESULTADO_MS = 4000;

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
uint32_t uptimeRemoto = 0;      // antigüedad del par según su última trama
unsigned long tUptimeRemoto = 0; // cuándo recibimos esa trama (para extrapolar)
bool candidatoPendiente = false;
uint8_t candidatoTipo = 0;
uint8_t macCandidato[6];
uint32_t candidatoUptime = 0;
unsigned long tCandidato = 0;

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
    uptimeRemoto = msg.uptime;
    tUptimeRemoto = millis();
  }
  // Lo relacionado con el enlace se procesa en loop() (aquí no se puede registrar peers ni enviar).
  // Los latidos del par ya enlazado no hace falta pasarlos.
  if (!candidatoPendiente && !(esDelPar && msg.tipo == MSG_HEARTBEAT)) {
    memcpy(macCandidato, origen, 6);
    candidatoTipo = msg.tipo;
    candidatoUptime = msg.uptime;
    tCandidato = millis();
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
  msg.uptime = millis();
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
    case CALIBRANDO:   return "CALIBRANDO";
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
  const char* modoSistema = modoActual == BUSCANDO   ? "BUSCANDO"
                          : modoActual == CALIBRANDO ? "CALIBRANDO"
                          : colaborativo             ? "COLABORATIVO" : "AUTONOMO";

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
  tUltimaRebusqueda = millis();
  Serial.println("[CLUSTER] Modo AUTONOMO");
}

// Aplica el rol: el líder emite el láser, el seguidor vigila con la LDR
void aplicarRol(bool lider) {
  soyLider = lider;
  sensores.setLaser(lider);
  sensores.setBuzzer(false);
  alarmaLocalAnterior = false;
}

// uptimePar: antigüedad del par tal como llegó en su trama; tRecibido: cuándo llegó
void entrarColaborativo(const uint8_t* mac, uint32_t uptimePar, unsigned long tRecibido) {
  portENTER_CRITICAL(&muxRx);
  memcpy(macPar, mac, 6);
  parValido = true;
  tUltimoLatidoRecibido = millis();
  alarmaRemota = false;
  uptimeRemoto = uptimePar;
  tUptimeRemoto = tRecibido;
  portEXIT_CRITICAL(&muxRx);

  hayOferta = false;
  uint32_t uptimeParAhora = uptimePar + (millis() - tRecibido);
  aplicarRol(esLider(millis(), macPropia, uptimeParAhora, mac));
  modoActual = COLABORATIVO;

  enviarMensaje(mac, MSG_HEARTBEAT, false);
  tUltimoLatidoEnviado = millis();

  Serial.print("[CLUSTER] Enlazado con ");
  imprimirMac(mac);
  Serial.printf(" (encendido: yo %lus, par %lus)", millis() / 1000, (unsigned long)(uptimeParAhora / 1000));
  Serial.println(soyLider ? " -> rol LIDER (laser ON)" : " -> rol SEGUIDOR (vigila LDR)");
}

// Modo calibración: el nodo sale del clúster y enciende su láser. Si se pone a calibrar
// el otro nodo a la vez, los dos láseres quedan encendidos y se alinean los dos haces.
void entrarCalibracion() {
  portENTER_CRITICAL(&muxRx);
  parValido = false;
  candidatoPendiente = false;
  portEXIT_CRITICAL(&muxRx);

  hayOferta = false;
  sensores.setLaser(true);
  sensores.setBuzzer(false);
  faseCalibracion = 1;
  modoActual = CALIBRANDO;
  Serial.printf("[CALIBRACION] Inicio (umbral actual %d). Apunta el haz a la LDR y pulsa el boton\n",
                sensores.umbralLaser);
}

// Cada pulsación del botón en modo calibración avanza una fase
void avanzarCalibracion() {
  if (faseCalibracion == 1) {
    luzCalibracion = sensores.leerLDRPromedio(64);
    faseCalibracion = 2;
    Serial.printf("[CALIBRACION] Haz recibido: %d. Corta el haz y pulsa el boton\n", luzCalibracion);
  } else if (faseCalibracion == 2) {
    int oscuro = sensores.leerLDRPromedio(64);
    bool correcta = (luzCalibracion - oscuro) >= GestorSensores::DIFERENCIA_MINIMA_CALIBRACION;
    int umbral = (luzCalibracion + oscuro) / 2;
    if (correcta) {
      sensores.guardarUmbral(umbral);
      Serial.printf("[CALIBRACION] Haz cortado: %d -> umbral %d guardado\n", oscuro, umbral);
    } else {
      Serial.printf("[CALIBRACION] Haz cortado: %d. Diferencia menor que %d: se mantiene el umbral %d\n",
                    oscuro, GestorSensores::DIFERENCIA_MINIMA_CALIBRACION, sensores.umbralLaser);
    }
    pantalla.mostrarResultadoCalibracion(correcta, luzCalibracion, oscuro, umbral);
    faseCalibracion = 3;
    tResultadoCalibracion = millis();
  } else {
    entrarBusqueda();  // pulsar durante el resultado: salir ya
  }
}

// Atiende una trama de enlace apuntada por el callback (saludo en tres pasos, ver ClusterProtocol.h)
void procesarCandidato() {
  uint8_t mac[6];
  uint8_t tipo;
  uint32_t uptime;
  unsigned long tRecibido;

  portENTER_CRITICAL(&muxRx);
  if (!candidatoPendiente) {
    portEXIT_CRITICAL(&muxRx);
    return;
  }
  memcpy(mac, macCandidato, 6);
  tipo = candidatoTipo;
  uptime = candidatoUptime;
  tRecibido = tCandidato;
  candidatoPendiente = false;
  portEXIT_CRITICAL(&muxRx);

  if (modoActual == CALIBRANDO) return;  // fuera del clúster mientras se calibra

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
      entrarColaborativo(mac, uptime, tRecibido);
      break;

    case MSG_HEARTBEAT:
      // Paso 4: el nodo al que nos ofrecimos nos ha aceptado
      if (esMiOferta) entrarColaborativo(mac, uptime, tRecibido);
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
  // Botón (flanco de bajada): entrar en calibración o avanzar a la siguiente fase
  int estadoBoton = digitalRead(PIN_BOTON);
  if (estadoBoton == LOW && estadoBotonAnterior == HIGH && millis() - tUltimaPulsacion > ANTIRREBOTE_MS) {
    tUltimaPulsacion = millis();
    if (modoActual == CALIBRANDO) avanzarCalibracion();
    else entrarCalibracion();
  }
  estadoBotonAnterior = estadoBoton;

  // Comando "buscar" por MQTT: forzar nueva búsqueda (también sale de la calibración)
  if (mqtt.comandoBuscar()) {
    entrarBusqueda();
  }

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
      unsigned long tUltimo, tUptime;
      uint32_t uptimePar;
      bool remota;
      portENTER_CRITICAL(&muxRx);
      tUltimo = tUltimoLatidoRecibido;
      remota = alarmaRemota;
      uptimePar = uptimeRemoto;
      tUptime = tUptimeRemoto;
      portEXIT_CRITICAL(&muxRx);

      // Watchdog: el par ha dejado de responder
      if (millis() - tUltimo > TIMEOUT_LATIDO_MS) {
        Serial.println("[CLUSTER] Timeout de latidos: par no disponible");
        entrarAutonomo();
        break;
      }

      // Revisar el rol con la antigüedad que anuncia el par en cada latido. Normalmente no
      // cambia; sí cuando el par se ha reiniciado y vuelto a enlazar antes de que saltara el
      // timeout: su tiempo encendido vuelve a empezar y el liderazgo pasa a este nodo.
      bool liderAhora = esLider(millis(), macPropia, uptimePar + (millis() - tUptime), macPar);
      if (liderAhora != soyLider) {
        aplicarRol(liderAhora);
        Serial.println(soyLider ? "[CLUSTER] Cambio de rol -> LIDER (laser ON)"
                                : "[CLUSTER] Cambio de rol -> SEGUIDOR (vigila LDR)");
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

    case CALIBRANDO: {
      alarmaActual = false;
      if (faseCalibracion == 3) {
        // La pantalla de resultado ya está dibujada; volver al clúster al cabo de unos segundos
        if (millis() - tResultadoCalibracion >= DURACION_RESULTADO_MS) entrarBusqueda();
      } else {
        int lectura = sensores.leerLDRPromedio();
        valorSensorActual = lectura;
        pantalla.mostrarCalibracion(faseCalibracion, lectura, sensores.umbralLaser, luzCalibracion);
      }
      delay(50);
      break;
    }

    case AUTONOMO: {
      // Rebúsqueda periódica: si el enlace se perdió sin que nadie se reiniciara, ningún nodo
      // volvería a buscar. Un descubrimiento suelto basta: si el otro nodo está en autónomo,
      // se ofrece con MSG_RESPUESTA y procesarCandidato() completa el enlace sin salir de aquí.
      if (millis() - tUltimaRebusqueda >= PERIODO_REBUSQUEDA_MS) {
        enviarMensaje(broadcastAddress, MSG_DESCUBRIMIENTO, false);
        tUltimaRebusqueda = millis();
      }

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
  // Mientras se calibra el nodo tampoco publica: está fuera del clúster
  bool publico = !(modoActual == COLABORATIVO && !soyLider) && modoActual != CALIBRANDO;
  mqtt.actualizar(json, alarmaActual, publico);
}
