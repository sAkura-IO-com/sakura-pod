#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifndef NET_AUTO_ENABLE_ON_PAGE
#define NET_AUTO_ENABLE_ON_PAGE 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NET_BT_SCAN_RUNNING = 0, /* also used when scan was not requested */
    NET_BT_SCAN_PAUSED_OFF,
    NET_BT_SCAN_PAUSED_CONNECTING,
    NET_BT_SCAN_PAUSED_STREAMING,
    NET_BT_SCAN_PAUSED_CONTROL,
} net_bt_scan_pause_t;

typedef struct {
    bool wifi_on, wifi_active, wifi_connected, wifi_scanning;
    char ssid[33];
    char ip[16];
    int8_t rssi;
    bool bt_on, bt_active, bt_scanning, bt_discoverable;
    char bt_name[33];
    char bt_mac[18];
    bool bt_connecting, bt_connected, bt_configured, bt_streaming;
    bool bt_absolute_volume;
    uint8_t bt_peer_bda[6];
    char bt_peer_name[64];
    esp_err_t bt_last_error;
    net_bt_scan_pause_t bt_scan_paused;
    uint32_t bt_scan_revision, bt_bond_revision, bt_generation;
    uint32_t bt_sample_rate;
    uint8_t bt_channels;
} net_status_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secure;
} net_wifi_ap_t;

typedef struct {
    uint8_t bda[6];
    char name[64];
    int8_t rssi;
    bool bonded;
} net_bt_device_t;

/* Prepare infrastructure, including pre-init-safe audio sink registration.
 * Does not enable a radio. restore_saved must still be called AFTER first UI frame. */
void net_infra_init(void);
void net_infra_restore_saved(void);
void net_infra_get_status(net_status_t *out);
void net_infra_wifi_set(bool on);
void net_infra_wifi_configure(const char *ssid, const char *password);
void net_infra_wifi_scan_start(void);
void net_infra_wifi_scan_stop(void);
int net_infra_wifi_scan_count(void);
bool net_infra_wifi_scan_get(int idx, net_wifi_ap_t *out);

/* BT mutators enqueue without waiting. ESP_OK means accepted, not completed;
 * completion/error is in get_status. All NVS writes run on internal net_ctrl. */
esp_err_t net_infra_bt_set(bool on);
esp_err_t net_infra_bt_set_name(const char *name);
esp_err_t net_infra_bt_set_discoverable(bool on);
esp_err_t net_infra_bt_scan_start(void);
esp_err_t net_infra_bt_scan_stop(void);
int net_infra_bt_scan_count(void);
bool net_infra_bt_scan_get(int idx, net_bt_device_t *out);
int net_infra_bt_bond_count(void);
bool net_infra_bt_bond_get(int idx, net_bt_device_t *out);
esp_err_t net_infra_bt_connect(const uint8_t bda[6]);
esp_err_t net_infra_bt_disconnect(void);
esp_err_t net_infra_bt_forget(const uint8_t bda[6]);

/* Task context only, never net_ctrl/BT callback/LVGL lock. Does not change
 * radio_wifi/radio_bt persisted intent. On failure remain muted and retain
 * callback resources; caller must not power down/unmount as if successful.
 * A timeout does not cancel teardown; call again to obtain/retry completion. */
esp_err_t net_infra_shutdown(uint32_t timeout_ms);
/* 非阻塞发起拆除，随后可与其他停机步骤并行，最后调用 wait。 */
esp_err_t net_infra_shutdown_begin(void);
esp_err_t net_infra_shutdown_wait(uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
