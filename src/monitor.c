/*
 * Monitor-Zustand (Topics, Paket-Log, Flashes, Nachrichtenrate).
 */
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "monitor.h"
#include "mqtt_broker.h"
#include "settings.h"

typedef struct {
    bool     used;
    char     name[MQTT_MAX_TOPIC_LEN + 1];
    uint32_t count;
    int8_t   last_qos;                      /* -1 = noch keine Nachricht */
    char     last_client[MQTT_MAX_CLIENT_ID + 1];
    uint64_t last_seen;                     /* 0 = nie */
    uint64_t touched;                       /* fuer Verdraengung (LRU) */
    char     last_payload[MON_PREVIEW_BUF];
    uint8_t  pub_mask;                      /* Bit je Client-Slot */
    uint8_t  sub_mask;
} mon_topic_t;

typedef enum { EV_CONNECT = 0, EV_DISCONNECT, EV_SUBSCRIBE, EV_UNSUBSCRIBE, EV_MESSAGE } ev_t;
static const char *const EV_NAMES[] = {"connect", "disconnect", "subscribe", "unsubscribe", "message"};

typedef struct {
    uint32_t seq;
    uint64_t ts;
    uint8_t  type;
    int8_t   qos;          /* -1 = keiner */
    bool     has_topic;
    bool     has_payload;
    char     client[MQTT_MAX_CLIENT_ID + 1];
    char     topic[MQTT_MAX_TOPIC_LEN + 1];
    char     payload[MON_PREVIEW_BUF];
} mon_log_t;

typedef struct {
    uint64_t ts;
    char     client[MQTT_MAX_CLIENT_ID + 1];
    char     topic[MQTT_MAX_TOPIC_LEN + 1];
} mon_flash_t;

static mon_topic_t g_topics[MON_MAX_TOPICS];
static mon_log_t   g_log[MON_LOG_CAPACITY];
static uint32_t    g_log_next, g_log_count, g_log_max = MON_LOG_CAPACITY;
static uint32_t    g_log_seq, g_log_epoch;
static mon_flash_t g_flash[MON_FLASH_CAPACITY];
static uint32_t    g_flash_next;
static uint32_t    g_rate_bucket[8];
static uint64_t    g_rate_sec[8];
static uint32_t    g_msgs_total;

static void copy_str(char *dst, size_t dstsz, const char *src)
{
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dstsz) n = dstsz - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

void mon_init(void)
{
    memset(g_topics, 0, sizeof(g_topics));
    memset(g_flash, 0, sizeof(g_flash));
    g_log_next = g_log_count = 0;
    g_log_seq = 0;
    g_log_epoch = 1;
    g_flash_next = 0;
    memset(g_rate_bucket, 0, sizeof(g_rate_bucket));
    memset(g_rate_sec, 0, sizeof(g_rate_sec));
    g_msgs_total = 0;
}

void mon_reset_traffic(void)
{
    memset(g_topics, 0, sizeof(g_topics));
    memset(g_flash, 0, sizeof(g_flash));
    g_flash_next = 0;
    g_log_next = g_log_count = 0;
    g_log_epoch++;
}

void mon_set_log_capacity(uint16_t n)
{
    if (n < 10) n = 10;
    if (n > MON_LOG_CAPACITY) n = MON_LOG_CAPACITY;
    g_log_max = n;
    if (g_log_count > g_log_max) g_log_count = g_log_max;
}

/* ---- Payload-Vorschau (wie AppState._preview_payload) ----------------- */

