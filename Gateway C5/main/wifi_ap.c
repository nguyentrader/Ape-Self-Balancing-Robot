#include "wifi_ap.h"
#include "wifi_channel.h"

#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"

#define WIFI_AP_SSID        "Xe Tàu Loại 3"
#define WIFI_AP_PASSWORD    "12345678"

#define WIFI_AP_MAX_CLIENTS 2
#define WIFI_AP_TX_POWER    78

#define WIFI_CHANNEL_2G     1

static const char *TAG = "WIFI_AP";

static esp_netif_t *ap_netif = NULL;

static esp_err_t set_ap_channel(uint8_t channel)
{
    wifi_config_t ap_config = {
        .ap = {
            .ssid_len = sizeof(WIFI_AP_SSID) - 1,
            .channel = channel,
            .password = WIFI_AP_PASSWORD,
            .max_connection = WIFI_AP_MAX_CLIENTS,
            .authmode = WIFI_AUTH_WPA2_PSK,
            .ssid_hidden = 0,
            .beacon_interval = 100
        }
    };

    memcpy(
        ap_config.ap.ssid,
        WIFI_AP_SSID,
        sizeof(WIFI_AP_SSID) - 1
    );

    return esp_wifi_set_config(WIFI_IF_AP, &ap_config);
}

esp_err_t wifi_ap_init(void)
{
    esp_err_t ret;
    uint8_t wifi_channel;

    ret = wifi_channel_config_init();

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Channel config initialization failed: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    wifi_channel = wifi_channel_config_get();

    if (!wifi_channel_is_valid(wifi_channel)) {
        wifi_channel = WIFI_CHANNEL_DEFAULT;

        ret = wifi_channel_config_set(wifi_channel);

        if (ret != ESP_OK) {
            return ret;
        }
    }

    ESP_LOGI(TAG, "Starting 5 GHz AP on channel %u", wifi_channel);

    ap_netif = esp_netif_create_default_wifi_ap();

    if (ap_netif == NULL) {
        ESP_LOGE(TAG, "Cannot create AP network interface");
        return ESP_FAIL;
    }

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();

    ret = esp_wifi_init(&init_config);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "WiFi initialization failed: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    ret = esp_wifi_set_mode(WIFI_MODE_AP);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot set AP mode: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    ret = set_ap_channel(wifi_channel);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot configure AP: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    ret = esp_wifi_start();

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot start WiFi: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    ret = esp_wifi_set_max_tx_power(WIFI_AP_TX_POWER);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot set TX power: %s",
                 esp_err_to_name(ret));
        esp_wifi_stop();
        return ret;
    }

    ret = esp_wifi_set_ps(WIFI_PS_NONE);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot disable WiFi power save: %s",
                 esp_err_to_name(ret));
        esp_wifi_stop();
        return ret;
    }

    esp_netif_ip_info_t ip_info;

    ret = esp_netif_get_ip_info(ap_netif, &ip_info);

    if (ret == ESP_OK) {
        ESP_LOGI(
            TAG,
            "SoftAP ready | SSID: %s | IP: " IPSTR,
            WIFI_AP_SSID,
            IP2STR(&ip_info.ip)
        );
    }

    ESP_LOGI(TAG, "5 GHz SoftAP initialized on channel %u", wifi_channel);

    return ESP_OK;
}

esp_err_t wifi_ap_set_channel(uint8_t channel)
{
    esp_err_t ret;
    esp_err_t rollback_ret;

    uint8_t active_channel;
    uint8_t previous_saved_channel;

    wifi_second_chan_t active_secondary;

    if (!wifi_channel_is_valid(channel)) {
        return ESP_ERR_INVALID_ARG;
    }

    ret = esp_wifi_get_channel(
        &active_channel,
        &active_secondary
    );

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot get active WiFi channel: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    if (!wifi_channel_is_valid(active_channel)) {
        ESP_LOGE(TAG, "Current channel %u does not support 5 GHz switching",
                 active_channel);
        return ESP_ERR_INVALID_STATE;
    }

    previous_saved_channel = wifi_channel_config_get();

    if (active_channel == channel) {
        return wifi_channel_config_set(channel);
    }

    ret = wifi_channel_config_set(channel);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot save new channel: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    ret = esp_wifi_set_channel(
        channel,
        WIFI_SECOND_CHAN_NONE
    );

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot change active channel: %s",
                 esp_err_to_name(ret));

        rollback_ret = wifi_channel_config_set(
            previous_saved_channel
        );

        if (rollback_ret != ESP_OK) {
            ESP_LOGE(TAG, "Cannot restore previous channel: %s",
                     esp_err_to_name(rollback_ret));
        }

        return ret;
    }

    ESP_LOGI(
        TAG,
        "SoftAP channel changed: %u -> %u",
        active_channel,
        channel
    );

    return ESP_OK;
}
