/*
 * MQTT-Monitor-Dashboard-RP2350
 * =============================
 * Firmware-Version des Python/Flask-Projekts "MQTT-Monitor-Dashboard-MK1" fuer das
 * Seengreat RP2350-MINI(ETH) (RP2350A + W5500).
 *
 * Das Board stellt einen MQTT-Broker im lokalen Netzwerk bereit und liefert die
 * Weboberflaeche mit dem Live-Knotengraph ("MQTT-Diagramm") direkt selbst aus.
 *
 * Ablauf der Hauptschleife (ein Kern, kooperativ, ohne RTOS):
 *   net_task()   Link-Erkennung, DHCP inkl. Lease-Erneuerung, Fallback-IP
 *   broker_poll  MQTT-Sockets bedienen
 *   http_poll    Web-Sockets bedienen
 *   cli_task     Befehle ueber USB-Seriell (Notfall-Konfiguration)
 *   led_task     Status-LED
 */
#include <ctype.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "hardware/watchdog.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"

#include "app.h"
#include "config.h"
#include "dhcp.h"
#include "http_server.h"
#include "monitor.h"
#include "mqtt_broker.h"
#include "settings.h"
#include "socket.h"
#include "status_led.h"
#include "wizchip_conf.h"

static net_status_t g_net;
static uint64_t     g_reboot_at;
static uint8_t      g_dhcp_buf[1024];
static bool         g_dhcp_running;
static uint64_t     g_dhcp_started;
static bool         g_ip_changed;

const net_status_t *app_net_status(void) { return &g_net; }

void app_request_reboot(uint32_t delay_ms)
{
    g_reboot_at = time_us_64() / 1000u + delay_ms;
}

/* ---- W5500: SPI-Anbindung --------------------------------------------- */

static void cs_select(void)   { gpio_put(PIN_W5500_CS, 0); }
static void cs_deselect(void) { gpio_put(PIN_W5500_CS, 1); }

static uint8_t spi_rb(void)
{
    uint8_t b = 0;
    spi_read_blocking(W5500_SPI, 0x00, &b, 1);
    return b;
}

static void spi_wb(uint8_t b)
{
    spi_write_blocking(W5500_SPI, &b, 1);
}

static void spi_rb_burst(uint8_t *buf, uint16_t len)
{
    spi_read_blocking(W5500_SPI, 0x00, buf, len);
}

static void spi_wb_burst(uint8_t *buf, uint16_t len)
{
    spi_write_blocking(W5500_SPI, buf, len);
}

static bool w5500_hw_init(void)
{
    spi_init(W5500_SPI, W5500_SPI_HZ);
    gpio_set_function(PIN_W5500_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_W5500_MOSI, GPIO_FUNC_SPI);
    gpio_set_function(PIN_W5500_MISO, GPIO_FUNC_SPI);

    gpio_init(PIN_W5500_CS);
    gpio_set_dir(PIN_W5500_CS, GPIO_OUT);
    gpio_put(PIN_W5500_CS, 1);

    gpio_init(PIN_W5500_INT);
    gpio_set_dir(PIN_W5500_INT, GPIO_IN);
    gpio_pull_up(PIN_W5500_INT);

    gpio_init(PIN_W5500_RST);
    gpio_set_dir(PIN_W5500_RST, GPIO_OUT);
    gpio_put(PIN_W5500_RST, 0);
    sleep_ms(5);
    gpio_put(PIN_W5500_RST, 1);
    sleep_ms(60);

    reg_wizchip_cs_cbfunc(cs_select, cs_deselect);
    reg_wizchip_spi_cbfunc(spi_rb, spi_wb);
    reg_wizchip_spiburst_cbfunc(spi_rb_burst, spi_wb_burst);

    uint8_t bufsize[2][8] = {{2, 2, 2, 2, 2, 2, 2, 2}, {2, 2, 2, 2, 2, 2, 2, 2}};
    if (ctlwizchip(CW_INIT_WIZCHIP, (void *)bufsize) == -1) return false;
    if (getVERSIONR() != 0x04) return false;

    /* Retransmission: 200 ms, 6 Wiederholungen -> tote Verbindungen schneller erkennen */
    wiz_NetTimeout to = {.retry_cnt = 6, .time_100us = 2000};
    ctlnetwork(CN_SET_TIMEOUT, &to);
    return true;
}

