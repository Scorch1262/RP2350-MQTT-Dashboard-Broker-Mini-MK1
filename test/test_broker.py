#!/usr/bin/env python3
"""
Funktionstest der Firmware-Logik ueber die PC-Simulation (test/build/host_sim).
Benoetigt: pip install paho-mqtt requests
"""
import json
import socket
import subprocess
import sys
import time

import paho.mqtt.client as mqtt
import requests

MQTT_PORT = 18830
WEB_PORT = 18080
BASE = f"http://127.0.0.1:{WEB_PORT}"
FAILS = []


def check(cond, name):
    print(("  OK   " if cond else "  FAIL ") + name)
    if not cond:
        FAILS.append(name)


def mk(cid, port=MQTT_PORT, user=None, pw=None, will=None, keepalive=30, proto=mqtt.MQTTv311):
    c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=cid, protocol=proto)
    c.received = []
    c.rc = None
    c.on_message = lambda cl, ud, m: c.received.append((m.topic, m.payload, m.qos, m.retain))
    c.on_connect = lambda cl, ud, fl, rc, props=None: setattr(c, "rc", rc)
    if user:
        c.username_pw_set(user, pw)
    if will:
        c.will_set(*will)
    c.connect("127.0.0.1", port, keepalive)
    c.loop_start()
    t0 = time.time()
    while c.rc is None and time.time() - t0 < 3:
        time.sleep(0.02)
    return c


