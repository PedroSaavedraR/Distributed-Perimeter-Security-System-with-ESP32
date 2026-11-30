#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include "ClusterProtocol.h"
#include "Pantalla.h"
#include "Sensores.h"

// Hardware e instancias
GestorPantalla pantalla;
GestorSensores sensores;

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
    if (msg.tipo == MSG_HEARTBEAT) alarmaRemota = (msg.alarma != 0);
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

void enviarMensaje(const uint8_t* destino, TipoMensaje tipo, bool alarma) {
  Mensaje msg;
  msg.tipo = tipo;
  msg.alarma = alarma ? 1 : 0;
  esp_now_send(destino, (uint8_t*)&msg, sizeof(Mensaje));
}

void imprimirMac(const uint8_t* mac) {
  Serial.printf("%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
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

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_get_mac(WIFI_IF_STA, macPropia);
  Serial.print("[CLUSTER] MAC propia: ");
  imprimirMac(macPropia);
  Serial.println();

  if (esp_now_init() == ESP_OK) {
    registrarPeer(broadcastAddress);
    esp_now_register_recv_cb(alRecibirDatos);
  } else {
    Serial.println("[CLUSTER] Error iniciando ESP-NOW");
  }

  entrarBusqueda();
}

void loop() {
  // Flanco de bajada del botón: forzar nueva búsqueda
  int estadoBoton = digitalRead(PIN_BOTON);
  if (estadoBoton == LOW && estadoBotonAnterior == HIGH) {
    entrarBusqueda();
  }
  estadoBotonAnterior = estadoBoton;

  procesarCandidato();

  switch (modoActual) {
    case BUSCANDO: {
      enviarMensaje(broadcastAddress, MSG_DESCUBRIMIENTO, false);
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
        enviarMensaje(macPar, MSG_HEARTBEAT, alarmaLocal);
        tUltimoLatidoEnviado = millis();
      }
      alarmaLocalAnterior = alarmaLocal;

      sensores.setBuzzer(alarma);
      pantalla.mostrar(soyLider ? "LIDER" : "SEGUIDOR", alarma, lecturaLDR);
      delay(60);
      break;
    }

    case AUTONOMO: {
      long distancia = sensores.medirDistanciaUltrasonidos();
      bool alarma = (distancia < sensores.UMBRAL_DISTANCIA_CM);
      sensores.setBuzzer(alarma);
      pantalla.mostrar("AUTONOMO", alarma, (int)distancia);
      delay(80);
      break;
    }
  }
}
