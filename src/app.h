/*
 * Schnittstelle zwischen Webserver/CLI und der Hauptanwendung (main.c).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool    chip_ok;      /* W5500 antwortet                       */
    bool    link;         /* Ethernet-Link (Kabel) vorhanden        */
    bool    up;           /* IP-Adresse konfiguriert                */
    bool    dhcp;         /* Adresse stammt vom DHCP-Server         */
    bool    fallback;     /* DHCP fehlgeschlagen -> statische Adresse */
    uint8_t ip[4];
    uint8_t netmask[4];
    uint8_t gateway[4];
    uint8_t dns[4];
    uint8_t mac[6];
} net_status_t;

const net_status_t *app_net_status(void);
void                app_request_reboot(uint32_t delay_ms);

/* eingebettete Weboberflaeche (aus src/web/index.html erzeugt) */
extern const uint8_t  web_index_html[];
extern const uint32_t web_index_html_len;
