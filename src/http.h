// Logica HTTP pura (sin ESP-IDF), probada en test/test_http.c
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_HEADERS 8192

typedef struct {
    char *method, *path;       // apuntan dentro del buffer
    char host[254];
    int port;
    bool connect, chunked;
    long long length;          // -1 = sin Content-Length
    const char *auth;          // valor de Proxy-Authorization o NULL
    char *headers;             // primera linea de header
    const char *connection;    // valor de Connection o NULL
} http_req_t;

// buf: bloque de headers completo terminado en "\r\n\r\n\0". Lo modifica. 0 = ok, -1 = 400.
int http_parse(char *buf, size_t len, http_req_t *r);

typedef bool (*http_out_t)(void *ctx, const char *data, size_t len);
// Emite el request reescrito (ruta relativa, Host, sin Proxy-* ni hop-by-hop).
bool http_forward(const http_req_t *r, http_out_t out, void *ctx);

// Destino prohibido (IP en orden de host).
bool http_ip_blocked(uint32_t ip);

typedef struct { int state; unsigned long long left; int digits, line; bool done; } chunk_t;
// Cuantos de los n bytes pertenecen al body chunked; -1 = mal formado.
int chunk_feed(chunk_t *c, const char *p, int n);
