/* One internal-stack task owns WiFi and all configuration writes.
 * Callbacks publish bounded messages/snapshots only. */
#include "core/net/net_infra.h"
#include "core/hardware/rtc.h"
#include "core/storage/config_store.h"
#include "core/utils/task_psram.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#define NET_SCAN_MAX 16
#define CTRL_STACK_BYTES (10 * 1024)
#define CFG_WIFI_ON "radio_wifi"
#define SHUTDOWN_DONE BIT0

static const char *TAG = "net_infra";

typedef enum {
    CMD_RESTORE,
    CMD_WIFI_SET,
    CMD_WIFI_CONFIG,
    CMD_WIFI_SCAN,
} command_t;

typedef struct {
    command_t cmd;
    bool on;
    char text[33];
    char password[65];
} command_msg_t;

typedef enum {
    WIFI_START,
    WIFI_DOWN,
    WIFI_IP,
    WIFI_SCAN_DONE,
} event_t;

typedef struct {
    event_t type;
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
static net_wifi_ap_t (*wifi_aps_storage)[NET_SCAN_MAX];
#define wifi_aps (*wifi_aps_storage)
static int wifi_count;
static bool wifi_scan_wanted;
static bool event_overflow;
static bool shutdown_requested;
static esp_err_t shutdown_result;
static bool cleanup_failed;
static bool initialized;
static bool ntp_running;
static bool ntp_synced;
static esp_netif_t *sta_netif;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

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
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        e.type = WIFI_START;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        e.type = WIFI_DOWN;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        e.type = WIFI_SCAN_DONE;
    } else {
        return;
    }
    post_event(&e);
}

static void ntp_task(void *arg)
{
    (void)arg;
    setenv("TZ", "CST-8", 1);
    tzset();
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
    bool ok = false;
    if (esp_netif_sntp_init(&cfg) == ESP_OK) {
        if (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(15000)) == ESP_OK) {
            time_t now = time(NULL);
            struct tm local;
            localtime_r(&now, &local);
            rtc_time_t rt;
            rtc_time_from_tm(&local, &rt);
            rtc_set_time(&rt);
            ok = true;
        }
        esp_netif_sntp_deinit();
    }
    portENTER_CRITICAL(&mux);
    if (ok) ntp_synced = true;
    ntp_running = false;
    portEXIT_CRITICAL(&mux);
    task_psram_exit();
}

static esp_err_t wifi_up(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;

    sta_netif = esp_netif_create_default_wifi_sta();
    if (!sta_netif) {
        esp_wifi_deinit();
        return ESP_ERR_NO_MEM;
    }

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
    } else {
        state.wifi_active = true;
    }
    memset(pass, 0, sizeof(pass));
    return err;
}

static esp_err_t wifi_down(void)
{
    if (!state.wifi_active) return ESP_OK;
    esp_err_t err = esp_wifi_stop();
    if (err != ESP_OK) return err;
    if (sta_netif) {
        esp_netif_destroy_default_wifi(sta_netif);
        sta_netif = NULL;
    }
    err = esp_wifi_deinit();
    if (err != ESP_OK) return err;
    state.wifi_active = false;
    state.wifi_connected = false;
    state.wifi_scanning = false;
    state.ip[0] = 0;
    state.rssi = 0;
    return ESP_OK;
}

static void controller_tick(void)
{
    if (cleanup_failed) return;
    if (state.wifi_active && !state.wifi_on) {
        if (wifi_down() != ESP_OK) cleanup_failed = true;
        return;
    }
    if (state.wifi_on && !state.wifi_active) {
        if (wifi_up() != ESP_OK) cleanup_failed = true;
        return;
    }
    if (state.wifi_active && wifi_scan_wanted && !state.wifi_scanning) {
        wifi_scan_config_t cfg = {0};
        state.wifi_scanning = esp_wifi_scan_start(&cfg, false) == ESP_OK;
        if (!state.wifi_scanning) wifi_scan_wanted = false;
    }
}

