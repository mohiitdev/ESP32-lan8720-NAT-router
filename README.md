# ESP32 NAT Router × V2Ray

### Ethernet in. Wi-Fi out. A V2Ray tunnel in between — all on a $5 microcontroller.

Turn an ESP32 and a cheap LAN8720 Ethernet module into a tiny **Ethernet → Wi-Fi NAT router** that can also act as a **built-in V2Ray (VLESS / Trojan) client**.
Plug a modem or router into the LAN8720, and the ESP32 shares that connection through its own Wi-Fi access point — either as a plain NAT router, or through an encrypted tunnel to your own V2Ray server.

```
                                  ┌───────────────────────── ESP32 ─────────────────────────┐
Modem / Router  ── Ethernet ──►   │  LAN8720 (RMII)                                         │
   (LAN port)                     │      │                                                  │
                                  │      ├── NAT (NAPT) ─────────────────►  Wi-Fi AP  ──────┼──►  Phones / laptops
                                  │      │                                  (plain internet)│
                                  │      └── Local proxy :10808 ◄───────── HTTP / SOCKS5 ◄──┼──   (proxy set to 192.168.4.1:10808)
                                  │            │                                            │
                                  │            └── VLESS / Trojan over TLS / WebSocket ──►  Your V2Ray server
                                  └─────────────────────────────────────────────────────────┘
```

Built with **ESP-IDF** (via **PlatformIO**). No Arduino layer, no extra libraries.

---

## What's new in this version

This release builds on the original Ethernet → Wi-Fi NAT router and adds a complete V2Ray client:

- **Built-in V2Ray client** — paste a `vless://` or `trojan://` link into `main.c` and you are done.
- **Local proxy on a single port** — HTTP *and* SOCKS5 are auto-detected on port `10808`.
- **Transports** — TCP or WebSocket, with or without TLS (certificates verified against the built-in CA bundle).
- **TLS ClientHello fragmentation** — an optional trick for networks that filter by SNI.
- **Self-test** — as soon as Ethernet gets an IP, the ESP32 opens a real test connection through the tunnel and tells you in the serial log whether your config works.
- **Memory-aware tunnel manager** — serialised TLS handshakes, a heap guard, and automatic eviction of idle tunnels so the ESP32 never runs itself out of RAM.
- **Heartbeat log** — a `[alive]` line every 10 seconds with the firmware tag and free heap.
- **Tuned build** — 240 MHz CPU, performance optimisation, low-memory mbedTLS, 16 sockets.
- **Cleaner code layout** — the application is split into `main.c` (router) and `proxy.c` / `proxy.h` (V2Ray client).
- All source comments are now in English.

> The classic NAT router still works exactly as before. The V2Ray proxy is an **optional extra layer** — devices that don't use the proxy simply get regular NAT internet.

---

## Features

- Ethernet (LAN8720, RMII) used as the **WAN / uplink** interface
- Wi-Fi **SoftAP** used as the **LAN** side for your own devices
- **NAT / NAPT** so Wi-Fi clients share the uplink's single IP address
- Built-in **DHCP server** on the AP side
- **DNS forwarding to clients** — the DNS server learned from the modem is handed to Wi-Fi clients (falls back to `8.8.8.8`)
- **V2Ray client**: VLESS and Trojan, TCP / WebSocket, TLS / no-TLS
- **HTTP + SOCKS5 proxy** on one port, reachable only from the Wi-Fi side
- Automatic PHY address detection (`PHY_ADDR = -1`) using the generic ESP-IDF PHY driver
- Optional PHY power-enable GPIO (for boards that gate the oscillator / PHY power)
- Serial log messages for link up/down, IP assignment, NAT status, tunnel status and Wi-Fi client connect/disconnect

---

## Hardware Required

| Part | Notes |
|------|-------|
| ESP32 dev board (`esp32dev`) | Must be a classic ESP32 (the one with the built-in Ethernet MAC) |
| LAN8720 Ethernet module | The common breakout with an on-board **50 MHz crystal/oscillator** |
| Ethernet cable | Connect to your modem or router's LAN port |
| Jumper wires | 3.3 V logic only |

### Wiring (LAN8720 → ESP32)

