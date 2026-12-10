#pragma once
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#define ANCHO_PANTALLA 128
#define ALTO_PANTALLA  64
#define DIRECCION_OLED 0x3C 

class GestorPantalla {
public:
  GestorPantalla() : _display(ANCHO_PANTALLA, ALTO_PANTALLA, &Wire, -1) {}

  bool begin() {
    Wire.begin(21, 22); // Pines nativos I2C
    return _display.begin(SSD1306_SWITCHCAPVCC, DIRECCION_OLED);
  }

  void mostrar(const char* modo, bool alarma, int valorSensor) {
    _display.clearDisplay();
    _display.setTextColor(SSD1306_WHITE);

    // Cabecera: Modo actual
    _display.setTextSize(1);
    _display.setCursor(0, 0);
    _display.print("MODO: ");
    _display.println(modo);
    _display.drawLine(0, 10, 127, 10, SSD1306_WHITE);

    // Estado central: ALARMA o VIGILANDO
    _display.setCursor(0, 18);
    _display.setTextSize(2);
    if (alarma) {
      _display.println("ALARMA!");
    } else {
      _display.println("VIGILANDO");
    }

    // Datos del sensor según modo
    _display.setTextSize(1);
    _display.setCursor(0, 48);
    if (strcmp(modo, "SEGUIDOR") == 0) {
      _display.print("LDR: ");
      _display.print(valorSensor);
    } else if (strcmp(modo, "LIDER") == 0) {
      _display.print("Laser: ON");
    } else if (strcmp(modo, "AUTONOMO") == 0) {
      _display.print("Distancia: ");
      _display.print(valorSensor);
      _display.print(" cm");
    } else {
      _display.println("Buscando red...");
    }

    _display.display();
  }

  // Pantalla del modo calibración. fase: 1 = haz recibido, 2 = haz cortado.
  // Muestra la lectura en grande y una barra 0..4095 con una marca en el umbral actual,
  // para alinear el haz buscando el valor máximo.
  void mostrarCalibracion(int fase, int lectura, int umbral, int luzMedida) {
    _display.clearDisplay();
    _display.setTextColor(SSD1306_WHITE);

    _display.setTextSize(1);
    _display.setCursor(0, 0);
    _display.print(fase == 1 ? "CALIBRAR 1/2: HAZ" : "CALIBRAR 2/2: CORTE");
    _display.drawLine(0, 10, 127, 10, SSD1306_WHITE);

    _display.setTextSize(3);
    _display.setCursor(0, 15);
    _display.print(lectura);

    // Barra de nivel con marca del umbral
    const int yBarra = 41, altoBarra = 8;
    _display.drawRect(0, yBarra, 128, altoBarra, SSD1306_WHITE);
    int relleno = map(constrain(lectura, 0, 4095), 0, 4095, 0, 126);
    _display.fillRect(1, yBarra + 1, relleno, altoBarra - 2, SSD1306_WHITE);
    int xUmbral = map(constrain(umbral, 0, 4095), 0, 4095, 0, 127);
    _display.drawLine(xUmbral, yBarra - 3, xUmbral, yBarra + altoBarra + 2, SSD1306_INVERSE);

    _display.setTextSize(1);
    _display.setCursor(0, 54);
    if (fase == 1) {
      _display.print("Apunta el haz y pulsa");
    } else {
      _display.print("Tapa y pulsa (L=");
      _display.print(luzMedida);
      _display.print(")");
    }
    _display.display();
  }

  void mostrarResultadoCalibracion(bool correcta, int luz, int oscuro, int umbral) {
    _display.clearDisplay();
    _display.setTextColor(SSD1306_WHITE);
    _display.setTextSize(1);
    _display.setCursor(0, 0);
    _display.print("CALIBRACION");
    _display.drawLine(0, 10, 127, 10, SSD1306_WHITE);

    _display.setCursor(0, 16);
    _display.print("Haz:   ");
    _display.println(luz);
    _display.print("Corte: ");
    _display.println(oscuro);

    _display.setCursor(0, 40);
    _display.setTextSize(2);
    if (correcta) {
      _display.print("U=");
      _display.print(umbral);
    } else {
      _display.print("ERROR");
    }
    _display.setTextSize(1);
    _display.setCursor(0, 57);
    _display.print(correcta ? "Guardado" : "Poca diferencia");
    _display.display();
  }

private:
  Adafruit_SSD1306 _display;
};