# ESP32 + LAN8720 Ethernet-to-Wi-Fi NAT Router

Turn an ESP32 and a cheap LAN8720 Ethernet module into a small **Ethernet → Wi-Fi NAT router**.
Plug a modem or router into the LAN8720 with an Ethernet cable, and the ESP32 shares that internet connection through its own Wi-Fi access point.

```
Modem / Router (LAN port)
          │  Ethernet cable
          ▼
      LAN8720 (RMII PHY)
          │
          ▼
        ESP32  ── NAT (NAPT) ──►  Wi-Fi Access Point  ──►  Your phones / laptops
```

Built with **ESP-IDF** (via **PlatformIO**). No Arduino layer, no extra libraries.

---

## Features

- Ethernet (LAN8720, RMII) used as the **WAN / uplink** interface
- Wi-Fi **SoftAP** used as the **LAN** side for your own devices
- **NAT / NAPT** so Wi-Fi clients share the uplink's single IP address
- Built-in **DHCP server** on the AP side
- **DNS forwarding to clients**: the DNS server learned from the modem is handed to Wi-Fi clients (falls back to `8.8.8.8` if none is provided)
- Automatic PHY address detection (`PHY_ADDR = -1`) using the generic ESP-IDF PHY driver
- Optional PHY power-enable GPIO (for boards that gate the oscillator / PHY power)
- Serial log messages for link up/down, IP assignment, NAT status and Wi-Fi client connect/disconnect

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
#define PIN_PHY_POWER        16
#define PHY_POWER_ON_LEVEL   0   // 0 = active low, 1 = active high
```

Adjust these three values to match your module. If your LAN8720 is powered directly from 3.3 V with no enable line, set `USE_POWER_PIN` to `0`.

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
├── sdkconfig.defaults    # Required ESP-IDF options (NAT support)
└── src/
    └── main.c            # Application code
```

> `sdkconfig.defaults` must sit **next to `platformio.ini`** (in the project root), not inside `src/`.

### `sdkconfig.defaults`

```
CONFIG_LWIP_IP_FORWARD=y
CONFIG_LWIP_IPV4_NAPT=y
```

These two options enable IP forwarding and NAPT in lwIP. Without them, `esp_netif_napt_enable()` fails and Wi-Fi clients will not get internet access.

### `platformio.ini`

```ini
[env:esp32dev]
platform = espressif32
board = esp32dev
framework = espidf
monitor_speed = 115200
```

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

### 3. Build and flash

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

### 4. Connect your devices

Join the Wi-Fi network:

| Setting  | Default value |
|----------|---------------|
| SSID     | `NAT bridge` |
| Password | `12345678`   |
| Channel  | 6            |
| Max clients | 8         |

Your device receives an IP from the ESP32's DHCP server (default AP subnet `192.168.4.0/24`, gateway `192.168.4.1`) and should have internet access once the Ethernet link gets an IP address.

---

## Configuration

All user settings are `#define`s at the top of `main.c`.

| Macro | Default | Description |
|-------|---------|-------------|
| `AP_SSID` | `"NAT bridge"` | Wi-Fi network name |
| `AP_PASS` | `"12345678"` | WPA2 password (min. 8 characters). Empty string = open network |
| `AP_CHANNEL` | `6` | Wi-Fi channel |
| `AP_MAX_CONN` | `8` | Maximum simultaneous Wi-Fi clients |
| `PIN_MDC` | `23` | SMI clock pin |
| `PIN_MDIO` | `18` | SMI data pin |
| `PHY_ADDR` | `-1` | PHY address, `-1` = auto-detect |
| `USE_POWER_PIN` | `1` | Enable the PHY power-control GPIO |
| `PIN_PHY_POWER` | `16` | GPIO that switches PHY/oscillator power |
| `PHY_POWER_ON_LEVEL` | `0` | GPIO level that turns the PHY on |

> 🔒 **Change the default Wi-Fi password** before using this on a real network.

---

## How It Works

1. **Startup** – NVS, the TCP/IP stack (`esp_netif`) and the default event loop are initialised.
2. **Wi-Fi AP** – a default Wi-Fi AP netif is created and the SoftAP is started with the configured SSID/password (WPA2-PSK, or open if the password is empty).
3. **Ethernet** – the PHY is powered on (if enabled), the ESP32 EMAC is configured for RMII with an **external 50 MHz clock on GPIO0**, and the generic PHY driver is installed. The Ethernet netif is attached and started.
4. **Got IP on Ethernet** – when the modem's DHCP server assigns an address, the handler:
   - sets the Ethernet interface as the **default network interface** (the route to the internet),
   - reads the DNS server received from the modem (or uses `8.8.8.8` as a fallback),
   - restarts the AP's DHCP server so it **offers that DNS server** to Wi-Fi clients,
   - enables **NAPT** on the AP interface so client traffic is translated and forwarded out through Ethernet.
5. **Logging** – link state, IP/gateway, NAT status and client connect/disconnect events (with MAC addresses) are printed on the serial console.

---

## Expected Serial Output

```
I (xxx) eth_nat: Wi-Fi AP started: SSID=NAT bridge
I (xxx) eth_nat: Ethernet link UP
I (xxx) eth_nat: ETH IP: 192.168.1.x  GW: 192.168.1.1
I (xxx) eth_nat: NAT enabled - Wi-Fi clients now have internet
I (xxx) eth_nat: client connected: xx:xx:xx:xx:xx:xx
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
| Cannot resolve domain names | Test with a public DNS on the client (e.g. `8.8.8.8`) and check the DNS value printed/handled in the log. |

> If you change `sdkconfig.defaults` after the first build, PlatformIO may keep using an old generated `sdkconfig.<env>` file. Delete it and rebuild so the new defaults apply.

---

## Limitations

- IPv4 only (NAPT in lwIP does not cover IPv6).
- Throughput is limited by the ESP32's CPU and the single 2.4 GHz Wi-Fi radio; expect a few Mbit/s to a few tens of Mbit/s, not gigabit speeds.
- The number of simultaneous NAT connections is limited by available RAM.
- No web UI: SSID, password and pins are set at compile time.

