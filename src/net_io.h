/*
 * Duenne Abstraktionsschicht ueber die W5500-Sockets.
 *
 * Broker und Webserver greifen ausschliesslich ueber diese Funktionen auf das
 * Netzwerk zu. Auf dem Board implementiert net_io_w5500.c sie mit der WIZnet
 * ioLibrary; fuer Tests auf dem PC gibt es eine Mock-Implementierung
 * (test/mock_net_io.c).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    NIO_CLOSED = 0,
    NIO_INIT,
    NIO_LISTEN,
    NIO_ESTABLISHED,
    NIO_CLOSE_WAIT,   /* Gegenstelle hat FIN gesendet                    */
    NIO_CLOSING,      /* FIN_WAIT / CLOSING / TIME_WAIT / LAST_ACK       */
    NIO_OTHER         /* SYN_SENT / SYN_RECV / UDP ...                   */
} nio_state_t;

uint64_t    now_ms(void);
/* vergangene Zeit seit t; robust, falls t neuer ist als ein zuvor gelesenes "now" */
static inline uint64_t ms_since(uint64_t t)
{
    uint64_t n = now_ms();
    return n > t ? n - t : 0;
}
void        nio_idle(void);                      /* Watchdog fuettern etc. */

nio_state_t nio_status(uint8_t sn);
void        nio_listen(uint8_t sn, uint16_t port); /* oeffnen + LISTEN      */
uint16_t    nio_rx_avail(uint8_t sn);
int32_t     nio_recv(uint8_t sn, uint8_t *buf, uint16_t len);
bool        nio_send_all(uint8_t sn, const uint8_t *buf, uint32_t len, uint32_t timeout_ms);
bool        nio_tx_drained(uint8_t sn);          /* alle Sendedaten bestaetigt */
void        nio_disconnect(uint8_t sn);          /* FIN (geordnet)          */
void        nio_close(uint8_t sn);               /* sofort schliessen       */
void        nio_remote(uint8_t sn, char *out, size_t n); /* "a.b.c.d:port" */
void        nio_ack_connect(uint8_t sn);

/* ---- gepufferter Ausgabestrom (HTTP-Antworten, MQTT-Pakete) ----------- */
typedef struct {
    uint8_t  sn;
    bool     err;
    uint16_t n;
    uint32_t timeout_ms;
    uint32_t total;
    uint8_t  buf[1400];
} out_t;

void out_begin(out_t *o, uint8_t sn, uint32_t timeout_ms);
void out_write(out_t *o, const void *data, size_t len);
void out_str(out_t *o, const char *s);
void out_printf(out_t *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void out_json_str(out_t *o, const char *s);              /* "..." mit Escaping */
void out_json_strn(out_t *o, const char *s, size_t len);
void out_ts(out_t *o, uint64_t ms);                      /* Sekunden mit 3 Nachkommastellen */
bool out_flush(out_t *o);