| LAN8720 pin | ESP32 GPIO | Function |
|-------------|-----------|----------|
| TXD0        | GPIO19    | RMII transmit data 0 |
| TX_EN       | GPIO21    | RMII transmit enable |
| TXD1        | GPIO22    | RMII transmit data 1 |
| RXD0        | GPIO25    | RMII receive data 0 |
| RXD1        | GPIO26    | RMII receive data 1 |
| CRS_DV      | GPIO27    | RMII carrier sense / data valid |
| MDC         | GPIO23    | SMI management clock |
| MDIO        | GPIO18    | SMI management data |
| CLK (nINT/REFCLK) | GPIO0 | 50 MHz reference clock **input** from the LAN8720 |
| VCC         | 3.3 V     | Power |
| GND         | GND       | Ground |

The RMII data pins (GPIO19, 21, 22, 25, 26, 27) are fixed by the ESP32 hardware. Only MDC/MDIO and the optional power pin can be changed in software.

### Optional PHY power pin

If your board has a power-enable line for the PHY/oscillator, it is controlled by GPIO16 by default:

```c
#define USE_POWER_PIN        1   // set to 0 if your board has no power-enable pin
#define PIN_PHY_POWER        16  // on a WROVER (PSRAM) module use 4 instead
#define PHY_POWER_ON_LEVEL   0   // 0 = P-MOSFET (active low), 1 = direct oscillator EN pin
```

Adjust these values to match your module. If your LAN8720 is powered directly from 3.3 V with no enable line, set `USE_POWER_PIN` to `0`.

---

## ⚠️ Important: GPIO0 and Uploading

The LAN8720 module's 50 MHz clock is wired to **GPIO0**. GPIO0 is also the ESP32's **boot-mode strapping pin**, so the clock signal interferes with flashing.

1. **Disconnect the GPIO0 (CLK) wire** from the LAN8720 before uploading firmware. If it stays connected, the upload fails with an error.
2. Upload the firmware.
3. **Reconnect GPIO0** to the module's CLK pin after the upload is finished, then reset the board.

Do this every time you flash new firmware.

---

## Project Structure

```
.
├── platformio.ini        # PlatformIO project configuration
├── CMakeLists.txt        # ESP-IDF project file
├── sdkconfig.defaults    # Required ESP-IDF options (NAT, sockets, TLS, performance)
└── main/
    ├── CMakeLists.txt    # Component registration
    ├── main.c            # Wi-Fi AP, Ethernet, NAT, DNS and your settings
    ├── proxy.c           # V2Ray client (VLESS / Trojan) + local HTTP/SOCKS5 proxy
    └── proxy.h           # Proxy API
```

> `sdkconfig.defaults` must sit **next to `platformio.ini`** (in the project root), not inside `main/`.

### `platformio.ini`

```ini
[env:esp32dev]
platform = espressif32
board = esp32dev
framework = espidf
monitor_speed = 115200
src_dir = main
```

`src_dir = main` tells PlatformIO that the sources live in `main/` (the standard ESP-IDF folder name). If you keep your sources in `src/` instead, drop that line and move the `main/` files into `src/`, including its `CMakeLists.txt`.

### `sdkconfig.defaults`

```
# NAT
CONFIG_LWIP_IP_FORWARD=y
CONFIG_LWIP_IPV4_NAPT=y
# More sockets for the proxy
CONFIG_LWIP_MAX_SOCKETS=16
# Ethernet
CONFIG_ETH_ENABLED=y
CONFIG_ETH_USE_ESP32_EMAC=y
# Low-memory TLS
CONFIG_MBEDTLS_DYNAMIC_BUFFER=y
CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN=y
CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN=16384
CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN=4096
CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y
# Speed and firmware size
CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y
CONFIG_COMPILER_OPTIMIZATION_PERF=y
CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y
CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE=y
```

The NAT options enable IP forwarding and NAPT in lwIP. Without them, `esp_netif_napt_enable()` fails and Wi-Fi clients will not get internet access. The remaining options give the proxy more sockets, make TLS fit into the ESP32's limited RAM, and tune speed and flash layout.

---

## Getting Started

### 1. Create / open the project

