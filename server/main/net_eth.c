// Ethernet, for boards with a wired port (net.h): the P4's internal EMAC and
// the board's IP101 PHY, DHCP, and the link watched for the page and the log.
// There is nothing to configure: no setup network, no scan, no antenna.

#include "net.h"

#include <stdio.h>
#include <string.h>
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"

static const char *TAG = "ethernet";            // the MSGID of its lines in the log (logsink.h)

static esp_eth_handle_t eth;
static volatile bool up, link, full_duplex;
static volatile int mbps;
static char ip[16];

static void on_eth(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    if (id == ETHERNET_EVENT_CONNECTED) {
        eth_speed_t speed = ETH_SPEED_10M;
        eth_duplex_t duplex = ETH_DUPLEX_HALF;
        esp_eth_ioctl(eth, ETH_CMD_G_SPEED, &speed);
        esp_eth_ioctl(eth, ETH_CMD_G_DUPLEX_MODE, &duplex);
        mbps = speed == ETH_SPEED_100M ? 100 : 10;
        full_duplex = duplex == ETH_DUPLEX_FULL;
        link = true;
        ESP_LOGI(TAG, "event=\"link_up\" mbps=%d duplex=\"%s\"", mbps, full_duplex ? "full" : "half");
    } else if (id == ETHERNET_EVENT_DISCONNECTED) {
        link = false;
        up = false;
        ESP_LOGW(TAG, "event=\"link_down\"");
    }
}

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id == IP_EVENT_ETH_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(ip, sizeof ip, IPSTR, IP2STR(&e->ip_info.ip));
        up = true;
        ESP_LOGI(TAG, "event=\"address\" ip=\"%s\" gateway=\"" IPSTR "\"", ip, IP2STR(&e->ip_info.gw));
    } else if (id == IP_EVENT_ETH_LOST_IP) {
        up = false;
        ip[0] = 0;
        ESP_LOGW(TAG, "event=\"address_lost\"");
    }
}

esp_err_t net_start(const server_config_t *c)
{
    (void)c;
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = ESP_ETH_PHY_ADDR_AUTO;
    phy_cfg.reset_gpio_num = BOARD_ETH_PHY_RESET_GPIO;
    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();      // the board is wired to the defaults
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_cfg);
    esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_err_t err = esp_eth_driver_install(&cfg, &eth);
    if (err != ESP_OK) { ESP_LOGE(TAG, "event=\"driver\" result=\"%s\"", esp_err_to_name(err)); return err; }

    esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&ncfg);
    esp_netif_set_hostname(netif, NET_HOSTNAME);
    ESP_ERROR_CHECK(esp_netif_attach(netif, esp_eth_new_netif_glue(eth)));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_ip, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, on_ip, NULL));
    ESP_LOGI(TAG, "event=\"start\" hostname=\"%s\"", NET_HOSTNAME);
    return esp_eth_start(eth);
}

void net_tick(uint32_t uptime_ms) { (void)uptime_ms; }    // the event handlers log as things happen

bool net_up(void) { return up; }
const char *net_ip(void) { return ip; }
const char *net_kind(void) { return "Ethernet"; }

void net_eth(net_eth_t *out) { *out = (net_eth_t){ .link = link, .mbps = mbps, .full_duplex = full_duplex }; }
