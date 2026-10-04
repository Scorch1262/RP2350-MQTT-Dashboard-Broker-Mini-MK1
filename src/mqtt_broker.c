/*
 * Eingebetteter MQTT-Broker (MQTT 3.1 / 3.1.1) fuer den W5500.
 */
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "monitor.h"
#include "mqtt_broker.h"
#include "net_io.h"
#include "settings.h"

#ifdef PICO_BUILD
#include "pico/rand.h"
static uint32_t rand32(void) { return get_rand_32(); }
#else
#include <stdlib.h>
static uint32_t rand32(void) { return ((uint32_t)rand() << 16) ^ (uint32_t)rand(); }
#endif

enum {
    PT_CONNECT = 1, PT_CONNACK, PT_PUBLISH, PT_PUBACK, PT_PUBREC, PT_PUBREL, PT_PUBCOMP,
    PT_SUBSCRIBE, PT_SUBACK, PT_UNSUBSCRIBE, PT_UNSUBACK, PT_PINGREQ, PT_PINGRESP, PT_DISCONNECT
};

typedef struct {
    bool    used;
    uint8_t qos;
    char    filter[MQTT_MAX_TOPIC_LEN + 1];
} sub_t;

typedef enum { CS_IDLE = 0, CS_TCP, CS_MQTT, CS_CLOSING } cstate_t;

typedef struct {
    uint8_t  sn;
    int      slot;
    cstate_t state;
    char     id[MQTT_MAX_CLIENT_ID + 1];
    char     addr[24];
    uint16_t keepalive;
    uint64_t tcp_since;
    uint64_t connected_at;
    uint64_t last_rx;
    uint64_t last_seen;
    uint64_t closing_since;
    uint32_t msg_count;
    uint16_t next_pid;
    sub_t    subs[MQTT_MAX_SUBS];
    bool     has_will;
    uint8_t  will_qos;
    bool     will_retain;
    char     will_topic[MQTT_MAX_TOPIC_LEN + 1];
    uint16_t will_len;
    uint8_t  will_payload[MQTT_WILL_MAX_PAYLOAD];
    uint32_t rx_len;
    uint32_t discard;
    uint8_t  rx[MQTT_RXBUF_SIZE];
} client_t;

typedef struct {
    bool     used;
    uint8_t  qos;
    uint16_t len;
    uint64_t stamp;
    char     topic[MQTT_MAX_TOPIC_LEN + 1];
    uint8_t  data[MQTT_RETAIN_MAX_PAYLOAD];
} retained_t;

static client_t   g_clients[MQTT_MAX_CLIENTS];
static retained_t g_retained[MQTT_MAX_RETAINED];
static bool       g_enabled;
static uint16_t   g_port;
static uint64_t   g_started;
static uint64_t   g_retain_stamp;
static out_t      g_out;

void (*broker_on_traffic)(void) = NULL;

static bool is_active(const client_t *c) { return c->state == CS_TCP || c->state == CS_MQTT; }

/* ---- Lesehilfen -------------------------------------------------------- */

typedef struct {
    const uint8_t *p;
    uint32_t       n;
    uint32_t       i;
    bool           err;
} rd_t;

static uint8_t rd_u8(rd_t *r)
{
    if (r->i + 1 > r->n) { r->err = true; return 0; }
    return r->p[r->i++];
}

static uint16_t rd_u16(rd_t *r)
{
    if (r->i + 2 > r->n) { r->err = true; return 0; }
    uint16_t v = (uint16_t)((r->p[r->i] << 8) | r->p[r->i + 1]);
    r->i += 2;
    return v;
}

static const uint8_t *rd_bytes(rd_t *r, uint16_t *len)
{
    *len = rd_u16(r);
    if (r->err || r->i + *len > r->n) { r->err = true; *len = 0; return NULL; }
    const uint8_t *s = r->p + r->i;
    r->i += *len;
    return s;
}

/* ---- Topic-Pruefung / Matching ---------------------------------------- */

