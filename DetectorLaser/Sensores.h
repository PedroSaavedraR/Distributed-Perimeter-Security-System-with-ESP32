#pragma once
#include <Arduino.h>
#include <Preferences.h>

class GestorSensores {
public:
  // La LDR debe ir en un pin ADC1: ADC2 (p. ej. GPIO 4) no se puede leer con Wi-Fi/ESP-NOW activo.
  const int PIN_LDR     = 34;  // ADC1, solo entrada
  const int PIN_LASER   = 18;
  const int PIN_BUZZER  = 15;
  const int PIN_US_TRIG = 19;
  const int PIN_US_ECHO = 23;

  // Umbral de la LDR: por debajo = haz cortado = alarma. Cada nodo guarda el suyo en la flash
  // (NVS) con el modo calibración; si nunca se ha calibrado se usa este valor por defecto.
  static const int UMBRAL_LASER_DEFECTO = 2900;
  // Diferencia mínima entre "haz recibido" y "haz cortado" para aceptar una calibración
  static const int DIFERENCIA_MINIMA_CALIBRACION = 300;
  const int UMBRAL_DISTANCIA_CM = 80;

  int umbralLaser = UMBRAL_LASER_DEFECTO;

  void begin() {
    pinMode(PIN_LDR, INPUT);
    pinMode(PIN_LASER, OUTPUT);
    pinMode(PIN_BUZZER, OUTPUT);
    pinMode(PIN_US_TRIG, OUTPUT);
    pinMode(PIN_US_ECHO, INPUT);

    digitalWrite(PIN_LASER, LOW);
    digitalWrite(PIN_BUZZER, LOW);
    digitalWrite(PIN_US_TRIG, LOW);

    Preferences prefs;
    prefs.begin("detector", true);  // solo lectura
    umbralLaser = prefs.getInt("umbral", UMBRAL_LASER_DEFECTO);
    prefs.end();
  }

  void guardarUmbral(int umbral) {
    umbralLaser = umbral;
    Preferences prefs;
    prefs.begin("detector", false);
    prefs.putInt("umbral", umbral);
    prefs.end();
  }

  // Media de varias lecturas: más estable para calibrar y alinear
  int leerLDRPromedio(int muestras = 16) {
    long suma = 0;
    for (int i = 0; i < muestras; i++) suma += analogRead(PIN_LDR);
    return (int)(suma / muestras);
  }

  bool verificarCorteLaser(int &valorLeido) {
    valorLeido = analogRead(PIN_LDR);
    return (valorLeido < umbralLaser);
  }

  long medirDistanciaUltrasonidos() {
    digitalWrite(PIN_US_TRIG, LOW);
    delayMicroseconds(2);
    digitalWrite(PIN_US_TRIG, HIGH);
    delayMicroseconds(10);
    digitalWrite(PIN_US_TRIG, LOW);

    long duracion = pulseIn(PIN_US_ECHO, HIGH, 25000);
    if (duracion == 0) return 999;
    return duracion * 0.034 / 2;
  }

  void setBuzzer(bool encendido) {
    digitalWrite(PIN_BUZZER, encendido ? HIGH : LOW);
  }

  void setLaser(bool encendido) {
    digitalWrite(PIN_LASER, encendido ? HIGH : LOW);
  }
};
