#pragma once
#include "esp_err.h"
typedef enum {
    ESP_BLUEDROID_STATUS_UNINITIALIZED = 0,
    ESP_BLUEDROID_STATUS_INITIALIZED,
    ESP_BLUEDROID_STATUS_ENABLED,
} esp_bluedroid_status_t;
typedef int esp_bt_status_t;
#define ESP_BT_STATUS_SUCCESS 0
#define ESP_BT_STATUS_FAIL 1
esp_bluedroid_status_t esp_bluedroid_get_status(void);