bool mqtt_filter_valid(const char *f, uint32_t len)
{
    if (len == 0 || len > MQTT_MAX_TOPIC_LEN) return false;
    for (uint32_t i = 0; i < len; i++) {
        char c = f[i];
        if (c == 0) return false;
        if (c == '+') {
            if (!((i == 0 || f[i - 1] == '/') && (i + 1 == len || f[i + 1] == '/'))) return false;
        } else if (c == '#') {
            if (!((i == 0 || f[i - 1] == '/') && i + 1 == len)) return false;
        }
    }
    return true;
}

static bool topic_name_valid(const uint8_t *t, uint32_t len)
{
    if (len == 0 || len > MQTT_MAX_TOPIC_LEN) return false;
    for (uint32_t i = 0; i < len; i++)
        if (t[i] == 0 || t[i] == '+' || t[i] == '#') return false;
    return true;
}

bool mqtt_topic_matches(const char *f, const char *t)
{
    if (t[0] == '$' && (f[0] == '+' || f[0] == '#')) return false;
    while (*f) {
        if (*f == '#') return true;
        if (*f == '+') {
            while (*t && *t != '/') t++;
            f++;
        } else {
            while (*f && *f != '/') {
                if (*f != *t) return false;
                f++;
                t++;
            }
            if (*t != '/' && *t != '\0') return false;
        }
        /* f steht auf '/' oder Ende, t ebenso */
        if (*f == '\0') return *t == '\0';
        if (*t == '\0') return f[1] == '#' && f[2] == '\0'; /* "a/#" passt auch auf "a" */
        f++;
        t++;
    }
    return *t == '\0';
}

/* ---- Senden ------------------------------------------------------------ */

static size_t encode_len(uint8_t *buf, uint32_t len)
{
    size_t n = 0;
    do {
        uint8_t b = len % 128;
        len /= 128;
        if (len) b |= 0x80;
        buf[n++] = b;
    } while (len && n < 4);
    return n;
}

static bool send_raw(client_t *c, const uint8_t *buf, size_t n)
{
    out_begin(&g_out, c->sn, MQTT_SEND_TIMEOUT_MS);
    out_write(&g_out, buf, n);
    return out_flush(&g_out);
}

static void send_ack(client_t *c, uint8_t first, uint16_t pid)
{
    uint8_t b[4] = {first, 2, (uint8_t)(pid >> 8), (uint8_t)pid};
    send_raw(c, b, 4);
}

static void deliver(client_t *d, const char *topic, const uint8_t *payload, uint32_t plen,
                    int qos, bool retain)
{
    uint32_t tlen = (uint32_t)strlen(topic);
    uint32_t rl = 2 + tlen + (qos ? 2 : 0) + plen;
    uint8_t hdr[8];
    size_t n = 0;
    hdr[n++] = (uint8_t)(0x30 | (qos << 1) | (retain ? 1 : 0));
    n += encode_len(hdr + n, rl);
    hdr[n++] = (uint8_t)(tlen >> 8);
    hdr[n++] = (uint8_t)tlen;
    out_begin(&g_out, d->sn, MQTT_SEND_TIMEOUT_MS);
    out_write(&g_out, hdr, n);
    out_write(&g_out, topic, tlen);
    if (qos) {
        if (d->next_pid == 0) d->next_pid = 1;
        uint16_t pid = d->next_pid++;
        uint8_t p[2] = {(uint8_t)(pid >> 8), (uint8_t)pid};
        out_write(&g_out, p, 2);
    }
    out_write(&g_out, payload, plen);
    out_flush(&g_out);
}

/* ---- Retained ---------------------------------------------------------- */