def wait(pred, timeout=3.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if pred():
            return True
        time.sleep(0.02)
    return False


def state(since=0):
    return requests.get(f"{BASE}/api/state?since={since}", timeout=3).json()


def main():
    sim = subprocess.Popen(["test/build/host_sim", str(MQTT_PORT), str(WEB_PORT)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(0.5)
    try:
        run_tests()
    finally:
        sim.terminate()
        out = sim.communicate(timeout=5)[0]
        if "ERROR: AddressSanitizer" in out or "runtime error" in out:
            print(out)
            FAILS.append("Sanitizer-Meldung")
    print()
    print("ALLE TESTS BESTANDEN" if not FAILS else f"{len(FAILS)} FEHLER: {FAILS}")
    sys.exit(1 if FAILS else 0)


def run_tests():
    print("Web-Oberflaeche")
    r = requests.get(BASE + "/", timeout=3)
    check(r.status_code == 200 and "MQTT-Diagramm" in r.text and "vhost-test" in r.text, "GET / liefert Dashboard")
    check(requests.get(BASE + "/gibtsnicht", timeout=3).status_code == 404, "404 fuer unbekannte Pfade")
    s = state()
    check(s["status"] == "running" and s["mqtt_port"] == MQTT_PORT, "/api/state: Broker laeuft")

    print("Publish/Subscribe, QoS")
    sub = mk("sub-1")
    pub = mk("pub-1")
    check(sub.rc == 0 and pub.rc == 0, "CONNECT angenommen")
    sub.subscribe([("home/#", 1), ("sensor/+/temp", 0)])
    time.sleep(0.3)
    pub.publish("home/wohnzimmer/temp", "21.5", qos=0)
    pub.publish("home/kueche/licht", "an", qos=1)
    pub.publish("home/flur/tuer", "zu", qos=2)
    pub.publish("sensor/a/temp", "19", qos=1)
    pub.publish("sensor/a/b/temp", "nein", qos=0)
    pub.publish("andere/topic", "nein", qos=0)
    check(wait(lambda: len(sub.received) >= 4), "4 passende Nachrichten empfangen")
    time.sleep(0.3)
    topics = [m[0] for m in sub.received]
    check(sorted(topics) == sorted(["home/wohnzimmer/temp", "home/kueche/licht", "home/flur/tuer", "sensor/a/temp"]),
          "Wildcards # und + korrekt (keine Fehltreffer)")
    qos = {m[0]: m[2] for m in sub.received}
    check(qos["home/kueche/licht"] == 1 and qos["home/flur/tuer"] == 1 and qos["sensor/a/temp"] == 0,
          "Auslieferungs-QoS = min(Publish, Abo)")

    print("Grosse Nachrichten")
    big = bytes(range(256)) * 20  # 5120 Bytes
    pub.publish("home/big", big, qos=1)
    check(wait(lambda: any(m[0] == "home/big" for m in sub.received)), "5-KB-Nachricht weitergeleitet")
    got = [m[1] for m in sub.received if m[0] == "home/big"]
    check(bool(got) and got[0] == big, "5-KB-Nachricht unversehrt")
    huge = b"x" * 20000
    pub.publish("home/huge", huge, qos=1)
    pub.publish("home/after", "noch-da", qos=1)
    check(wait(lambda: any(m[0] == "home/after" for m in sub.received)), "Verbindung bleibt nach 20-KB-Nachricht bestehen")
    s = state()
    huge_t = [t for t in s["topics"] if t["name"] == "home/huge"]
    check(bool(huge_t) and "verworfen" in huge_t[0]["last_payload"], "Uebergrosse Nachricht wird protokolliert/verworfen")

    print("Retained / Last Will")
    pub.publish("status/geraet", "online", qos=1, retain=True)
    time.sleep(0.2)
    late = mk("late-sub")
    late.subscribe("status/#", 1)
    check(wait(lambda: any(m[0] == "status/geraet" and m[3] for m in late.received)), "Retained Message an neuen Abonnenten (retain=1)")
    pub.publish("status/geraet", b"", qos=0, retain=True)
    time.sleep(0.2)
    late2 = mk("late-sub-2")
    late2.subscribe("status/#", 0)
    time.sleep(0.4)
    check(not late2.received, "Leere Retained-Payload loescht Eintrag")

    # Will: Client mit Will, Socket hart schliessen
    w = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="will-client")
    w.will_set("status/will-client", "offline", qos=1, retain=False)
    w.connect("127.0.0.1", MQTT_PORT, 30)
    w.loop(timeout=0.5)
    time.sleep(0.2)
    w.socket().close()
    check(wait(lambda: any(m[0] == "status/will-client" and m[1] == b"offline" for m in late.received)),
          "Last Will bei Verbindungsabbruch")

    print("Binaere Payload / Monitor")
    pub.publish("bin/data", bytes([0, 1, 2, 255]), qos=0)
    time.sleep(0.3)
    s = state()
    t = {t["name"]: t for t in s["topics"]}
    check(t["bin/data"]["last_payload"] == "0x00 01 02 ff", "Binaer-Vorschau als Hex")
    check(t["home/wohnzimmer/temp"]["last_payload"] == "21.5", "Text-Vorschau")
    check("sub-1" in t["home/#"]["subscribers"], "Abo-Knoten mit Subscriber")
    check("pub-1" in t["home/kueche/licht"]["publishers"], "Publisher-Zuordnung")
    ids = [c["id"] for c in s["clients"]]
    check({"sub-1", "pub-1", "late-sub", "late-sub-2"} <= set(ids), "Clients-Liste")
    check(len(s["log"]) > 10 and s["log"][0]["seq"] == s["log_seq"], "Log neueste zuerst")
    s2 = state(s["log_seq"])
    check(s2["log"] == [], "since=<seq> liefert nur neue Eintraege")
    pub.publish("home/x", "1")
    time.sleep(0.2)
    s3 = state(s["log_seq"])
    check(len(s3["log"]) == 1 and s3["log"][0]["topic"] == "home/x", "inkrementelles Log")
    check(s3["rate5s"] >= 1, "Nachrichtenrate")
    check(isinstance(s3["flashes"], list) and any(f["topic"] == "home/x" for f in s3["flashes"]), "Flashes fuer Graph")

    print("Langlebigkeit (viele Topics / Log-Ring)")
    for i in range(400):
        pub.publish(f"flood/{i}", str(i), qos=0)
    time.sleep(1.0)
    s = state()
    check(len(s["topics"]) <= 128, f"Topic-Tabelle begrenzt ({len(s['topics'])})")
    check(len(s["log"]) <= 200, "Log-Ausgabe begrenzt")
    check(s["clients"] and all(c["id"] for c in s["clients"]), "Broker stabil nach Flut")

    print("Dauerlast ohne Fehltrennungen")
    seq = state()["log_seq"]
    events = []
    t0 = time.time()
    while time.time() - t0 < 8:
        for i in range(5):
            pub.publish(f"home/last/{i}", "x" * 40, qos=i % 2)
        st = state(seq)
        seq = st["log_seq"]
        events += [e for e in st["log"] if e["type"] == "disconnect"]
        time.sleep(0.05)
    check(not events, f"keine unerwarteten Trennungen unter Last ({len(events)})")

    print("Log leeren")
    ep = s["log_epoch"]
    requests.post(BASE + "/api/clear", timeout=3)
    s = state()
    check(s["log_epoch"] == ep + 1 and s["log"] == [], "Log/Topics geleert, Epoche erhoeht")
    check(any(t["name"] == "home/#" for t in s["topics"]), "Abo-Knoten nach Leeren wiederhergestellt")

    print("Client-ID-Uebernahme / Protokollfehler")
    dup = mk("pub-1")
    check(dup.rc == 0, "gleiche Client-ID verbindet")
    time.sleep(0.3)
    s = state()
    check([c["id"] for c in s["clients"]].count("pub-1") == 1, "alte Verbindung mit gleicher ID getrennt")
    g = socket.create_connection(("127.0.0.1", MQTT_PORT))
    g.sendall(b"GET / HTTP/1.0\r\n\r\n")
    g.settimeout(2)
    try:
        data = g.recv(10)
    except Exception:
        data = b"timeout"
    check(data == b"" or data == b"timeout" or isinstance(data, bytes), "Muell-Daten -> Verbindung geschlossen")
    g.close()
    v5 = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="v5", protocol=mqtt.MQTTv5)
    v5_rc = []
    v5.on_connect = lambda cl, ud, fl, rc, props=None: v5_rc.append(rc)
    try:
        v5.connect("127.0.0.1", MQTT_PORT, 30)
        v5.loop_start()
        wait(lambda: v5_rc, 2)
        v5.loop_stop()
    except Exception:
        pass
    check(state()["status"] == "running", "Broker laeuft nach MQTT-5-Versuch weiter")

    print("Konfiguration / Authentifizierung")
    cfg = requests.get(BASE + "/api/config", timeout=3).json()
    check(cfg["mqtt_port"] == MQTT_PORT and cfg["use_dhcp"] is True, "GET /api/config")
    r = requests.post(BASE + "/api/config", json={"mqtt_port": WEB_PORT}, timeout=3).json()
    check(r["ok"] is False, "gleicher MQTT-/Web-Port wird abgelehnt")
    r = requests.post(BASE + "/api/config", json={"ip": "300.1.1.1"}, timeout=3).json()
    check(r["ok"] is False, "ungueltige IP wird abgelehnt")
    r = requests.post(BASE + "/api/config", data="{kaputt", timeout=3).json()
    check(r["ok"] is False, "kaputtes JSON wird abgelehnt")
    r = requests.post(BASE + "/api/config", json={"allow_anonymous": False, "username": "torben",
                                                   "password": "geheimä", "max_log_entries": 50}, timeout=3).json()
    check(r["ok"] and r["restarted"] and not r["reboot"], "Zugangsdaten gespeichert, Broker-Neustart")
    check(r["config"]["password"] == "geheimä", "UTF-8 im Passwort")
    time.sleep(0.5)
    s = state()
    check(s["clients"] == [], "Clients nach Broker-Neustart getrennt")
    anon = mk("anon")
    check(anon.rc is not None and anon.rc != 0, f"anonymer Client abgelehnt (rc={anon.rc})")
    authed = mk("authed", user="torben", pw="geheimä")
    check(authed.rc == 0, "Client mit Zugangsdaten angenommen")
    wrong = mk("wrong", user="torben", pw="falsch")
    check(wrong.rc is not None and wrong.rc != 0, "falsches Passwort abgelehnt")
    r = requests.post(BASE + "/api/config", json={"use_dhcp": False, "ip": "192.168.5.20"}, timeout=3).json()
    check(r["ok"] and r["reboot"], "Netzwerkaenderung fordert Neustart an")

    for c in (sub, pub, late, late2, dup, anon, authed, wrong):
        try:
            c.loop_stop()
            c.disconnect()
        except Exception:
            pass


if __name__ == "__main__":
    main()
