/*
 * ESP32 + LAN8720  =>  NAT Router
 *
 *   Modem/router (LAN cable) --> LAN8720 --> ESP32 --(NAT)--> Wi-Fi AP --> phones / laptops
 *
 * ESP-IDF 5.3 or newer
 */
#include <string.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_mac.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_eth.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "proxy.h"

static const char *TAG = "eth_nat";

/* Version tag: if you see this in the serial log, this exact code is running on the ESP32 */
#define FW_VERSION "diag-4"

/* ================= Wi-Fi settings ================= */
#define AP_SSID        "ESP32-NAT"
#define AP_PASS        "12345678"   // At least 8 characters (change it!). Empty = open network
#define AP_CHANNEL     6
#define AP_MAX_CONN    8

/* ================= V2Ray config =================
 * Paste your full config link here (only vless:// or trojan:// are supported).
 * Examples:
 *   vless://UUID@server.com:443?security=tls&sni=server.com&type=ws&host=server.com&path=%2Fws#name
 *   trojan://PASSWORD@server.com:443?security=tls&sni=server.com&type=tcp#name
 */
#define PROXY_ENABLE   1
#define V2RAY_LINK     "vless://00000000-0000-0000-0000-000000000000@example.com:443" \
                       "?security=tls&sni=example.com&type=ws&host=example.com&path=%2F"
#define PROXY_PORT     10808       // On the phone: Proxy = 192.168.4.1  Port = 10808
#define TLS_FRAGMENT   0           // If TLS fails to connect, try: 50

/* ================= LAN8720 pins =================
 * The RMII pins are fixed and cannot be changed:
 *   TXD0=GPIO19  TX_EN=GPIO21  TXD1=GPIO22
 *   RXD0=GPIO25  RXD1=GPIO26   CRS_DV=GPIO27
 *   REF_CLK (50 MHz input from the module) = GPIO0

  LAN8720 -> ESP32 wiring:
    TXD0     -> GPIO19
    TX_EN    -> GPIO21
    TXD1     -> GPIO22
    RXD0     -> GPIO25
    RXD1     -> GPIO26
    CRS_DV   -> GPIO27  (some boards label the neighbouring pin RX_ER/MODE0; use CRS_DV only)
    MDC      -> GPIO23
    MDIO     -> GPIO18
    50 MHz clock (nINT/REFCLK or CLK pin of the module) -> GPIO0
    VCC -> 3.3V   GND -> GND

 */
#define PIN_MDC        23
#define PIN_MDIO       18
#define PHY_ADDR       (-1)         // -1 = PHY address is auto-detected

/* Module power control: keeps the 50 MHz clock off GPIO0 while the ESP32 boots */
#define USE_POWER_PIN        1      // Set to 0 if you have no power control
#define PIN_PHY_POWER        16     // If you have a WROVER ESP32 (with PSRAM), use 4
#define PHY_POWER_ON_LEVEL   0      // 0 = P-MOSFET (gate + pull-up), 1 = direct oscillator EN pin

static esp_netif_t *s_eth_netif;
static esp_netif_t *s_ap_netif;

/* ---------------------------------------------------------------- */
static void on_eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    switch (id) {
    case ETHERNET_EVENT_CONNECTED:    ESP_LOGI(TAG, "Ethernet link UP");   break;
    case ETHERNET_EVENT_DISCONNECTED: ESP_LOGW(TAG, "Ethernet link DOWN"); break;
    default: break;
    }
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *e = (wifi_event_ap_staconnected_t *)data;
        ESP_LOGI(TAG, "client connected: " MACSTR, MAC2STR(e->mac));
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *e = (wifi_event_ap_stadisconnected_t *)data;
        ESP_LOGI(TAG, "client disconnected: " MACSTR, MAC2STR(e->mac));
    }
}

/* When the ESP32 gets an IP over the LAN cable: hand DNS to Wi-Fi clients and enable NAT */
static void on_eth_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
    ESP_LOGI(TAG, "ETH IP: " IPSTR "  GW: " IPSTR,
             IP2STR(&e->ip_info.ip), IP2STR(&e->ip_info.gw));

    /* Default route to the internet = Ethernet */
    esp_netif_set_default_netif(s_eth_netif);

    /* Take the primary DNS from the upstream router; fall back to 8.8.8.8 */
    esp_netif_dns_info_t dns = {0};
    if (esp_netif_get_dns_info(s_eth_netif, ESP_NETIF_DNS_MAIN, &dns) != ESP_OK ||
        dns.ip.u_addr.ip4.addr == 0) {
        dns.ip.type = ESP_IPADDR_TYPE_V4;
        dns.ip.u_addr.ip4.addr = ESP_IP4TOADDR(8, 8, 8, 8);
    }

    /* The AP's DHCP server must also hand out DNS to clients */
    esp_netif_dhcps_stop(s_ap_netif);                       // an "already stopped" error is harmless
    esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &dns);
    uint8_t offer_dns = 0x02;                               // OFFER_DNS
    esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET,
                           ESP_NETIF_DOMAIN_NAME_SERVER, &offer_dns, sizeof(offer_dns));
    esp_netif_dhcps_start(s_ap_netif);

    /* Enable NAT on the Wi-Fi interface (LAN side) */
    esp_err_t err = esp_netif_napt_enable(s_ap_netif);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "NAT enabled - Wi-Fi clients now have internet");
    } else {
        ESP_LOGE(TAG, "NAT enable failed (%s) - check CONFIG_LWIP_IPV4_NAPT", esp_err_to_name(err));
    }

