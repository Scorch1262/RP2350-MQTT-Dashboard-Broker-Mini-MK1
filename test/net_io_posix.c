/*
 * PC-Testumgebung: emuliert das W5500-Socketmodell mit POSIX-Sockets.
 * Damit laufen Broker, Monitor und Webserver unveraendert auf dem PC und
 * koennen mit echten MQTT-Clients und Browsern getestet werden.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "net_io.h"

#define NSOCK 8

typedef struct {
    nio_state_t st;
    int         fd;
    uint16_t    port;
} vsock_t;

static vsock_t g_s[NSOCK];

typedef struct {
    uint16_t port;
    int      fd;
} lfd_t;
static lfd_t g_listen[4];

uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

void nio_idle(void) {}

static int listen_fd(uint16_t port)
{
    for (int i = 0; i < 4; i++)
        if (g_listen[i].fd > 0 && g_listen[i].port == port) return g_listen[i].fd;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 8) < 0) {
        perror("bind/listen");
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, O_NONBLOCK);
    for (int i = 0; i < 4; i++)
        if (g_listen[i].fd <= 0) { g_listen[i].fd = fd; g_listen[i].port = port; break; }
    return fd;
}

nio_state_t nio_status(uint8_t sn)
{
    vsock_t *s = &g_s[sn];
    if (s->st == NIO_LISTEN) {
        int lfd = listen_fd(s->port);
        if (lfd < 0) return s->st;
        int fd = accept(lfd, NULL, NULL);
        if (fd >= 0) {
            fcntl(fd, F_SETFL, O_NONBLOCK);
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            s->fd = fd;
            s->st = NIO_ESTABLISHED;
        }
    } else if (s->st == NIO_ESTABLISHED) {
        char c;
        ssize_t r = recv(s->fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
        if (r == 0) s->st = NIO_CLOSE_WAIT;
        else if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) s->st = NIO_CLOSE_WAIT;
    } else if (s->st == NIO_CLOSING) {
        s->st = NIO_CLOSED;
    }
    return s->st;
}

void nio_listen(uint8_t sn, uint16_t port)
{
    g_s[sn].port = port;
    g_s[sn].st = NIO_LISTEN;
    listen_fd(port);
}

uint16_t nio_rx_avail(uint8_t sn)
{
    int n = 0;
    if (g_s[sn].fd <= 0) return 0;
    if (ioctl(g_s[sn].fd, FIONREAD, &n) < 0) return 0;
    return n > 2048 ? 2048 : (uint16_t)n; /* W5500: 2 KB Empfangspuffer */
}

int32_t nio_recv(uint8_t sn, uint8_t *buf, uint16_t len)
{
    ssize_t r = recv(g_s[sn].fd, buf, len, MSG_DONTWAIT);
    return r < 0 ? 0 : (int32_t)r;
}

bool nio_send_all(uint8_t sn, const uint8_t *buf, uint32_t len, uint32_t timeout_ms)
{
    vsock_t *s = &g_s[sn];
    if (s->st != NIO_ESTABLISHED && s->st != NIO_CLOSE_WAIT) return false;
    uint64_t deadline = now_ms() + timeout_ms;
    while (len) {
        ssize_t r = send(s->fd, buf, len > 2048 ? 2048 : len, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (r > 0) { buf += r; len -= (uint32_t)r; continue; }
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (now_ms() > deadline) return false;
            struct pollfd p = {s->fd, POLLOUT, 0};
            poll(&p, 1, 10);
            continue;
        }
        return false;
    }
    return true;
}

bool nio_tx_drained(uint8_t sn)
{
    (void)sn;
    return true;
}

void nio_disconnect(uint8_t sn)
{
    vsock_t *s = &g_s[sn];
    if (s->fd > 0) {
        shutdown(s->fd, SHUT_WR);
        close(s->fd);
        s->fd = 0;
    }
    s->st = NIO_CLOSING;
}

void nio_close(uint8_t sn)
{
    vsock_t *s = &g_s[sn];
    if (s->fd > 0) {
        struct linger l = {1, 0}; /* RST wie W5500 CLOSE */
        setsockopt(s->fd, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
        close(s->fd);
        s->fd = 0;
    }
    s->st = NIO_CLOSED;
}

void nio_remote(uint8_t sn, char *out, size_t n)
{
    struct sockaddr_in a;
    socklen_t al = sizeof(a);
    if (getpeername(g_s[sn].fd, (struct sockaddr *)&a, &al) == 0)
        snprintf(out, n, "%s:%u", inet_ntoa(a.sin_addr), ntohs(a.sin_port));
    else
        snprintf(out, n, "?");
}

void nio_ack_connect(uint8_t sn) { (void)sn; }
