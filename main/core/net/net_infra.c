/* One internal-stack task owns controller, Bluedroid, GAP, profiles and all
 * configuration writes. Callbacks publish bounded messages/snapshots only. */
#include "core/net/net_infra.h"
#include "core/net/bt_audio_profile.h"
#include "core/hardware/rtc.h"
#include "core/storage/config_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

#define NET_SCAN_MAX 16
#define CTRL_STACK_BYTES (10 * 1024)
#define CFG_WIFI_ON "radio_wifi"
#define CFG_BT_ON "radio_bt"
#define CFG_LAST "bt_last"
#define CFG_LAST_NAME "bt_last_name"
#define BT_NAME_DEFAULT "SakuraPod"
#define SHUTDOWN_DONE BIT0
static const char *TAG = "net_infra";

typedef enum {
    CMD_WIFI_SET, CMD_BT_SET, CMD_RESTORE, CMD_WIFI_CONFIG,
    CMD_WIFI_SCAN, CMD_BT_SCAN, CMD_BT_NAME, CMD_BT_DISCOVERABLE,
    CMD_CONNECT, CMD_DISCONNECT, CMD_FORGET,
} command_t;
typedef struct {
    command_t cmd;
    bool on;
    uint8_t bda[6];
    char text[33], password[65];
} command_msg_t;
typedef enum { GAP_AUTH, GAP_PIN, GAP_CONFIRM, GAP_REMOVE, WIFI_START, WIFI_DOWN, WIFI_IP, WIFI_SCAN_DONE } event_t;
typedef struct {
    event_t type;
    uint8_t bda[6];
    bool flag;
    int status;
    char text[64];
} net_event_t;

static QueueHandle_t commands, events;
static TaskHandle_t ctrl_task;
static StaticTask_t ctrl_tcb;
static StackType_t ctrl_stack[CTRL_STACK_BYTES / sizeof(StackType_t)];
static StaticQueue_t commands_tcb, events_tcb;
static uint8_t commands_storage[24 * sizeof(command_msg_t)];
static uint8_t events_storage[32 * sizeof(net_event_t)];
static StaticEventGroup_t shutdown_tcb;
static EventGroupHandle_t shutdown_event;
static StaticSemaphore_t shutdown_lock_tcb;
static SemaphoreHandle_t shutdown_lock;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
/* Only ctrl writes state; cached is the coherent cross-task copy. */
static net_status_t state, cached;
typedef struct {
    net_bt_device_t scan[NET_SCAN_MAX];
    net_bt_device_t working[NET_SCAN_MAX];
    net_bt_device_t bonds[NET_SCAN_MAX];
} net_bt_scan_store_t;
static net_wifi_ap_t (*wifi_aps_storage)[NET_SCAN_MAX];
static net_bt_scan_store_t *s_bt_scan_store;
#define wifi_aps (*wifi_aps_storage)
#define scan (s_bt_scan_store->scan)
#define working (s_bt_scan_store->working)
#define bonds (s_bt_scan_store->bonds)
static int wifi_count;
static int scan_count, work_count, bond_count;
static bool inquiry, inquiry_done, inquiry_accept, event_overflow;
static bool shutdown_requested, shutdown_attempted;
static esp_err_t shutdown_result;
enum { FAIL_PROFILE = 1, FAIL_FORGET = 2, FAIL_INQUIRY = 4, FAIL_RADIO = 8, FAIL_OPEN = 16 };
static unsigned cleanup_failed;
static bool initialized, stack_present, ble_released;
static bool close_waiting, retry_cleanup, profile_closed = true;
static uint32_t close_revision;
static int64_t close_deadline, open_retry_at;
static esp_err_t close_error;
static unsigned open_failures;
static bool reconnect_suppressed, recent_valid, page_scan, scan_mode_dirty;
static uint8_t recent_peer[6];
static net_event_t remove_completion;
static bool remove_done;
static bool scan_wanted, inquiry_cancelled, wifi_scan_wanted;
static int64_t inquiry_deadline;
static bool auto_pending, target_pending, recycle, forget_pending;
static unsigned auto_attempts;
static uint8_t target[6], forgotten[6];
static uint32_t saved_generation;
static int64_t forget_deadline;
static bool forget_issued;
static bool ntp_started;
static esp_netif_t *sta_netif;
static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static bool same(const uint8_t *a, const uint8_t *b) { return memcmp(a, b, 6) == 0; }

static void publish(void)
{
    portENTER_CRITICAL(&mux);
    cached = state;
    portEXIT_CRITICAL(&mux);
}

static void post_event(const net_event_t *e)
{
    if (events && xQueueSend(events, e, 0) == pdTRUE) return;
    portENTER_CRITICAL(&mux);
    event_overflow = true;
    portEXIT_CRITICAL(&mux);
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    net_event_t e = {0};
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *p = data;
        e.type = WIFI_IP;
        snprintf(e.text, sizeof(e.text), IPSTR, IP2STR(&p->ip_info.ip));
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) e.type = WIFI_START;
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) e.type = WIFI_DOWN;
    else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) e.type = WIFI_SCAN_DONE;
    else return;
    post_event(&e);
}

static void parse_eir(const uint8_t *eir, int len, char *name, size_t capacity)
{
    for (int pos = 0; eir && pos + 1 < len;) {
        int n = eir[pos];
        if (!n || pos + n >= len) break;
        if (eir[pos+1] == ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME || eir[pos+1] == ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME) {
            size_t count = (size_t)(n - 1);
            if (count >= capacity) count = capacity - 1;
            memcpy(name, eir + pos + 2, count);
            name[count] = 0;
            return;
        }
        pos += n + 1;
    }
}