/* ---- Netzwerk ---------------------------------------------------------- */

static void make_mac(uint8_t mac[6])
{
    pico_unique_board_id_t id;
    pico_get_unique_board_id(&id);
    mac[0] = 0x02; /* lokal administriert, Unicast */
    mac[1] = id.id[3];
    mac[2] = id.id[4];
    mac[3] = id.id[5];
    mac[4] = id.id[6];
    mac[5] = id.id[7];
}

static void apply_netinfo(const uint8_t ip[4], const uint8_t nm[4], const uint8_t gw[4], const uint8_t dns[4])
{
    setSIPR((uint8_t *)ip);
    setSUBR((uint8_t *)nm);
    setGAR((uint8_t *)gw);
    memcpy(g_net.ip, ip, 4);
    memcpy(g_net.netmask, nm, 4);
    memcpy(g_net.gateway, gw, 4);
    memcpy(g_net.dns, dns, 4);
}

static void print_status(void)
{
    const settings_t *s = settings_get();
    printf("\n=== %s v%s (Seengreat RP2350-MINI(ETH)) ===\n", FW_NAME, FW_VERSION);
    printf("MAC        : %02X:%02X:%02X:%02X:%02X:%02X\n", g_net.mac[0], g_net.mac[1], g_net.mac[2],
           g_net.mac[3], g_net.mac[4], g_net.mac[5]);
    printf("W5500      : %s\n", g_net.chip_ok ? "OK" : "FEHLER (keine Antwort ueber SPI)");
    printf("Link       : %s\n", g_net.link ? "verbunden" : "KEIN LINK");
    printf("Modus      : %s\n", s->use_dhcp ? (g_net.fallback ? "DHCP fehlgeschlagen -> Fallback-IP" : "DHCP")
                                            : "statisch");
    if (g_net.up) {
        printf("IP-Adresse : %u.%u.%u.%u / %u.%u.%u.%u, Gateway %u.%u.%u.%u\n", g_net.ip[0], g_net.ip[1], g_net.ip[2],
               g_net.ip[3], g_net.netmask[0], g_net.netmask[1], g_net.netmask[2], g_net.netmask[3],
               g_net.gateway[0], g_net.gateway[1], g_net.gateway[2], g_net.gateway[3]);
        if (s->web_port == 80)
            printf("Dashboard  : http://%u.%u.%u.%u/\n", g_net.ip[0], g_net.ip[1], g_net.ip[2], g_net.ip[3]);
        else
            printf("Dashboard  : http://%u.%u.%u.%u:%u/\n", g_net.ip[0], g_net.ip[1], g_net.ip[2], g_net.ip[3],
                   s->web_port);
        printf("MQTT-Broker: %u.%u.%u.%u:%u (%s)\n", g_net.ip[0], g_net.ip[1], g_net.ip[2], g_net.ip[3],
               s->mqtt_port, s->allow_anonymous || !s->username[0] ? "anonym erlaubt" : "Login erforderlich");
    } else {
        printf("IP-Adresse : (noch keine)\n");
    }
    printf("Clients    : %d/%d, Topics: %lu, Nachrichten: %lu\n", broker_client_count(), MQTT_MAX_CLIENTS,
           (unsigned long)mon_topic_count(), (unsigned long)mon_msgs_total());
    printf("Befehle    : help\n\n");
}

static void dhcp_assign(void)
{
    uint8_t ip[4], nm[4], gw[4], dns[4];
    getIPfromDHCP(ip);
    getSNfromDHCP(nm);
    getGWfromDHCP(gw);
    getDNSfromDHCP(dns);
    bool changed = g_net.up && memcmp(ip, g_net.ip, 4) != 0;
    apply_netinfo(ip, nm, gw, dns);
    g_net.dhcp = true;
    if (!g_net.up) {
        g_net.up = true;
        print_status();
    } else if (changed) {
        g_ip_changed = true;
        printf("DHCP: neue IP-Adresse %u.%u.%u.%u\n", ip[0], ip[1], ip[2], ip[3]);
    }
}

static void dhcp_conflict(void)
{
    printf("DHCP: IP-Adresskonflikt erkannt, frage neue Adresse an\n");
}

