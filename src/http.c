#include "http.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool is_token(const char *s)
{
    if (!*s) return false;
    for (; *s; s++)
        if (*s <= ' ' || *s >= 127 || strchr("()<>@,;:\\\"/[]?={}", *s)) return false;
    return true;
}

static int parse_authority(const char *s, size_t n, int def_port, http_req_t *r)
{
    const char *colon = memchr(s, ':', n);
    size_t hl = colon ? (size_t)(colon - s) : n;
    if (hl == 0 || hl >= sizeof(r->host)) return -1;
    for (size_t i = 0; i < hl; i++) {  // solo nombres e IPv4
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '-' || c == '_'))
            return -1;
    }
    memcpy(r->host, s, hl);
    r->host[hl] = 0;
    r->port = def_port;
    if (colon) {
        long port = 0;
        const char *p = colon + 1, *end = s + n;
        if (p == end) return -1;
        for (; p < end; p++) {
            if (*p < '0' || *p > '9' || (port = port * 10 + *p - '0') > 65535) return -1;
        }
        if (!port) return -1;
        r->port = (int)port;
    } else if (!def_port) {
        return -1;
    }
    return 0;
}

int http_parse(char *buf, size_t len, http_req_t *r)
{
    memset(r, 0, sizeof(*r));
    r->length = -1;
    if (len < 4 || memchr(buf, 0, len)) return -1;
    for (size_t i = 0; i < len; i++)  // solo CRLF, nada de CR o LF sueltos
        if ((buf[i] == '\n' && (i == 0 || buf[i - 1] != '\r')) ||
            (buf[i] == '\r' && (i + 1 >= len || buf[i + 1] != '\n')))
            return -1;

    char *eol = strstr(buf, "\r\n");
    *eol = 0;
    r->headers = eol + 2;
    char *target = strchr(buf, ' ');
    if (!target) return -1;
    *target++ = 0;
    char *ver = strchr(target, ' ');
    if (!ver) return -1;
    *ver++ = 0;
    if (strcmp(ver, "HTTP/1.1") && strcmp(ver, "HTTP/1.0")) return -1;
    r->method = buf;
    if (!is_token(r->method)) return -1;
    for (char *p = target; *p; p++)
        if ((unsigned char)*p <= ' ' || *p == 127) return -1;

    if (!strcmp(r->method, "CONNECT")) {
        r->connect = true;
        if (parse_authority(target, strlen(target), 0, r)) return -1;
    } else {
        if (strncasecmp(target, "http://", 7)) return -1;
        char *auth = target + 7;
        size_t n = strcspn(auth, "/?#");
        if (parse_authority(auth, n, 80, r)) return -1;
        r->path = auth + n;
    }

    for (char *line = r->headers; strncmp(line, "\r\n", 2); ) {
        char *end = strstr(line, "\r\n");
        char *colon = memchr(line, ':', end - line);
        if (!colon || colon == line || *line == ' ' || *line == '\t') return -1;
        for (char *p = line; p < colon; p++)
            if (*p == ' ' || *p == '\t') return -1;
        *end = 0;  // temporal
        char *v = colon + 1;
        while (*v == ' ' || *v == '\t') v++;
        size_t nl = colon - line;
#define IS(name) (nl == sizeof(name) - 1 && !strncasecmp(line, name, nl))
        if (IS("Content-Length")) {
            char *stop;
            long long cl = strtoll(v, &stop, 10);
            while (*stop == ' ' || *stop == '\t') stop++;
            if (*v < '0' || *v > '9' || *stop || cl < 0 || cl > (1LL << 40) ||
                (r->length >= 0 && r->length != cl))
                return -1;
            r->length = cl;
        } else if (IS("Transfer-Encoding")) {
            if (r->chunked || strcasecmp(v, "chunked")) return -1;
            r->chunked = true;
        } else if (IS("Proxy-Authorization")) {
            r->auth = v;
        } else if (IS("Connection")) {
            r->connection = v;
        }
#undef IS
        line = end + 2;
    }
    return r->chunked && r->length >= 0 ? -1 : 0;  // ambos = smuggling
}

static bool listed(const char *list, const char *name, size_t nl)
{
    while (list && *list) {
        list += strspn(list, ", \t");
        size_t n = strcspn(list, ", \t");
        if (n == nl && !strncasecmp(list, name, nl)) return true;
        list += n;
    }
    return false;
}