static void retained_store(const char *topic, const uint8_t *data, uint32_t len, int qos)
{
    retained_t *slot = NULL;
    for (int i = 0; i < MQTT_MAX_RETAINED; i++)
        if (g_retained[i].used && strcmp(g_retained[i].topic, topic) == 0) { slot = &g_retained[i]; break; }
    if (len == 0 || len > MQTT_RETAIN_MAX_PAYLOAD) {
        /* leere Payload loescht; zu grosse Payload kann nicht gehalten werden */
        if (slot) slot->used = false;
        return;
    }
    if (!slot) {
        for (int i = 0; i < MQTT_MAX_RETAINED; i++)
            if (!g_retained[i].used) { slot = &g_retained[i]; break; }
    }
    if (!slot) {
        slot = &g_retained[0];
        for (int i = 1; i < MQTT_MAX_RETAINED; i++)
            if (g_retained[i].stamp < slot->stamp) slot = &g_retained[i];
    }
    slot->used = true;
    slot->qos = (uint8_t)qos;
    slot->len = (uint16_t)len;
    slot->stamp = ++g_retain_stamp;
    strncpy(slot->topic, topic, sizeof(slot->topic) - 1);
    slot->topic[sizeof(slot->topic) - 1] = 0;
    memcpy(slot->data, data, len);
}

int broker_retained_count(void)
{
    int n = 0;
    for (int i = 0; i < MQTT_MAX_RETAINED; i++) n += g_retained[i].used;
    return n;
}

/* ---- Routing ----------------------------------------------------------- */

static void route(int src_slot, const char *cid, const char *topic, const uint8_t *payload,
                  uint32_t plen, int qos, bool retain)
{
    mon_on_message(src_slot, cid, topic, payload, plen, qos);
    if (retain) retained_store(topic, payload, plen, qos);
    for (int i = 0; i < MQTT_MAX_CLIENTS; i++) {
        client_t *d = &g_clients[i];
        if (d->state != CS_MQTT) continue;
        int best = -1;
        for (int s = 0; s < MQTT_MAX_SUBS; s++) {
            if (d->subs[s].used && d->subs[s].qos > best && mqtt_topic_matches(d->subs[s].filter, topic))
                best = d->subs[s].qos;
        }
        if (best >= 0) deliver(d, topic, payload, plen, qos < best ? qos : best, false);
    }
    if (broker_on_traffic) broker_on_traffic();
}

/* ---- Client-Lebenszyklus ---------------------------------------------- */

static void client_reset_fields(client_t *c)
{
    c->id[0] = 0;
    c->addr[0] = 0;
    c->keepalive = 0;
    c->msg_count = 0;
    c->next_pid = 1;
    memset(c->subs, 0, sizeof(c->subs));
    c->has_will = false;
    c->will_len = 0;
    c->rx_len = 0;
    c->discard = 0;
}

/* Client logisch entfernen (Will optional veroeffentlichen) */
static void client_lost(client_t *c, bool publish_will)
{
    if (c->state == CS_MQTT) {
        if (publish_will && c->has_will) {
            c->has_will = false;
            route(c->slot, c->id, c->will_topic, c->will_payload, c->will_len, c->will_qos, c->will_retain);
        }
        mon_on_disconnect(c->slot, c->id);
    }
    client_reset_fields(c);
    c->state = CS_CLOSING;
    c->closing_since = now_ms();
}

static void client_drop(client_t *c, bool publish_will, bool hard)
{
    client_lost(c, publish_will);
    if (hard) {
        nio_close(c->sn);
        c->state = CS_IDLE;
    } else {
        nio_disconnect(c->sn);
    }
}

/* ---- Pakete ------------------------------------------------------------ */

static void send_connack(client_t *c, uint8_t rc)
{
    uint8_t b[4] = {0x20, 2, 0, rc};
    send_raw(c, b, 4);
}

