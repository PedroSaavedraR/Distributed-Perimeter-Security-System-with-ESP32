#pragma once
// Copia este archivo como "secretos.h" en la misma carpeta y rellena tus datos.
// secretos.h está en .gitignore: no se sube al repositorio.

// Red Wi-Fi con acceso a internet. Los dos nodos deben conectarse a la misma red,
// porque ESP-NOW funciona en el canal del router.
// Déjalo vacío ("") para funcionar sin router: ESP-NOW usa el canal 1 y no hay MQTT.
#define WIFI_SSID   "TuRedWiFi"
#define WIFI_CLAVE  "TuClaveWiFi"

// Broker MQTT
#define MQTT_BROKER "broker.hivemq.com"
#define MQTT_PUERTO 1883

// Prefijo de todos los temas. En un broker público cualquiera que lo conozca puede leer
// los mensajes y enviar comandos: usa uno largo y aleatorio.
#define MQTT_PREFIJO "perimetro-CAMBIAME"
