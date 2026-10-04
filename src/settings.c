#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "settings.h"

static settings_t g_settings;

void settings_defaults(settings_t *s)
{
    memset(s, 0, sizeof(*s));
    s->magic = SETTINGS_MAGIC;
    s->version = SETTINGS_VERSION;
    s->use_dhcp = 1;
    /* statische Adresse / Fallback, falls kein DHCP-Server antwortet */
    const uint8_t ip[4] = {192, 168, 1, 200};
    const uint8_t nm[4] = {255, 255, 255, 0};
    const uint8_t gw[4] = {192, 168, 1, 1};
    memcpy(s->ip, ip, 4);
    memcpy(s->netmask, nm, 4);
    memcpy(s->gateway, gw, 4);
    memcpy(s->dns, gw, 4);
    s->mqtt_port = 1883;
    s->web_port = 80;
    s->allow_anonymous = 1;
    s->max_log_entries = MON_LOG_CAPACITY;
    s->client_timeout_s = 90;
}

uint32_t settings_crc(const settings_t *s)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t n = offsetof(settings_t, crc);
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return ~crc;
}

void settings_sanitize(settings_t *s)
{
    s->username[sizeof(s->username) - 1] = 0;
    s->password[sizeof(s->password) - 1] = 0;
    if (s->mqtt_port == 0) s->mqtt_port = 1883;
    if (s->web_port == 0) s->web_port = 80;
    if (s->web_port == s->mqtt_port) s->web_port = (s->mqtt_port == 80) ? 8090 : 80;
    if (s->max_log_entries < 10) s->max_log_entries = 10;
    if (s->max_log_entries > MON_LOG_CAPACITY) s->max_log_entries = MON_LOG_CAPACITY;
    s->use_dhcp = s->use_dhcp ? 1 : 0;
    s->allow_anonymous = s->allow_anonymous ? 1 : 0;
}

void settings_load(void)
{
    settings_t tmp;
    if (settings_storage_read(&tmp) && tmp.magic == SETTINGS_MAGIC &&
        tmp.version == SETTINGS_VERSION && tmp.crc == settings_crc(&tmp)) {
        g_settings = tmp;
        settings_sanitize(&g_settings);
    } else {
        settings_defaults(&g_settings);
    }
}

bool settings_save(const settings_t *s)
{
    settings_t tmp = *s;
    tmp.magic = SETTINGS_MAGIC;
    tmp.version = SETTINGS_VERSION;
    settings_sanitize(&tmp);
    tmp.crc = settings_crc(&tmp);
    g_settings = tmp;
    return settings_storage_write(&tmp);
}

const settings_t *settings_get(void)
{
    return &g_settings;
}

bool parse_ipv4(const char *s, uint8_t out[4])
{
    unsigned a, b, c, d;
    char tail;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255) return false;
    out[0] = (uint8_t)a;
    out[1] = (uint8_t)b;
    out[2] = (uint8_t)c;
    out[3] = (uint8_t)d;
    return true;
}