static void handle_connect(client_t *c, const uint8_t *body, uint32_t len)
{
    rd_t r = {body, len, 0, false};
    uint16_t pn_len;
    const uint8_t *pn = rd_bytes(&r, &pn_len);
    uint8_t level = rd_u8(&r);
    uint8_t flags = rd_u8(&r);
    uint16_t ka = rd_u16(&r);
    if (r.err) { client_drop(c, false, true); return; }

    bool proto_ok = (pn_len == 4 && memcmp(pn, "MQTT", 4) == 0 && level == 4) ||
                    (pn_len == 6 && memcmp(pn, "MQIsdp", 6) == 0 && level == 3);
    if (!proto_ok) {
        send_connack(c, 0x01); /* unacceptable protocol version (z. B. MQTT 5) */
        client_drop(c, false, false);
        return;
    }
    if (flags & 0x01) { client_drop(c, false, true); return; }

    uint16_t cid_len;
    const uint8_t *cid = rd_bytes(&r, &cid_len);

    bool has_will = false;
    uint16_t wt_len = 0, wm_len = 0;
    const uint8_t *wt = NULL, *wm = NULL;
    if (flags & 0x04) {
        wt = rd_bytes(&r, &wt_len);
        wm = rd_bytes(&r, &wm_len);
        if (((flags >> 3) & 3) == 3) { client_drop(c, false, true); return; }
        has_will = true;
    } else if (flags & 0x38) {
        client_drop(c, false, true);
        return;
    }
    uint16_t user_len = 0, pass_len = 0;
    const uint8_t *user = NULL, *pass = NULL;
    if (flags & 0x80) user = rd_bytes(&r, &user_len);
    if (flags & 0x40) pass = rd_bytes(&r, &pass_len);
    if (r.err) { client_drop(c, false, true); return; }

    /* Authentifizierung (wie AuthPlugin der Python-Version) */
    const settings_t *s = settings_get();
    bool auth_ok = s->allow_anonymous || s->username[0] == 0;
    if (!auth_ok && user) {
        size_t eu = strlen(s->username), ep = strlen(s->password);
        bool user_ok = user_len == eu && memcmp(user, s->username, eu) == 0;
        bool pass_ok = pass ? (pass_len == ep && memcmp(pass, s->password, ep) == 0) : (ep == 0);
        auth_ok = user_ok && pass_ok;
    }
    if (!auth_ok) {
        send_connack(c, 0x05);
        client_drop(c, false, false);
        return;
    }

    if (cid_len > MQTT_MAX_CLIENT_ID || memchr(cid, 0, cid_len)) {
        send_connack(c, 0x02);
        client_drop(c, false, false);
        return;
    }
    char id[MQTT_MAX_CLIENT_ID + 1];
    if (cid_len == 0) snprintf(id, sizeof(id), "auto-%08lx", (unsigned long)rand32());
    else {
        memcpy(id, cid, cid_len);
        id[cid_len] = 0;
    }

    /* gleiche Client-ID bereits verbunden -> alte Verbindung trennen (MQTT-Spezifikation) */
    for (int i = 0; i < MQTT_MAX_CLIENTS; i++) {
        client_t *o = &g_clients[i];
        if (o != c && o->state == CS_MQTT && strcmp(o->id, id) == 0) client_drop(o, false, true);
    }

    strcpy(c->id, id);
    c->keepalive = ka;
    c->connected_at = now_ms();
    c->last_seen = c->connected_at;
    c->msg_count = 0;
    c->next_pid = 1;
    c->has_will = false;
    if (has_will && topic_name_valid(wt, wt_len) && wm_len <= MQTT_WILL_MAX_PAYLOAD) {
        c->has_will = true;
        memcpy(c->will_topic, wt, wt_len);
        c->will_topic[wt_len] = 0;
        memcpy(c->will_payload, wm, wm_len);
        c->will_len = wm_len;
        c->will_qos = (flags >> 3) & 3;
        c->will_retain = (flags & 0x20) != 0;
    }
    c->state = CS_MQTT;
    send_connack(c, 0x00);
    mon_on_connect(c->slot, c->id);
}

static void handle_publish(client_t *c, uint8_t h, const uint8_t *body, uint32_t len)
{
    int qos = (h >> 1) & 3;
    bool retain = h & 1;
    if (qos == 3) { client_drop(c, true, true); return; }
    rd_t r = {body, len, 0, false};
    uint16_t tlen;
    const uint8_t *t = rd_bytes(&r, &tlen);
    uint16_t pid = 0;
    if (qos) pid = rd_u16(&r);
    if (r.err || !topic_name_valid(t, tlen)) { client_drop(c, true, true); return; }
    char topic[MQTT_MAX_TOPIC_LEN + 1];
    memcpy(topic, t, tlen);
    topic[tlen] = 0;
    if (qos == 1) send_ack(c, 0x40, pid);
    else if (qos == 2) send_ack(c, 0x50, pid);
    c->msg_count++;
    route(c->slot, c->id, topic, body + r.i, len - r.i, qos, retain);
}

