/*
 * Gepufferter Ausgabestrom auf einen Socket (hardwareunabhaengig).
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "net_io.h"

void out_begin(out_t *o, uint8_t sn, uint32_t timeout_ms)
{
    o->sn = sn;
    o->err = false;
    o->n = 0;
    o->total = 0;
    o->timeout_ms = timeout_ms;
}

bool out_flush(out_t *o)
{
    if (o->err) return false;
    if (o->n) {
        if (!nio_send_all(o->sn, o->buf, o->n, o->timeout_ms)) o->err = true;
        o->n = 0;
    }
    return !o->err;
}

void out_write(out_t *o, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len && !o->err) {
        size_t space = sizeof(o->buf) - o->n;
        size_t chunk = len < space ? len : space;
        memcpy(o->buf + o->n, p, chunk);
        o->n += (uint16_t)chunk;
        o->total += (uint32_t)chunk;
        p += chunk;
        len -= chunk;
        if (o->n == sizeof(o->buf)) out_flush(o);
    }
}

void out_str(out_t *o, const char *s)
{
    out_write(o, s, strlen(s));
}

void out_printf(out_t *o, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof(tmp)) n = sizeof(tmp) - 1;
    out_write(o, tmp, (size_t)n);
}

void out_json_strn(out_t *o, const char *s, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    out_write(o, "\"", 1);
    size_t start = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        const char *esc = NULL;
        char ubuf[7];
        if (c == '"') esc = "\\\"";
        else if (c == '\\') esc = "\\\\";
        else if (c == '\n') esc = "\\n";
        else if (c == '\r') esc = "\\r";
        else if (c == '\t') esc = "\\t";
        else if (c < 0x20 || c == 0x7f) {
            ubuf[0] = '\\'; ubuf[1] = 'u'; ubuf[2] = '0'; ubuf[3] = '0';
            ubuf[4] = hex[c >> 4]; ubuf[5] = hex[c & 15]; ubuf[6] = 0;
            esc = ubuf;
        } else if (c == '<') {
            esc = "\\u003c"; /* schuetzt eingebettetes HTML */
        }
        if (esc) {
            if (i > start) out_write(o, s + start, i - start);
            out_str(o, esc);
            start = i + 1;
        }
    }
    if (len > start) out_write(o, s + start, len - start);
    out_write(o, "\"", 1);
}

void out_json_str(out_t *o, const char *s)
{
    if (!s) {
        out_str(o, "null");
        return;
    }
    out_json_strn(o, s, strlen(s));
}

void out_ts(out_t *o, uint64_t ms)
{
    out_printf(o, "%lu.%03u", (unsigned long)(ms / 1000u), (unsigned)(ms % 1000u));
}
