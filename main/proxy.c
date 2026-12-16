/*
 * Lightweight VLESS / Trojan client for ESP32  +  local HTTP/SOCKS5 proxy
 *
 *   Phone --(HTTP or SOCKS5)--> ESP32 --(TLS/WS + VLESS|Trojan)--> Server --> Internet
 */
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_netif_ip_addr.h"
#include "esp_crt_bundle.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semaphore.h"
#include "esp_heap_caps.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "mbedtls/version.h"
#include "mbedtls/ssl.h"
#include "mbedtls/net_sockets.h"
#include "psa/crypto.h"
#include "proxy.h"

static const char *TAG = "proxy";

#define MAX_TUNNELS     3          /* Number of simultaneous connections (do not raise without PSRAM; memory runs out) */
#define TLS_MIN_FREE    50000      /* Minimum free memory required to start a TLS handshake */
#define TLS_MIN_BLOCK   20000      /* Largest contiguous block required */
#define TUNNEL_STACK    9216
#define BUF_SIZE        4096
#define MIN_FREE_HEAP   45000
#define IDLE_CLOSE_MS   120000     /* Close idle tunnels */
#define EVICT_IDLE_MS   10000      /* When full, a tunnel idle for this long gets evicted */

/* ===================== Config ===================== */
typedef struct {
    bool     trojan;
    bool     tls;
    bool     ws;
    bool     insecure;
    uint8_t  uuid[16];
    char     trojan_hash[57];
    char     server[128];
    uint16_t port;
    char     sni[128];
    char     host[128];
    char     path[160];
} node_t;

static node_t s_node;
static proxy_config_t s_cfg;
static bool s_ready;

/* ---------------- SHA-224 (for Trojan) ---------------- */
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha224_hex(const char *msg, char out[57])
{
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    uint32_t h[8] = { 0xc1059ed8,0x367cd507,0x3070dd17,0xf70e5939,
                      0xffc00b31,0x68581511,0x64f98fa7,0xbefa4fa4 };
    size_t len = strlen(msg);
    size_t total = ((len + 8) / 64 + 1) * 64;
    for (size_t off = 0; off < total; off += 64) {
        uint8_t block[64] = {0};
        for (int i = 0; i < 64; i++) {
            size_t p = off + i;
            if (p < len) block[i] = (uint8_t)msg[p];
            else if (p == len) block[i] = 0x80;
        }
        if (off + 64 == total) {
            uint64_t bits = (uint64_t)len * 8;
            for (int i = 0; i < 8; i++) block[63 - i] = (uint8_t)(bits >> (8 * i));
        }
        uint32_t w[64], v[8];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)block[4*i] << 24 | (uint32_t)block[4*i+1] << 16 |
                   (uint32_t)block[4*i+2] << 8 | block[4*i+3];
        for (int i = 16; i < 64; i++)
            w[i] = w[i-16] + (ROR(w[i-15],7) ^ ROR(w[i-15],18) ^ (w[i-15] >> 3)) +
                   w[i-7]  + (ROR(w[i-2],17) ^ ROR(w[i-2],19)  ^ (w[i-2] >> 10));
        memcpy(v, h, sizeof(v));
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = v[7] + (ROR(v[4],6) ^ ROR(v[4],11) ^ ROR(v[4],25)) +
                          ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
            uint32_t t2 = (ROR(v[0],2) ^ ROR(v[0],13) ^ ROR(v[0],22)) +
                          ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            memmove(&v[1], &v[0], 7 * sizeof(uint32_t));
            v[4] += t1;
            v[0] = t1 + t2;
        }
        for (int i = 0; i < 8; i++) h[i] += v[i];
    }
    for (int i = 0; i < 7; i++) snprintf(out + 8*i, 9, "%08x", (unsigned)h[i]);
}

/* ---------------- Subscription link parsing ---------------- */
static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Copy while decoding %XX escapes */
static bool url_copy(char *dst, size_t cap, const char *src, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        char c = src[i];
        if (c == '%' && i + 2 < n && hexval(src[i+1]) >= 0 && hexval(src[i+2]) >= 0) {
            c = (char)(hexval(src[i+1]) * 16 + hexval(src[i+2]));
            i += 2;
        }
        if (o + 1 >= cap || c == '\r' || c == '\n') return false;
        dst[o++] = c;
    }
    dst[o] = 0;
    return true;
}

