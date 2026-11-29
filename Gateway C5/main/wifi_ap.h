#ifndef WIFI_AP_H
#define WIFI_AP_H

#include <stdint.h>
#include "esp_err.h"

// Initialize the Wi-Fi SoftAP.
esp_err_t wifi_ap_init(void);

// Change the active SoftAP channel without restarting Wi-Fi.
esp_err_t wifi_ap_set_channel(uint8_t channel);

#endif