#if PROXY_ENABLE
    proxy_test_async();   // The config test result is printed on the serial monitor
#endif
}

/* ---------------------------------------------------------------- */
static esp_netif_t *wifi_ap_init(void)
{
    esp_netif_t *ap = esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &on_wifi_event, NULL));

    wifi_config_t ap_cfg = {
        .ap = {
            .ssid           = AP_SSID,
            .ssid_len       = strlen(AP_SSID),
            .password       = AP_PASS,
            .channel        = AP_CHANNEL,
            .max_connection = AP_MAX_CONN,
            .authmode       = WIFI_AUTH_WPA2_PSK,
            .pmf_cfg        = { .required = false },
        },
    };
    if (strlen(AP_PASS) == 0) {
        ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Wi-Fi AP started: SSID=%s", AP_SSID);
    return ap;
}

static void phy_power_on(void)
{
#if USE_POWER_PIN
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_PHY_POWER,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(PIN_PHY_POWER, PHY_POWER_ON_LEVEL);
    vTaskDelay(pdMS_TO_TICKS(100));   // Wait for the oscillator and PHY to stabilise
#endif
}

static esp_netif_t *eth_init(void)
{
    phy_power_on();

    /* ESP32 internal MAC (RMII) with the 50 MHz external clock input on GPIO0 */
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac_cfg.smi_gpio.mdc_num  = PIN_MDC;
    emac_cfg.smi_gpio.mdio_num = PIN_MDIO;
    emac_cfg.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
    emac_cfg.clock_config.rmii.clock_gpio = 0;                 // GPIO0 is the only possible choice
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);

    /* PHY (LAN8720) - if esp_eth_phy_new_generic is not found (old IDF), use esp_eth_phy_new_lan87xx instead */
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = PHY_ADDR;
    phy_cfg.reset_gpio_num = -1;
    esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_cfg);

    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t eth_handle = NULL;
    ESP_ERROR_CHECK(esp_eth_driver_install(&eth_cfg, &eth_handle));

    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();    // DHCP client enabled
    esp_netif_t *eth_netif = esp_netif_new(&netif_cfg);
    ESP_ERROR_CHECK(esp_netif_attach(eth_netif, esp_eth_new_netif_glue(eth_handle)));

    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &on_eth_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &on_eth_got_ip, NULL));

    ESP_ERROR_CHECK(esp_eth_start(eth_handle));
    return eth_netif;
}

/* Prints a line every 10 seconds so you can tell which firmware is running (even if you missed the boot log) */
static void heartbeat_task(void *arg)
{
    for (;;) {
        ESP_LOGW(TAG, "[alive] FW=%s  build(main.c)=%s %s  free heap=%u",
                 FW_VERSION, __DATE__, __TIME__, (unsigned)esp_get_free_heap_size());
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}

void app_main(void)
{
    ESP_LOGW(TAG, "========== FIRMWARE %s  (%s %s) ==========", FW_VERSION, __DATE__, __TIME__);
    xTaskCreate(heartbeat_task, "heartbeat", 3072, NULL, 1, NULL);

    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_ap_netif  = wifi_ap_init();   // Wi-Fi first (LAN side)

#if PROXY_ENABLE
    /* Start the proxy before Ethernet so it is ready by the time the IP is obtained */
    esp_netif_ip_info_t ap_ip;
    ESP_ERROR_CHECK(esp_netif_get_ip_info(s_ap_netif, &ap_ip));
    const proxy_config_t px = {
        .link     = V2RAY_LINK,
        .port     = PROXY_PORT,
        .fragment = TLS_FRAGMENT,
        .ap_ip    = ap_ip.ip.addr,
        .ap_mask  = ap_ip.netmask.addr,
    };
    if (proxy_start(&px) != ESP_OK) {
        ESP_LOGE(TAG, "proxy not started - check V2RAY_LINK");
    }
#endif
    s_eth_netif = eth_init();       // Ethernet afterwards (WAN side)
}