static void gap_callback(esp_bt_gap_cb_event_t id, esp_bt_gap_cb_param_t *p)
{
    if (id == ESP_BT_GAP_DISC_RES_EVT) {
        net_bt_device_t d = {.rssi = -128};
        memcpy(d.bda, p->disc_res.bda, 6);
        for (int i = 0; i < p->disc_res.num_prop; ++i) {
            esp_bt_gap_dev_prop_t *prop = &p->disc_res.prop[i];
            if (!prop->val || prop->len <= 0) continue;
            if (prop->type == ESP_BT_GAP_DEV_PROP_BDNAME) {
                size_t n = prop->len;
                if (n >= sizeof(d.name)) n = sizeof(d.name) - 1;
                memcpy(d.name, prop->val, n);
                d.name[n] = 0;
            } else if (prop->type == ESP_BT_GAP_DEV_PROP_RSSI) d.rssi = *(int8_t *)prop->val;
            else if (prop->type == ESP_BT_GAP_DEV_PROP_EIR) parse_eir(prop->val, prop->len, d.name, sizeof(d.name));
        }
        portENTER_CRITICAL(&mux);
        if (inquiry_accept) {
            int i;
            for (i = 0; i < work_count && !same(working[i].bda, d.bda); ++i) {}
            if (i < NET_SCAN_MAX) {
                if (i == work_count) ++work_count;
                if (!d.name[0] && working[i].name[0]) memcpy(d.name, working[i].name, sizeof(d.name));
                working[i] = d;
            }
        }
        portEXIT_CRITICAL(&mux);
        return;
    }
    if (id == ESP_BT_GAP_DISC_STATE_CHANGED_EVT) {
        if (p->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
            portENTER_CRITICAL(&mux);
            inquiry = false;
            inquiry_accept = false;
            inquiry_done = true;
            portEXIT_CRITICAL(&mux);
        }
        return;
    }
    net_event_t e = {0};
    switch (id) {
    case ESP_BT_GAP_AUTH_CMPL_EVT:
        e.type = GAP_AUTH;
        e.status = p->auth_cmpl.stat;
        memcpy(e.bda, p->auth_cmpl.bda, 6);
        snprintf(e.text, sizeof(e.text), "%.63s", (char *)p->auth_cmpl.device_name);
        break;
    case ESP_BT_GAP_CFM_REQ_EVT:
        e.type = GAP_CONFIRM;
        memcpy(e.bda, p->cfm_req.bda, 6);
        break;
    case ESP_BT_GAP_PIN_REQ_EVT:
        e.type = GAP_PIN;
        e.flag = p->pin_req.min_16_digit;
        memcpy(e.bda, p->pin_req.bda, 6);
        break;
    case ESP_BT_GAP_REMOVE_BOND_DEV_COMPLETE_EVT:
        e.type = GAP_REMOVE;
        e.status = p->remove_bond_dev_cmpl.status;
        memcpy(e.bda, p->remove_bond_dev_cmpl.bda, 6);
        portENTER_CRITICAL(&mux);
        remove_completion = e;
        remove_done = true;
        portEXIT_CRITICAL(&mux);
        return;
    default: return;
    }
    post_event(&e);
}

static void lookup_name(const uint8_t bda[6], char *out, size_t len)
{
    char name[64] = "";
    portENTER_CRITICAL(&mux);
    for (int i = 0; i < scan_count; ++i) if (same(scan[i].bda, bda)) {
        memcpy(name, scan[i].name, sizeof(name)); break;
    }
    if (!name[0]) for (int i = 0; i < bond_count; ++i) if (same(bonds[i].bda, bda)) {
        memcpy(name, bonds[i].name, sizeof(name)); break;
    }
    portEXIT_CRITICAL(&mux);
    if (!name[0]) snprintf(name, sizeof(name), "%02X:%02X:%02X:%02X:%02X:%02X",
                           bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
    snprintf(out, len, "%s", name);
}

static void refresh_bonds(void)
{
    esp_bd_addr_t list[NET_SCAN_MAX];
    int n = NET_SCAN_MAX;
    net_bt_device_t result[NET_SCAN_MAX] = {0};
    if (esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK) return;
    if (n > NET_SCAN_MAX) n = NET_SCAN_MAX;
    uint8_t last[6];
    size_t len = sizeof(last);
    bool have_last = config_store_get_blob(CFG_LAST, last, &len) && len == sizeof(last);
    recent_valid = false;
    for (int i = 0; i < n; ++i) {
        memcpy(result[i].bda, list[i], 6);
        result[i].bonded = true;
        result[i].rssi = -128;
        lookup_name(list[i], result[i].name, sizeof(result[i].name));
        if (have_last && same(last, list[i])) {
            recent_valid = true;
            memcpy(recent_peer, last, 6);
            char saved_name[64];
            if (config_store_get_str(CFG_LAST_NAME, saved_name, sizeof(saved_name), "") && saved_name[0])
                snprintf(result[i].name, sizeof(result[i].name), "%s", saved_name);
        }
    }
    portENTER_CRITICAL(&mux);
    memcpy(bonds, result, sizeof(bonds));
    bond_count = n;
    for (int i = 0; i < scan_count; ++i) {
        scan[i].bonded = false;
        for (int j = 0; j < n; ++j) if (same(scan[i].bda, bonds[j].bda)) scan[i].bonded = true;
    }
    cached.bt_bond_revision = ++state.bt_bond_revision;
    cached.bt_scan_revision = ++state.bt_scan_revision;
    portEXIT_CRITICAL(&mux);
}

static bool bonded(const uint8_t bda[6])
{
    for (int i = 0; i < bond_count; ++i) if (same(bonds[i].bda, bda)) return true;
    return false; /* ctrl-only; callback never changes bonds */
}

static void resolve_auto(bool available)
{
    auto_pending = false;
    audio_service_boot_resolved(available);
}

static void cancel_auto(void)
{
    if (auto_pending) {
        if (stack_present) recycle = true; /* cancel an attempt already in flight */
        resolve_auto(false);
    }
    auto_pending = false;
    target_pending = false;
}

static void prepare_auto(void)
{
    uint8_t bda[6];
    size_t n = sizeof(bda);
    if (!config_store_get_blob(CFG_LAST, bda, &n) || n != sizeof(bda) || !bonded(bda)) {
        resolve_auto(false);
        return;
    }
    memcpy(target, bda, 6);
    target_pending = auto_pending = true;
    auto_attempts = 0;
}

static void ntp_task(void *arg)
{
    (void)arg;
    setenv("TZ", "CST-8", 1);
    tzset();
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
    if (esp_netif_sntp_init(&cfg) == ESP_OK) {
        if (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(15000)) == ESP_OK) {
            time_t now = time(NULL);
            struct tm local;
            localtime_r(&now, &local);
            rtc_time_t rt;
            rtc_time_from_tm(&local, &rt);
            rtc_set_time(&rt);
        }
        esp_netif_sntp_deinit();
    }
    vTaskDelete(NULL);
}

