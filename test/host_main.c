/*
 * PC-Testprogramm: Broker + Webserver der Firmware mit POSIX-Sockets.
 *   ./host_sim [mqtt_port] [web_port]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "http_server.h"
#include "monitor.h"
#include "mqtt_broker.h"
#include "settings.h"

static net_status_t g_net = {.chip_ok = true, .link = true, .up = true, .dhcp = true,
                             .ip = {127, 0, 0, 1}, .netmask = {255, 0, 0, 0},
                             .mac = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55}};
static settings_t g_store;
static bool g_have_store;

const net_status_t *app_net_status(void) { return &g_net; }
void app_request_reboot(uint32_t delay_ms) { printf("[sim] Neustart angefordert (%u ms)\n", delay_ms); fflush(stdout); }

bool settings_storage_read(settings_t *s)
{
    if (!g_have_store) return false;
    *s = g_store;
    return true;
}

bool settings_storage_write(const settings_t *s)
{
    g_store = *s;
    g_have_store = true;
    return true;
}

int main(int argc, char **argv)
{
    settings_load();
    settings_t s = *settings_get();
    s.mqtt_port = (uint16_t)(argc > 1 ? atoi(argv[1]) : 18830);
    s.web_port = (uint16_t)(argc > 2 ? atoi(argv[2]) : 18080);
    settings_save(&s);

    mon_init();
    mon_set_log_capacity(settings_get()->max_log_entries);
    broker_init();
    http_init();
    broker_set_enabled(true);
    http_set_enabled(true);
    printf("[sim] MQTT %u, Web %u\n", s.mqtt_port, s.web_port);
    fflush(stdout);
    for (;;) {
        broker_poll();
        http_poll();
        usleep(500);
    }
}
