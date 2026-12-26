// Proxy HTTP en :8080, solo por la interfaz de Tailscale.
#include <errno.h>
#include <string.h>
#include <strings.h>
#include <sys/param.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "http.h"
#include "lwip/netdb.h"
#include "lwip/netif.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "microlink_internal.h"  // ml->wg_netif
#include "proxy.h"
#include "secrets.h"

#define LISTEN_PORT   8080
#define MAX_CLIENTS   2
#define RELAY_CHUNK   2048
#define CONNECT_S     15
#define IDLE_S        60

static const char *TAG = "proxy";
static SemaphoreHandle_t s_slots;
static char s_auth[160];  // base64(user:pass)

static void set_timeouts(int fd, int secs)
{
    struct timeval tv = { .tv_sec = secs };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static bool send_all(int fd, const char *p, size_t n, int flags)
{
    while (n) {
        int k = send(fd, p, n, flags);
        if (k <= 0) return false;
        p += k;
        n -= k;
    }
    return true;
}

static bool send_upstream(void *ctx, const char *p, size_t n)
{
    return send_all(*(int *)ctx, p, n, MSG_MORE);
}

static void reply(int fd, const char *status)
{
    char msg[200];
    int n = snprintf(msg, sizeof(msg), "HTTP/1.1 %s\r\n%sContent-Length: 0\r\nConnection: close\r\n\r\n",
                     status, status[0] == '4' && status[2] == '7'
                         ? "Proxy-Authenticate: Basic realm=\"esp\"\r\n" : "");
    ESP_LOGI(TAG, "-> %s", status);
    send_all(fd, msg, n, 0);
}

static bool auth_ok(const char *v)
{
    if (!v || strncasecmp(v, "Basic ", 6)) return false;
    v += 6;
    while (*v == ' ') v++;
    size_t n = strlen(s_auth), vn = strlen(v);
    unsigned diff = n ^ vn;
    for (size_t i = 0; i < n; i++) diff |= (unsigned char)s_auth[i] ^ (unsigned char)v[i < vn ? i : 0];
    return !diff;
}

// ventana deslizante de una hora
static bool rate_ok(void)
{
    static int64_t at[CONFIG_PROXY_MAX_PER_HOUR];
    static int next;
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    bool ok = !at[next] || now - at[next] >= 3600LL * 1000000;
    if (ok) {
        at[next] = now ? now : 1;
        next = (next + 1) % CONFIG_PROXY_MAX_PER_HOUR;
    }
    portEXIT_CRITICAL(&mux);
    return ok;
}

// Resuelve, valida y conecta a la MISMA IP validada. Devuelve fd o NULL en *err.
static int dial(const char *host, int port, const char **err)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res = NULL;
    *err = "502 Bad Gateway";
    if (getaddrinfo(host, NULL, &hints, &res) || !res) return -1;
    struct sockaddr_in to = {0};
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        struct sockaddr_in *sa = (struct sockaddr_in *)a->ai_addr;
        if (!http_ip_blocked(ntohl(sa->sin_addr.s_addr))) {
            to = *sa;
            break;
        }
    }
    freeaddrinfo(res);
    if (!to.sin_family) {
        *err = "403 Forbidden";
        return -1;
    }
    to.sin_port = htons(port);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, (struct sockaddr *)&to, sizeof(to));
    if (rc && errno == EINPROGRESS) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(fd, &w);
        struct timeval tv = { .tv_sec = CONNECT_S };
        if (select(fd + 1, NULL, &w, NULL, &tv) <= 0) {
            *err = "504 Gateway Timeout";
        } else {
            int so = 0;
            socklen_t l = sizeof(so);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &l);
            rc = so;
        }
    }
    if (rc) {
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, flags);
    set_timeouts(fd, IDLE_S);
    return fd;
}

typedef struct {
    bool tunnel, chunked;
    long long left;  // bytes de body pendientes (no tunnel, no chunked)
    chunk_t chunk;
} framing_t;

static bool body_done(const framing_t *f)
{
    return !f->tunnel && (f->chunked ? f->chunk.done : f->left <= 0);
}

// Manda al servidor solo lo que pertenece a este request.
static bool push_up(framing_t *f, int up, const char *p, int n)
{
    if (!f->tunnel) {
        if (f->chunked) {
            n = chunk_feed(&f->chunk, p, n);
            if (n < 0) return false;
        } else {
            if (n > f->left) n = (int)f->left;
            f->left -= n;
        }
    }
    return send_all(up, p, n, 0);
}

// ponytail: un hilo y send bloqueante; si ambos sentidos se llenan a la vez,
// corta por timeout. Con 2 clientes y poco trafico basta.
static void relay(int cli, int up, framing_t *f, char *buf)
{
    bool cli_open = true, up_open = true;
    while (up_open || (f->tunnel && cli_open)) {
        bool want_cli = cli_open && !body_done(f);
        fd_set r;
        FD_ZERO(&r);
        if (want_cli) FD_SET(cli, &r);
        if (up_open) FD_SET(up, &r);
        struct timeval tv = { .tv_sec = IDLE_S };
        if (select(MAX(cli, up) + 1, &r, NULL, NULL, &tv) <= 0) return;
        if (want_cli && FD_ISSET(cli, &r)) {
            int n = recv(cli, buf, RELAY_CHUNK, 0);
            if (n < 0) return;
            if (n == 0) {
                cli_open = false;
                if (f->tunnel) shutdown(up, SHUT_WR);
            } else if (!push_up(f, up, buf, n)) {
                return;
            }
        }
        if (up_open && FD_ISSET(up, &r)) {
            int n = recv(up, buf, RELAY_CHUNK, 0);
            if (n < 0) return;
            if (n == 0) {
                up_open = false;
                shutdown(cli, SHUT_WR);
            } else if (!send_all(cli, buf, n, 0)) {
                return;
            }
        }
    }
}

