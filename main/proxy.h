#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

/*
 * Local proxy (HTTP + SOCKS5 on a single port) that routes traffic through a VLESS or Trojan tunnel.
 * Supported:     VLESS / Trojan  +  tcp or ws  +  tls or no tls
 * Not supported: VMess, Reality, XTLS-Vision, gRPC, xHTTP, Hysteria, UDP
 */
typedef struct {
    const char *link;      /* Subscription link: vless://...  or  trojan://... */
    uint16_t    port;      /* Proxy port on the ESP32 */
    int         fragment;  /* 0 = off. e.g. 50 = split the TLS ClientHello into 50-byte pieces */
    uint32_t    ap_ip;     /* IP and netmask of the Wi-Fi side (network byte order) */
    uint32_t    ap_mask;
} proxy_config_t;

esp_err_t proxy_start(const proxy_config_t *cfg);

/* Runs a real test through the tunnel and writes the result to the log */
void proxy_test_async(void);
