/*
 * Monitor-Zustand: Topics, Paket-Log, "Flashes" fuer den Live-Knotengraph.
 * C-Gegenstueck zur Klasse AppState der Python-Version.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "net_io.h"

void mon_init(void);
void mon_reset_traffic(void);
void mon_set_log_capacity(uint16_t n);

void mon_on_connect(int slot, const char *client_id);
void mon_on_disconnect(int slot, const char *client_id);
void mon_on_subscribe(int slot, const char *client_id, const char *filter, int qos);
void mon_add_subscriber(int slot, const char *filter); /* ohne Log-Eintrag */
void mon_on_unsubscribe(int slot, const char *client_id, const char *filter);
void mon_on_message(int slot, const char *client_id, const char *topic,
                    const uint8_t *data, uint32_t len, int qos);
/* Nachricht, deren Inhalt nicht verarbeitet werden konnte (z. B. zu gross) */
void mon_on_message_note(int slot, const char *client_id, const char *topic,
                         const char *note, int qos);

uint32_t mon_log_seq(void);
uint32_t mon_log_epoch(void);
uint32_t mon_rate5s(void);
uint32_t mon_msgs_total(void);
uint32_t mon_topic_count(void);

void mon_write_topics_json(out_t *o);
void mon_write_log_json(out_t *o, uint32_t since_seq);
void mon_write_flashes_json(out_t *o);

/* intern genutzt, fuer Tests exportiert */
void mon_make_preview(const uint8_t *d, uint32_t n, char *out, size_t outsz);