static bool query_get(const char *q, const char *qend, const char *key, char *out, size_t cap)
{
    size_t klen = strlen(key);
    out[0] = 0;
    while (q < qend) {
        const char *amp = memchr(q, '&', qend - q);
        const char *end = amp ? amp : qend;
        if ((size_t)(end - q) > klen && strncmp(q, key, klen) == 0 && q[klen] == '=')
            return url_copy(out, cap, q + klen + 1, end - q - klen - 1);
        q = end + 1;
    }
    return false;
}

#define FAIL(...) do { ESP_LOGE(TAG, __VA_ARGS__); return false; } while (0)

static bool parse_link(const char *link, node_t *n)
{
    memset(n, 0, sizeof(*n));
    if      (strncmp(link, "vless://", 8) == 0)  { link += 8; }
    else if (strncmp(link, "trojan://", 9) == 0) { link += 9; n->trojan = true; }
    else FAIL("only vless:// and trojan:// links are supported (not vmess/ss/hysteria)");

    const char *end = strchr(link, '#');
    if (!end) end = link + strlen(link);
    const char *q = memchr(link, '?', end - link);
    const char *auth_end = q ? q : end;
    const char *at = memchr(link, '@', auth_end - link);
    if (!at) FAIL("link: '@' not found");

    char id[128];
    if (!url_copy(id, sizeof(id), link, at - link) || !id[0]) FAIL("link: bad UUID/password");

    /* host:port */
    const char *h = at + 1, *he, *p;
    if (*h == '[') {
        h++;
        he = memchr(h, ']', auth_end - h);
        if (!he || he[1] != ':') FAIL("link: bad IPv6 address");
        p = he + 2;
    } else {
        he = memchr(h, ':', auth_end - h);
        if (!he) FAIL("link: port not found");
        p = he + 1;
    }
    if (!url_copy(n->server, sizeof(n->server), h, he - h) || !n->server[0]) FAIL("link: bad server");
    n->port = (uint16_t)atoi(p);
    if (!n->port) FAIL("link: bad port");

    const char *qs = q ? q + 1 : end;
    char v[64];

    query_get(qs, end, "security", v, sizeof(v));
    if (!v[0]) n->tls = n->trojan;
    else if (strcmp(v, "tls") == 0) n->tls = true;
    else if (strcmp(v, "none") != 0) FAIL("security=%s is not supported (only tls / none)", v);

    query_get(qs, end, "type", v, sizeof(v));
    if (strcmp(v, "ws") == 0) n->ws = true;
    else if (v[0] && strcmp(v, "tcp") != 0 && strcmp(v, "raw") != 0)
        FAIL("type=%s is not supported (only tcp / ws)", v);

    query_get(qs, end, "flow", v, sizeof(v));
    if (v[0]) FAIL("flow=%s is not supported", v);
    query_get(qs, end, "headerType", v, sizeof(v));
    if (v[0] && strcmp(v, "none") != 0) FAIL("headerType=%s is not supported", v);
    query_get(qs, end, "encryption", v, sizeof(v));
    if (v[0] && strcmp(v, "none") != 0) FAIL("VLESS encryption other than 'none' is not supported");

    query_get(qs, end, "allowInsecure", v, sizeof(v));
    n->insecure = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0);

    query_get(qs, end, "host", n->host, sizeof(n->host));
    query_get(qs, end, "sni", n->sni, sizeof(n->sni));
    if (!n->sni[0]) strcpy(n->sni, n->host[0] ? n->host : n->server);
    if (!n->host[0]) strcpy(n->host, n->sni);

    query_get(qs, end, "path", n->path, sizeof(n->path));
    if (!n->path[0]) strcpy(n->path, "/");
    char *ed = strstr(n->path, "?ed=");          /* early data is not needed */
    if (ed) *ed = 0;

    if (n->trojan) {
        sha224_hex(id, n->trojan_hash);
    } else {
        int nib = 0;
        for (const char *c = id; *c; c++) {
            if (*c == '-') continue;
            int x = hexval(*c);
            if (x < 0 || nib >= 32) FAIL("link: UUID is not valid");
            n->uuid[nib / 2] = (uint8_t)((n->uuid[nib / 2] << 4) | x);
            nib++;
        }
        if (nib != 32) FAIL("link: UUID is not valid");
    }
    return true;
}

/* ===================== Upstream connection ===================== */
typedef struct {
    int fd;
    bool tls_on;
    bool first_send;            /* Used to fragment the ClientHello */
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    uint64_t ws_left;           /* Bytes remaining in the current frame */
    int vl_state;               /* Stripping the VLESS response header */
    int vl_skip;
} upstream_t;