static esp_err_t wifi_up(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;
    sta_netif = esp_netif_create_default_wifi_sta();
    if (!sta_netif) { esp_wifi_deinit(); return ESP_ERR_NO_MEM; }
    char pass[65];
    config_store_get_str("wifi_ssid", state.ssid, sizeof(state.ssid), "Xiaomi_0333");
    config_store_get_str("wifi_pass", pass, sizeof(pass), "13662888988");
    wifi_config_t wc = {0};
    snprintf((char *)wc.sta.ssid, sizeof(wc.sta.ssid), "%.31s", state.ssid);
    snprintf((char *)wc.sta.password, sizeof(wc.sta.password), "%.63s", pass);
    wc.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wc.sta.pmf_cfg.capable = true;
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err != ESP_OK) {
        esp_netif_destroy_default_wifi(sta_netif);
        sta_netif = NULL;
        esp_wifi_deinit();
    } else state.wifi_active = true;
    memset(pass, 0, sizeof(pass));
    return err;
}

static esp_err_t wifi_down(void)
{
    if (!state.wifi_active) return ESP_OK;
    esp_err_t err = esp_wifi_stop();
    if (err != ESP_OK) return err;
    if (sta_netif) { esp_netif_destroy_default_wifi(sta_netif); sta_netif = NULL; }
    err = esp_wifi_deinit();
    if (err != ESP_OK) return err;
    state.wifi_active = state.wifi_connected = state.wifi_scanning = false;
    state.ip[0] = 0;
    state.rssi = 0;
    return ESP_OK;
}

static esp_err_t host_down(void)
{
    audio_service_radio_ready();
    esp_err_t err;
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED) {
        err = esp_bluedroid_disable(); if (err != ESP_OK) return err;
    }
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED) {
        err = esp_bluedroid_deinit(); if (err != ESP_OK) return err;
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
        err = esp_bt_controller_disable(); if (err != ESP_OK) return err;
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
        err = esp_bt_controller_deinit(); if (err != ESP_OK) return err;
    }
    stack_present = state.bt_active = false;
    return ESP_OK;
}

static esp_err_t close_profile(void)
{
    uint32_t rev = bt_audio_profile_revision();
    if (close_waiting && rev == close_revision && !retry_cleanup) {
        if (now_ms() >= close_deadline) {
            cleanup_failed |= FAIL_PROFILE;
            state.bt_last_error = close_error == ESP_OK ? ESP_ERR_TIMEOUT : close_error;
        }
        return ESP_ERR_TIMEOUT;
    }
    if (!close_waiting) close_deadline = now_ms() + 5000;
    close_waiting = true;
    retry_cleanup = false;
    close_revision = rev;
    esp_err_t err = bt_audio_profile_needs_host_reset() ? ESP_ERR_INVALID_STATE : bt_audio_profile_close(0);
    if (bt_audio_profile_needs_host_reset()) {
        err = host_down();
        if (err == ESP_OK) err = bt_audio_profile_host_stopped();
    }
    close_error = err;
    if (err == ESP_OK) {
        close_waiting = false;
        profile_closed = true;
        cleanup_failed &= ~FAIL_PROFILE;
    } else if (err != ESP_ERR_TIMEOUT || now_ms() >= close_deadline) {
        cleanup_failed |= FAIL_PROFILE;
        state.bt_last_error = err;
    }
    return err;
}

static esp_err_t bt_up(void)
{
    if (!ble_released) {
        esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
        ble_released = true;
    }
    esp_err_t err = audio_service_prepare_radio(1200);
    if (err != ESP_OK) return err;
    ESP_LOGI(TAG, "bt_up: controller init after audio barrier");
    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    err = esp_bt_controller_init(&cfg);
    if (err != ESP_OK) return err;
    stack_present = true;
    err = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
    if (err != ESP_OK) goto fail;
    esp_bluedroid_config_t bd = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    err = esp_bluedroid_init_with_cfg(&bd);
    if (err != ESP_OK) goto fail;
    err = esp_bluedroid_enable();
    if (err != ESP_OK) goto fail;
    err = esp_bt_gap_register_callback(gap_callback);
    if (err != ESP_OK) goto fail;
    esp_bt_io_cap_t io = ESP_BT_IO_CAP_NONE;
    esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &io, sizeof(io));
    esp_bt_pin_code_t pin = {0};
    esp_bt_gap_set_pin(ESP_BT_PIN_TYPE_VARIABLE, 0, pin);
    esp_bt_gap_set_device_name(state.bt_name);
    page_scan = false;
    scan_mode_dirty = true;
    esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
    const uint8_t *mac = esp_bt_dev_get_address();
    if (mac) snprintf(state.bt_mac, sizeof(state.bt_mac), "%02X:%02X:%02X:%02X:%02X:%02X",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    state.bt_active = true;
    profile_closed = false;
    err = bt_audio_profile_open(4000);
    if (err != ESP_OK) {
        ++open_failures;
        open_retry_at = now_ms() + 1000;
        cleanup_failed |= FAIL_OPEN;
        recycle = true;
        return err;
    }
    open_failures = 0;
    cleanup_failed &= ~FAIL_OPEN;
    state.bt_last_error = ESP_OK;
    refresh_bonds();
    if (!target_pending && !reconnect_suppressed) prepare_auto();
    if (!target_pending) audio_service_radio_ready();
    return ESP_OK;
fail:
    if (host_down() != ESP_OK) cleanup_failed |= FAIL_RADIO;
    return err;
}

static bool inquiry_busy(void)
{
    portENTER_CRITICAL(&mux);
    bool busy = inquiry;
    portEXIT_CRITICAL(&mux);
    return busy;
}

