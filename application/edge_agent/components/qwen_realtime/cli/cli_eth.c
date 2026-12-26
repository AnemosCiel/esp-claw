// SPDX-License-Identifier: Apache-2.0
#include "cli_internal.h"
#include "esp_eth.h"
#include "esp_log.h"
#include "esp_netif.h"
#include <stdatomic.h>
#include <stdio.h>

// IDF 6.1 S31 RGMII defaults: MDC/MDIO 5/6, TX 8..13, RX 14..19.
// A dedicated APLL supplies TX. Octal PSRAM uses MPLL and I2S0 uses XTAL.
#if !CONFIG_ETH_EMAC_RGMII_TX_CLK_SRC_APLL
#error "S31 RGMII TX must use APLL"
#endif
static _Atomic(esp_eth_handle_t) ethernet;

static bool phy_delay(esp_eth_handle_t eth, uint32_t address, uint32_t mask, uint32_t bits)
{
    uint32_t value = address;
    esp_eth_phy_reg_rw_data_t reg = {.reg_addr = 0x1e, .reg_value_p = &value};
    if (esp_eth_ioctl(eth, ETH_CMD_WRITE_PHY_REG, &reg) != ESP_OK) return false;
    reg.reg_addr = 0x1f;
    if (esp_eth_ioctl(eth, ETH_CMD_READ_PHY_REG, &reg) != ESP_OK) return false;
    value = (value & ~mask) | bits;
    return esp_eth_ioctl(eth, ETH_CMD_WRITE_PHY_REG, &reg) == ESP_OK;
}

void cli_eth_start(void)
{
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t hw = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.reset_gpio_num = 7;
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&hw, &mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_cfg);
    esp_eth_handle_t eth = NULL;
    esp_eth_netif_glue_handle_t glue = NULL;
    esp_netif_t *netif = NULL;
    esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy);
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();
    bool autoneg = true;
    if (!mac || !phy || esp_eth_driver_install(&config, &eth) != ESP_OK) goto failed;
    // The generic 802.3 reset disables YT8531 negotiation. IDF's S31 example
    // restores it and programs ~2 ns RX and TX skew in the extended registers.
    if (esp_eth_ioctl(eth, ETH_CMD_S_AUTONEGO, &autoneg) != ESP_OK ||
        !phy_delay(eth, 0xa001, 0, 1u << 8) || !phy_delay(eth, 0xa003, 0xff, 0xdd)) goto failed;
    netif = esp_netif_new(&cfg);
    glue = esp_eth_new_netif_glue(eth);
    if (!netif || !glue || esp_netif_attach(netif, glue) != ESP_OK) goto failed;
    if (esp_eth_start(eth) != ESP_OK) {
        // IDF marks the driver started before negotiating or starting the link timer.
        esp_eth_stop(eth);
        goto failed;
    }
    atomic_store(&ethernet, eth);
    return;
failed:
    ESP_LOGW("claw_cli", "YT8531 unavailable, continuing over Wi-Fi");
    if (glue) esp_eth_del_netif_glue(glue);
    if (netif) esp_netif_destroy(netif);
    if (eth && esp_eth_driver_uninstall(eth) != ESP_OK) return;
    if (phy) phy->del(phy);
    if (mac) mac->del(mac);
}

static bool ip_ready(const char *key, esp_netif_ip_info_t *ip)
{
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey(key);
    return netif && esp_netif_is_netif_up(netif) &&
           esp_netif_get_ip_info(netif, ip) == ESP_OK && ip->ip.addr;
}

bool cli_has_ip(void)
{
    esp_netif_ip_info_t ip;
    return ip_ready("WIFI_STA_DEF", &ip) || (atomic_load(&ethernet) && ip_ready("ETH_DEF", &ip));
}

cJSON *cli_eth_info(void)
{
    esp_eth_handle_t eth = atomic_load(&ethernet);
    esp_netif_ip_info_t info = {0};
    bool ready = eth && ip_ready("ETH_DEF", &info);
    char ip[16] = "";
    if (ready) snprintf(ip, sizeof(ip), IPSTR, IP2STR(&info.ip));
    cJSON *out = cJSON_CreateObject();
    cJSON_AddBoolToObject(out, "available", eth != NULL);
    cJSON_AddBoolToObject(out, "connected", ready);
    cJSON_AddStringToObject(out, "ip", ip);
    eth_speed_t speed;
    if (ready && esp_eth_ioctl(eth, ETH_CMD_G_SPEED, &speed) == ESP_OK)
        cJSON_AddNumberToObject(out, "mbps", speed == ETH_SPEED_1000M ? 1000 : speed == ETH_SPEED_100M ? 100 : 10);
    return out;
}