static int add_sub(client_t *c, const char *filter, uint8_t qos)
{
    int free_idx = -1;
    for (int i = 0; i < MQTT_MAX_SUBS; i++) {
        if (c->subs[i].used && strcmp(c->subs[i].filter, filter) == 0) {
            c->subs[i].qos = qos;
            return i;
        }
        if (!c->subs[i].used && free_idx < 0) free_idx = i;
    }
    if (free_idx < 0) return -1;
    c->subs[free_idx].used = true;
    c->subs[free_idx].qos = qos;
    strcpy(c->subs[free_idx].filter, filter);
    return free_idx;
}

static void handle_subscribe(client_t *c, uint8_t h, const uint8_t *body, uint32_t len)
{
    if ((h & 0x0F) != 0x02) { client_drop(c, true, true); return; }
    rd_t r = {body, len, 0, false};
    uint16_t pid = rd_u16(&r);
    uint8_t codes[64];
    int new_idx[64];
    int ncodes = 0, nnew = 0;
    while (!r.err && r.i < r.n) {
        uint16_t flen;
        const uint8_t *f = rd_bytes(&r, &flen);
        uint8_t q = rd_u8(&r);
        if (r.err) break;
        uint8_t rc = 0x80;
        if (q <= 2 && mqtt_filter_valid((const char *)f, flen)) {
            char filt[MQTT_MAX_TOPIC_LEN + 1];
            memcpy(filt, f, flen);
            filt[flen] = 0;
            int si = add_sub(c, filt, q > 1 ? 1 : q);
            if (si >= 0) {
                rc = c->subs[si].qos;
                mon_on_subscribe(c->slot, c->id, filt, rc);
                if (nnew < 64) new_idx[nnew++] = si;
            }
        }
        if (ncodes < 64) codes[ncodes++] = rc;
    }
    if (r.err || ncodes == 0) { client_drop(c, true, true); return; }

    uint8_t hdr[8];
    size_t n = 0;
    hdr[n++] = 0x90;
    n += encode_len(hdr + n, 2u + (uint32_t)ncodes);
    hdr[n++] = (uint8_t)(pid >> 8);
    hdr[n++] = (uint8_t)pid;
    out_begin(&g_out, c->sn, MQTT_SEND_TIMEOUT_MS);
    out_write(&g_out, hdr, n);
    out_write(&g_out, codes, (size_t)ncodes);
    out_flush(&g_out);

    /* Retained Messages an neue Abos ausliefern */
    for (int k = 0; k < nnew; k++) {
        sub_t *s = &c->subs[new_idx[k]];
        for (int i = 0; i < MQTT_MAX_RETAINED; i++) {
            retained_t *rm = &g_retained[i];
            if (!rm->used || !mqtt_topic_matches(s->filter, rm->topic)) continue;
            int q = rm->qos < s->qos ? rm->qos : s->qos;
            deliver(c, rm->topic, rm->data, rm->len, q, true);
        }
    }
}

static void handle_unsubscribe(client_t *c, uint8_t h, const uint8_t *body, uint32_t len)
{
    if ((h & 0x0F) != 0x02) { client_drop(c, true, true); return; }
    rd_t r = {body, len, 0, false};
    uint16_t pid = rd_u16(&r);
    int count = 0;
    while (!r.err && r.i < r.n) {
        uint16_t flen;
        const uint8_t *f = rd_bytes(&r, &flen);
        if (r.err) break;
        count++;
        if (flen == 0 || flen > MQTT_MAX_TOPIC_LEN) continue;
        char filt[MQTT_MAX_TOPIC_LEN + 1];
        memcpy(filt, f, flen);
        filt[flen] = 0;
        for (int i = 0; i < MQTT_MAX_SUBS; i++) {
            if (c->subs[i].used && strcmp(c->subs[i].filter, filt) == 0) c->subs[i].used = false;
        }
        mon_on_unsubscribe(c->slot, c->id, filt);
    }
    if (r.err || count == 0) { client_drop(c, true, true); return; }
    send_ack(c, 0xB0, pid);
}

