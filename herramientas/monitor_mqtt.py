"""Monitor MQTT de depuración, sin dependencias (solo la biblioteca estándar de Python).

Lee el broker, el puerto y el prefijo de DetectorLaser/secretos.h, se suscribe a
<prefijo>/# y muestra cada mensaje con la hora. El JSON de <prefijo>/estado se
resume en una línea por nodo.

Uso:
    python herramientas/monitor_mqtt.py            # ver todo
    python herramientas/monitor_mqtt.py --crudo    # ver el JSON tal cual
    python herramientas/monitor_mqtt.py --buscar   # enviar el comando "buscar" y salir
"""
import json
import os
import re
import socket
import struct
import sys
import time

RAIZ = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SECRETOS = os.path.join(RAIZ, "DetectorLaser", "secretos.h")


def leer_config():
    try:
        texto = open(SECRETOS, encoding="utf-8").read()
    except FileNotFoundError:
        sys.exit(f"No encuentro {SECRETOS}: copia secretos.example.h como secretos.h")
    def valor(nombre):
        m = re.search(r'#define\s+' + nombre + r'\s+"?([^"\n]*)"?', texto)
        return m.group(1).strip() if m else None
    return valor("MQTT_BROKER"), int(valor("MQTT_PUERTO") or 1883), valor("MQTT_PREFIJO")


# ---------- MQTT 3.1.1 mínimo ----------

def longitud_restante(n):
    salida = bytearray()
    while True:
        byte, n = n % 128, n // 128
        salida.append(byte | (0x80 if n else 0))
        if not n:
            return bytes(salida)


def cadena(s):
    b = s.encode()
    return struct.pack("!H", len(b)) + b


def paquete(tipo, cuerpo):
    return bytes([tipo]) + longitud_restante(len(cuerpo)) + cuerpo


def leer_exacto(sock, n):
    datos = b""
    while len(datos) < n:
        trozo = sock.recv(n - len(datos))
        if not trozo:
            raise ConnectionError("el broker cerró la conexión")
        datos += trozo
    return datos


def leer_paquete(sock):
    cabecera = leer_exacto(sock, 1)[0]
    mult, longitud = 1, 0
    while True:
        b = leer_exacto(sock, 1)[0]
        longitud += (b & 0x7F) * mult
        mult *= 128
        if not b & 0x80:
            break
    return cabecera, leer_exacto(sock, longitud)


def conectar(broker, puerto):
    sock = socket.create_connection((broker, puerto), timeout=10)
    id_cliente = f"monitor-pc-{os.getpid()}"
    cuerpo = cadena("MQTT") + bytes([4, 0x02]) + struct.pack("!H", 30) + cadena(id_cliente)
    sock.sendall(paquete(0x10, cuerpo))
    cab, datos = leer_paquete(sock)
    if cab >> 4 != 2 or datos[1] != 0:
        raise ConnectionError(f"CONNACK rechazado (código {datos[1] if len(datos) > 1 else '?'})")
    return sock


# ---------- Presentación ----------

def resumen_estado(payload):
    try:
        e = json.loads(payload)
    except ValueError:
        return payload
    lineas = [f"modo={e.get('modo')}  alarma={'SI' if e.get('alarma') else 'no'}  nodos={len(e.get('nodos', []))}"]
    for n in e.get("nodos", []):
        partes = [f"{n.get('rol', '?'):9}", n.get("mac", "")]
        if n.get("sensor"):
            partes.append(f"{n['sensor']}={n.get('valor')}")
        partes.append("laser=ON" if n.get("laser") else "laser=off")
        partes.append("ALARMA" if n.get("alarma") else "ok")
        if n.get("latidoMs", -1) >= 0:
            partes.append(f"latido hace {n['latidoMs']} ms")
        lineas.append("    " + "  ".join(partes))
    return "\n".join(lineas)


def main():
    broker, puerto, prefijo = leer_config()
    crudo = "--crudo" in sys.argv

    if "--buscar" in sys.argv:
        sock = conectar(broker, puerto)
        sock.sendall(paquete(0x30, cadena(f"{prefijo}/cmd") + b"buscar"))
        sock.sendall(b"\xe0\x00")  # DISCONNECT
        print(f"Enviado 'buscar' a {prefijo}/cmd")
        return

    while True:
        try:
            print(f"Conectando a {broker}:{puerto}, tema {prefijo}/# ...")
            sock = conectar(broker, puerto)
            sock.sendall(paquete(0x82, struct.pack("!H", 1) + cadena(f"{prefijo}/#") + b"\x00"))
            print("Conectado. Ctrl+C para salir.\n")
            sock.settimeout(1)
            ultimo_ping = time.time()
            while True:
                if time.time() - ultimo_ping > 20:
                    sock.sendall(b"\xc0\x00")  # PINGREQ
                    ultimo_ping = time.time()
                try:
                    cab, datos = leer_paquete(sock)
                except socket.timeout:
                    continue
                if cab >> 4 != 3:  # solo PUBLISH
                    continue
                largo = struct.unpack("!H", datos[:2])[0]
                tema = datos[2:2 + largo].decode(errors="replace")
                inicio = 2 + largo + (2 if (cab >> 1) & 0x03 else 0)
                payload = datos[inicio:].decode(errors="replace")
                retenido = " (retenido)" if cab & 0x01 else ""
                corto = tema[len(prefijo) + 1:] if tema.startswith(prefijo + "/") else tema
                hora = time.strftime("%H:%M:%S")
                if corto == "estado" and not crudo:
                    print(f"[{hora}] estado{retenido}: {resumen_estado(payload)}")
                else:
                    print(f"[{hora}] {corto}{retenido}: {payload}")
        except KeyboardInterrupt:
            print("\nSaliendo")
            return
        except (OSError, ConnectionError) as err:
            print(f"Conexión perdida ({err}); reintento en 3 s")
            time.sleep(3)


if __name__ == "__main__":
    main()