static void handle_command(const command_msg_t *m)
{
    switch (m->cmd) {
    case CMD_RESTORE:
        state.wifi_on = config_store_get_bool(CFG_WIFI_ON, false);
        cleanup_failed = false;
        break;
    case CMD_WIFI_SET:
        state.wifi_on = m->on;
        config_store_set_bool(CFG_WIFI_ON, m->on);
        cleanup_failed = false;
        break;
    case CMD_WIFI_CONFIG:
        config_store_set_str("wifi_ssid", m->text);
        config_store_set_str("wifi_pass", m->password);
        state.wifi_on = true;
        config_store_set_bool(CFG_WIFI_ON, true);
        if (state.wifi_active && wifi_down() != ESP_OK) cleanup_failed = true;
        else cleanup_failed = false;
        break;
    case CMD_WIFI_SCAN:
        wifi_scan_wanted = m->on;
        if (!m->on && state.wifi_active && state.wifi_scanning) {
            esp_wifi_scan_stop();
        }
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
        portENTER_CRITICAL(&mux);
        bool launch_ntp = !ntp_synced && !ntp_running;
        if (launch_ntp) ntp_running = true;
        portEXIT_CRITICAL(&mux);
        if (launch_ntp &&
            task_create_psram_stack(ntp_task, "ntp_sync", 8192, NULL, 3,
                                    NULL, 0) != pdPASS) {
            portENTER_CRITICAL(&mux);
            ntp_running = false;
            portEXIT_CRITICAL(&mux);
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
    }
}

static void net_ctrl_task(void *arg)
{
    (void)arg;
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
    if (err == ESP_OK) {
        err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  wifi_event, NULL, NULL);
    }
    if (err == ESP_OK) {
        err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                  wifi_event, NULL, NULL);
    }
    cleanup_failed = err != ESP_OK;
    publish();

    int64_t monitor_at = now_ms() + 10000;
    for (;;) {
        command_msg_t m;
        bool got = xQueueReceive(commands, &m, pdMS_TO_TICKS(20)) == pdTRUE;
        portENTER_CRITICAL(&mux);
        bool stop = shutdown_requested;
        bool lost = event_overflow;
        event_overflow = false;
        portEXIT_CRITICAL(&mux);

        if (stop) {
            wifi_scan_wanted = false;
            esp_err_t down_err = wifi_down();
            if (down_err == ESP_OK) {
                portENTER_CRITICAL(&mux);
                shutdown_result = ESP_OK;
                portEXIT_CRITICAL(&mux);
                xEventGroupSetBits(shutdown_event, SHUTDOWN_DONE);
            }
        } else {
            if (got && err == ESP_OK) handle_command(&m);
            net_event_t e;
            for (unsigned i = 0; i < 32 && xQueueReceive(events, &e, 0) == pdTRUE; ++i) {
                handle_event(&e);
            }
            if (lost && state.wifi_active) state.wifi_scanning = false;
            controller_tick();
        }
        publish();

        if (now_ms() >= monitor_at) {
            wifi_ap_record_t ap;
            if (state.wifi_active && state.wifi_connected &&
                esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                state.rssi = ap.rssi;
            }
            ESP_LOGI(TAG, "mem internal=%u largest=%u DMA=%u PSRAM=%u wifi=%d",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     state.wifi_active);
            monitor_at = now_ms() + 10000;
        }
    }
}

void net_infra_init(void)
{
    if (initialized) return;
    wifi_aps_storage = heap_caps_calloc(1, sizeof(*wifi_aps_storage),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wifi_aps_storage) {
        ESP_LOGE(TAG, "scan cache allocation failed");
        return;
    }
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
    (void)send_bool(CMD_RESTORE, true);
}

void net_infra_wifi_set(bool on)
{
    (void)send_bool(CMD_WIFI_SET, on);
}

void net_infra_wifi_configure(const char *ssid, const char *password)
{
    if (!ssid) return;
    command_msg_t m = {.cmd = CMD_WIFI_CONFIG};
    snprintf(m.text, sizeof(m.text), "%s", ssid);
    snprintf(m.password, sizeof(m.password), "%s", password ? password : "");
    (void)send_command(&m);
}

void net_infra_wifi_scan_start(void)
{
    (void)send_bool(CMD_WIFI_SCAN, true);
}

void net_infra_wifi_scan_stop(void)
{
    (void)send_bool(CMD_WIFI_SCAN, false);
}

int net_infra_wifi_scan_count(void)
{
    portENTER_CRITICAL(&mux);
    int n = wifi_count;
    portEXIT_CRITICAL(&mux);
    return n;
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
        portEXIT_CRITICAL(&mux);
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

void net_infra_shutdown_abort(void)
{
    if (!initialized) return;
    portENTER_CRITICAL(&mux);
    shutdown_requested = false;
    shutdown_result = ESP_OK;
    portEXIT_CRITICAL(&mux);
}