static bool utf8_valid(const uint8_t *d, uint32_t n)
{
    uint32_t i = 0;
    while (i < n) {
        uint8_t c = d[i];
        uint32_t extra;
        uint32_t cp;
        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0) { extra = 1; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07; }
        else return false;
        if (i + extra >= n) return false;
        for (uint32_t k = 1; k <= extra; k++) {
            if ((d[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (d[i + k] & 0x3F);
        }
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += extra + 1;
    }
    return true;
}

void mon_make_preview(const uint8_t *d, uint32_t n, char *out, size_t outsz)
{
    static const char hex[] = "0123456789abcdef";
    bool text = utf8_valid(d, n);
    if (text) {
        for (uint32_t i = 0; i < n; i++) {
            if (d[i] < 9) { text = false; break; }
        }
    }
    size_t o = 0;
    if (text) {
        uint32_t m = n;
        bool cut = false;
        if (m > MON_PREVIEW_LIMIT) {
            m = MON_PREVIEW_LIMIT;
            while (m > 0 && (d[m] & 0xC0) == 0x80) m--; /* nicht mitten im Zeichen schneiden */
            cut = true;
        }
        if (m > outsz - 4) m = (uint32_t)(outsz - 4);
        memcpy(out, d, m);
        o = m;
        if (cut) { memcpy(out + o, "\xE2\x80\xA6", 3); o += 3; } /* "…" */
        out[o] = 0;
        return;
    }
    /* Binaer: "0x" + Hex mit Leerzeichen, auf MON_PREVIEW_LIMIT Zeichen gekuerzt */
    char tmp[MON_PREVIEW_LIMIT + 2];
    size_t t = 0;
    bool cut = false;
    for (uint32_t i = 0; i < n; i++) {
        char part[3] = {hex[d[i] >> 4], hex[d[i] & 15], ' '};
        size_t plen = (i + 1 < n) ? 3 : 2;
        for (size_t k = 0; k < plen; k++) {
            if (t >= MON_PREVIEW_LIMIT) { cut = true; break; }
            tmp[t++] = part[k];
        }
        if (cut) break;
    }
    out[o++] = '0';
    out[o++] = 'x';
    if (t > outsz - o - 4) t = outsz - o - 4;
    memcpy(out + o, tmp, t);
    o += t;
    if (cut) { memcpy(out + o, "\xE2\x80\xA6", 3); o += 3; }
    out[o] = 0;
}

/* ---- Topics ------------------------------------------------------------ */

static mon_topic_t *find_topic(const char *name)
{
    for (int i = 0; i < MON_MAX_TOPICS; i++)
        if (g_topics[i].used && strcmp(g_topics[i].name, name) == 0) return &g_topics[i];
    return NULL;
}

static mon_topic_t *ensure_topic(const char *name)
{
    mon_topic_t *t = find_topic(name);
    if (t) return t;
    for (int i = 0; i < MON_MAX_TOPICS; i++) {
        if (!g_topics[i].used) { t = &g_topics[i]; break; }
    }
    if (!t) {
        /* Tabelle voll: am laengsten unberuehrtes Topic ohne Abonnenten verdraengen */
        mon_topic_t *best = NULL;
        for (int pass = 0; pass < 2 && !best; pass++) {
            for (int i = 0; i < MON_MAX_TOPICS; i++) {
                mon_topic_t *c = &g_topics[i];
                if (pass == 0 && c->sub_mask) continue;
                if (!best || c->touched < best->touched) best = c;
            }
        }
        t = best;
    }
    memset(t, 0, sizeof(*t));
    t->used = true;
    t->last_qos = -1;
    t->touched = now_ms();
    copy_str(t->name, sizeof(t->name), name);
    return t;
}

uint32_t mon_topic_count(void)
{
    uint32_t n = 0;
    for (int i = 0; i < MON_MAX_TOPICS; i++) n += g_topics[i].used;
    return n;
}

/* ---- Log --------------------------------------------------------------- */

static mon_log_t *log_append(ev_t type, const char *client, const char *topic, int qos)
{
    mon_log_t *e = &g_log[g_log_next];
    g_log_next = (g_log_next + 1) % MON_LOG_CAPACITY;
    if (g_log_count < g_log_max) g_log_count++;
    e->seq = ++g_log_seq;
    e->ts = now_ms();
    e->type = (uint8_t)type;
    e->qos = (int8_t)qos;
    copy_str(e->client, sizeof(e->client), client);
    e->has_topic = topic != NULL;
    copy_str(e->topic, sizeof(e->topic), topic);
    e->has_payload = false;
    e->payload[0] = 0;
    return e;
}

uint32_t mon_log_seq(void) { return g_log_seq; }
uint32_t mon_log_epoch(void) { return g_log_epoch; }
uint32_t mon_msgs_total(void) { return g_msgs_total; }

uint32_t mon_rate5s(void)
{
    uint64_t sec = now_ms() / 1000u;
    uint32_t sum = 0;
    for (int i = 0; i < 8; i++)
        if (g_rate_sec[i] + 5 > sec && g_rate_sec[i] <= sec) sum += g_rate_bucket[i];
    return sum;
}

static void rate_count(void)
{
    uint64_t sec = now_ms() / 1000u;
    int idx = (int)(sec % 8u);
    if (g_rate_sec[idx] != sec) {
        g_rate_sec[idx] = sec;
        g_rate_bucket[idx] = 0;
    }
    g_rate_bucket[idx]++;
    g_msgs_total++;
}

/* ---- Ereignisse aus dem Broker ---------------------------------------- */

void mon_on_connect(int slot, const char *client_id)
{
    (void)slot;
    log_append(EV_CONNECT, client_id, NULL, -1);
}

void mon_on_disconnect(int slot, const char *client_id)
{
    uint8_t bit = (uint8_t)(1u << slot);
    for (int i = 0; i < MON_MAX_TOPICS; i++) {
        g_topics[i].sub_mask &= (uint8_t)~bit;
        g_topics[i].pub_mask &= (uint8_t)~bit;
    }
    log_append(EV_DISCONNECT, client_id, NULL, -1);
}

void mon_on_subscribe(int slot, const char *client_id, const char *filter, int qos)
{
    mon_topic_t *t = ensure_topic(filter);
    t->sub_mask |= (uint8_t)(1u << slot);
    t->touched = now_ms();
    log_append(EV_SUBSCRIBE, client_id, filter, qos);
}

void mon_add_subscriber(int slot, const char *filter)
{
    mon_topic_t *t = ensure_topic(filter);
    t->sub_mask |= (uint8_t)(1u << slot);
}

void mon_on_unsubscribe(int slot, const char *client_id, const char *filter)
{
    mon_topic_t *t = find_topic(filter);
    if (t) t->sub_mask &= (uint8_t)~(1u << slot);
    log_append(EV_UNSUBSCRIBE, client_id, filter, -1);
}

static void flash_add(const char *client_id, const char *topic, uint64_t now)
{
    mon_flash_t *f = &g_flash[g_flash_next];
    g_flash_next = (g_flash_next + 1) % MON_FLASH_CAPACITY;
    f->ts = now;
    copy_str(f->client, sizeof(f->client), client_id);
    copy_str(f->topic, sizeof(f->topic), topic);
}

static void message_common(int slot, const char *client_id, const char *topic,
                           const char *preview, int qos)
{
    uint64_t now = now_ms();
    mon_topic_t *t = ensure_topic(topic);
    if (slot >= 0) t->pub_mask |= (uint8_t)(1u << slot);
    t->count++;
    t->last_qos = (int8_t)qos;
    copy_str(t->last_client, sizeof(t->last_client), client_id);
    t->last_seen = now;
    t->touched = now;
    copy_str(t->last_payload, sizeof(t->last_payload), preview);
    flash_add(client_id, topic, now);
    rate_count();
    mon_log_t *e = log_append(EV_MESSAGE, client_id, topic, qos);
    e->has_payload = true;
    copy_str(e->payload, sizeof(e->payload), preview);
}

void mon_on_message(int slot, const char *client_id, const char *topic,
                    const uint8_t *data, uint32_t len, int qos)
{
    char preview[MON_PREVIEW_BUF];
    mon_make_preview(data, len, preview, sizeof(preview));
    message_common(slot, client_id, topic, preview, qos);
}

void mon_on_message_note(int slot, const char *client_id, const char *topic,
                         const char *note, int qos)
{
    message_common(slot, client_id, topic, note, qos);
}

/* ---- JSON-Ausgabe ------------------------------------------------------ */

static void write_slot_ids(out_t *o, uint8_t mask)
{
    /* Ausgabe alphabetisch sortiert wie in der Python-Version (sorted(set)) */
    const char *ids[8];
    int n = 0;
    for (int s = 0; s < 8; s++) {
        if (!(mask & (1u << s))) continue;
        const char *id = broker_client_id(s);
        if (id) ids[n++] = id;
    }
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && strcmp(ids[j - 1], ids[j]) > 0; j--) {
            const char *tmp = ids[j]; ids[j] = ids[j - 1]; ids[j - 1] = tmp;
        }
    out_str(o, "[");
    for (int i = 0; i < n; i++) {
        if (i) out_str(o, ",");
        out_json_str(o, ids[i]);
    }
    out_str(o, "]");
}

void mon_write_topics_json(out_t *o)
{
    /* nach last_seen absteigend sortieren (nie gesehene zuletzt) */
    uint8_t idx[MON_MAX_TOPICS];
    int n = 0;
    for (int i = 0; i < MON_MAX_TOPICS; i++)
        if (g_topics[i].used) idx[n++] = (uint8_t)i;
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && g_topics[idx[j - 1]].last_seen < g_topics[idx[j]].last_seen; j--) {
            uint8_t tmp = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = tmp;
        }
    out_str(o, "[");
    for (int i = 0; i < n; i++) {
        mon_topic_t *t = &g_topics[idx[i]];
        if (i) out_str(o, ",");
        out_str(o, "{\"name\":");
        out_json_str(o, t->name);
        out_printf(o, ",\"count\":%lu,\"last_qos\":", (unsigned long)t->count);
        if (t->last_qos < 0) out_str(o, "null");
        else out_printf(o, "%d", t->last_qos);
        out_str(o, ",\"last_client\":");
        out_json_str(o, t->last_seen ? t->last_client : NULL);
        out_str(o, ",\"last_seen\":");
        if (t->last_seen) out_ts(o, t->last_seen);
        else out_str(o, "null");
        out_str(o, ",\"last_payload\":");
        out_json_str(o, t->last_payload);
        out_str(o, ",\"publishers\":");
        write_slot_ids(o, t->pub_mask);
        out_str(o, ",\"subscribers\":");
        write_slot_ids(o, t->sub_mask);
        out_str(o, "}");
    }
    out_str(o, "]");
}