static void cancel_inquiry(void)
{
    if (inquiry_busy() && !inquiry_cancelled) {
        esp_err_t err = esp_bt_gap_cancel_discovery();
        inquiry_cancelled = true;
        inquiry_deadline = now_ms() + 3000;
        if (err != ESP_OK) { state.bt_last_error = err; cleanup_failed |= FAIL_INQUIRY; }
    }
}

static void report_bt_offline(void)
{
    state.bt_connecting = state.bt_connected = state.bt_configured = state.bt_streaming = false;
    state.bt_absolute_volume = false;
}

static esp_err_t bt_down(void)
{
    report_bt_offline();
    cancel_auto();
    scan_wanted = false;
    bt_audio_profile_allow_incoming(NULL);
    bt_audio_profile_interrupt();
    if (!stack_present) return ESP_OK;
    cancel_inquiry();
    esp_err_t err = profile_closed ? ESP_OK : close_profile();
    if (err != ESP_OK) return err;
    if (forget_issued) return ESP_ERR_TIMEOUT;
    if ((cleanup_failed & FAIL_RADIO) && !retry_cleanup) return ESP_FAIL;
    retry_cleanup = false;
    err = host_down();
    if (err != ESP_OK) { cleanup_failed |= FAIL_RADIO; return err; }
    portENTER_CRITICAL(&mux);
    inquiry = inquiry_accept = inquiry_done = false;
    bond_count = 0;
    cached.bt_bond_revision = ++state.bt_bond_revision;
    portEXIT_CRITICAL(&mux);
    state.bt_scanning = false;
    state.bt_connecting = state.bt_connected = state.bt_configured = state.bt_streaming = false;
    state.bt_absolute_volume = false;
    recycle = false;
    if (forget_pending) { forget_pending = false; state.bt_last_error = ESP_ERR_INVALID_STATE; }
    cleanup_failed &= ~(FAIL_PROFILE | FAIL_INQUIRY | FAIL_RADIO | FAIL_OPEN);
    return ESP_OK;
}

static void set_radio(bool bluetooth, bool on, bool persist)
{
    if (bluetooth) {
        reconnect_suppressed = !on;
        if (!on) bt_audio_profile_allow_incoming(NULL);
        state.bt_on = on;
        if (persist) config_store_set_bool(CFG_BT_ON, on);
        if (on) {
            state.wifi_on = false;
            if (persist) config_store_set_bool(CFG_WIFI_ON, false);
        } else cancel_auto();
    } else {
        state.wifi_on = on;
        if (persist) config_store_set_bool(CFG_WIFI_ON, on);
        if (on) {
            reconnect_suppressed = true;
            bt_audio_profile_allow_incoming(NULL);
            state.bt_on = false;
            if (persist) config_store_set_bool(CFG_BT_ON, false);
            cancel_auto();
        }
    }
    retry_cleanup = true;
    open_failures = 0;
    cleanup_failed &= ~FAIL_RADIO;
    if (bluetooth && on && state.bt_active && !target_pending && !state.bt_connected) prepare_auto();
}

static void handle_command(const command_msg_t *m)
{
    switch (m->cmd) {
    case CMD_RESTORE:
        if (config_store_get_bool(CFG_WIFI_ON, false)) {
            set_radio(false, true, false);
            resolve_auto(false);
        } else if (config_store_get_bool(CFG_BT_ON, false)) set_radio(true, true, false);
        else resolve_auto(false);
        break;
    case CMD_WIFI_SET: set_radio(false, m->on, true); break;
    case CMD_BT_SET: set_radio(true, m->on, true); break;
    case CMD_WIFI_CONFIG:
        config_store_set_str("wifi_ssid", m->text);
        config_store_set_str("wifi_pass", m->password);
        set_radio(false, true, true);
        if (wifi_down() != ESP_OK) cleanup_failed |= FAIL_RADIO;
        break;
    case CMD_WIFI_SCAN:
        wifi_scan_wanted = m->on;
        if (!m->on && state.wifi_active && state.wifi_scanning) esp_wifi_scan_stop();
        break;
    case CMD_BT_SCAN: scan_wanted = m->on; break;
    case CMD_BT_NAME:
        snprintf(state.bt_name, sizeof(state.bt_name), "%s", m->text);
        config_store_set_str("bt_name", state.bt_name);
        if (state.bt_active) state.bt_last_error = esp_bt_gap_set_device_name(state.bt_name);
        break;
    case CMD_BT_DISCOVERABLE:
        state.bt_discoverable = m->on;
        config_store_set_bool("bt_disc", m->on);
        scan_mode_dirty = true;
        break;
    case CMD_CONNECT:
        cancel_auto();
        if (!state.bt_on) { state.bt_last_error = ESP_ERR_INVALID_STATE; break; }
        reconnect_suppressed = false;
        bt_audio_profile_allow_incoming(NULL);
        retry_cleanup = true;
        open_failures = 0;
        if (state.bt_connected && same(state.bt_peer_bda, m->bda)) break;
        memcpy(target, m->bda, 6);
        target_pending = true;
        recycle = !profile_closed;
        break;
    case CMD_DISCONNECT:
        reconnect_suppressed = true;
        bt_audio_profile_allow_incoming(NULL);
        cancel_auto();
        recycle = !profile_closed;
        retry_cleanup = true;
        break;
    case CMD_FORGET:
        reconnect_suppressed = true;
        bt_audio_profile_allow_incoming(NULL);
        cancel_auto();
        if (!state.bt_active || forget_pending) { state.bt_last_error = ESP_ERR_INVALID_STATE; break; }
        memcpy(forgotten, m->bda, 6);
        forget_pending = true;
        forget_issued = false;
        recycle = !profile_closed; /* Also fence a CT-first incoming claim not yet published. */
        retry_cleanup = true;
        break;
    }
}

