/*
 * net_io-Implementierung fuer den WIZnet W5500 (ioLibrary).
 * Alle TCP-Sockets laufen im Non-Blocking-Modus, damit ein haengender
 * Client niemals die Hauptschleife blockieren kann.
 */
#include <stdio.h>

#include "hardware/watchdog.h"
#include "pico/time.h"

#include "net_io.h"
#include "socket.h"
#include "wizchip_conf.h"

uint64_t now_ms(void)
{
    return time_us_64() / 1000u;
}

void nio_idle(void)
{
    watchdog_update();
}

nio_state_t nio_status(uint8_t sn)
{
    switch (getSn_SR(sn)) {
    case SOCK_CLOSED:      return NIO_CLOSED;
    case SOCK_INIT:        return NIO_INIT;
    case SOCK_LISTEN:      return NIO_LISTEN;
    case SOCK_ESTABLISHED: return NIO_ESTABLISHED;
    case SOCK_CLOSE_WAIT:  return NIO_CLOSE_WAIT;
    case SOCK_FIN_WAIT:
    case SOCK_CLOSING:
    case SOCK_TIME_WAIT:
    case SOCK_LAST_ACK:    return NIO_CLOSING;
    default:               return NIO_OTHER;
    }
}

void nio_listen(uint8_t sn, uint16_t port)
{
    if (getSn_SR(sn) != SOCK_INIT) {
        if (socket(sn, Sn_MR_TCP, port, SF_TCP_NODELAY | SF_IO_NONBLOCK) != (int8_t)sn) return;
    }
    listen(sn);
}

uint16_t nio_rx_avail(uint8_t sn)
{
    return getSn_RX_RSR(sn);
}

int32_t nio_recv(uint8_t sn, uint8_t *buf, uint16_t len)
{
    return recv(sn, buf, len);
}

bool nio_send_all(uint8_t sn, const uint8_t *buf, uint32_t len, uint32_t timeout_ms)
{
    uint64_t deadline = now_ms() + timeout_ms;
    while (len) {
        uint8_t sr = getSn_SR(sn);
        if (sr != SOCK_ESTABLISHED && sr != SOCK_CLOSE_WAIT) return false;
        uint16_t fsr = getSn_TX_FSR(sn);
        uint16_t chunk = (len > fsr) ? fsr : (uint16_t)len;
        int32_t r = SOCK_BUSY;
        if (chunk) r = send(sn, (uint8_t *)buf, chunk);
        if (r > 0) {
            buf += r;
            len -= (uint32_t)r;
            deadline = now_ms() + timeout_ms;
            continue;
        }
        if (r == SOCK_BUSY) {
            if (now_ms() > deadline) return false;
            nio_idle();
            continue;
        }
        return false; /* Fehler, Socket wurde geschlossen */
    }
    return true;
}

bool nio_tx_drained(uint8_t sn)
{
    uint8_t sr = getSn_SR(sn);
    if (sr != SOCK_ESTABLISHED && sr != SOCK_CLOSE_WAIT) return true;
    return getSn_TX_FSR(sn) == getSn_TxMAX(sn);
}

void nio_disconnect(uint8_t sn)
{
    disconnect(sn);
}

void nio_close(uint8_t sn)
{
    close(sn);
}

void nio_remote(uint8_t sn, char *out, size_t n)
{
    uint8_t ip[4];
    getSn_DIPR(sn, ip);
    uint16_t port = getSn_DPORT(sn);
    snprintf(out, n, "%u.%u.%u.%u:%u", ip[0], ip[1], ip[2], ip[3], port);
}

void nio_ack_connect(uint8_t sn)
{
    if (getSn_IR(sn) & Sn_IR_CON) setSn_IR(sn, Sn_IR_CON);
}