static void set_timeouts(int fd, int sec)
{
    struct timeval tv = { .tv_sec = sec, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static bool sock_send_all(int fd, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len) {
        int n = send(fd, p, len, 0);
        if (n <= 0) return false;
        p += n;
        len -= n;
    }
    return true;
}

static bool sock_read_exact(int fd, void *data, size_t len)
{
    uint8_t *p = data;
    while (len) {
        int n = recv(fd, p, len, 0);
        if (n <= 0) return false;
        p += n;
        len -= n;
    }
    return true;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    upstream_t *u = ctx;
    if (u->first_send) {
        u->first_send = false;
        if (s_cfg.fragment > 0) {
            for (size_t off = 0; off < len; ) {
                size_t chunk = len - off < (size_t)s_cfg.fragment ? len - off : (size_t)s_cfg.fragment;
                if (!sock_send_all(u->fd, buf + off, chunk)) return MBEDTLS_ERR_NET_SEND_FAILED;
                off += chunk;
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            return (int)len;
        }
    }
    int n = send(u->fd, buf, len, 0);
    if (n >= 0) return n;
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE
                                                    : MBEDTLS_ERR_NET_SEND_FAILED;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    upstream_t *u = ctx;
    int n = recv(u->fd, buf, len, 0);
    if (n >= 0) return n;
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ
                                                    : MBEDTLS_ERR_NET_RECV_FAILED;
}

#if MBEDTLS_VERSION_MAJOR < 4
static int rng_cb(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    esp_fill_random(out, len);
    return 0;
}
#endif

/* >0 data, 0 nothing for now, -1 closed/error */
static int raw_read(upstream_t *u, uint8_t *buf, size_t len)
{
    if (u->tls_on) {
        int n = mbedtls_ssl_read(&u->ssl, buf, len);
        if (n > 0) return n;
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
        if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) return 0;
#endif
        return -1;
    }
    int n = recv(u->fd, buf, len, 0);
    if (n > 0) return n;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    return -1;
}

static bool raw_write_all(upstream_t *u, const uint8_t *buf, size_t len)
{
    if (!u->tls_on) return sock_send_all(u->fd, buf, len);
    int stalls = 0;
    while (len) {
        int n = mbedtls_ssl_write(&u->ssl, buf, len);
        if (n > 0) { buf += n; len -= n; continue; }
        if ((n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) && ++stalls < 4) continue;
        return false;
    }
    return true;
}

static bool raw_read_exact(upstream_t *u, uint8_t *buf, size_t len)
{
    int stalls = 0;
    while (len) {
        int n = raw_read(u, buf, len);
        if (n < 0) return false;
        if (n == 0) { if (++stalls > 3) return false; continue; }
        buf += n;
        len -= n;
    }
    return true;
}

/* ---------------- WebSocket ---------------- */
static bool ws_send(upstream_t *u, int opcode, const uint8_t *data, size_t len)
{
    /* len <= BUF_SIZE + protocol header */
    uint8_t *f = malloc(len + 8);
    if (!f) return false;
    size_t o = 0;
    f[o++] = 0x80 | opcode;
    if (len < 126) {
        f[o++] = 0x80 | (uint8_t)len;
    } else {
        f[o++] = 0x80 | 126;
        f[o++] = (uint8_t)(len >> 8);
        f[o++] = (uint8_t)len;
    }
    uint8_t mask[4];
    esp_fill_random(mask, 4);
    memcpy(f + o, mask, 4);
    o += 4;
    for (size_t i = 0; i < len; i++) f[o + i] = data[i] ^ mask[i & 3];
    bool ok = raw_write_all(u, f, o + len);
    free(f);
    return ok;
}

static int ws_read(upstream_t *u, uint8_t *buf, size_t len)
{
    if (u->ws_left == 0) {
        uint8_t h[8];
        int n = raw_read(u, h, 1);
        if (n <= 0) return n;
        if (!raw_read_exact(u, h + 1, 1)) return -1;
        int opcode = h[0] & 0x0F;
        if (h[1] & 0x80) return -1;              /* Server must not mask */
        uint64_t plen = h[1] & 0x7F;
        if (plen == 126) {
            if (!raw_read_exact(u, h, 2)) return -1;
            plen = (uint64_t)h[0] << 8 | h[1];
        } else if (plen == 127) {
            if (!raw_read_exact(u, h, 8)) return -1;
            plen = 0;
            for (int i = 0; i < 8; i++) plen = plen << 8 | h[i];
        }
        if (opcode >= 8) {                       /* close / ping / pong */
            uint8_t ctl[125];
            if (plen > sizeof(ctl) || (plen && !raw_read_exact(u, ctl, (size_t)plen))) return -1;
            if (opcode == 8) return -1;
            if (opcode == 9 && !ws_send(u, 10, ctl, (size_t)plen)) return -1;
            return 0;
        }
        u->ws_left = plen;
        return 0;
    }
    size_t want = u->ws_left < len ? (size_t)u->ws_left : len;
    int n = raw_read(u, buf, want);
    if (n > 0) u->ws_left -= n;
    return n;
}

static bool ws_handshake(upstream_t *u)
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t rnd[16];
    char key[25];
    esp_fill_random(rnd, sizeof(rnd));
    for (int i = 0, o = 0; i < 18; i += 3) {
        uint32_t v = (uint32_t)rnd[i] << 16;
        if (i + 1 < 16) v |= (uint32_t)rnd[i+1] << 8;
        if (i + 2 < 16) v |= rnd[i+2];
        for (int j = 18; j >= 0; j -= 6) key[o++] = b64[(v >> j) & 63];
    }
    key[22] = key[23] = '=';
    key[24] = 0;

    /* The path was already %XX-decoded; re-encode spaces and illegal characters */
    char path[400];
    size_t po = 0;
    for (const char *c = s_node.path; *c && po + 4 < sizeof(path); c++) {
        if ((uint8_t)*c <= 0x20 || (uint8_t)*c >= 0x7F) po += snprintf(path + po, 4, "%%%02X", (uint8_t)*c);
        else path[po++] = *c;
    }
    path[po] = 0;

    char req[800];
    int n = snprintf(req, sizeof(req),
        "GET %s%s HTTP/1.1\r\nHost: %s\r\n"
        "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
        path[0] == '/' ? "" : "/", path, s_node.host, key);
    if (n <= 0 || n >= (int)sizeof(req) || !raw_write_all(u, (uint8_t *)req, n)) return false;

    /* Read byte by byte so data following the header is not consumed */
    char line[40] = {0};
    uint32_t tail = 0;
    for (int i = 0; i < 4096; i++) {
        uint8_t c;
        if (!raw_read_exact(u, &c, 1)) return false;
        if (i < (int)sizeof(line) - 1) line[i] = (char)c;
        tail = tail << 8 | c;
        if (tail == 0x0D0A0D0A) {
            if (strstr(line, " 101")) return true;
            line[strcspn(line, "\r")] = 0;
            ESP_LOGE(TAG, "websocket refused: %s (check host/path)", line);
            return false;
        }
    }
    return false;
}

