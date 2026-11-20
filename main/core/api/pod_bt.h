#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    POD_BT_SCAN_NOT_PAUSED = 0,
    POD_BT_SCAN_PAUSED_OFF,
    POD_BT_SCAN_PAUSED_CONNECTING,
    POD_BT_SCAN_PAUSED_STREAMING,
    POD_BT_SCAN_PAUSED_CONTROL,
} pod_bt_scan_pause_t;

typedef struct {
    bool on, active, scanning, discoverable;
    char name[33], mac[18];
    bool connecting, connected, configured, streaming, absolute_volume;
    uint8_t peer_bda[6];
    char peer_name[64];
    esp_err_t last_error;
    pod_bt_scan_pause_t scan_paused;
    uint32_t scan_revision, bond_revision, generation;
    uint32_t sample_rate;
    uint8_t channels;
} pod_bt_status_t;

typedef struct {
    uint8_t bda[6];
    char name[64];
    int8_t rssi;
    bool bonded;
} pod_bt_device_t;

/* Any task, no LVGL requirement. Mutators are nonblocking: ESP_OK means
 * queued; inspect status for asynchronous completion/error. ESP_ERR_NO_MEM
 * means queue full, command was NOT accepted. getters only copy cached data.
 * Scan keeps previous results until completion. Rebuild on revision, not count.
 * For a coherent multi-row read, compare revision before/after count/get calls
 * and retry the UI refresh next tick if it changed. */
bool pod_bt_auto_enable_on_page(void);
esp_err_t pod_bt_set(bool on);
void pod_bt_get_status(pod_bt_status_t *out);
esp_err_t pod_bt_scan_start(void); /* continuous until stop; may pause for audio */
esp_err_t pod_bt_scan_stop(void);
int pod_bt_scan_count(void);
bool pod_bt_scan_get(int idx, pod_bt_device_t *out);
int pod_bt_bond_count(void);
bool pod_bt_bond_get(int idx, pod_bt_device_t *out);
esp_err_t pod_bt_connect(const uint8_t bda[6]);
esp_err_t pod_bt_disconnect(void);
esp_err_t pod_bt_forget(const uint8_t bda[6]);
esp_err_t pod_bt_set_name(const char *name); /* 1..32 UTF-8 bytes */
esp_err_t pod_bt_set_discoverable(bool on);

#ifdef __cplusplus
}
#endif
