/*
 * Persistente Konfiguration (Gegenstueck zu config.json der Python-Version).
 * Wird im letzten 4-KB-Sektor des Flash abgelegt.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SETTINGS_MAGIC   0x4D514D31u /* "MQM1" */
#define SETTINGS_VERSION 1u

typedef struct {
    uint32_t magic;
    uint32_t version;
    /* Netzwerk */
    uint8_t  use_dhcp;
    uint8_t  ip[4];
    uint8_t  netmask[4];
    uint8_t  gateway[4];
    uint8_t  dns[4];
    /* Dienste */
    uint16_t mqtt_port;
    uint16_t web_port;
    /* Broker-Zugang */
    uint8_t  allow_anonymous;
    char     username[64];
    char     password[64];
    /* Monitor */
    uint16_t max_log_entries;
    uint16_t client_timeout_s;
    uint32_t crc;
} settings_t;

void              settings_defaults(settings_t *s);
void              settings_load(void);
bool              settings_save(const settings_t *s);
const settings_t *settings_get(void);
void              settings_sanitize(settings_t *s);

/* Speicher-Backend (Flash auf dem Board, RAM im Test) */
bool settings_storage_read(settings_t *s);
bool settings_storage_write(const settings_t *s);

uint32_t settings_crc(const settings_t *s);
bool     parse_ipv4(const char *s, uint8_t out[4]);