/* ---------------- Tunnel layer ---------------- */
static bool up_write(upstream_t *u, const uint8_t *buf, size_t len)
{
    return s_node.ws ? ws_send(u, 2, buf, len) : raw_write_all(u, buf, len);
}

static int up_read(upstream_t *u, uint8_t *buf, size_t len)
{
    int n = s_node.ws ? ws_read(u, buf, len) : raw_read(u, buf, len);
    if (n <= 0 || s_node.trojan) return n;

    /* VLESS response: [ver][addon_len][addon...] followed by data */
    int i = 0;
    while (i < n && u->vl_state < 3) {
        if (u->vl_state == 0) { u->vl_state = 1; i++; }
        else if (u->vl_state == 1) { u->vl_skip = buf[i++]; u->vl_state = u->vl_skip ? 2 : 3; }
        else { i++; if (--u->vl_skip == 0) u->vl_state = 3; }
    }
    if (i) memmove(buf, buf + i, n - i);
    return n - i;
}

static void up_close(upstream_t *u)
{
    if (!u) return;
    if (u->tls_on) mbedtls_ssl_close_notify(&u->ssl);
    mbedtls_ssl_free(&u->ssl);
    mbedtls_ssl_config_free(&u->conf);
    if (u->fd >= 0) close(u->fd);
    free(u);
}

