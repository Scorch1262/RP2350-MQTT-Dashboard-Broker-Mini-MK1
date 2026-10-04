# MQTT-Monitor-Dashboard-RP2350

Firmware-Version von **MQTT-Monitor-Dashboard-MK1** für das
**Seengreat RP2350-MINI(ETH)** (RP2350A + WIZnet W5500, 4 MB Flash).

Das Board stellt selbst einen **MQTT-Broker** im lokalen Netzwerk bereit und liefert
die gewohnte Weboberfläche mit dem **Live-Knotengraph („MQTT-Diagramm“)**,
der Client-/Topic-Tabelle und dem Paket-Log direkt aus – ohne PC, ohne Python.

![Dashboard](docs/dashboard.png)

Aktuelle Version: **v1.0.1**

## Schnellstart

1. **BOOT**-Taste gedrückt halten, Board per USB-C anstecken (oder bei angestecktem
   Board BOOT halten und kurz **RUN** drücken) → es erscheint ein Laufwerk `RP2350`.
2. `MQTT-Monitor-Dashboard-RP2350-v1.0.1.uf2` auf das Laufwerk ziehen. Das Board
   startet danach automatisch neu.
3. Netzwerkkabel anstecken. Das Board bezieht per **DHCP** eine Adresse und meldet
   sich am Router als **`MQTTMON-xxxxxx`** (xxxxxx = letzte 3 Bytes der MAC).
4. Dashboard im Browser öffnen: `http://<IP-des-Boards>/`
   MQTT-Clients verbinden sich mit `<IP-des-Boards>:1883`.

Die IP-Adresse steht in der Geräteliste des Routers – oder im seriellen Terminal
(USB, z. B. Thonny/PuTTY/Arduino-Monitor, Baudrate egal), wo sie beim Verbinden
automatisch ausgegeben wird.

## Status-LED (WS2812)

| Farbe | Bedeutung |
|---|---|
| weiß | Start |
| rot blinkend | W5500 antwortet nicht (Hardwarefehler) |
| blau blinkend | kein Ethernet-Link (Kabel prüfen) |
| blau | Link vorhanden, warte auf DHCP |
| grün | Broker läuft |
| türkis | Broker läuft mit **Fallback-IP** (DHCP hat 30 s nicht geantwortet) |
| amber Blitz | MQTT-Nachricht wurde verarbeitet |

## Änderungen

- **v1.0.1** – Fehlerbehebung: Clients wurden sporadisch kurz nach dem Verbinden fälschlich wegen
  „Keepalive abgelaufen“ getrennt (Zeitunterlauf bei Zeitvergleichen). Gleiche Ursache konnte
  Web-Antworten vorzeitig beenden. Regressionstest ergänzt.
- **v1.0.0** – erste Version

## Weboberfläche

Gleiches Design und gleiche Bedienung wie die Python-Version (dunkles
Anduril-Lattice-Theme, Amber/Teal):

- Kennzahlen: Broker-Adresse, Laufzeit, Clients (x/5), Topics, Nachrichten/5 s
- Live-Knotengraph: Broker in der Mitte, Clients und Topics drumherum,
  Verbindungslinien pulsieren bei jedem Paket
- Tabellen für Clients und Topics, chronologisches Paket-Log
- **Konfiguration** (wird dauerhaft im Flash gespeichert):
  - Netzwerk: DHCP an/aus, statische IP/Maske/Gateway/DNS, Web-Port, MQTT-Port
  - Broker: anonyme Verbindungen, Benutzername/Passwort, Client-Timeout, Log-Größe
  - Änderungen an MQTT-Port/Zugangsdaten starten nur den Broker neu,
    Änderungen an Netzwerk/Web-Port starten das Board neu
- **Log leeren**, **Neustart**

## Broker-Funktionen

- MQTT 3.1.1 und 3.1 (MQTT 5 wird mit „unacceptable protocol version“ abgelehnt;
  die meisten Clients fallen dann auf 3.1.1 zurück bzw. lassen sich darauf einstellen)
- QoS 0/1/2 beim Empfang, Auslieferung mit QoS 0/1 (Abos werden mit max. QoS 1 bestätigt)
- Wildcards `+` und `#`, Retained Messages (48 Stück, je bis 512 Bytes), Last Will,
  Keepalive-Überwachung, Übernahme bei doppelter Client-ID
- Optional Benutzername/Passwort (wie `allow_anonymous`/`username`/`password` in
  der `config.json` der Python-Version)

## Grenzen der Hardware

Der W5500 hat genau **8 Hardware-Sockets**. Aufteilung:

| Socket | Verwendung |
|---|---|
| 0 | DHCP |
| 1–2 | Weboberfläche |
| 3–7 | MQTT – **max. 5 gleichzeitige Clients** |