static void handle_packet(client_t *c, uint8_t h, const uint8_t *body, uint32_t len)
{
    uint8_t type = h >> 4;
    c->last_seen = now_ms();
    if (c->state == CS_TCP) {
        if (type != PT_CONNECT) { client_drop(c, false, true); return; }
        handle_connect(c, body, len);
        return;
    }
    switch (type) {
    case PT_PUBLISH:     handle_publish(c, h, body, len); break;
    case PT_PUBACK:
    case PT_PUBREC:
    case PT_PUBCOMP:     break; /* Bestaetigungen fuer ausgehende QoS-1-Nachrichten */
    case PT_PUBREL:
        if (len >= 2) send_ack(c, 0x70, (uint16_t)((body[0] << 8) | body[1]));
        break;
    case PT_SUBSCRIBE:   handle_subscribe(c, h, body, len); break;
    case PT_UNSUBSCRIBE: handle_unsubscribe(c, h, body, len); break;
    case PT_PINGREQ: {
        uint8_t b[2] = {0xD0, 0x00};
        send_raw(c, b, 2);
        break;
    }
    case PT_DISCONNECT:
        c->has_will = false;
        client_drop(c, false, false);
        break;
    default:
        client_drop(c, true, true); /* CONNECT doppelt oder unbekannter Typ */
        break;
    }
}

/* Paket groesser als der Empfangspuffer: nur protokollieren, Inhalt verwerfen */
static void handle_oversize(client_t *c, const uint8_t *p, uint32_t avail, uint32_t hdr, uint32_t rl)
{
    if (c->state != CS_MQTT || (p[0] >> 4) != PT_PUBLISH) { client_drop(c, true, true); return; }
    int qos = (p[0] >> 1) & 3;
    char topic[MQTT_MAX_TOPIC_LEN + 1] = "?";
    if (avail >= hdr + 2) {
        uint32_t tlen = (uint32_t)((p[hdr] << 8) | p[hdr + 1]);
        if (tlen && tlen <= MQTT_MAX_TOPIC_LEN && avail >= hdr + 2 + tlen) {
            memcpy(topic, p + hdr + 2, tlen);
            topic[tlen] = 0;
            if (qos && avail >= hdr + 4 + tlen) {
                uint16_t pid = (uint16_t)((p[hdr + 2 + tlen] << 8) | p[hdr + 3 + tlen]);
                send_ack(c, qos == 1 ? 0x40 : 0x50, pid);
            }
        }
    }
    char note[96];
    snprintf(note, sizeof(note), "[verworfen: %lu Bytes - groesser als Puffer (%u Bytes)]",
             (unsigned long)(hdr + rl), (unsigned)MQTT_RXBUF_SIZE);
    c->msg_count++;
    c->last_seen = now_ms();
    mon_on_message_note(c->slot, c->id, topic, note, qos);
    if (broker_on_traffic) broker_on_traffic();
}

static void process_buffer(client_t *c)
{
    uint32_t off = 0;
    while (is_active(c) && c->rx_len - off >= 2) {
        const uint8_t *p = c->rx + off;
        uint32_t avail = c->rx_len - off;
        uint32_t rl = 0, mult = 1, i = 1;
        bool done = false;
        while (i < avail && i <= 4) {
            rl += (uint32_t)(p[i] & 0x7F) * mult;
            mult <<= 7;
            if (!(p[i] & 0x80)) { done = true; break; }
            i++;
        }
        if (!done) {
            if (i > 4) { client_drop(c, true, true); return; } /* ungueltige Laengenangabe */
            break;                                            /* Header noch unvollstaendig */
        }
        uint32_t hdr = i + 1;
        uint32_t total = hdr + rl;
        if (total > MQTT_RXBUF_SIZE) {
            handle_oversize(c, p, avail, hdr, rl);
            if (!is_active(c)) return;
            c->discard = total - avail;
            off += avail;
            break;
        }
        if (avail < total) break;
        handle_packet(c, p[0], p + hdr, rl);
        off += total;
    }
    if (!is_active(c)) return;
    if (off) {
        memmove(c->rx, c->rx + off, c->rx_len - off);
        c->rx_len -= off;
    }
}