static int tcp_connect(const char *host, uint16_t port)
{
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM, .ai_family = AF_UNSPEC };
    struct addrinfo *res = NULL;
    char ps[8];
    snprintf(ps, sizeof(ps), "%u", port);
    if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) {
        ESP_LOGE(TAG, "DNS failed for %s (try putting the server IP in the link)", host);
        return -1;
    }
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0) {
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd, res->ai_addr, res->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            fd_set w;
            FD_ZERO(&w);
            FD_SET(fd, &w);
            struct timeval tv = { .tv_sec = 8 };
            int err = 0;
            socklen_t el = sizeof(err);
            if (select(fd + 1, NULL, &w, NULL, &tv) == 1 &&
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err == 0) rc = 0;
        }
        if (rc != 0) {
            ESP_LOGE(TAG, "TCP connect to %s:%u failed (IP/port blocked?)", host, port);
            close(fd);
            fd = -1;
        } else {
            fcntl(fd, F_SETFL, flags);
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            set_timeouts(fd, 8);
        }
    }
    freeaddrinfo(res);
    return fd;
}

static SemaphoreHandle_t s_tls_lock;

static bool tls_start_locked(upstream_t *u)
{
    static const char *alpn[] = { "http/1.1", NULL };
    int rc = mbedtls_ssl_config_defaults(&u->conf, MBEDTLS_SSL_IS_CLIENT,
                                         MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc) goto fail;
#if MBEDTLS_VERSION_MAJOR < 4
    mbedtls_ssl_conf_rng(&u->conf, rng_cb, NULL);
#endif
    if (s_node.insecure) {
        mbedtls_ssl_conf_authmode(&u->conf, MBEDTLS_SSL_VERIFY_NONE);
    } else {
        mbedtls_ssl_conf_authmode(&u->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        if (esp_crt_bundle_attach(&u->conf) != ESP_OK) return false;
    }
    if (s_node.ws && (rc = mbedtls_ssl_conf_alpn_protocols(&u->conf, alpn)) != 0) goto fail;
    if ((rc = mbedtls_ssl_setup(&u->ssl, &u->conf)) != 0) goto fail;
    if ((rc = mbedtls_ssl_set_hostname(&u->ssl, s_node.sni)) != 0) goto fail;
    u->first_send = true;
    mbedtls_ssl_set_bio(&u->ssl, u, bio_send, bio_recv, NULL);

    for (int stalls = 0; (rc = mbedtls_ssl_handshake(&u->ssl)) != 0; ) {
        if ((rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) || ++stalls > 2)
            goto fail;
    }
    u->tls_on = true;
    return true;
fail:
    ESP_LOGE(TAG, "TLS failed: -0x%04x (SNI filtered? try TLS_FRAGMENT / check certificate)", -rc);
    return false;
}

/* The TLS handshake uses the most memory: one at a time, and only when enough memory is free */
static bool tls_start(upstream_t *u)
{
    if (xSemaphoreTake(s_tls_lock, pdMS_TO_TICKS(20000)) != pdTRUE) return false;
    bool ok = false, enough = false;
    for (int i = 0; i < 60 && !enough; i++) {
        enough = esp_get_free_heap_size() >= TLS_MIN_FREE &&
                 heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) >= TLS_MIN_BLOCK;
        if (!enough) vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (enough) ok = tls_start_locked(u);
    else ESP_LOGE(TAG, "not enough memory for TLS (free %u) - too many parallel connections",
                  (unsigned)esp_get_free_heap_size());
    xSemaphoreGive(s_tls_lock);
    return ok;
}

/* Destination address; address types differ between VLESS and Trojan */
static size_t put_address(uint8_t *p, const char *host, bool trojan)
{
    struct in_addr a4;
    struct in6_addr a6;
    if (inet_pton(AF_INET, host, &a4) == 1) {
        p[0] = 1;
        memcpy(p + 1, &a4, 4);
        return 5;
    }
    if (inet_pton(AF_INET6, host, &a6) == 1) {
        p[0] = trojan ? 4 : 3;
        memcpy(p + 1, &a6, 16);
        return 17;
    }
    size_t l = strlen(host);
    p[0] = trojan ? 3 : 2;
    p[1] = (uint8_t)l;
    memcpy(p + 2, host, l);
    return l + 2;
}

static upstream_t *up_open(const char *dst, uint16_t port)
{
    if (strlen(dst) > 255) return NULL;
    ESP_LOGI(TAG, "open %s:%u (free heap %u)", dst, port, (unsigned)esp_get_free_heap_size());
    upstream_t *u = calloc(1, sizeof(*u));
    if (!u) return NULL;
    mbedtls_ssl_init(&u->ssl);
    mbedtls_ssl_config_init(&u->conf);
    u->fd = tcp_connect(s_node.server, s_node.port);
    if (u->fd < 0) goto fail;
    if (s_node.tls && !tls_start(u)) goto fail;
    if (s_node.ws && !ws_handshake(u)) goto fail;

    uint8_t h[340];
    size_t o = 0;
    if (s_node.trojan) {
        memcpy(h, s_node.trojan_hash, 56);
        o = 56;
        h[o++] = '\r'; h[o++] = '\n';
        h[o++] = 1;                                  /* CONNECT */
        o += put_address(h + o, dst, true);
        h[o++] = port >> 8; h[o++] = port & 0xFF;
        h[o++] = '\r'; h[o++] = '\n';
    } else {
        h[o++] = 0;                                  /* Version */
        memcpy(h + o, s_node.uuid, 16);
        o += 16;
        h[o++] = 0;                                  /* No addon */
        h[o++] = 1;                                  /* TCP */
        h[o++] = port >> 8; h[o++] = port & 0xFF;
        o += put_address(h + o, dst, false);
    }
    if (!up_write(u, h, o)) goto fail;
    return u;
fail:
    ESP_LOGW(TAG, "open %s:%u FAILED (free heap %u, min ever %u)", dst, port,
             (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
    up_close(u);
    return NULL;
}

/* ===================== Local proxy ===================== */
typedef struct {
    volatile bool busy;
    volatile bool kill;
    volatile TickType_t last;
    int fd;
} slot_t;

static slot_t s_slots[MAX_TUNNELS];

static bool split_host_port(char *s, char *host, size_t cap, uint16_t *port)
{
    char *colon = NULL, *h = s;
    if (*s == '[') {
        h = s + 1;
        char *e = strchr(h, ']');
        if (!e) return false;
        *e = 0;
        if (e[1] == ':') colon = e + 1;
    } else {
        colon = strrchr(s, ':');
        if (colon) *colon = 0;
    }
    if (colon) *port = (uint16_t)atoi(colon + 1);
    if (!*h || strlen(h) >= cap || !*port) return false;
    strcpy(host, h);
    return true;
}

static upstream_t *socks5_accept(int fd)
{
    uint8_t b[262];
    char host[256];
    if (!sock_read_exact(fd, b, 2) || b[0] != 5 || !sock_read_exact(fd, b + 2, b[1])) return NULL;
    if (!sock_send_all(fd, "\x05\x00", 2)) return NULL;
    if (!sock_read_exact(fd, b, 4) || b[0] != 5) return NULL;
    if (b[1] != 1) {                                 /* CONNECT only (no UDP) */
        sock_send_all(fd, "\x05\x07\x00\x01\0\0\0\0\0\0", 10);
        return NULL;
    }
    if (b[3] == 1) {
        if (!sock_read_exact(fd, b, 4) || !inet_ntop(AF_INET, b, host, sizeof(host))) return NULL;
    } else if (b[3] == 4) {
        if (!sock_read_exact(fd, b, 16) || !inet_ntop(AF_INET6, b, host, sizeof(host))) return NULL;
    } else if (b[3] == 3) {
        if (!sock_read_exact(fd, b, 1)) return NULL;
        int l = b[0];
        if (!l || !sock_read_exact(fd, host, l)) return NULL;
        host[l] = 0;
    } else return NULL;
    if (!sock_read_exact(fd, b, 2)) return NULL;
    upstream_t *u = up_open(host, (uint16_t)(b[0] << 8 | b[1]));
    uint8_t rep[10] = { 5, u ? 0 : 1, 0, 1 };
    if (!sock_send_all(fd, rep, sizeof(rep))) { up_close(u); return NULL; }
    return u;
}

static upstream_t *http_accept(int fd, char *buf)
{
    size_t len = 0;
    char *body = NULL;
    while (!body) {
        if (len >= BUF_SIZE - 1) return NULL;
        int n = recv(fd, buf + len, BUF_SIZE - 1 - len, 0);
        if (n <= 0) return NULL;
        len += n;
        buf[len] = 0;
        body = strstr(buf, "\r\n\r\n");
    }
    body += 4;
    size_t body_len = len - (body - buf);

    char method[12], target[1024], host[256];
    if (sscanf(buf, "%11s %1023s", method, target) != 2) return NULL;

    if (strcmp(method, "CONNECT") == 0) {
        uint16_t port = 443;
        if (!split_host_port(target, host, sizeof(host), &port)) return NULL;
        upstream_t *u = up_open(host, port);
        const char *rep = u ? "HTTP/1.1 200 Connection established\r\n\r\n"
                            : "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n";
        if (!sock_send_all(fd, rep, strlen(rep)) ||
            (u && body_len && !up_write(u, (uint8_t *)body, body_len))) { up_close(u); return NULL; }
        return u;
    }

    /* Plain HTTP:  GET http://host/path */
    if (strncasecmp(target, "http://", 7) != 0) return NULL;
    char *auth = target + 7;
    char *path = strchr(auth, '/');
    char hp[300];
    size_t al = path ? (size_t)(path - auth) : strlen(auth);
    if (al >= sizeof(hp)) return NULL;
    memcpy(hp, auth, al);
    hp[al] = 0;
    uint16_t port = 80;
    if (!split_host_port(hp, host, sizeof(host), &port)) return NULL;

    /* Rewrite the request and force Connection: close (each connection serves a single destination) */
    size_t cap = BUF_SIZE + 64, o = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    o += snprintf(out, cap, "%s %s HTTP/1.1\r\nConnection: close\r\n", method, path ? path : "/");
    char *line = strstr(buf, "\r\n") + 2;
    while (line < body - 2) {
        char *e = strstr(line, "\r\n");
        if (strncasecmp(line, "Connection:", 11) != 0 && strncasecmp(line, "Proxy-", 6) != 0) {
            memcpy(out + o, line, e + 2 - line);
            o += e + 2 - line;
        }
        line = e + 2;
    }
    memcpy(out + o, "\r\n", 2);
    o += 2;
    upstream_t *u = up_open(host, port);
    if (u && (!up_write(u, (uint8_t *)out, o) ||
              (body_len && !up_write(u, (uint8_t *)body, body_len)))) { up_close(u); u = NULL; }
    free(out);
    return u;
}

static void relay(slot_t *s, upstream_t *u, uint8_t *buf)
{
    int cfd = s->fd;
    s->last = xTaskGetTickCount();
    while (!s->kill) {
        bool buffered = u->tls_on && mbedtls_ssl_get_bytes_avail(&u->ssl) > 0;
        fd_set r;
        FD_ZERO(&r);
        FD_SET(cfd, &r);
        FD_SET(u->fd, &r);
        struct timeval tv = { .tv_sec = 0, .tv_usec = buffered ? 0 : 500000 };
        int rc = select((cfd > u->fd ? cfd : u->fd) + 1, &r, NULL, NULL, &tv);
        if (rc < 0) break;

        if (FD_ISSET(cfd, &r)) {
            int n = recv(cfd, buf, BUF_SIZE, 0);
            if (n <= 0 || !up_write(u, buf, n)) break;
            s->last = xTaskGetTickCount();
        }
        if (buffered || FD_ISSET(u->fd, &r)) {
            int n = up_read(u, buf, BUF_SIZE);
            if (n < 0) break;
            if (n > 0) {
                if (!sock_send_all(cfd, buf, n)) break;
                s->last = xTaskGetTickCount();
            }
        }
        if (xTaskGetTickCount() - s->last > pdMS_TO_TICKS(IDLE_CLOSE_MS)) break;
    }
}

static void tunnel_task(void *arg)
{
    slot_t *s = arg;
    uint8_t *buf = malloc(BUF_SIZE);
    if (buf) {
        uint8_t first;
        set_timeouts(s->fd, 10);
        if (recv(s->fd, &first, 1, MSG_PEEK) == 1) {
            upstream_t *u = (first == 5) ? socks5_accept(s->fd) : http_accept(s->fd, (char *)buf);
            if (!u) ESP_LOGW(TAG, "request not handled (first byte 0x%02x) - not a proxy request, or tunnel open failed", first);
            if (u) {
                relay(s, u, buf);
                up_close(u);
            }
        }
        free(buf);
    }
    close(s->fd);
    s->busy = false;
    vTaskDelete(NULL);
}

/* Find a free slot; if none, close the most idle tunnel */
static slot_t *get_slot(void)
{
    for (int tries = 0; tries < 50; tries++) {
        slot_t *idle = NULL;
        TickType_t now = xTaskGetTickCount(), worst = pdMS_TO_TICKS(EVICT_IDLE_MS);
        for (int i = 0; i < MAX_TUNNELS; i++) {
            slot_t *s = &s_slots[i];
            if (!s->busy) {
                if (esp_get_free_heap_size() >= MIN_FREE_HEAP) return s;
            } else if (now - s->last > worst) {
                worst = now - s->last;
                idle = s;
            }
        }
        if (idle) idle->kill = true;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return NULL;
}

static void listen_task(void *arg)
{
    int ls = (int)(intptr_t)arg;
    for (;;) {
        struct sockaddr_in peer, local;
        socklen_t pl = sizeof(peer), ll = sizeof(local);
        int fd = accept(ls, (struct sockaddr *)&peer, &pl);
        if (fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        /* Only our own Wi-Fi clients; not usable from the LAN cable side */
        if (getsockname(fd, (struct sockaddr *)&local, &ll) != 0 ||
            local.sin_addr.s_addr != s_cfg.ap_ip ||
            (peer.sin_addr.s_addr & s_cfg.ap_mask) != (s_cfg.ap_ip & s_cfg.ap_mask)) {
            ESP_LOGW(TAG, "rejected client " IPSTR " -> " IPSTR " (expected AP " IPSTR ")",
                     IP2STR((esp_ip4_addr_t *)&peer.sin_addr.s_addr),
                     IP2STR((esp_ip4_addr_t *)&local.sin_addr.s_addr),
                     IP2STR((esp_ip4_addr_t *)&s_cfg.ap_ip));
            close(fd);
            continue;
        }
        ESP_LOGI(TAG, "connection from " IPSTR " reached the proxy",
                 IP2STR((esp_ip4_addr_t *)&peer.sin_addr.s_addr));
        slot_t *s = get_slot();
        if (!s) {
            ESP_LOGW(TAG, "no free slot / low heap (free %u) - connection dropped",
                     (unsigned)esp_get_free_heap_size());
            close(fd);
            continue;
        }
        s->fd = fd;
        s->kill = false;
        s->last = xTaskGetTickCount();
        s->busy = true;
        if (xTaskCreate(tunnel_task, "tunnel", TUNNEL_STACK, s, 5, NULL) != pdPASS) {
            close(fd);
            s->busy = false;
        }
    }
}

static void test_task(void *arg)
{
    static const char req[] =
        "GET /generate_204 HTTP/1.1\r\nHost: www.gstatic.com\r\nConnection: close\r\n\r\n";
    vTaskDelay(pdMS_TO_TICKS(1000));
    upstream_t *u = up_open("www.gstatic.com", 80);
    char res[64] = {0};
    size_t got = 0;
    if (u && up_write(u, (const uint8_t *)req, sizeof(req) - 1)) {
        for (int i = 0; i < 20 && got < 12; i++) {
            int n = up_read(u, (uint8_t *)res + got, sizeof(res) - 1 - got);
            if (n < 0) break;
            got += n;
        }
    }
    if (strstr(res, " 204")) ESP_LOGI(TAG, "TUNNEL TEST OK - config works");
    else ESP_LOGE(TAG, "TUNNEL TEST FAILED - see errors above (or server rejected UUID/password)");
    up_close(u);
    vTaskDelete(NULL);
}

void proxy_test_async(void)
{
    if (s_ready) xTaskCreate(test_task, "px_test", TUNNEL_STACK, NULL, 4, NULL);
}

esp_err_t proxy_start(const proxy_config_t *cfg)
{
    s_cfg = *cfg;
    if (!parse_link(cfg->link, &s_node)) return ESP_ERR_INVALID_ARG;
    if (psa_crypto_init() != PSA_SUCCESS) return ESP_FAIL;
    s_tls_lock = xSemaphoreCreateMutex();
    if (!s_tls_lock) return ESP_FAIL;

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return ESP_FAIL;
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(cfg->port) };
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 8) != 0 ||
        xTaskCreate(listen_task, "px_listen", 4096, (void *)(intptr_t)ls, 5, NULL) != pdPASS) {
        close(ls);
        return ESP_FAIL;
    }
    s_ready = true;
    ESP_LOGI(TAG, "listening on " IPSTR ":%u (free heap %u)",
             IP2STR((esp_ip4_addr_t *)&s_cfg.ap_ip), cfg->port, (unsigned)esp_get_free_heap_size());
    ESP_LOGI(TAG, "%s %s%s -> %s:%u  | local HTTP/SOCKS5 port %u",
             s_node.trojan ? "Trojan" : "VLESS", s_node.ws ? "ws" : "tcp",
             s_node.tls ? "+tls" : "", s_node.server, s_node.port, cfg->port);
    return ESP_OK;
}