static bool drop_header(const http_req_t *r, const char *name, size_t nl)
{
    static const char *const hop[] = { "Host", "Connection", "Keep-Alive", "TE", "Trailer", "Upgrade" };
    if (nl >= 6 && !strncasecmp(name, "Proxy-", 6)) return true;
    for (size_t i = 0; i < sizeof(hop) / sizeof(*hop); i++)
        if (strlen(hop[i]) == nl && !strncasecmp(name, hop[i], nl)) return true;
    if (listed("Content-Length, Transfer-Encoding", name, nl)) return false;
    return listed(r->connection, name, nl);
}

#define OUT(s, n) do { if (!out(ctx, (s), (n))) return false; } while (0)
#define OUTS(s) OUT((s), strlen(s))

bool http_forward(const http_req_t *r, http_out_t out, void *ctx)
{
    char port[8] = "";
    if (r->port != 80) snprintf(port, sizeof(port), ":%d", r->port);
    OUTS(r->method);
    OUTS(" ");
    if (r->path[0] != '/') OUTS("/");
    OUT(r->path, strcspn(r->path, "#"));
    OUTS(" HTTP/1.1\r\nHost: ");
    OUTS(r->host);
    OUTS(port);
    OUTS("\r\n");
    // http_parse dejo un NUL en lugar del CR de cada linea
    for (const char *line = r->headers; strncmp(line, "\r\n", 2); ) {
        size_t n = strlen(line);
        if (!drop_header(r, line, strcspn(line, ":"))) {
            OUT(line, n);
            OUTS("\r\n");
        }
        line += n + 2;
    }
    OUTS("Connection: close\r\n\r\n");
    return true;
}

bool http_ip_blocked(uint32_t ip)
{
    static const struct { uint32_t net; int bits; } deny[] = {
        { 0x00000000, 8 },  { 0x0A000000, 8 },  { 0x64400000, 10 }, { 0x7F000000, 8 },
        { 0xA9FE0000, 16 }, { 0xAC100000, 12 }, { 0xC0000000, 24 }, { 0xC0A80000, 16 },
        { 0xC6120000, 15 }, { 0xE0000000, 3 },  // multicast, reservado y broadcast
    };
    for (size_t i = 0; i < sizeof(deny) / sizeof(*deny); i++)
        if (!((ip ^ deny[i].net) >> (32 - deny[i].bits))) return true;
    return false;
}

enum { SIZE, EXT, SIZE_LF, DATA, DATA_CR, DATA_LF, TRAILER, TRAILER_LF };

int chunk_feed(chunk_t *c, const char *p, int n)
{
    int i = 0;
    while (i < n && !c->done) {
        if (c->state == DATA) {
            unsigned long long take = c->left < (unsigned)(n - i) ? c->left : (unsigned)(n - i);
            i += (int)take;
            if (!(c->left -= take)) c->state = DATA_CR;
            continue;
        }
        char ch = p[i++];
        switch (c->state) {
        case SIZE: {
            int d = ch >= '0' && ch <= '9' ? ch - '0'
                  : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                  : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
            if (d >= 0) {
                if (++c->digits > 12) return -1;
                c->left = c->left * 16 + d;
            } else if (!c->digits) return -1;
            else if (ch == '\r') c->state = SIZE_LF;
            else if (ch == ';' || ch == ' ') c->state = EXT;
            else return -1;
            break;
        }
        case EXT:
            if (ch == '\r') c->state = SIZE_LF;
            else if (ch == '\n') return -1;
            break;
        case SIZE_LF:
            if (ch != '\n') return -1;
            c->state = c->left ? DATA : TRAILER;
            c->digits = c->line = 0;
            break;
        case DATA_CR:
            if (ch != '\r') return -1;
            c->state = DATA_LF;
            break;
        case DATA_LF:
            if (ch != '\n') return -1;
            c->state = SIZE;
            break;
        case TRAILER:
            if (ch == '\r') c->state = TRAILER_LF;
            else if (ch == '\n') return -1;
            else c->line++;
            break;
        case TRAILER_LF:
            if (ch != '\n') return -1;
            if (!c->line) c->done = true;
            else { c->line = 0; c->state = TRAILER; }
            break;
        }
    }
    return i;
}
