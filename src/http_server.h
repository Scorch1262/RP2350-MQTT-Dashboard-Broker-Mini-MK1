/*
 * Minimaler HTTP/1.1-Server fuer die Weboberflaeche und die JSON-API.
 *
 *   GET  /              Dashboard (HTML/CSS/JS, eingebettet)
 *   GET  /api/state     Live-Zustand (?since=<log_seq> liefert nur neue Log-Eintraege)
 *   GET  /api/config    Konfiguration
 *   POST /api/config    Konfiguration speichern
 *   POST /api/clear     Topics/Log leeren
 *   POST /api/reboot    Board neu starten
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

void http_init(void);
void http_poll(void);
void http_set_enabled(bool enabled);

/* fuer Tests exportiert */
typedef enum { JV_STR, JV_NUM, JV_BOOL, JV_NULL } jv_type_t;
typedef struct {
    jv_type_t type;
    char      str[128];
    long      num;
    bool      b;
} jv_t;
typedef void (*json_kv_cb)(const char *key, const jv_t *val, void *ctx);
bool json_parse_flat(const char *s, size_t n, json_kv_cb cb, void *ctx);