Ein 6. MQTT-Client wird vom W5500 abgewiesen („connection refused“), bis ein Platz
frei wird. Weitere Grenzen (in `src/config.h` änderbar): MQTT-Pakete bis 8 KB
(größere werden im Log als „verworfen“ angezeigt, die Verbindung bleibt bestehen),
16 Abos je Client, 128 Topics im Monitor, 300 Log-Einträge.

## Unterschiede zur Python-Version

- „Bind-Adresse“ entfällt (das Board hat nur eine Netzwerkschnittstelle);
  stattdessen gibt es die Netzwerkeinstellungen (DHCP/statisch).
- Web-Port Standard **80** statt 8090 → Aufruf einfach mit `http://<IP>/`.
- Das Board hat keine Uhr: Zeitstempel werden im Browser in die lokale Uhrzeit
  umgerechnet.
- Das Paket-Log wird inkrementell übertragen (`/api/state?since=<seq>`), damit das
  Board nicht bei jeder Abfrage das ganze Log senden muss.
- `client_timeout_seconds` trennt keine Clients (das übernimmt der echte
  MQTT-Keepalive), sondern blendet Clients ohne Aktivität im Graph/der Tabelle grau aus.
- Nach „Log leeren“ bleiben verbundene Clients und ihre Abo-Knoten sichtbar.

## Notfall-Konfiguration über USB-Seriell

Falls das Board z. B. nach falscher statischer IP nicht erreichbar ist: seriellen
Monitor auf dem USB-Port öffnen und Befehle eingeben:

```
status                          Zustand anzeigen (IP, Ports, Clients)
dhcp                            wieder DHCP verwenden (Neustart)
static 192.168.1.200 255.255.255.0 192.168.1.1 [DNS]
webport 80 | mqttport 1883      Ports setzen (Neustart)
anon on|off                     anonyme MQTT-Clients erlauben
factory                         Werkseinstellungen (Neustart)
reboot                          Neustart
```

Werkseinstellungen: DHCP an (Fallback 192.168.1.200/24, Gateway 192.168.1.1),
Web-Port 80, MQTT-Port 1883, anonyme Clients erlaubt.

## Pinbelegung (laut Seengreat-Schaltplan RP2350-Eth V1.1)

| Signal | GPIO |
|---|---|
| W5500 MISO | GP16 |
| W5500 CS | GP17 |
| W5500 SCK | GP18 |
| W5500 MOSI | GP19 |
| W5500 RST | GP20 |
| W5500 INT | GP21 |
| WS2812 DIN | GP25 |

## Selbst bauen

Voraussetzungen: `gcc-arm-none-eabi`, CMake ≥ 3.13, Ninja, Pico SDK 2.1.1.

```
git clone -b 2.1.1 https://github.com/raspberrypi/pico-sdk.git
git -C pico-sdk submodule update --init lib/tinyusb
cmake -S . -B build -G Ninja -DPICO_SDK_PATH=$PWD/pico-sdk
cmake --build build
# Ergebnis: build/mqtt_monitor.uf2
```

`.github/workflows/build-uf2.yml` baut bei **jedem Push** automatisch die UF2-Datei
und lädt sie als Build-Artefakt hoch (5 Tage Aufbewahrung); bei einem `v*`-Tag wird sie
zusätzlich an ein GitHub-Release angehängt. Vorher laufen die PC-Tests (siehe unten).

## Test auf dem PC

Broker, Monitor und Webserver sind hardwareunabhängig (Netzwerkzugriff nur über
`src/net_io.h`). `test/net_io_posix.c` bildet das W5500-Socketmodell mit normalen
PC-Sockets nach, sodass die Firmware-Logik unverändert auf dem PC läuft:

```
./test/build_host.sh            # baut test/build/host_sim (mit Address-/UB-Sanitizer)
python3 test/test_broker.py     # 45 Funktionstests (paho-mqtt, requests)
./test/build/host_sim 1883 8080 # manuell: Dashboard unter http://localhost:8080/
```

## Projektstruktur

- `src/main.c` – Start, W5500-SPI-Anbindung, DHCP/Fallback, USB-Kommandozeile, Hauptschleife
- `src/mqtt_broker.c` – MQTT-Broker (Protokoll, Abos, Retained, Will, Keepalive)
- `src/monitor.c` – Monitor-Zustand (Topics, Log, Flashes) – Gegenstück zu `AppState`
- `src/http_server.c` – Webserver + JSON-API (`/api/state`, `/api/config`, `/api/clear`, `/api/reboot`)
- `src/web/index.html` – Weboberfläche (wird beim Bauen in die Firmware eingebettet)
- `src/settings*.c` – Konfiguration im letzten Flash-Sektor
- `src/status_led.c`, `src/ws2812.pio` – Status-LED
- `src/net_io_w5500.c` – Socket-Schicht für den W5500
- `lib/ioLibrary/` – WIZnet ioLibrary_Driver v3.2.0 (W5500 + DHCP, MIT-Lizenz;
  DHCP-Hostname auf `MQTTMON-` angepasst)
- `test/` – PC-Simulation und Funktionstests