static void start_dhcp(void)
{
    uint8_t zero[4] = {0, 0, 0, 0};
    setSIPR(zero);
    DHCP_init(SOCK_DHCP, g_dhcp_buf);
    reg_dhcp_cbfunc(dhcp_assign, dhcp_assign, dhcp_conflict);
    g_dhcp_running = true;
    g_dhcp_started = time_us_64() / 1000u;
}

static void use_static(bool fallback)
{
    const settings_t *s = settings_get();
    apply_netinfo(s->ip, s->netmask, s->gateway, s->dns);
    g_net.dhcp = false;
    g_net.fallback = fallback;
    g_net.up = true;
    print_status();
}

static void net_init(void)
{
    make_mac(g_net.mac);
    setSHAR(g_net.mac);
    if (settings_get()->use_dhcp) start_dhcp();
    else use_static(false);
}

static void net_task(uint64_t now)
{
    static uint64_t last_link_check, last_dhcp_tick;
    if (now - last_link_check >= 250) {
        last_link_check = now;
        bool link = wizphy_getphylink() == PHY_LINK_ON;
        if (link != g_net.link) {
            g_net.link = link;
            printf("Ethernet-Link: %s\n", link ? "verbunden" : "getrennt");
            if (link && g_dhcp_running && !g_net.up) g_dhcp_started = now; /* Fallback-Timer neu starten */
        }
    }
    if (!g_dhcp_running) return;

    if (now - last_dhcp_tick >= 1000) {
        last_dhcp_tick = now;
        DHCP_time_handler();
    }
    uint8_t r = DHCP_run();
    if (r == DHCP_FAILED) {
        if (g_net.up) {
            /* Lease konnte nicht erneuert werden: Adresse behalten und weiter versuchen */
            DHCP_init(SOCK_DHCP, g_dhcp_buf);
            setSIPR(g_net.ip);
            setGAR(g_net.gateway);
        } else if (g_net.link) {
            DHCP_stop();
            g_dhcp_running = false;
            printf("DHCP: keine Antwort - verwende statische Fallback-Adresse\n");
            use_static(true);
        } else {
            start_dhcp();
        }
    } else if (!g_net.up && g_net.link && now - g_dhcp_started > DHCP_FALLBACK_AFTER_MS) {
        DHCP_stop();
        g_dhcp_running = false;
        printf("DHCP: Zeitueberschreitung - verwende statische Fallback-Adresse\n");
        use_static(true);
    }
}

/* ---- USB-Seriell: Notfall-Kommandozeile -------------------------------- */

static void cli_exec(char *line)
{
    char cmd[16] = {0}, a1[20] = {0}, a2[20] = {0}, a3[20] = {0}, a4[20] = {0};
    int n = sscanf(line, "%15s %19s %19s %19s %19s", cmd, a1, a2, a3, a4);
    if (n <= 0) return;
    for (char *p = cmd; *p; p++) *p = (char)tolower((unsigned char)*p);
    settings_t s = *settings_get();

    if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
        printf("Befehle:\n"
               "  status                       Zustand anzeigen\n"
               "  dhcp                         IP per DHCP beziehen (Neustart)\n"
               "  static IP MASKE GATEWAY [DNS] feste IP setzen (Neustart)\n"
               "  webport N | mqttport N       Ports setzen (Neustart)\n"
               "  anon on|off                  anonyme MQTT-Clients erlauben\n"
               "  factory                      Werkseinstellungen (Neustart)\n"
               "  reboot                       Neustart\n");
    } else if (!strcmp(cmd, "status")) {
        print_status();
    } else if (!strcmp(cmd, "dhcp")) {
        s.use_dhcp = 1;
        settings_save(&s);
        printf("DHCP aktiviert, starte neu...\n");
        app_request_reboot(300);
    } else if (!strcmp(cmd, "static")) {
        uint8_t ip[4], nm[4], gw[4], dns[4];
        if (n < 4 || !parse_ipv4(a1, ip) || !parse_ipv4(a2, nm) || !parse_ipv4(a3, gw)) {
            printf("Aufruf: static 192.168.1.200 255.255.255.0 192.168.1.1 [DNS]\n");
            return;
        }
        if (n < 5 || !parse_ipv4(a4, dns)) memcpy(dns, gw, 4);
        s.use_dhcp = 0;
        memcpy(s.ip, ip, 4);
        memcpy(s.netmask, nm, 4);
        memcpy(s.gateway, gw, 4);
        memcpy(s.dns, dns, 4);
        settings_save(&s);
        printf("Statische IP gespeichert, starte neu...\n");
        app_request_reboot(300);
    } else if (!strcmp(cmd, "webport") || !strcmp(cmd, "mqttport")) {
        int port = n >= 2 ? atoi(a1) : 0;
        if (port < 1 || port > 65535) { printf("Ungueltiger Port\n"); return; }
        if (cmd[0] == 'w') s.web_port = (uint16_t)port;
        else s.mqtt_port = (uint16_t)port;
        if (s.web_port == s.mqtt_port) { printf("Web- und MQTT-Port muessen verschieden sein\n"); return; }
        settings_save(&s);
        printf("Gespeichert, starte neu...\n");
        app_request_reboot(300);
    } else if (!strcmp(cmd, "anon")) {
        s.allow_anonymous = !strcmp(a1, "on") || !strcmp(a1, "1");
        settings_save(&s);
        broker_restart(true);
        printf("Anonyme Clients: %s\n", s.allow_anonymous ? "erlaubt" : "nicht erlaubt");
    } else if (!strcmp(cmd, "factory")) {
        settings_defaults(&s);
        settings_save(&s);
        printf("Werkseinstellungen gespeichert, starte neu...\n");
        app_request_reboot(300);
    } else if (!strcmp(cmd, "reboot")) {
        app_request_reboot(100);
    } else {
        printf("Unbekannter Befehl '%s' - 'help' zeigt alle Befehle\n", cmd);
    }
}