static void handle_event(net_event_t *e)
{
    switch (e->type) {
    case WIFI_START:
        if (state.wifi_on && state.wifi_active) esp_wifi_connect();
        break;
    case WIFI_DOWN:
        state.wifi_connected = false;
        state.ip[0] = 0;
        state.rssi = 0;
        if (state.wifi_on && state.wifi_active && !shutdown_requested) esp_wifi_connect();
        break;
    case WIFI_IP:
        if (!state.wifi_active || shutdown_requested) break;
        state.wifi_connected = true;
        snprintf(state.ip, sizeof(state.ip), "%.15s", e->text);
        if (!ntp_started) {
            ntp_started = xTaskCreate(ntp_task, "ntp_sync", 8192, NULL, 3, NULL) == pdPASS;
        }
        break;
    case WIFI_SCAN_DONE: {
        if (!state.wifi_active) break;
        wifi_ap_record_t records[NET_SCAN_MAX];
        uint16_t n = NET_SCAN_MAX;
        if (esp_wifi_scan_get_ap_records(&n, records) == ESP_OK) {
            net_wifi_ap_t list[NET_SCAN_MAX] = {0};
            for (int i = 0; i < n; ++i) {
                snprintf(list[i].ssid, sizeof(list[i].ssid), "%s", (char *)records[i].ssid);
                list[i].rssi = records[i].rssi;
                list[i].secure = records[i].authmode != WIFI_AUTH_OPEN;
            }
            portENTER_CRITICAL(&mux);
            memcpy(wifi_aps, list, sizeof(list));
            wifi_count = n;
            portEXIT_CRITICAL(&mux);
        }
        esp_wifi_clear_ap_list();
        state.wifi_scanning = false;
        break;
    }
    case GAP_AUTH:
        if (!state.bt_active) break;
        if (e->status != ESP_BT_STATUS_SUCCESS) { state.bt_last_error = ESP_FAIL; break; }
        refresh_bonds();
        portENTER_CRITICAL(&mux);
        for (int i = 0; i < bond_count; ++i) if (same(bonds[i].bda, e->bda) && e->text[0])
            memcpy(bonds[i].name, e->text, sizeof(bonds[i].name));
        cached.bt_bond_revision = ++state.bt_bond_revision;
        portEXIT_CRITICAL(&mux);
        break;
    case GAP_CONFIRM:
        if (state.bt_active) esp_bt_gap_ssp_confirm_reply(e->bda,
            !shutdown_requested && same(state.bt_peer_bda, e->bda));
        break;
    case GAP_PIN: {
        esp_bt_pin_code_t pin;
        memset(pin, '0', sizeof(pin));
        if (state.bt_active) esp_bt_gap_pin_reply(e->bda,
            !shutdown_requested && same(state.bt_peer_bda, e->bda), e->flag ? 16 : 4, pin);
        break;
    }
    case GAP_REMOVE:
        if (!forget_issued || !same(forgotten, e->bda)) break;
        forget_issued = forget_pending = false;
        cleanup_failed &= ~FAIL_FORGET;
        if (e->status != ESP_BT_STATUS_SUCCESS) state.bt_last_error = ESP_FAIL;
        else if (!cleanup_failed) state.bt_last_error = ESP_OK;
        if (e->status == ESP_BT_STATUS_SUCCESS) {
            uint8_t last[6]; size_t n = sizeof(last);
            if (config_store_get_blob(CFG_LAST, last, &n) && n == sizeof(last) && same(last, e->bda)) {
                config_store_erase(CFG_LAST);
                config_store_erase(CFG_LAST_NAME);
            }
        }
        refresh_bonds();
        break;
    }
}

static void scan_tick(const bt_audio_profile_status_t *p)
{
    portENTER_CRITICAL(&mux);
    if (inquiry_done) {
        memcpy(scan, working, sizeof(scan));
        scan_count = work_count;
        for (int i = 0; i < scan_count; ++i)
            for (int j = 0; j < bond_count; ++j)
                if (same(scan[i].bda, bonds[j].bda)) scan[i].bonded = true;
        inquiry_done = false;
        cached.bt_scan_revision = ++state.bt_scan_revision;
    }
    bool busy = inquiry;
    portEXIT_CRITICAL(&mux);
    if (!busy) {
        inquiry_cancelled = false;
        cleanup_failed &= ~FAIL_INQUIRY;
    }
    net_bt_scan_pause_t reason = !state.bt_active ? NET_BT_SCAN_PAUSED_OFF :
        recycle || forget_pending || cleanup_failed || p->fault || !p->ready ? NET_BT_SCAN_PAUSED_CONTROL :
        target_pending || p->connecting || p->disconnecting || (p->connected && !p->configured) ? NET_BT_SCAN_PAUSED_CONNECTING :
        p->streaming || p->stream_requested ? NET_BT_SCAN_PAUSED_STREAMING : NET_BT_SCAN_RUNNING;
    state.bt_scan_paused = scan_wanted ? reason : NET_BT_SCAN_RUNNING;
    if (busy && (!scan_wanted || reason != NET_BT_SCAN_RUNNING)) cancel_inquiry();
    if (busy && inquiry_cancelled && now_ms() >= inquiry_deadline) {
        state.bt_last_error = ESP_ERR_TIMEOUT;
        cleanup_failed |= FAIL_INQUIRY; /* STOPPED, not elapsed time, releases the inquiry. */
    }
    if (!busy && scan_wanted && reason == NET_BT_SCAN_RUNNING) {
        portENTER_CRITICAL(&mux);
        memset(working, 0, sizeof(working));
        work_count = 0;
        inquiry_accept = inquiry = true;
        portEXIT_CRITICAL(&mux);
        esp_err_t err = esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 4, 0);
        if (err != ESP_OK) {
            portENTER_CRITICAL(&mux);
            inquiry_accept = inquiry = false;
            portEXIT_CRITICAL(&mux);
            state.bt_last_error = err;
            scan_wanted = false;
        }
    }
    state.bt_scanning = inquiry_busy();
    bt_audio_profile_set_inquiry_busy(state.bt_scanning);
}