static void client_read(client_t *c)
{
    static uint8_t scratch[512];
    while (is_active(c)) {
        uint16_t avail = nio_rx_avail(c->sn);
        if (!avail) break;
        if (c->discard) {
            uint32_t n = avail;
            if (n > c->discard) n = c->discard;
            if (n > sizeof(scratch)) n = sizeof(scratch);
            int32_t r = nio_recv(c->sn, scratch, (uint16_t)n);
            if (r <= 0) break;
            c->discard -= (uint32_t)r;
            c->last_rx = now_ms();
            continue;
        }
        uint32_t space = MQTT_RXBUF_SIZE - c->rx_len;
        if (space == 0) { client_drop(c, true, true); break; }
        uint32_t n = avail < space ? avail : space;
        int32_t r = nio_recv(c->sn, c->rx + c->rx_len, (uint16_t)n);
        if (r <= 0) break;
        c->rx_len += (uint32_t)r;
        c->last_rx = now_ms();
        process_buffer(c);
    }
}

/* ---- Poll-Schleife ----------------------------------------------------- */

static void slot_poll(client_t *c)
{
    uint64_t now = now_ms();
    switch (nio_status(c->sn)) {
    case NIO_CLOSED:
        if (is_active(c)) client_lost(c, true);
        c->state = CS_IDLE;
        nio_listen(c->sn, g_port);
        break;
    case NIO_INIT:
        nio_listen(c->sn, g_port);
        break;
    case NIO_LISTEN:
        break;
    case NIO_ESTABLISHED:
        if (c->state == CS_IDLE) {
            client_reset_fields(c);
            c->state = CS_TCP;
            c->tcp_since = now;
            c->last_rx = now;
            nio_remote(c->sn, c->addr, sizeof(c->addr));
            nio_ack_connect(c->sn);
        }
        if (c->state == CS_CLOSING) {
            if (now - c->closing_since > 3000) { nio_close(c->sn); c->state = CS_IDLE; }
            break;
        }
        client_read(c);
        if (c->state == CS_TCP && now - c->tcp_since > MQTT_CONNECT_TIMEOUT_MS) {
            client_drop(c, false, true);
        } else if (c->state == CS_MQTT && c->keepalive &&
                   now - c->last_rx > (uint64_t)c->keepalive * 1500u) {
            client_drop(c, true, true); /* Keepalive abgelaufen -> Last Will */
        }
        break;
    case NIO_CLOSE_WAIT:
        if (is_active(c)) {
            client_read(c);
            if (is_active(c)) client_lost(c, true); /* Gegenstelle ohne DISCONNECT weg */
            nio_disconnect(c->sn);
            c->closing_since = now;
        } else if (c->state == CS_IDLE) {
            nio_disconnect(c->sn);
            c->state = CS_CLOSING;
            c->closing_since = now;
        } else if (now - c->closing_since > 3000) {
            nio_close(c->sn);
            c->state = CS_IDLE;
        }
        break;
    case NIO_CLOSING:
        if (is_active(c)) client_lost(c, true);
        if (c->state == CS_IDLE) { c->state = CS_CLOSING; c->closing_since = now; }
        if (now - c->closing_since > 3000) { nio_close(c->sn); c->state = CS_IDLE; }
        break;
    case NIO_OTHER:
    default:
        break;
    }
}