static void serve(int cli, char **pbuf)
{
    char *buf = *pbuf;
    // headers, con plazo total
    size_t len = 0, head = 0;
    int64_t deadline = esp_timer_get_time() + CONNECT_S * 1000000LL;
    set_timeouts(cli, CONNECT_S);
    while (!head) {
        if (len >= MAX_HEADERS) return reply(cli, "431 Request Header Fields Too Large");
        int n = recv(cli, buf + len, MAX_HEADERS - len, 0);
        if (n <= 0 || esp_timer_get_time() > deadline) return;
        size_t from = len > 3 ? len - 3 : 0;
        len += n;
        char *end = memmem(buf + from, len - from, "\r\n\r\n", 4);
        if (end) head = end + 4 - buf;
    }
    set_timeouts(cli, IDLE_S);

    // lo que llego pegado a los headers se aparta antes de parsear
    size_t extra = len - head;
    memmove(buf + head + 1, buf + head, extra);
    buf[head] = 0;
    char *rest = buf + head + 1;

    http_req_t r;
    if (http_parse(buf, head, &r)) return reply(cli, "400 Bad Request");
    if (!auth_ok(r.auth)) return reply(cli, "407 Proxy Authentication Required");
    if (!rate_ok()) return reply(cli, "429 Too Many Requests");
    if (r.port != (r.connect ? CONFIG_PROXY_CONNECT_PORT : CONFIG_PROXY_HTTP_PORT))
        return reply(cli, "403 Forbidden");

    const char *err;
    int up = dial(r.host, r.port, &err);
    if (up < 0) return reply(cli, err);
    ESP_LOGI(TAG, "%s %s:%d", r.connect ? "CONNECT" : "HTTP", r.host, r.port);

    framing_t f = { .tunnel = r.connect, .chunked = r.chunked, .left = r.length > 0 ? r.length : 0 };
    bool ok;
    if (r.connect) {
        static const char est[] = "HTTP/1.1 200 Connection Established\r\n\r\n";
        ok = send_all(cli, est, sizeof(est) - 1, 0);
    } else {
        ok = http_forward(&r, send_upstream, &up);
    }
    if (ok && extra) ok = push_up(&f, up, rest, (int)extra);
    if (ok) {  // los headers ya no hacen falta: devolver RAM durante el relay
        char *small = realloc(*pbuf, RELAY_CHUNK);
        if (small) *pbuf = small;
        relay(cli, up, &f, *pbuf);
    }
    close(up);
}

static void client_task(void *arg)
{
    int cli = (intptr_t)arg;
    char *buf = malloc(MAX_HEADERS + 2);
    if (buf) {
        serve(cli, &buf);
        free(buf);
    } else {
        reply(cli, "502 Bad Gateway");
    }
    shutdown(cli, SHUT_RDWR);
    close(cli);
    xSemaphoreGive(s_slots);
    ESP_LOGI(TAG, "cerrada, stack_libre=%u", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    vTaskDelete(NULL);
}

static void listen_task(void *arg)
{
    microlink_t *ml = arg;
    struct netif *wg = ml->wg_netif;
    struct ifreq ifr = {0};
    int srv = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in any = { .sin_family = AF_INET, .sin_port = htons(LISTEN_PORT) };
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    // Falla cerrado: sin atar a la interfaz del tunel no se escucha.
    if (srv < 0 || !wg || !netif_index_to_name(netif_get_index(wg), ifr.ifr_name) ||
        setsockopt(srv, SOL_SOCKET, SO_BINDTODEVICE, &ifr, sizeof(ifr)) ||
        bind(srv, (struct sockaddr *)&any, sizeof(any)) || listen(srv, MAX_CLIENTS)) {
        ESP_LOGE(TAG, "no pude abrir el puerto en el tunel, errno=%d", errno);
        vTaskDelete(NULL);
    }
    ESP_LOGI(TAG, "escuchando :%d en %s", LISTEN_PORT, ifr.ifr_name);
    for (;;) {
        xSemaphoreTake(s_slots, portMAX_DELAY);
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int cli = accept(srv, (struct sockaddr *)&from, &fl);
        // solo origen 100.64.0.0/10
        if (cli < 0 || (ntohl(from.sin_addr.s_addr) >> 22) != (0x64400000 >> 22)) {
            if (cli >= 0) close(cli);
            else vTaskDelay(pdMS_TO_TICKS(500));
            xSemaphoreGive(s_slots);
            continue;
        }
        if (xTaskCreate(client_task, "proxy_cli", 4608, (void *)(intptr_t)cli, 5, NULL) != pdPASS) {
            close(cli);
            xSemaphoreGive(s_slots);
        }
    }
}

void proxy_start(microlink_t *ml)
{
    static const char userpass[] = PROXY_USER ":" PROXY_PASS;
    _Static_assert(sizeof(PROXY_PASS) > 8, "PROXY_PASS: minimo 8 caracteres");
    size_t n;
    if (mbedtls_base64_encode((unsigned char *)s_auth, sizeof(s_auth), &n,
                              (const unsigned char *)userpass, sizeof(userpass) - 1)) {
        ESP_LOGE(TAG, "credenciales demasiado largas");
        return;
    }
    s_slots = xSemaphoreCreateCounting(MAX_CLIENTS, MAX_CLIENTS);
    xTaskCreate(listen_task, "proxy_srv", 3072, ml, 5, NULL);
}