void mon_write_log_json(out_t *o, uint32_t since_seq)
{
    out_str(o, "[");
    uint32_t written = 0;
    for (uint32_t k = 0; k < g_log_count && written < MON_LOG_API_MAX; k++) {
        uint32_t idx = (g_log_next + MON_LOG_CAPACITY - 1 - k) % MON_LOG_CAPACITY;
        mon_log_t *e = &g_log[idx];
        if (e->seq <= since_seq) break; /* neueste zuerst -> Rest ist bekannt */
        if (written++) out_str(o, ",");
        out_printf(o, "{\"seq\":%lu,\"ts\":", (unsigned long)e->seq);
        out_ts(o, e->ts);
        out_printf(o, ",\"type\":\"%s\",\"client\":", EV_NAMES[e->type]);
        out_json_str(o, e->client);
        out_str(o, ",\"topic\":");
        out_json_str(o, e->has_topic ? e->topic : NULL);
        out_str(o, ",\"payload\":");
        out_json_str(o, e->has_payload ? e->payload : NULL);
        out_str(o, ",\"qos\":");
        if (e->qos < 0) out_str(o, "null");
        else out_printf(o, "%d", e->qos);
        out_str(o, "}");
    }
    out_str(o, "]");
}

void mon_write_flashes_json(out_t *o)
{
    uint64_t now = now_ms();
    out_str(o, "[");
    int written = 0;
    for (uint32_t k = 0; k < MON_FLASH_CAPACITY; k++) {
        uint32_t idx = (g_flash_next + k) % MON_FLASH_CAPACITY; /* aelteste zuerst */
        mon_flash_t *f = &g_flash[idx];
        if (!f->ts || now - f->ts >= MON_FLASH_WINDOW_MS) continue;
        if (written++) out_str(o, ",");
        out_str(o, "{\"client\":");
        out_json_str(o, f->client);
        out_str(o, ",\"topic\":");
        out_json_str(o, f->topic);
        out_str(o, ",\"ts\":");
        out_ts(o, f->ts);
        out_str(o, "}");
    }
    out_str(o, "]");
}
