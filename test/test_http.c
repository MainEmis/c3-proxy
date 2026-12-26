// cc -Wall -Isrc test/test_http.c src/http.c -o /tmp/t && /tmp/t
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "http.h"

static char out[1024];
static bool sink(void *c, const char *d, size_t n) { strncat(out, d, n); return true; }

static int parse(const char *s, http_req_t *r)
{
    static char b[1024];
    strcpy(b, s);
    return http_parse(b, strlen(s), r);
}

int main(void)
{
    http_req_t r;
    assert(!parse("POST http://a.com/x?q=1 HTTP/1.1\r\nHost: evil\r\nProxy-Authorization: Basic abc\r\n"
                  "Proxy-Connection: keep-alive\r\nConnection: X-Foo, Content-Length\r\nX-Foo: 1\r\n"
                  "Content-Length: 3\r\nAccept: */*\r\n\r\n", &r));
    assert(!strcmp(r.host, "a.com") && r.port == 80 && r.length == 3 && !strcmp(r.auth, "Basic abc"));
    assert(http_forward(&r, sink, NULL));
    assert(!strcmp(out, "POST /x?q=1 HTTP/1.1\r\nHost: a.com\r\nContent-Length: 3\r\nAccept: */*\r\n"
                        "Connection: close\r\n\r\n"));

    out[0] = 0;
    assert(!parse("GET http://a.com:8000?z HTTP/1.1\r\n\r\n", &r) && r.port == 8000);
    http_forward(&r, sink, NULL);
    assert(strstr(out, "GET /?z HTTP/1.1\r\nHost: a.com:8000\r\n"));

    assert(!parse("CONNECT api.ipify.org:443 HTTP/1.1\r\n\r\n", &r) && r.connect && r.port == 443);
    const char *bad[] = {
        "CONNECT a.com HTTP/1.1\r\n\r\n", "CONNECT a.com:99999 HTTP/1.1\r\n\r\n",
        "CONNECT [::1]:443 HTTP/1.1\r\n\r\n", "GET /relative HTTP/1.1\r\n\r\n",
        "GET http://u@a.com/ HTTP/1.1\r\n\r\n", "GET http://a.com/ HTTP/2.0\r\n\r\n",
        "GET http://a.com/ HTTP/1.1\nX: 1\r\n\r\n", "GET http://a.com/ HTTP/1.1\r\n folded\r\n\r\n",
        "GET http://a.com/ HTTP/1.1\r\nContent-Length : 1\r\n\r\n",
        "GET http://a.com/ HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n",
        "GET http://a.com/ HTTP/1.1\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n",
        "GET http://a.com/ HTTP/1.1\r\nTransfer-Encoding: gzip\r\n\r\n",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) assert(parse(bad[i], &r) == -1);

    assert(http_ip_blocked(0xC0A86401) && http_ip_blocked(0x64776A01) && http_ip_blocked(0x7F000001));
    assert(http_ip_blocked(0xA9FE0101) && http_ip_blocked(0xAC1F0001) && http_ip_blocked(0xE0000001));
    assert(http_ip_blocked(0xFFFFFFFF) && !http_ip_blocked(0x08080808) && !http_ip_blocked(0x64800001));

    const char *body = "4;x=1\r\nWiki\r\n0\r\nT: 1\r\n\r\nGET /smuggled";
    int want = (int)(strstr(body, "GET") - body);
    for (int step = 1; step <= 40; step++) {  // lecturas parciales de cualquier tamano
        chunk_t c = {0};
        int used = 0, len = (int)strlen(body);
        while (!c.done) {
            int n = len - used < step ? len - used : step;
            int k = chunk_feed(&c, body + used, n);
            assert(k >= 0);
            used += k;
        }
        assert(used == want);
    }
    chunk_t c = {0};
    assert(chunk_feed(&c, "zz\r\n", 4) == -1);
    puts("OK");
    return 0;
}