static void incoming_tick(const bt_audio_profile_status_t *p)
{
    bool allow = state.bt_on && !state.wifi_on && !shutdown_requested && !reconnect_suppressed &&
        recent_valid && bonded(recent_peer) && p->ready && !p->fault && !p->connected &&
        !p->connecting && !p->disconnecting && !target_pending && !recycle && !forget_pending && !cleanup_failed;
    bt_audio_profile_allow_incoming(allow ? recent_peer : NULL);
    if (page_scan != allow || scan_mode_dirty) {
        page_scan = allow;
        scan_mode_dirty = false;
        esp_err_t err = esp_bt_gap_set_scan_mode(allow ? ESP_BT_CONNECTABLE : ESP_BT_NON_CONNECTABLE,
            state.bt_discoverable ? ESP_BT_GENERAL_DISCOVERABLE : ESP_BT_NON_DISCOVERABLE);
        if (err != ESP_OK) {
            bt_audio_profile_allow_incoming(NULL);
            state.bt_last_error = err;
        }
    }
}

static void profile_tick(void)
{
    bt_audio_profile_status_t p;
    bt_audio_profile_status(&p);
    scan_tick(&p); /* close inquiry before CHECK_SRC_RDY/START */
    bt_audio_profile_poll();
    bt_audio_profile_status(&p);
    state.bt_connecting = p.connecting || target_pending;
    state.bt_connected = p.connected && !p.disconnecting && !p.fault;
    state.bt_configured = p.configured && state.bt_connected;
    state.bt_streaming = p.streaming && state.bt_configured;
    state.bt_absolute_volume = p.absolute_volume;
    state.bt_generation = p.generation;
    state.bt_sample_rate = p.sample_rate;
    state.bt_channels = p.channels;
    memcpy(state.bt_peer_bda, target_pending ? target : p.peer_bda, 6);
    lookup_name(state.bt_peer_bda, state.bt_peer_name, sizeof(state.bt_peer_name));
    if (p.last_error != ESP_OK) state.bt_last_error = p.last_error;
    if (p.configured && !p.fault && !p.disconnecting && saved_generation != p.generation) {
        saved_generation = p.generation;
        state.bt_last_error = ESP_OK;
        config_store_set_blob(CFG_LAST, p.peer_bda, 6);
        config_store_set_str(CFG_LAST_NAME, state.bt_peer_name);
        refresh_bonds();
        if (auto_pending) resolve_auto(true);
    }
    if (p.fault && !recycle && !profile_closed) {
        recycle = true;
        if (auto_pending && auto_attempts < 2) target_pending = true;
        else if (auto_pending) resolve_auto(false);
    }
    incoming_tick(&p);
    if (recycle) {
        cancel_inquiry();
        if (inquiry_busy()) return;
        report_bt_offline();
        if (close_profile() != ESP_OK) {
            if ((cleanup_failed & FAIL_PROFILE) && auto_pending) resolve_auto(false);
            return;
        }
        recycle = false;
        if (!stack_present) return; /* failed-init host barrier; controller reopens if still wanted */
    }
    if (forget_pending && !forget_issued) {
        esp_err_t err = esp_bt_gap_remove_bond_device(forgotten);
        if (err != ESP_OK) { state.bt_last_error = err; forget_pending = false; }
        else { forget_issued = true; forget_deadline = now_ms() + 3000; }
    }
    if (forget_issued && now_ms() >= forget_deadline) {
        state.bt_last_error = ESP_ERR_TIMEOUT;
        cleanup_failed |= FAIL_FORGET;
    }
    if (!state.bt_on || state.wifi_on || shutdown_requested || forget_pending ||
        (cleanup_failed & ~FAIL_OPEN)) return;
    if (profile_closed) {
        if (open_failures >= 2 || now_ms() < open_retry_at) return;
        profile_closed = false;
        esp_err_t err = bt_audio_profile_open(4000);
        if (err != ESP_OK) {
            ++open_failures;
            open_retry_at = now_ms() + 1000;
            cleanup_failed |= FAIL_OPEN;
            state.bt_last_error = err;
            recycle = true;
            return;
        }
        open_failures = 0;
        cleanup_failed &= ~FAIL_OPEN;
    }
    if (target_pending) {
        cancel_inquiry();
        if (inquiry_busy()) return;
        bt_audio_profile_allow_incoming(NULL);
        if (auto_pending) ++auto_attempts;
        esp_err_t err = bt_audio_profile_connect(target, auto_pending ? 5000 : 10000);
        if (err == ESP_OK) target_pending = false;
        else {
            state.bt_last_error = err;
            recycle = true; /* Preserve the latest target across an incoming-claim collision. */
        }
    }
}

static void controller_tick(void)
{
    /* Failures gate new work, never the completions needed to release resources. */
    if (state.bt_active) profile_tick();
    else if (stack_present) bt_audio_profile_poll();
    if (state.wifi_active && (!state.wifi_on || state.bt_on)) {
        if (cleanup_failed & FAIL_RADIO) return;
        if (wifi_down() != ESP_OK) { cleanup_failed |= FAIL_RADIO; return; }
    }
    if (stack_present && (!state.bt_on || state.wifi_on)) {
        if (bt_down() != ESP_OK) return;
    }
    if (cleanup_failed & (FAIL_RADIO | FAIL_PROFILE | FAIL_FORGET | FAIL_INQUIRY)) return;
    if (state.bt_on && !stack_present && !state.wifi_active && open_failures < 2 && now_ms() >= open_retry_at) {
        esp_err_t err = bt_up();
        if (err != ESP_OK) {
            state.bt_last_error = err;
            if (!state.bt_active) cleanup_failed |= FAIL_RADIO;
            resolve_auto(false);
        }
    } else if (state.wifi_on && !state.wifi_active && !stack_present) {
        if (wifi_up() != ESP_OK) cleanup_failed |= FAIL_RADIO;
    }
    if (state.wifi_active && wifi_scan_wanted && !state.wifi_scanning) {
        wifi_scan_config_t cfg = {0};
        state.wifi_scanning = esp_wifi_scan_start(&cfg, false) == ESP_OK;
        if (!state.wifi_scanning) wifi_scan_wanted = false;
    }
}