void broker_init(void)
{
    memset(g_clients, 0, sizeof(g_clients));
    memset(g_retained, 0, sizeof(g_retained));
    for (int i = 0; i < MQTT_MAX_CLIENTS; i++) {
        g_clients[i].sn = (uint8_t)(SOCK_MQTT_FIRST + i);
        g_clients[i].slot = i;
        g_clients[i].state = CS_IDLE;
    }
    g_port = settings_get()->mqtt_port;
    g_enabled = false;
    g_started = 0;
}

static void close_all(void)
{
    for (int i = 0; i < MQTT_MAX_CLIENTS; i++) {
        client_t *c = &g_clients[i];
        if (is_active(c)) client_lost(c, false);
        nio_close(c->sn);
        c->state = CS_IDLE;
    }
}

void broker_restart(bool reset_monitor)
{
    close_all();
    g_port = settings_get()->mqtt_port;
    if (reset_monitor) mon_reset_traffic();
    g_started = now_ms();
}

void broker_set_enabled(bool enabled)
{
    if (enabled == g_enabled) return;
    g_enabled = enabled;
    if (enabled) {
        g_port = settings_get()->mqtt_port;
        g_started = now_ms();
    } else {
        close_all();
        g_started = 0;
    }
}

bool broker_enabled(void) { return g_enabled; }
uint64_t broker_started_at(void) { return g_started; }

void broker_poll(void)
{
    if (!g_enabled) return;
    for (int i = 0; i < MQTT_MAX_CLIENTS; i++) slot_poll(&g_clients[i]);
}

const char *broker_client_id(int slot)
{
    if (slot < 0 || slot >= MQTT_MAX_CLIENTS) return NULL;
    client_t *c = &g_clients[slot];
    return c->state == CS_MQTT ? c->id : NULL;
}

int broker_client_count(void)
{
    int n = 0;
    for (int i = 0; i < MQTT_MAX_CLIENTS; i++) n += g_clients[i].state == CS_MQTT;
    return n;
}

void broker_resync_monitor(void)
{
    for (int i = 0; i < MQTT_MAX_CLIENTS; i++) {
        client_t *c = &g_clients[i];
        if (c->state != CS_MQTT) continue;
        c->msg_count = 0;
        for (int s = 0; s < MQTT_MAX_SUBS; s++)
            if (c->subs[s].used) mon_add_subscriber(c->slot, c->subs[s].filter);
    }
}

void broker_write_clients_json(out_t *o, uint32_t idle_timeout_s)
{
    client_t *list[MQTT_MAX_CLIENTS];
    int n = 0;
    for (int i = 0; i < MQTT_MAX_CLIENTS; i++)
        if (g_clients[i].state == CS_MQTT) list[n++] = &g_clients[i];
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && list[j - 1]->connected_at > list[j]->connected_at; j--) {
            client_t *t = list[j]; list[j] = list[j - 1]; list[j - 1] = t;
        }
    uint64_t now = now_ms();
    out_str(o, "[");
    for (int i = 0; i < n; i++) {
        client_t *c = list[i];
        if (i) out_str(o, ",");
        out_str(o, "{\"id\":");
        out_json_str(o, c->id);
        out_str(o, ",\"address\":");
        out_json_str(o, c->addr[0] ? c->addr : "?");
        out_str(o, ",\"connected_at\":");
        out_ts(o, c->connected_at);
        out_str(o, ",\"last_seen\":");
        out_ts(o, c->last_seen);
        out_str(o, ",\"subs\":[");
        int k = 0;
        for (int s = 0; s < MQTT_MAX_SUBS; s++) {
            if (!c->subs[s].used) continue;
            if (k++) out_str(o, ",");
            out_json_str(o, c->subs[s].filter);
        }
        bool idle = idle_timeout_s && (now - c->last_seen) > (uint64_t)idle_timeout_s * 1000u;
        out_printf(o, "],\"msg_count\":%lu,\"keepalive\":%u,\"idle\":%s}",
                   (unsigned long)c->msg_count, c->keepalive, idle ? "true" : "false");
    }
    out_str(o, "]");
}
