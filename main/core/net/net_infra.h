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

typedef struct {
    bool wifi_on, wifi_active, wifi_connected, wifi_scanning;
    char ssid[33];
    char ip[16];
    int8_t rssi;
} net_status_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secure;
} net_wifi_ap_t;

/* Prepare NVS, the default event loop and the WiFi control task.
 * Does not enable WiFi; call restore_saved after the first UI frame. */
void net_infra_init(void);
void net_infra_restore_saved(void);
void net_infra_get_status(net_status_t *out);

/* Mutators enqueue without waiting. All configuration writes run on net_ctrl. */
void net_infra_wifi_set(bool on);
void net_infra_wifi_configure(const char *ssid, const char *password);
void net_infra_wifi_scan_start(void);
void net_infra_wifi_scan_stop(void);
int net_infra_wifi_scan_count(void);
bool net_infra_wifi_scan_get(int idx, net_wifi_ap_t *out);

/* Task context only, never net_ctrl/the WiFi event callback/the LVGL lock.
 * Does not change the persisted radio_wifi intent. On failure the radio stays
 * up and the caller must not power down or unmount as if teardown succeeded.
 * A timeout does not cancel teardown; call again to obtain/retry completion. */
esp_err_t net_infra_shutdown(uint32_t timeout_ms);
/* 非阻塞发起拆除，随后可与其他停机步骤并行，最后调用 wait。 */
esp_err_t net_infra_shutdown_begin(void);
esp_err_t net_infra_shutdown_wait(uint32_t timeout_ms);
/* 取消未完成的关机WiFi停机请求，恢复正常事件循环 */
void net_infra_shutdown_abort(void);

#ifdef __cplusplus
}
#endif