static void net_ctrl_task(void *arg)
{
    (void)arg;
    /* Includes recovery erase: no caller/PSRAM task can execute this Flash path. */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        err = nvs_flash_erase();
        if (err == ESP_OK) err = nvs_flash_init();
    }
    if (err == ESP_OK) err = esp_netif_init();
    if (err == ESP_OK) {
        err = esp_event_loop_create_default();
        if (err == ESP_ERR_INVALID_STATE) err = ESP_OK;
    }
    if (err == ESP_OK) err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL, NULL);
    if (err == ESP_OK) err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL, NULL);
    config_store_get_str("bt_name", state.bt_name, sizeof(state.bt_name), BT_NAME_DEFAULT);
    state.bt_discoverable = config_store_get_bool("bt_disc", true);
    state.bt_last_error = err;
    cleanup_failed = err != ESP_OK ? FAIL_RADIO : 0;
    if (err != ESP_OK) audio_service_boot_resolved(false);
    publish();
    int64_t monitor_at = now_ms() + 10000;
    for (;;) {
        command_msg_t m;
        bool got = xQueueReceive(commands, &m, pdMS_TO_TICKS(20)) == pdTRUE;
        portENTER_CRITICAL(&mux);
        bool stop = shutdown_requested;
        bool attempt = stop && !shutdown_attempted;
        if (attempt) shutdown_attempted = true;
        bool lost = event_overflow;
        event_overflow = false;
        portEXIT_CRITICAL(&mux);
        if (attempt) {
            reconnect_suppressed = true;
            bt_audio_profile_allow_incoming(NULL);
            cancel_auto();
            wifi_scan_wanted = false;
            retry_cleanup = true;
        }
        if (got && !stop && err == ESP_OK) handle_command(&m);
        net_event_t e;
        for (unsigned i = 0; i < 32 && xQueueReceive(events, &e, 0) == pdTRUE; ++i) handle_event(&e);
        portENTER_CRITICAL(&mux);
        bool removed = remove_done;
        if (removed) { e = remove_completion; remove_done = false; }
        portEXIT_CRITICAL(&mux);
        if (removed) handle_event(&e);
        if (lost) {
            state.bt_last_error = ESP_ERR_NO_MEM;
            if (state.bt_active) {
                cancel_auto();
                bt_audio_profile_interrupt();
                recycle = true;
            }
            if (state.wifi_active) state.wifi_scanning = false;
        }
        if (!stop) controller_tick();
        else {
            if (state.bt_active) profile_tick();
            else if (stack_present) bt_audio_profile_poll();
            esp_err_t down_err = bt_down();
            if (down_err == ESP_OK) {
                if ((cleanup_failed & FAIL_RADIO) && !retry_cleanup) down_err = ESP_FAIL;
                else {
                    retry_cleanup = false;
                    down_err = wifi_down();
                    if (down_err != ESP_OK) cleanup_failed |= FAIL_RADIO;
                }
            }
            if (down_err == ESP_OK || cleanup_failed) {
                portENTER_CRITICAL(&mux);
                shutdown_result = down_err;
                portEXIT_CRITICAL(&mux);
                xEventGroupSetBits(shutdown_event, SHUTDOWN_DONE);
            }
        }
        publish();
        if (now_ms() >= monitor_at) {
            wifi_ap_record_t ap;
            if (state.wifi_active && state.wifi_connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) state.rssi = ap.rssi;
            ESP_LOGI(TAG, "mem internal=%u largest=%u DMA=%u PSRAM=%u wifi=%d bt=%d",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), state.wifi_active, state.bt_active);
            monitor_at = now_ms() + 10000;
        }
    }
}

