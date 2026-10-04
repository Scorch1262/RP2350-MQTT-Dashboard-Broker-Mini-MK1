/*
 * Eingebetteter MQTT-3.1.1-Broker (auch 3.1 / "MQIsdp") fuer den W5500.
 *
 * - bis zu MQTT_MAX_CLIENTS gleichzeitige Clients (ein W5500-Socket je Client)
 * - QoS 0/1/2 eingehend, Auslieferung mit QoS 0/1 (Abos werden mit max. QoS 1 bestaetigt)
 * - Wildcards + und #, Retained Messages, Last Will, Keepalive
 * - optionale Benutzername/Passwort-Pruefung
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "net_io.h"

void        broker_init(void);
void        broker_poll(void);                 /* in der Hauptschleife aufrufen */
void        broker_restart(bool reset_monitor); /* alle Clients trennen, Port neu oeffnen */
const char *broker_client_id(int slot);         /* NULL, wenn Slot nicht verbunden */
int         broker_client_count(void);
int         broker_retained_count(void);
uint64_t    broker_started_at(void);
void        broker_set_enabled(bool enabled);   /* false, solange kein Netz */
bool        broker_enabled(void);
void        broker_resync_monitor(void);        /* Abo-Knoten nach "Log leeren" neu anlegen */
void        broker_write_clients_json(out_t *o, uint32_t idle_timeout_s);

/* Topic-Matching (fuer Tests exportiert) */
bool mqtt_topic_matches(const char *filter, const char *topic);
bool mqtt_filter_valid(const char *f, uint32_t len);

/* wird bei jeder weitergeleiteten Nachricht aufgerufen (Status-LED) */
extern void (*broker_on_traffic)(void);
