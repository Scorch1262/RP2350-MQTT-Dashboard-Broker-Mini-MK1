/*
 * HTTP-Server + JSON-API (entspricht den Flask-Routen der Python-Version).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "app.h"
#include "config.h"
#include "http_server.h"
#include "monitor.h"
#include "mqtt_broker.h"
#include "net_io.h"
#include "settings.h"

typedef enum { HS_IDLE = 0, HS_READING, HS_DONE, HS_CLOSING } hstate_t;

typedef struct {
    uint8_t  sn;
    hstate_t st;
    uint64_t since;
    uint16_t len;
    char     buf[HTTP_REQ_BUF + 1];
} http_conn_t;

static http_conn_t g_conns[HTTP_SOCKETS];
static bool        g_enabled;
static uint16_t    g_port;
static out_t       g_out;

/* ---- JSON-Parser fuer flache Objekte ---------------------------------- */

static size_t skip_ws(const char *s, size_t n, size_t i)
{
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    return i;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* liest einen JSON-String ab s[i] == '"'; gibt Index hinter dem Ende zurueck oder 0 */
static size_t parse_str(const char *s, size_t n, size_t i, char *out, size_t outsz)
{
    size_t o = 0;
    if (i >= n || s[i] != '"') return 0;
    i++;
    while (i < n && s[i] != '"') {
        unsigned cp;
        if (s[i] == '\\') {
            if (++i >= n) return 0;
            switch (s[i]) {
            case '"': cp = '"'; break;
            case '\\': cp = '\\'; break;
            case '/': cp = '/'; break;
            case 'b': cp = '\b'; break;
            case 'f': cp = '\f'; break;
            case 'n': cp = '\n'; break;
            case 'r': cp = '\r'; break;
            case 't': cp = '\t'; break;
            case 'u': {
                if (i + 4 >= n) return 0;
                cp = 0;
                for (int k = 1; k <= 4; k++) {
                    int h = hexval(s[i + k]);
                    if (h < 0) return 0;
                    cp = (cp << 4) | (unsigned)h;
                }
                i += 4;
                if (cp >= 0xD800 && cp <= 0xDFFF) cp = '?';
                break;
            }
            default: return 0;
            }
            i++;
        } else {
            cp = (unsigned char)s[i++];
            if (cp >= 0x80) { /* UTF-8-Byte unveraendert uebernehmen */
                if (o + 1 < outsz) out[o++] = (char)cp;
                continue;
            }
        }
        char enc[3];
        size_t el;
        if (cp < 0x80) { enc[0] = (char)cp; el = 1; }
        else if (cp < 0x800) { enc[0] = (char)(0xC0 | (cp >> 6)); enc[1] = (char)(0x80 | (cp & 0x3F)); el = 2; }
        else {
            enc[0] = (char)(0xE0 | (cp >> 12));
            enc[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
            enc[2] = (char)(0x80 | (cp & 0x3F));
            el = 3;
        }
        if (o + el < outsz) { memcpy(out + o, enc, el); o += el; }
    }
    if (i >= n) return 0;
    out[o] = 0;
    return i + 1;
}

bool json_parse_flat(const char *s, size_t n, json_kv_cb cb, void *ctx)
{
    size_t i = skip_ws(s, n, 0);
    if (i >= n || s[i] != '{') return false;
    i = skip_ws(s, n, i + 1);
    if (i < n && s[i] == '}') return true;
    while (i < n) {
        char key[48];
        jv_t v;
        i = parse_str(s, n, i, key, sizeof(key));
        if (!i) return false;
        i = skip_ws(s, n, i);
        if (i >= n || s[i] != ':') return false;
        i = skip_ws(s, n, i + 1);
        if (i >= n) return false;
        memset(&v, 0, sizeof(v));
        if (s[i] == '"') {
            v.type = JV_STR;
            i = parse_str(s, n, i, v.str, sizeof(v.str));
            if (!i) return false;
        } else if (s[i] == '-' || isdigit((unsigned char)s[i])) {
            v.type = JV_NUM;
            char numbuf[32];
            size_t k = 0;
            while (i < n && k < sizeof(numbuf) - 1 &&
                   (isdigit((unsigned char)s[i]) || s[i] == '-' || s[i] == '+' || s[i] == '.' || s[i] == 'e' || s[i] == 'E'))
                numbuf[k++] = s[i++];
            numbuf[k] = 0;
            v.num = strtol(numbuf, NULL, 10);
        } else if (n - i >= 4 && memcmp(s + i, "true", 4) == 0) {
            v.type = JV_BOOL; v.b = true; i += 4;
        } else if (n - i >= 5 && memcmp(s + i, "false", 5) == 0) {
            v.type = JV_BOOL; v.b = false; i += 5;
        } else if (n - i >= 4 && memcmp(s + i, "null", 4) == 0) {
            v.type = JV_NULL; i += 4;
        } else {
            return false; /* verschachtelte Objekte/Arrays werden nicht unterstuetzt */
        }
        cb(key, &v, ctx);
        i = skip_ws(s, n, i);
        if (i < n && s[i] == ',') { i = skip_ws(s, n, i + 1); continue; }
        if (i < n && s[i] == '}') return true;
        return false;
    }
    return false;
}

/* ---- Antwort-Hilfen ---------------------------------------------------- */

static void respond_head(out_t *o, int code, const char *status, const char *ctype, long clen)
{
    out_printf(o, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nCache-Control: no-store\r\n"
                  "Connection: close\r\n", code, status, ctype);
    if (clen >= 0) out_printf(o, "Content-Length: %ld\r\n", clen);
    out_str(o, "\r\n");
}

static void respond_json_msg(out_t *o, int code, const char *status, bool ok, const char *err)
{
    respond_head(o, code, status, "application/json", -1);
    out_printf(o, "{\"ok\":%s", ok ? "true" : "false");
    if (err) {
        out_str(o, ",\"error\":");
        out_json_str(o, err);
    }
    out_str(o, "}");
}

static void ip_str(char *out, const uint8_t ip[4])
{
    sprintf(out, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

static void out_ip(out_t *o, const uint8_t ip[4])
{
    char b[16];
    ip_str(b, ip);
    out_json_str(o, b);
}

/* ---- API: Zustand ------------------------------------------------------ */

static void api_state(out_t *o, uint32_t since)
{
    const net_status_t *ns = app_net_status();
    const settings_t *s = settings_get();
    uint64_t now = now_ms();
    uint64_t started = broker_started_at();
    const char *status = broker_enabled() ? "running" : "starting";
    const char *err = "";
    if (!ns->link) { status = "error"; err = "Kein Ethernet-Link"; }

    respond_head(o, 200, "OK", "application/json", -1);
    out_printf(o, "{\"version\":\"%s\",\"board\":\"RP2350-MINI(ETH)\",\"status\":\"%s\",\"error\":",
               FW_VERSION, status);
    out_json_str(o, err);
    out_str(o, ",\"uptime\":");
    out_ts(o, started ? ms_since(started) : 0);
    out_str(o, ",\"now\":");
    out_ts(o, now);
    out_str(o, ",\"ip\":");
    out_ip(o, ns->ip);
    out_str(o, ",\"mqtt_host\":");
    out_ip(o, ns->ip);
    out_printf(o, ",\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\"", ns->mac[0], ns->mac[1], ns->mac[2],
               ns->mac[3], ns->mac[4], ns->mac[5]);
    out_printf(o, ",\"dhcp\":%s,\"dhcp_fallback\":%s,\"link\":%s", ns->dhcp ? "true" : "false",
               ns->fallback ? "true" : "false", ns->link ? "true" : "false");
    out_printf(o, ",\"mqtt_port\":%u,\"web_port\":%u,\"allow_anonymous\":%s,\"max_clients\":%d",
               s->mqtt_port, s->web_port, s->allow_anonymous ? "true" : "false", MQTT_MAX_CLIENTS);
    out_printf(o, ",\"retained\":%d,\"msgs_total\":%lu,\"rate5s\":%lu", broker_retained_count(),
               (unsigned long)mon_msgs_total(), (unsigned long)mon_rate5s());
    out_str(o, ",\"clients\":");
    broker_write_clients_json(o, s->client_timeout_s);
    out_str(o, ",\"topics\":");
    mon_write_topics_json(o);
    out_str(o, ",\"log\":");
    mon_write_log_json(o, since);
    out_printf(o, ",\"log_seq\":%lu,\"log_epoch\":%lu", (unsigned long)mon_log_seq(),
               (unsigned long)mon_log_epoch());
    out_str(o, ",\"flashes\":");
    mon_write_flashes_json(o);
    out_str(o, "}");
}

/* ---- API: Konfiguration ------------------------------------------------ */

static void write_config_json(out_t *o, const settings_t *s)
{
    out_printf(o, "{\"mqtt_port\":%u,\"web_port\":%u,\"allow_anonymous\":%s,\"username\":", s->mqtt_port,
               s->web_port, s->allow_anonymous ? "true" : "false");
    out_json_str(o, s->username);
    out_str(o, ",\"password\":");
    out_json_str(o, s->password);
    out_printf(o, ",\"max_log_entries\":%u,\"client_timeout_seconds\":%u,\"use_dhcp\":%s", s->max_log_entries,
               s->client_timeout_s, s->use_dhcp ? "true" : "false");
    out_str(o, ",\"ip\":");
    out_ip(o, s->ip);
    out_str(o, ",\"netmask\":");
    out_ip(o, s->netmask);
    out_str(o, ",\"gateway\":");
    out_ip(o, s->gateway);
    out_str(o, ",\"dns\":");
    out_ip(o, s->dns);
    out_str(o, "}");
}

typedef struct {
    settings_t s;
    const char *err;
} cfg_ctx_t;

static void cfg_kv(const char *key, const jv_t *v, void *vctx)
{
    cfg_ctx_t *c = (cfg_ctx_t *)vctx;
    if (v->type == JV_NULL || c->err) return;
    settings_t *s = &c->s;
    if (!strcmp(key, "mqtt_port") || !strcmp(key, "web_port")) {
        if (v->type != JV_NUM || v->num < 1 || v->num > 65535) { c->err = "Ungueltiger Port"; return; }
        if (key[0] == 'm') s->mqtt_port = (uint16_t)v->num;
        else s->web_port = (uint16_t)v->num;
    } else if (!strcmp(key, "allow_anonymous") || !strcmp(key, "use_dhcp")) {
        if (v->type != JV_BOOL) { c->err = "Ungueltiger Wahrheitswert"; return; }
        if (key[0] == 'a') s->allow_anonymous = v->b;
        else s->use_dhcp = v->b;
    } else if (!strcmp(key, "username") || !strcmp(key, "password")) {
        if (v->type != JV_STR) { c->err = "Ungueltige Zeichenkette"; return; }
        char *dst = key[0] == 'u' ? s->username : s->password;
        if (strlen(v->str) >= sizeof(s->username)) { c->err = "Benutzername/Passwort zu lang (max. 63 Zeichen)"; return; }
        strcpy(dst, v->str);
    } else if (!strcmp(key, "max_log_entries")) {
        if (v->type != JV_NUM || v->num < 10 || v->num > MON_LOG_CAPACITY) { c->err = "Log-Groesse muss zwischen 10 und 300 liegen"; return; }
        s->max_log_entries = (uint16_t)v->num;
    } else if (!strcmp(key, "client_timeout_seconds")) {
        if (v->type != JV_NUM || v->num < 0 || v->num > 65535) { c->err = "Ungueltiger Timeout"; return; }
        s->client_timeout_s = (uint16_t)v->num;
    } else if (!strcmp(key, "ip") || !strcmp(key, "netmask") || !strcmp(key, "gateway") || !strcmp(key, "dns")) {
        uint8_t ip[4];
        if (v->type != JV_STR || !parse_ipv4(v->str, ip)) { c->err = "Ungueltige IP-Adresse"; return; }
        uint8_t *dst = !strcmp(key, "ip") ? s->ip : !strcmp(key, "netmask") ? s->netmask
                     : !strcmp(key, "gateway") ? s->gateway : s->dns;
        memcpy(dst, ip, 4);
    }
    /* unbekannte Schluessel werden ignoriert (wie in der Python-Version) */
}

static void api_config_post(out_t *o, const char *body, size_t blen)
{
    const settings_t *old = settings_get();
    cfg_ctx_t ctx;
    ctx.s = *old;
    ctx.err = NULL;
    if (!json_parse_flat(body, blen, cfg_kv, &ctx)) ctx.err = "Ungueltiges JSON";
    if (!ctx.err && ctx.s.mqtt_port == ctx.s.web_port) ctx.err = "MQTT-Port und Web-Port muessen verschieden sein";
    if (!ctx.err && !ctx.s.use_dhcp && (ctx.s.ip[0] == 0 || ctx.s.ip[0] >= 224))
        ctx.err = "Statische IP-Adresse ist ungueltig";
    if (ctx.err) {
        respond_json_msg(o, 400, "Bad Request", false, ctx.err);
        return;
    }
    bool mqtt_changed = ctx.s.mqtt_port != old->mqtt_port || ctx.s.allow_anonymous != old->allow_anonymous ||
                        strcmp(ctx.s.username, old->username) || strcmp(ctx.s.password, old->password);
    bool net_changed = ctx.s.use_dhcp != old->use_dhcp || ctx.s.web_port != old->web_port ||
                       (!ctx.s.use_dhcp && (memcmp(ctx.s.ip, old->ip, 4) || memcmp(ctx.s.netmask, old->netmask, 4) ||
                                            memcmp(ctx.s.gateway, old->gateway, 4) || memcmp(ctx.s.dns, old->dns, 4)));
    bool saved = settings_save(&ctx.s);
    mon_set_log_capacity(settings_get()->max_log_entries);

    respond_head(o, 200, "OK", "application/json", -1);
    out_printf(o, "{\"ok\":true,\"saved\":%s,\"restarted\":%s,\"reboot\":%s,\"config\":", saved ? "true" : "false",
               (mqtt_changed && !net_changed) ? "true" : "false", net_changed ? "true" : "false");
    write_config_json(o, settings_get());
    out_str(o, "}");
    out_flush(o);

    if (net_changed) app_request_reboot(1500);
    else if (mqtt_changed) broker_restart(true);
}

/* ---- Request-Verarbeitung --------------------------------------------- */

static long find_content_length(const char *hdr, size_t hlen)
{
    static const char key[] = "content-length:";
    size_t kl = sizeof(key) - 1;
    for (size_t i = 0; i + kl <= hlen; i++) {
        if ((i == 0 || hdr[i - 1] == '\n') && strncasecmp(hdr + i, key, kl) == 0)
            return strtol(hdr + i + kl, NULL, 10);
    }
    return 0;
}

static void handle_request(http_conn_t *c, char *req, size_t hlen, const char *body, size_t blen)
{
    (void)hlen;
    out_t *o = &g_out;
    out_begin(o, c->sn, HTTP_SEND_TIMEOUT_MS);

    char method[8] = {0}, path[160] = {0};
    sscanf(req, "%7s %159s", method, path);
    char *query = strchr(path, '?');
    if (query) *query++ = 0;

    bool get = !strcmp(method, "GET"), head = !strcmp(method, "HEAD"), post = !strcmp(method, "POST");

    if ((get || head) && (!strcmp(path, "/") || !strcmp(path, "/index.html"))) {
        respond_head(o, 200, "OK", "text/html; charset=utf-8", (long)web_index_html_len);
        if (get) out_write(o, web_index_html, web_index_html_len);
    } else if (get && !strcmp(path, "/api/state")) {
        uint32_t since = 0;
        if (query) {
            const char *p = strstr(query, "since=");
            if (p) since = (uint32_t)strtoul(p + 6, NULL, 10);
        }
        api_state(o, since);
    } else if (get && !strcmp(path, "/api/config")) {
        respond_head(o, 200, "OK", "application/json", -1);
        write_config_json(o, settings_get());
    } else if (post && !strcmp(path, "/api/config")) {
        api_config_post(o, body, blen);
    } else if (post && !strcmp(path, "/api/clear")) {
        mon_reset_traffic();
        broker_resync_monitor();
        respond_json_msg(o, 200, "OK", true, NULL);
    } else if (post && !strcmp(path, "/api/reboot")) {
        respond_json_msg(o, 200, "OK", true, NULL);
        app_request_reboot(800);
    } else if (get && !strcmp(path, "/favicon.ico")) {
        respond_head(o, 204, "No Content", "text/plain", 0);
    } else if (!get && !post && !head) {
        respond_json_msg(o, 405, "Method Not Allowed", false, "Methode nicht erlaubt");
    } else {
        respond_json_msg(o, 404, "Not Found", false, "Nicht gefunden");
    }
    out_flush(o);
}

/* true, sobald die Anfrage beantwortet wurde */
static bool try_handle(http_conn_t *c)
{
    char *hend = strstr(c->buf, "\r\n\r\n");
    if (!hend) {
        if (c->len >= HTTP_REQ_BUF) {
            out_begin(&g_out, c->sn, HTTP_SEND_TIMEOUT_MS);
            respond_json_msg(&g_out, 431, "Request Header Fields Too Large", false, "Anfrage zu gross");
            out_flush(&g_out);
            return true;
        }
        return false;
    }
    size_t hlen = (size_t)(hend - c->buf) + 4;
    long clen = find_content_length(c->buf, hlen);
    if (clen < 0 || hlen + (size_t)clen > HTTP_REQ_BUF) {
        out_begin(&g_out, c->sn, HTTP_SEND_TIMEOUT_MS);
        respond_json_msg(&g_out, 413, "Payload Too Large", false, "Anfrage zu gross");
        out_flush(&g_out);
        return true;
    }
    if (c->len < hlen + (size_t)clen) return false;
    handle_request(c, c->buf, hlen, c->buf + hlen, (size_t)clen);
    return true;
}

static void conn_read(http_conn_t *c)
{
    while (c->st == HS_READING) {
        uint16_t avail = nio_rx_avail(c->sn);
        if (!avail) break;
        uint16_t space = (uint16_t)(HTTP_REQ_BUF - c->len);
        if (space == 0) break;
        int32_t r = nio_recv(c->sn, (uint8_t *)c->buf + c->len, avail < space ? avail : space);
        if (r <= 0) break;
        c->len = (uint16_t)(c->len + r);
        c->buf[c->len] = 0;
    }
    if (c->st == HS_READING && try_handle(c)) {
        c->st = HS_DONE;
        c->since = now_ms();
    }
}

static void conn_poll(http_conn_t *c)
{
    uint64_t now = now_ms();
    switch (nio_status(c->sn)) {
    case NIO_CLOSED:
        c->st = HS_IDLE;
        nio_listen(c->sn, g_port);
        break;
    case NIO_INIT:
        nio_listen(c->sn, g_port);
        break;
    case NIO_LISTEN:
        c->st = HS_IDLE;
        break;
    case NIO_ESTABLISHED:
    case NIO_CLOSE_WAIT:
        if (c->st == HS_IDLE) {
            c->st = HS_READING;
            c->since = now;
            c->len = 0;
            c->buf[0] = 0;
            nio_ack_connect(c->sn);
        }
        if (c->st == HS_READING) {
            conn_read(c);
            if (c->st == HS_READING && ms_since(c->since) > HTTP_REQ_TIMEOUT_MS) {
                nio_close(c->sn);
                c->st = HS_IDLE;
            }
        }
        if (c->st == HS_DONE && (nio_tx_drained(c->sn) || ms_since(c->since) > 2000)) {
            nio_disconnect(c->sn);
            c->st = HS_CLOSING;
            c->since = now;
        } else if (c->st == HS_CLOSING && ms_since(c->since) > 2000) {
            nio_close(c->sn);
            c->st = HS_IDLE;
        }
        break;
    case NIO_CLOSING:
        if (c->st != HS_CLOSING) { c->st = HS_CLOSING; c->since = now; }
        if (ms_since(c->since) > 2000) { nio_close(c->sn); c->st = HS_IDLE; }
        break;
    default:
        break;
    }
}

void http_init(void)
{
    memset(g_conns, 0, sizeof(g_conns));
    for (int i = 0; i < HTTP_SOCKETS; i++) g_conns[i].sn = (uint8_t)(SOCK_HTTP_FIRST + i);
    g_port = settings_get()->web_port;
    g_enabled = false;
}

void http_set_enabled(bool enabled)
{
    if (enabled == g_enabled) return;
    g_enabled = enabled;
    g_port = settings_get()->web_port;
    for (int i = 0; i < HTTP_SOCKETS; i++) {
        nio_close(g_conns[i].sn);
        g_conns[i].st = HS_IDLE;
    }
}

void http_poll(void)
{
    if (!g_enabled) return;
    for (int i = 0; i < HTTP_SOCKETS; i++) conn_poll(&g_conns[i]);
}