void net_infra_init(void)
{
    if (initialized) return;
    if (wifi_aps_storage == NULL) {
        wifi_aps_storage = heap_caps_calloc(1, sizeof(*wifi_aps_storage),
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_bt_scan_store = heap_caps_calloc(1, sizeof(*s_bt_scan_store),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (wifi_aps_storage == NULL || s_bt_scan_store == NULL) {
            ESP_LOGE(TAG, "scan cache allocation failed");
            return;
        }
    }
    bt_audio_profile_register_sink();
    commands = xQueueCreateStatic(24, sizeof(command_msg_t), commands_storage, &commands_tcb);
    events = xQueueCreateStatic(32, sizeof(net_event_t), events_storage, &events_tcb);
    shutdown_event = xEventGroupCreateStatic(&shutdown_tcb);
    shutdown_lock = xSemaphoreCreateMutexStatic(&shutdown_lock_tcb);
    esp_log_level_set("wifi", ESP_LOG_ERROR);
    ctrl_task = xTaskCreateStaticPinnedToCore(net_ctrl_task, "net_ctrl", CTRL_STACK_BYTES,
                                            NULL, 4, ctrl_stack, &ctrl_tcb, 0);
    initialized = ctrl_task != NULL;
}

static esp_err_t send_command(const command_msg_t *m)
{
    portENTER_CRITICAL(&mux);
    bool stopped = shutdown_requested;
    portEXIT_CRITICAL(&mux);
    if (!initialized || stopped) return ESP_ERR_INVALID_STATE;
    return xQueueSend(commands, m, 0) == pdTRUE ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t send_bool(command_t cmd, bool on)
{
    command_msg_t m = {.cmd = cmd, .on = on};
    return send_command(&m);
}

void net_infra_get_status(net_status_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&mux);
    *out = cached;
    portEXIT_CRITICAL(&mux);
}

void net_infra_restore_saved(void)
{
    if (send_bool(CMD_RESTORE, true) != ESP_OK) audio_service_boot_resolved(false);
}
void net_infra_wifi_set(bool on)
{
    if (send_bool(CMD_WIFI_SET, on) == ESP_OK && on) {
        net_status_t st; net_infra_get_status(&st);
        if (st.bt_connected) audio_service_interrupt();
    }
}
esp_err_t net_infra_bt_set(bool on)
{
    esp_err_t err = send_bool(CMD_BT_SET, on);
    if (err == ESP_OK && !on) {
        net_status_t st; net_infra_get_status(&st);
        if (st.bt_connected) audio_service_interrupt();
    }
    return err;
}
void net_infra_wifi_configure(const char *ssid, const char *password)
{
    if (!ssid) return;
    command_msg_t m = {.cmd = CMD_WIFI_CONFIG};
    snprintf(m.text, sizeof(m.text), "%s", ssid);
    snprintf(m.password, sizeof(m.password), "%s", password ? password : "");
    if (send_command(&m) == ESP_OK) {
        net_status_t st; net_infra_get_status(&st);
        if (st.bt_connected) audio_service_interrupt();
    }
}
void net_infra_wifi_scan_start(void) { send_bool(CMD_WIFI_SCAN, true); }
void net_infra_wifi_scan_stop(void) { send_bool(CMD_WIFI_SCAN, false); }
esp_err_t net_infra_bt_scan_start(void) { return send_bool(CMD_BT_SCAN, true); }
esp_err_t net_infra_bt_scan_stop(void) { return send_bool(CMD_BT_SCAN, false); }
esp_err_t net_infra_bt_set_discoverable(bool on) { return send_bool(CMD_BT_DISCOVERABLE, on); }
esp_err_t net_infra_bt_set_name(const char *name)
{
    if (!name || !name[0] || strlen(name) > 32) return ESP_ERR_INVALID_ARG;
    command_msg_t m = {.cmd = CMD_BT_NAME};
    snprintf(m.text, sizeof(m.text), "%s", name);
    return send_command(&m);
}

static esp_err_t send_address(command_t cmd, const uint8_t *bda)
{
    if (!bda) return ESP_ERR_INVALID_ARG;
    static const uint8_t zero[6] = {0};
    if (same(bda, zero)) return ESP_ERR_INVALID_ARG;
    command_msg_t m = {.cmd = cmd};
    memcpy(m.bda, bda, 6);
    esp_err_t err = send_command(&m);
    if (err == ESP_OK) {
        net_status_t st; net_infra_get_status(&st);
        if (st.bt_connected && ((cmd == CMD_CONNECT && !same(st.bt_peer_bda, bda)) ||
            (cmd == CMD_FORGET && same(st.bt_peer_bda, bda)))) audio_service_interrupt();
    }
    return err;
}
esp_err_t net_infra_bt_connect(const uint8_t bda[6]) { return send_address(CMD_CONNECT, bda); }
esp_err_t net_infra_bt_forget(const uint8_t bda[6]) { return send_address(CMD_FORGET, bda); }
esp_err_t net_infra_bt_disconnect(void)
{
    esp_err_t err = send_bool(CMD_DISCONNECT, true);
    if (err == ESP_OK) {
        net_status_t st; net_infra_get_status(&st);
        if (st.bt_connected) audio_service_interrupt();
    }
    return err;
}

int net_infra_wifi_scan_count(void)
{
    portENTER_CRITICAL(&mux); int n = wifi_count; portEXIT_CRITICAL(&mux); return n;
}
int net_infra_bt_scan_count(void)
{
    portENTER_CRITICAL(&mux); int n = scan_count; portEXIT_CRITICAL(&mux); return n;
}
int net_infra_bt_bond_count(void)
{
    portENTER_CRITICAL(&mux); int n = bond_count; portEXIT_CRITICAL(&mux); return n;
}
bool net_infra_wifi_scan_get(int idx, net_wifi_ap_t *out)
{
    if (!out) return false;
    portENTER_CRITICAL(&mux);
    bool ok = idx >= 0 && idx < wifi_count;
    if (ok) *out = wifi_aps[idx];
    portEXIT_CRITICAL(&mux);
    return ok;
}
bool net_infra_bt_scan_get(int idx, net_bt_device_t *out)
{
    if (!out) return false;
    portENTER_CRITICAL(&mux);
    bool ok = idx >= 0 && idx < scan_count;
    if (ok) *out = scan[idx];
    portEXIT_CRITICAL(&mux);
    return ok;
}
bool net_infra_bt_bond_get(int idx, net_bt_device_t *out)
{
    if (!out) return false;
    portENTER_CRITICAL(&mux);
    bool ok = idx >= 0 && idx < bond_count;
    if (ok) *out = bonds[idx];
    portEXIT_CRITICAL(&mux);
    return ok;
}

esp_err_t net_infra_shutdown_begin(void)
{
    if (!initialized) return ESP_OK;
    if (xTaskGetCurrentTaskHandle() == ctrl_task) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(shutdown_lock, 0) != pdTRUE) return ESP_ERR_INVALID_STATE;
    bool done = (xEventGroupGetBits(shutdown_event) & SHUTDOWN_DONE) != 0;
    portENTER_CRITICAL(&mux);
    bool first = !shutdown_requested;
    esp_err_t result = shutdown_result;
    portEXIT_CRITICAL(&mux);
    if (done && result == ESP_OK) {
        xSemaphoreGive(shutdown_lock);
        return ESP_OK;
    }
    if (first || done) {
        xEventGroupClearBits(shutdown_event, SHUTDOWN_DONE);
        portENTER_CRITICAL(&mux);
        shutdown_requested = true;
        shutdown_attempted = false;
        portEXIT_CRITICAL(&mux);
        net_status_t st;
        net_infra_get_status(&st);
        if (st.bt_connected) audio_service_interrupt();
    }
    xSemaphoreGive(shutdown_lock);
    return ESP_OK;
}

esp_err_t net_infra_shutdown_wait(uint32_t timeout_ms)
{
    if (!initialized) return ESP_OK;
    if (xTaskGetCurrentTaskHandle() == ctrl_task) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(shutdown_lock, 0) != pdTRUE) return ESP_ERR_INVALID_STATE;
    EventBits_t bits = xEventGroupWaitBits(shutdown_event, SHUTDOWN_DONE, pdFALSE,
                                           pdTRUE, pdMS_TO_TICKS(timeout_ms));
    portENTER_CRITICAL(&mux);
    esp_err_t result = shutdown_result;
    portEXIT_CRITICAL(&mux);
    xSemaphoreGive(shutdown_lock);
    return (bits & SHUTDOWN_DONE) ? result : ESP_ERR_TIMEOUT;
}

esp_err_t net_infra_shutdown(uint32_t timeout_ms)
{
    esp_err_t err = net_infra_shutdown_begin();
    return err == ESP_OK ? net_infra_shutdown_wait(timeout_ms) : err;
}