- Install [PlatformIO](https://platformio.org/) (VS Code extension or CLI).
- Clone this repository:
  ```bash
  git clone https://github.com/<your-username>/<your-repo>.git
  cd <your-repo>
  ```
- If you create the project from scratch, choose **Espressif 32** as the platform, **ESP32 Dev Module** as the board, and **ESP-IDF** as the framework (not Arduino).

### 2. Check the requirements

- **ESP-IDF 5.3 or newer** (the code uses the ESP-IDF 5.x Ethernet driver API with `esp_eth_phy_new_generic`). Make sure the PlatformIO `espressif32` platform version you use ships ESP-IDF 5.3+.
- `sdkconfig.defaults` is in the project root, next to `platformio.ini`.
- A classic **ESP32** with **4 MB flash**.

### 3. Add your V2Ray link (optional)

Open `main/main.c` and replace the placeholder link:

```c
#define PROXY_ENABLE   1
#define V2RAY_LINK     "vless://UUID@your-server.com:443?security=tls&sni=your-server.com&type=ws&host=your-server.com&path=%2Fws"
```

Don't need the tunnel? Set `PROXY_ENABLE` to `0` and the firmware behaves as a pure NAT router.

### 4. Build and flash

1. **Unplug the GPIO0 / CLK wire** from the LAN8720.
2. Build and upload:
   ```bash
   pio run -t upload
   ```
3. **Plug the GPIO0 / CLK wire back in.**
4. Open the serial monitor:
   ```bash
   pio device monitor
   ```
5. Connect the LAN8720 to your modem/router with an Ethernet cable and reset the ESP32.

### 5. Connect your devices

Join the Wi-Fi network:

| Setting  | Default value |
|----------|---------------|
| SSID     | `ESP32-NAT` |
| Password | `12345678`   |
| Channel  | 6            |
| Max clients | 8         |

Your device receives an IP from the ESP32's DHCP server (default AP subnet `192.168.4.0/24`, gateway `192.168.4.1`) and has regular internet access once the Ethernet link gets an IP address.

**To send your traffic through the V2Ray tunnel**, set a manual proxy in the Wi-Fi settings of your phone or laptop:

| Setting | Value |
|---------|-------|
| Proxy type | HTTP *or* SOCKS5 (both work on the same port) |
| Server | `192.168.4.1` |
| Port | `10808` |

---

## V2Ray Configuration

### Supported

| | |
|---|---|
| Protocols | **VLESS**, **Trojan** |
| Transports | **TCP**, **WebSocket (ws)** |
| Security | **TLS** (with certificate verification) or none |
| Client side | HTTP (`CONNECT` and plain `GET http://…`) and SOCKS5 (`CONNECT`) |

### Not supported

VMess · Reality · XTLS-Vision (`flow=`) · gRPC · xHTTP · Hysteria · UDP

### Link examples

```
vless://UUID@server.com:443?security=tls&sni=server.com&type=ws&host=server.com&path=%2Fws#name
trojan://PASSWORD@server.com:443?security=tls&sni=server.com&type=tcp#name
```

### Link parameters understood by the firmware

| Parameter | Meaning |
|-----------|---------|
| `security` | `tls` or `none` (Trojan defaults to `tls`) |
| `type` | `tcp` (default) or `ws` |
| `sni` | TLS server name (falls back to `host`, then the server address) |
| `host` | WebSocket `Host` header |
| `path` | WebSocket path (`?ed=` early-data suffix is ignored) |
| `allowInsecure` | `1` / `true` skips certificate verification — only use this if you know why |

### Tuning knobs (in `main.c`)

| Macro | Default | Description |
|-------|---------|-------------|
| `PROXY_ENABLE` | `1` | `0` = pure NAT router, no tunnel code runs |
| `V2RAY_LINK` | placeholder | Your full `vless://` or `trojan://` link |
| `PROXY_PORT` | `10808` | Proxy port on the ESP32 |
| `TLS_FRAGMENT` | `0` | `0` = off. If TLS refuses to connect on a filtered network, try `50` to split the ClientHello |

---

## Configuration

All user settings are `#define`s at the top of `main/main.c`.

| Macro | Default | Description |
|-------|---------|-------------|
| `AP_SSID` | `"ESP32-NAT"` | Wi-Fi network name |
| `AP_PASS` | `"12345678"` | WPA2 password (min. 8 characters, **change it!**). Empty string = open network |
| `AP_CHANNEL` | `6` | Wi-Fi channel |
| `AP_MAX_CONN` | `8` | Maximum simultaneous Wi-Fi clients |
| `PIN_MDC` | `23` | SMI clock pin |
| `PIN_MDIO` | `18` | SMI data pin |
| `PHY_ADDR` | `-1` | PHY address, `-1` = auto-detect |
| `USE_POWER_PIN` | `1` | Enable the PHY power-control GPIO |
| `PIN_PHY_POWER` | `16` | GPIO that switches PHY/oscillator power |
| `PHY_POWER_ON_LEVEL` | `0` | GPIO level that turns the PHY on |

Memory-related limits (`MAX_TUNNELS`, `TLS_MIN_FREE`, `MIN_FREE_HEAP`, `IDLE_CLOSE_MS`, …) live at the top of `main/proxy.c`.

---

## Real-World Performance — What to Expect

The V2Ray tunnel on this board works, and works well for **light browsing**. But it is an honest little microcontroller, not a router with gigabytes of RAM, and it's worth knowing where the limits are.

### ✅ Works great

Anything that opens a **single page or a handful of connections**:

- Google Search and other Google pages
- Regular websites and blogs, news pages, documentation
- Small API calls, `curl` / `wget` requests, checking your IP address

These load quickly and reliably through the tunnel.

### 🐢 Works, but slowly

Apps that fire **dozens of parallel connections** to many different hosts:

- **Instagram** — opens slowly, feed and images arrive late
- **YouTube** — the page and video start with noticeable delay
- Similar media-heavy social, streaming and short-video apps

They usually *do* load — they just take a while.

### Why does this happen?

It comes down to **RAM**. The ESP32 has only about 520 KB of SRAM in total, and the Wi-Fi stack, Ethernet driver and NAT already take a large share. Every tunnel needs its own TLS session, and the TLS handshake is the most memory-hungry step. To keep the device stable, this firmware deliberately protects itself:

| Safety mechanism | Default | Effect |
|------------------|---------|--------|
| Concurrent tunnels (`MAX_TUNNELS`) | **3** | Only three connections are relayed at the same time |
| TLS handshakes | **one at a time** | New connections queue up behind each other |
| Minimum free heap for a handshake | **50,000 bytes** (+ 20,000-byte contiguous block) | A new tunnel waits until enough memory is free |
| Idle-tunnel eviction | after **10 s** idle when full | Old tunnels are closed to make room for new ones |

A simple page like Google needs only one or two connections, so it flies. Instagram or YouTube need many connections at once (API, images, thumbnails, video chunks, CDN, analytics …), so they wait in line for a free slot and for the next memory-heavy handshake. The result: it works, but feels slow.

These limits are a *deliberate trade-off*: slower is better than crashing and rebooting.

### Tips for the best experience

- Use the tunnel for what it is great at: browsing, search, messaging, lightweight apps.
- Keep the number of simultaneously active devices low (one or two) when using heavy apps.
- Don't raise `MAX_TUNNELS` on a board without PSRAM — you'll trade slowness for instability.
- Plain NAT (no proxy configured on the device) is much lighter on the ESP32 and is the better choice for bandwidth-hungry traffic that doesn't need the tunnel.

---

## How It Works

1. **Startup** – NVS, the TCP/IP stack (`esp_netif`) and the default event loop are initialised, and a heartbeat task starts logging the firmware tag and free heap every 10 s.
2. **Wi-Fi AP** – a default Wi-Fi AP netif is created and the SoftAP is started with the configured SSID/password (WPA2-PSK, or open if the password is empty).
3. **Proxy** – if `PROXY_ENABLE` is on, your `vless://` / `trojan://` link is parsed and the local HTTP/SOCKS5 proxy starts listening on the AP address, *before* Ethernet comes up. Only clients from the Wi-Fi subnet are accepted; connections from the cable side are rejected.
4. **Ethernet** – the PHY is powered on (if enabled), the ESP32 EMAC is configured for RMII with an **external 50 MHz clock on GPIO0**, and the generic PHY driver is installed. The Ethernet netif is attached and started.
5. **Got IP on Ethernet** – when the modem's DHCP server assigns an address, the handler:
   - sets the Ethernet interface as the **default network interface** (the route to the internet),
   - reads the DNS server received from the modem (or uses `8.8.8.8` as a fallback),
   - restarts the AP's DHCP server so it **offers that DNS server** to Wi-Fi clients,
   - enables **NAPT** on the AP interface so client traffic is translated and forwarded out through Ethernet,
   - launches a **tunnel self-test** (`generate_204` request through your V2Ray server).
6. **Tunnelling** – for each proxied connection the ESP32 opens a TCP connection to your server, performs TLS (and the WebSocket upgrade, if configured), sends the VLESS/Trojan request header and then relays data in both directions.
7. **Logging** – link state, IP/gateway, NAT status, tunnel results and client connect/disconnect events (with MAC addresses) are printed on the serial console.

---

## Expected Serial Output

```
W (xxx) eth_nat: ========== FIRMWARE diag-4  (… …) ==========
I (xxx) eth_nat: Wi-Fi AP started: SSID=ESP32-NAT
I (xxx) proxy: listening on 192.168.4.1:10808 (free heap …)
I (xxx) proxy: VLESS ws+tls -> your-server.com:443  | local HTTP/SOCKS5 port 10808
I (xxx) eth_nat: Ethernet link UP
I (xxx) eth_nat: ETH IP: 192.168.1.x  GW: 192.168.1.1
I (xxx) eth_nat: NAT enabled - Wi-Fi clients now have internet
I (xxx) proxy: TUNNEL TEST OK - config works
I (xxx) eth_nat: client connected: xx:xx:xx:xx:xx:xx
W (xxx) eth_nat: [alive] FW=diag-4  build(main.c)=… free heap=…
```

---

## Troubleshooting

| Problem | Likely cause / fix |
|---------|--------------------|
| Upload fails or the board will not enter flash mode | The LAN8720 CLK wire is still on GPIO0. Remove it, flash, then reconnect it. |
| Board boots but "Ethernet link UP" never appears | Check the 50 MHz clock on GPIO0, the RMII wiring, the cable, and the PHY power pin settings (`USE_POWER_PIN`, `PIN_PHY_POWER`, `PHY_POWER_ON_LEVEL`). |
| Repeated reboots / EMAC init errors | The reference clock is missing, or the CLK wire is not reconnected after flashing. |
| `NAT enable failed ... check CONFIG_LWIP_IPV4_NAPT` | `sdkconfig.defaults` is missing or not in the project root. Place it next to `platformio.ini`, delete the generated `sdkconfig.esp32dev` file (and `.pio` if needed), then rebuild. |
| Wi-Fi clients connect but have no internet | Make sure Ethernet got an IP (see serial log). Check that the modem's LAN subnet is **not** `192.168.4.x`, which would clash with the ESP32 AP subnet. |
| Cannot resolve domain names | Test with a public DNS on the client (e.g. `8.8.8.8`) and check the DNS value handled in the log. |
| `proxy not started - check V2RAY_LINK` | The link is malformed or uses an unsupported type. Only `vless://` and `trojan://` are accepted; the log line just above says exactly what was rejected. |
| `TUNNEL TEST FAILED` | See the errors above it: wrong UUID/password, blocked server IP/port, wrong WebSocket `host`/`path`, or a TLS problem. |
| `TLS failed: -0x…` | The SNI may be filtered (try `TLS_FRAGMENT 50`) or the certificate doesn't verify for the `sni` you set. |
| `websocket refused: … (check host/path)` | `host` or `path` in the link doesn't match the server's WebSocket setup. |
| `DNS failed for …` | The ESP32 couldn't resolve your server's hostname. Put the server's **IP** in the link instead. |
| `not enough memory for TLS` / `no free slot / low heap` | Too many parallel connections for the available RAM — this is the memory limit described above, not a bug. |
| `rejected client … (expected AP …)` | Someone tried to use the proxy from outside the Wi-Fi subnet. This is intentional. |
| Some Android apps ignore the proxy | Not every app respects the system Wi-Fi proxy setting. Those apps will simply use plain NAT. |

> If you change `sdkconfig.defaults` after the first build, PlatformIO may keep using an old generated `sdkconfig.<env>` file. Delete it and rebuild so the new defaults apply.

---

## Security Notes

- **Never commit your real V2Ray link.** The UUID/password inside it is the key to your server. Keep the placeholder in the repository and edit your local copy only.
- **Change `AP_PASS`.** The default is public knowledge.
- Traffic between your device and the ESP32's proxy port travels over your WPA2 Wi-Fi network. HTTPS content stays end-to-end encrypted either way, and everything from the ESP32 to your server is carried inside the V2Ray tunnel.
- Certificates are verified against the built-in CA bundle unless you explicitly add `allowInsecure=1`.

---

## Limitations

- IPv4 only (NAPT in lwIP does not cover IPv6).
- Throughput is limited by the ESP32's CPU and the single 2.4 GHz Wi-Fi radio; expect a few Mbit/s to a few tens of Mbit/s, not gigabit speeds. Through the V2Ray tunnel (TLS on a microcontroller) expect less.
- Memory is the main bottleneck: at most 3 simultaneous tunnels and one TLS handshake at a time. Light browsing is smooth; connection-heavy apps such as Instagram and YouTube load slowly (see [Real-World Performance](#real-world-performance--what-to-expect)).
- The number of simultaneous NAT connections is limited by available RAM.
- TCP only through the tunnel — no UDP.
- No web UI: SSID, password, V2Ray link and pins are set at compile time.