static void cli_task(void)
{
    static char line[96];
    static size_t len;
    static bool was_connected;
    bool connected = stdio_usb_connected();
    if (connected && !was_connected) {
        sleep_ms(50);
        print_status();
    }
    was_connected = connected;
    for (int k = 0; k < 32; k++) {
        int ch = getchar_timeout_us(0);
        if (ch == PICO_ERROR_TIMEOUT) break;
        if (ch == '\r' || ch == '\n') {
            if (len) {
                putchar('\n');
                line[len] = 0;
                cli_exec(line);
                len = 0;
            }
        } else if ((ch == 8 || ch == 127) && len) {
            len--;
            printf("\b \b");
        } else if (ch >= 32 && ch < 127 && len < sizeof(line) - 1) {
            line[len++] = (char)ch;
            putchar(ch);
        }
    }
}

/* ---- Hauptprogramm ----------------------------------------------------- */

static void on_traffic(void)
{
    led_flash(time_us_64() / 1000u);
}

int main(void)
{
    stdio_init_all();
    led_init();
    led_set_mode(LED_BOOT);

    settings_load();
    mon_init();
    mon_set_log_capacity(settings_get()->max_log_entries);
    broker_init();
    broker_on_traffic = on_traffic;
    http_init();

    g_net.chip_ok = w5500_hw_init();
    if (!g_net.chip_ok) {
        led_set_mode(LED_HW_ERROR);
        uint64_t last = 0;
        while (true) {
            uint64_t now = time_us_64() / 1000u;
            led_task(now);
            if (now - last > 3000) {
                last = now;
                printf("FEHLER: W5500 antwortet nicht (SPI0, CS=GP%d, RST=GP%d). Neuer Versuch...\n",
                       PIN_W5500_CS, PIN_W5500_RST);
                if (w5500_hw_init()) watchdog_reboot(0, 0, 10);
            }
            sleep_ms(10);
        }
    }

    net_init();
    watchdog_enable(8000, true);

    while (true) {
        uint64_t now = time_us_64() / 1000u;
        watchdog_update();

        net_task(now);

        if (g_ip_changed) {
            g_ip_changed = false;
            broker_set_enabled(false);
            http_set_enabled(false);
        }
        bool serve = g_net.up;
        broker_set_enabled(serve);
        http_set_enabled(serve);
        broker_poll();
        http_poll();

        cli_task();

        if (!g_net.link) led_set_mode(LED_NO_LINK);
        else if (!g_net.up) led_set_mode(LED_DHCP);
        else led_set_mode(g_net.fallback ? LED_FALLBACK : LED_RUNNING);
        led_task(now);

        if (g_reboot_at && now >= g_reboot_at) {
            printf("Neustart...\n");
            sleep_ms(50);
            watchdog_reboot(0, 0, 10);
            while (true) tight_loop_contents();
        }
    }
}
