/**
 * @file net_infra.c
 * @brief WiFi STA + BT 运行时开关 + 内存/无线状态监视（基础设施，无 UI）
 *
 * 默认关闭，首页 switch 控制：开→完整初始化栈，关→stop+deinit 真正
 * 回收内部 RAM（WiFi/BT 控制器与 DMA 必须内部 RAM，见 sdkconfig.defaults
 * 「无线共存配置档」）。开关命令走独立控制任务（栈在 PSRAM），避免
 * esp_wifi/bt 的阻塞调用卡住 LVGL 渲染。
 *
 * 监视任务每 10s 打印内存账与无线状态（栈同样在 PSRAM，示范
 * FREERTOS_TASK_CREATE_ALLOW_EXT_MEM 的静态创建用法）。
 */

#include "core/net/net_infra.h"
#include "core/hardware/rtc.h"
#include "core/storage/config_store.h"
#include "core/utils/task_psram.h"
#include "core/ui/lvgl_mem.h"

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
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"

static const char *TAG = "net_infra";

#define WIFI_SSID_DEFAULT  "Xiaomi_0333"
#define WIFI_PASS_DEFAULT   "13662888988"
#define BT_NAME_DEFAULT     "SakuraPod"

/* NVS 键（≤15 字符） */
#define CFG_WIFI_ON      "radio_wifi"
#define CFG_BT_ON        "radio_bt"
#define CFG_WIFI_SSID    "wifi_ssid"
#define CFG_WIFI_PASS    "wifi_pass"
#define CFG_BT_NAME      "bt_name"

#define NET_SCAN_MAX     16

static esp_netif_t *s_sta_netif = NULL;
static volatile bool s_wifi_connected = false;
/* 用户意图（开关位置）与实际栈状态分开：意图在 LVGL 线程设置，
   断线重连回调据此判断是否还要重连 */
static volatile bool s_wifi_on = false;
static volatile bool s_bt_on = false;
static char s_wifi_ssid[33];
static char s_wifi_ip[16];
static volatile int8_t s_wifi_rssi;
static char s_bt_name[33];
static bool s_bt_discoverable = true;

/* 扫描结果缓存（UI 轮询；回调/扫描任务写入） */
static net_wifi_ap_t s_wifi_aps[NET_SCAN_MAX];
static volatile int s_wifi_ap_count;
static volatile bool s_wifi_scanning;
static net_bt_device_t s_bt_devs[NET_SCAN_MAX];
static volatile int s_bt_dev_count;
static volatile bool s_bt_scanning;
static portMUX_TYPE s_scan_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_wifi_active = false;
static bool s_bt_active = false;
static bool s_ble_released = false;
static bool s_ntp_started = false;

static void ntp_sync_task(void *arg);

/* ------------------------------------------------------------------ */
/* WiFi                                                                */
/* ------------------------------------------------------------------ */

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            ESP_LOGI(TAG, "wifi started, connecting to %s ...", s_wifi_ssid);
            esp_wifi_connect();
            break;
        case WIFI_EVENT_STA_DISCONNECTED: {
            const wifi_event_sta_disconnected_t *d = data;
            s_wifi_connected = false;
            s_wifi_ip[0] = '\0';
            s_wifi_rssi = 0;
            /* 开关关闭触发的 stop 也会发 DISCONNECTED，此时不再重连 */
            if (s_wifi_on) {
                ESP_LOGW(TAG, "wifi disconnected, reason=%u, retrying",
                         (unsigned)(d ? d->reason : 0));
                esp_wifi_connect();
            }
            break;
        }
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        s_wifi_connected = true;
        snprintf(s_wifi_ip, sizeof(s_wifi_ip), IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "wifi connected, ip=" IPSTR ", gw=" IPSTR ", mask=" IPSTR,
                 IP2STR(&e->ip_info.ip), IP2STR(&e->ip_info.gw),
                 IP2STR(&e->ip_info.netmask));
        /* 每次开机只在首次拿到 IP 时对一次时；RTC 芯片负责之后走时 */
        if (!s_ntp_started) {
            s_ntp_started = true;
            if (xTaskCreate(ntp_sync_task, "ntp_sync", 8192, NULL, 3, NULL) != pdPASS) {
                ESP_LOGW(TAG, "ntp task create failed");
            }
        }
    }
}

/* 完整初始化并启动 WiFi（首次开启时调用） */
static bool wifi_up(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init: %s", esp_err_to_name(err));
        return false;
    }
    if (s_sta_netif == NULL) {
        s_sta_netif = esp_netif_create_default_wifi_sta();
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    config_store_get_str(CFG_WIFI_SSID, s_wifi_ssid, sizeof(s_wifi_ssid),
                         WIFI_SSID_DEFAULT);
    char pass[65];
    config_store_get_str(CFG_WIFI_PASS, pass, sizeof(pass), WIFI_PASS_DEFAULT);

    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    snprintf((char *)wc.sta.ssid, sizeof(wc.sta.ssid), "%.31s", s_wifi_ssid);
    snprintf((char *)wc.sta.password, sizeof(wc.sta.password), "%.63s", pass);
    wc.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    /* WPA3 过渡兼容：PMF capable 但不强制（小米路由多为 WPA2/WPA3 混合） */
    wc.sta.pmf_cfg.capable = true;
    wc.sta.pmf_cfg.required = false;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));

    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start: %s", esp_err_to_name(err));
        esp_wifi_deinit();
        return false;
    }
    /* WiFi 库的 "m f null" 等 WARN 在 UI 刷屏时每 100ms 一条，UART 输出
       本身拖帧率；连接状态由本模块事件日志负责，库日志压到 ERROR */
    esp_log_level_set("wifi", ESP_LOG_ERROR);
    ESP_LOGI(TAG, "wifi on");
    return true;
}

/* 停止并反初始化，回收内部 RAM。teardown 顺序：stop → netif → deinit */
static void wifi_down(void)
{
    esp_wifi_stop();
    if (s_sta_netif != NULL) {
        esp_netif_destroy(s_sta_netif);
        s_sta_netif = NULL;
    }
    esp_wifi_deinit();
    s_wifi_connected = false;
    ESP_LOGI(TAG, "wifi off (memory released)");
}

/* NTP 对时：拿到 IP 后跑一次，把本地时间写进 RTC（PCF85063A）。
   之后断网/重启都靠 RTC 走时，不需要频繁对时。 */
static void ntp_sync_task(void *arg)
{
    (void)arg;
    setenv("TZ", "CST-8", 1);   /* 中国标准时间 UTC+8 */
    tzset();

    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err == ESP_OK) {
        if (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(15000)) == ESP_OK) {
            const time_t now = time(NULL);
            struct tm tm_local;
            localtime_r(&now, &tm_local);
            rtc_time_t rt;
            rtc_time_from_tm(&tm_local, &rt);
            if (rtc_set_time(&rt) == ESP_OK) {
                ESP_LOGI(TAG, "ntp synced: RTC = %04u-%02u-%02u %02u:%02u",
                         rt.year, rt.month, rt.day, rt.hour, rt.minute);
            } else {
                ESP_LOGW(TAG, "ntp synced but RTC write failed");
            }
        } else {
            ESP_LOGW(TAG, "ntp sync timeout");
        }
        esp_netif_sntp_deinit();
    } else {
        ESP_LOGW(TAG, "esp_netif_sntp_init: %s", esp_err_to_name(err));
    }
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------------ */
/* 蓝牙（仅使能，不连接；GAP 可发现/可连接，供将来 app 使用）            */
/* ------------------------------------------------------------------ */

static void bt_add_device(const uint8_t bda[6], const char *name, int8_t rssi)
{
    portENTER_CRITICAL(&s_scan_mux);
    for (int i = 0; i < s_bt_dev_count; i++) {
        if (memcmp(s_bt_devs[i].bda, bda, 6) == 0) {
            if (name != NULL && name[0] != '\0') {
                snprintf(s_bt_devs[i].name, sizeof(s_bt_devs[i].name), "%s", name);
            }
            s_bt_devs[i].rssi = rssi;
            portEXIT_CRITICAL(&s_scan_mux);
            return;
        }
    }
    if (s_bt_dev_count < NET_SCAN_MAX) {
        net_bt_device_t *d = &s_bt_devs[s_bt_dev_count++];
        memset(d, 0, sizeof(*d));
        memcpy(d->bda, bda, 6);
        snprintf(d->name, sizeof(d->name), "%s",
                 (name != NULL && name[0] != '\0') ? name : "未知设备");
        d->rssi = rssi;
    }
    portEXIT_CRITICAL(&s_scan_mux);
}

static void bt_parse_eir(const uint8_t *eir, int len, char *name, size_t name_len)
{
    int pos = 0;
    while (eir != NULL && pos + 1 < len) {
        const int l = eir[pos];
        if (l == 0 || pos + l >= len) {
            break;
        }
        const uint8_t type = eir[pos + 1];
        if ((type == 0x08 || type == 0x09) && (l - 1) < (int)name_len) {
            memcpy(name, eir + pos + 2, (size_t)(l - 1));
            name[l - 1] = '\0';
            return;
        }
        pos += l + 1;
    }
}

static void bt_gap_callback(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    switch (event) {
    case ESP_BT_GAP_DISC_RES_EVT: {
        char name[64] = "";
        int8_t rssi = -128;
        for (int i = 0; i < param->disc_res.num_prop; i++) {
            const esp_bt_gap_dev_prop_t *p = &param->disc_res.prop[i];
            if (p->type == ESP_BT_GAP_DEV_PROP_BDNAME && p->val != NULL) {
                const int l = (p->len < sizeof(name) - 1) ? p->len : (int)sizeof(name) - 1;
                memcpy(name, p->val, (size_t)l);
                name[l] = '\0';
            } else if (p->type == ESP_BT_GAP_DEV_PROP_RSSI && p->val != NULL) {
                rssi = *(const int8_t *)p->val;
            } else if (p->type == ESP_BT_GAP_DEV_PROP_EIR && p->val != NULL) {
                bt_parse_eir((const uint8_t *)p->val, p->len, name, sizeof(name));
            }
        }
        bt_add_device(param->disc_res.bda, name, rssi);
        break;
    }
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
        if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
            s_bt_scanning = false;
            ESP_LOGI(TAG, "bt discovery stopped (%d devices)", s_bt_dev_count);
        }
        break;
    case ESP_BT_GAP_AUTH_CMPL_EVT:
        ESP_LOGI(TAG, "bt auth complete, status=%d", param->auth_cmpl.stat);
        break;
    case ESP_BT_GAP_CFM_REQ_EVT:
        esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
        break;
    case ESP_BT_GAP_PIN_REQ_EVT: {
        esp_bt_pin_code_t pin = { '0', '0', '0', '0' };
        esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin);
        break;
    }
    default:
        break;
    }
}

static bool bt_enable(void)
{
    /* Classic-only 配置下释放 BLE 控制器内存（上游同款）。
       ⚠ S31 的 porting 层暂未实现（会打 "not implement yet" WARN，无害）；
       释放是永久性的，重复调用会报错，只做一次 */
    if (!s_ble_released) {
        esp_err_t err = esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "bt mem_release(BLE): %s", esp_err_to_name(err));
        }
        s_ble_released = true;
    }

    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_bt_controller_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bt controller init: %s", esp_err_to_name(err));
        return false;
    }
    err = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bt controller enable: %s", esp_err_to_name(err));
        esp_bt_controller_deinit();
        return false;
    }

    esp_bluedroid_config_t bd_cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    err = esp_bluedroid_init_with_cfg(&bd_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bluedroid init: %s", esp_err_to_name(err));
        goto fail_ctrl;
    }
    err = esp_bluedroid_enable();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bluedroid enable: %s", esp_err_to_name(err));
        esp_bluedroid_deinit();
        goto fail_ctrl;
    }

    esp_bt_gap_register_callback(bt_gap_callback);
    config_store_get_str(CFG_BT_NAME, s_bt_name, sizeof(s_bt_name), BT_NAME_DEFAULT);
    s_bt_discoverable = config_store_get_bool("bt_disc", true);
    esp_bt_gap_set_device_name(s_bt_name);
    /* 可发现 + 可连接（不主动连任何设备）。
       ⚠ 参数顺序是 (connection_mode, discovery_mode)，反了会报
       "invalid connection mode" 且设置不生效 */
    esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE,
                             s_bt_discoverable ? ESP_BT_GENERAL_DISCOVERABLE
                                               : ESP_BT_NON_DISCOVERABLE);

    esp_bt_sp_param_t sp_param = ESP_BT_SP_IOCAP_MODE;
    esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_NONE;
    esp_bt_gap_set_security_param(sp_param, &iocap, sizeof(iocap));

    ESP_LOGI(TAG, "bt on (classic, name=%s, discoverable/connectable)", s_bt_name);
    return true;

fail_ctrl:
    esp_bt_controller_disable();
    esp_bt_controller_deinit();
    return false;
}

/* 反初始化 host + 控制器，回收内部 RAM。顺序与 enable 相反 */
static void bt_disable(void)
{
    esp_bluedroid_disable();
    esp_bluedroid_deinit();
    esp_bt_controller_disable();
    esp_bt_controller_deinit();
    s_bt_scanning = false;
    s_bt_dev_count = 0;
    ESP_LOGI(TAG, "bt off (memory released)");
}

/* ------------------------------------------------------------------ */
/* 控制任务：开关命令串行执行（esp_wifi/bt 调用阻塞，不能进 LVGL 线程） */
/* ------------------------------------------------------------------ */

typedef struct {
    bool is_bt;
    bool on;
} net_ctrl_msg_t;

static QueueHandle_t s_ctrl_q;
#define CTRL_STACK_BYTES (8 * 1024)
static StaticTask_t s_ctrl_tcb;   /* TCB 必须内部 RAM */

static void net_ctrl_task(void *arg)
{
    net_ctrl_msg_t m;
    for (;;) {
        if (xQueueReceive(s_ctrl_q, &m, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (m.is_bt) {
            if (m.on) {
                /* WiFi 与蓝牙互斥（硬件 RAM 只够同时开一个；先开 WiFi 再开
                   BT 会初始化失败/崩溃）。开 BT 前先彻底关 WiFi。 */
                if (s_wifi_active) {
                    ESP_LOGW(TAG, "BT on: WiFi off first (mutually exclusive)");
                    s_wifi_on = false;
                    wifi_down();
                    s_wifi_active = false;
                }
                if (!s_bt_active) {
                    s_bt_active = bt_enable();
                }
            } else if (s_bt_active) {
                bt_disable();
                s_bt_active = false;
            }
        } else {
            if (m.on) {
                if (s_bt_active) {
                    ESP_LOGW(TAG, "WiFi on: BT off first (mutually exclusive)");
                    s_bt_on = false;
                    bt_disable();
                    s_bt_active = false;
                }
                if (!s_wifi_active) {
                    s_wifi_active = wifi_up();
                }
            } else if (s_wifi_active) {
                wifi_down();
                s_wifi_active = false;
            }
        }
    }
}

static void net_ctrl_send(bool is_bt, bool on)
{
    const net_ctrl_msg_t m = { .is_bt = is_bt, .on = on };
    if (xQueueSend(s_ctrl_q, &m, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "ctrl queue full, %s cmd dropped", is_bt ? "bt" : "wifi");
    }
}

void net_infra_wifi_set(bool on)
{
    s_wifi_on = on;   /* 先更新意图：stop 触发的 DISCONNECTED 不再重连 */
    config_store_set_bool(CFG_WIFI_ON, on);
    if (on) {
        config_store_set_bool(CFG_BT_ON, false);
    }
    net_ctrl_send(false, on);
}

void net_infra_bt_set(bool on)
{
    s_bt_on = on;
    config_store_set_bool(CFG_BT_ON, on);
    if (on) {
        config_store_set_bool(CFG_WIFI_ON, false);
    }
    net_ctrl_send(true, on);
}

/* ------------------------------------------------------------------ */
/* 监视任务：每 10s 打印内存账与无线状态（栈在 PSRAM）                  */
/* ------------------------------------------------------------------ */

#define MONITOR_STACK_BYTES  (6 * 1024)
static StaticTask_t s_monitor_tcb;   /* TCB 必须内部 RAM */

/* 真实任务级 CPU 占用（LVGL perf monitor 的 idle 钩子在 IDF 下没接，恒 100%，
   不可信）。注意 uxTaskGetSystemState 的 pulTotalRunTime 返回的是单核时基
   计数值（不是双核总和），直接拿它差分算占比会翻倍——用 esp_timer 实测
   时间差 × 核数做分母（满载=100%）。 */
#define MON_MAX_TASKS 32
static TaskStatus_t s_ts_prev[MON_MAX_TASKS];
static UBaseType_t s_ts_prev_cnt;
static int64_t s_ts_prev_us;

static void monitor_log_cpu(void)
{
    static TaskStatus_t cur[MON_MAX_TASKS];
    uint32_t total = 0;
    UBaseType_t cnt = uxTaskGetSystemState(cur, MON_MAX_TASKS, &total);
    const int64_t now = esp_timer_get_time();
    if (cnt == 0 || s_ts_prev_cnt == 0 || now <= s_ts_prev_us) {
        goto snapshot;
    }
    const uint64_t dt = (uint64_t)(now - s_ts_prev_us) * configNUMBER_OF_CORES;
    uint32_t idle = 0;
    char line[192];
    int off = snprintf(line, sizeof(line), "cpu:");
    for (UBaseType_t i = 0; i < cnt && off < (int)sizeof(line) - 24; i++) {
        uint32_t delta = cur[i].ulRunTimeCounter;
        for (UBaseType_t j = 0; j < s_ts_prev_cnt; j++) {
            if (s_ts_prev[j].xHandle == cur[i].xHandle) {
                delta -= s_ts_prev[j].ulRunTimeCounter;
                break;
            }
        }
        const uint32_t pct = (uint32_t)((uint64_t)delta * 100 / dt);
        if (strncmp(cur[i].pcTaskName, "IDLE", 4) == 0) {
            idle += pct;
        } else if (pct >= 2) {
            off += snprintf(line + off, sizeof(line) - off, " %s=%u%%",
                            cur[i].pcTaskName, (unsigned)pct);
        }
    }
    ESP_LOGI(TAG, "%s | total=%u%% (双核)", line,
             (unsigned)(idle <= 100 ? 100 - idle : 0));
snapshot:
    memcpy(s_ts_prev, cur, cnt * sizeof(TaskStatus_t));
    s_ts_prev_cnt = cnt;
    s_ts_prev_us = now;
}

static void monitor_task(void *arg)
{
    for (;;) {
        wifi_ap_record_t ap;
        const bool linked = s_wifi_active && s_wifi_connected &&
                            esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
        if (linked) {
            s_wifi_rssi = ap.rssi;
        }
        const char *wifi_st = !s_wifi_on ? "off" : (linked ? "linked" : "down");
        ESP_LOGI(TAG, "mem: int free=%u largest=%u | dma free=%u largest=%u | "
                      "psram free=%u | wifi=%s rssi=%d bt=%s",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 wifi_st, linked ? (int)s_wifi_rssi : 0,
                 s_bt_active ? "on" : "off");
        size_t ib, pb, imax;
        uint32_t ic, pc;
        lvgl_mem_get_stats(&ib, &pb, &ic, &pc, &imax);
        ESP_LOGI(TAG, "lvgl alloc: int=%uB/%u笔(max单笔%uB) psram=%uB/%u笔",
                 (unsigned)ib, (unsigned)ic, (unsigned)imax,
                 (unsigned)pb, (unsigned)pc);
        monitor_log_cpu();
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}

/* 栈从 PSRAM 分配（非实时任务）；失败回退内部小栈，保证功能可用 */
static void psram_stack_task_create(TaskFunction_t fn, const char *name,
                                    StackType_t *stack, StaticTask_t *tcb,
                                    UBaseType_t prio, size_t bytes)
{
    if (stack != NULL) {
        xTaskCreateStaticPinnedToCore(fn, name, bytes / sizeof(StackType_t),
                                      NULL, prio, stack, tcb, 0);
    } else {
        ESP_LOGW(TAG, "%s PSRAM stack alloc failed, use internal", name);
        xTaskCreatePinnedToCore(fn, name, 4096, NULL, prio, NULL, 0);
    }
}

static void monitor_start(void)
{
    StackType_t *stack = heap_caps_malloc(MONITOR_STACK_BYTES,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    psram_stack_task_create(monitor_task, "net_mon", stack, &s_monitor_tcb,
                            1, MONITOR_STACK_BYTES);
}

static void net_ctrl_start(void)
{
    s_ctrl_q = xQueueCreate(4, sizeof(net_ctrl_msg_t));
    StackType_t *stack = heap_caps_malloc(CTRL_STACK_BYTES,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    psram_stack_task_create(net_ctrl_task, "net_ctrl", stack, &s_ctrl_tcb,
                            2, CTRL_STACK_BYTES);
}

/* ------------------------------------------------------------------ */

void net_infra_init(void)
{
    /* WiFi 库的速率/功率 WARN 在连接阶段刷屏，UART 输出本身拖 UI 帧率；
       连接状态由本模块日志负责。尽早压到 ERROR。 */
    esp_log_level_set("wifi", ESP_LOG_ERROR);

    /* NVS：WiFi PHY 校准数据需要；损坏时擦除重建 */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init: %s", esp_err_to_name(err));
        return;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    /* 事件回调注册一次，跨 WiFi init/deinit 周期保持有效 */
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, NULL));

    net_ctrl_start();
    monitor_start();
    ESP_LOGI(TAG, "net_infra ready (wifi/bt default OFF, use UI switches)");
}

/* ------------------------------------------------------------------ */
/* 连接页 API                                                          */
/* ------------------------------------------------------------------ */

void net_infra_get_status(net_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->wifi_on = s_wifi_on;
    out->wifi_active = s_wifi_active;
    out->wifi_connected = s_wifi_connected;
    out->wifi_scanning = s_wifi_scanning;
    snprintf(out->ssid, sizeof(out->ssid), "%s", s_wifi_ssid);
    snprintf(out->ip, sizeof(out->ip), "%s", s_wifi_ip);
    out->rssi = s_wifi_rssi;
    out->bt_on = s_bt_on;
    out->bt_active = s_bt_active;
    out->bt_scanning = s_bt_scanning;
    out->bt_discoverable = s_bt_discoverable;
    snprintf(out->bt_name, sizeof(out->bt_name), "%s", s_bt_name);
    if (s_bt_active) {
        const uint8_t *m = esp_bt_dev_get_address();
        if (m != NULL) {
            snprintf(out->bt_mac, sizeof(out->bt_mac),
                     "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3],
                     m[4], m[5]);
        }
    }
}

void net_infra_restore_saved(void)
{
    const bool wifi = config_store_get_bool(CFG_WIFI_ON, false);
    const bool bt = config_store_get_bool(CFG_BT_ON, false);
    if (wifi) {
        ESP_LOGI(TAG, "restore saved state: WiFi on");
        net_infra_wifi_set(true);
    } else if (bt) {
        ESP_LOGI(TAG, "restore saved state: BT on");
        net_infra_bt_set(true);
    }
}

void net_infra_wifi_configure(const char *ssid, const char *password)
{
    if (ssid == NULL) {
        return;
    }
    config_store_set_str(CFG_WIFI_SSID, ssid);
    config_store_set_str(CFG_WIFI_PASS, password != NULL ? password : "");
    ESP_LOGI(TAG, "wifi credentials saved: %s", ssid);
    net_infra_wifi_set(true);
    /* 重启协议栈以应用新账号（串行执行：off → on） */
    net_ctrl_send(false, false);
    net_ctrl_send(false, true);
}

static void wifi_scan_task(void *arg)
{
    (void)arg;
    wifi_scan_config_t cfg = { 0 };
    wifi_ap_record_t records[NET_SCAN_MAX];
    uint16_t n = NET_SCAN_MAX;

    esp_err_t err = esp_wifi_scan_start(&cfg, true);
    if (err == ESP_OK) {
        err = esp_wifi_scan_get_ap_records(&n, records);
    }
    if (err == ESP_OK) {
        portENTER_CRITICAL(&s_scan_mux);
        s_wifi_ap_count = 0;
        for (uint16_t i = 0; i < n && i < NET_SCAN_MAX; i++) {
            net_wifi_ap_t *ap = &s_wifi_aps[s_wifi_ap_count++];
            snprintf(ap->ssid, sizeof(ap->ssid), "%s",
                     (const char *)records[i].ssid);
            ap->rssi = records[i].rssi;
            ap->secure = records[i].authmode != WIFI_AUTH_OPEN;
        }
        portEXIT_CRITICAL(&s_scan_mux);
        ESP_LOGI(TAG, "wifi scan done: %d APs", s_wifi_ap_count);
    } else {
        ESP_LOGW(TAG, "wifi scan failed: %s", esp_err_to_name(err));
    }
    esp_wifi_clear_ap_list();
    s_wifi_scanning = false;
    vTaskDelete(NULL);
}

void net_infra_wifi_scan_start(void)
{
    if (!s_wifi_active) {
        ESP_LOGW(TAG, "wifi scan ignored: WiFi is off");
        return;
    }
    if (s_wifi_scanning) {
        return;
    }
    s_wifi_scanning = true;
    /* 不清空旧结果：扫描过程中列表保持可见，完成后再整体替换 */
    if (task_create_psram_stack(wifi_scan_task, "wifi_scan", 6144, NULL, 2,
                                NULL, 0) != pdPASS) {
        s_wifi_scanning = false;
    }
}

void net_infra_wifi_scan_stop(void)
{
    if (s_wifi_active && s_wifi_scanning) {
        esp_wifi_scan_stop();
    }
}

int net_infra_wifi_scan_count(void)
{
    return s_wifi_ap_count;
}

bool net_infra_wifi_scan_get(int idx, net_wifi_ap_t *out)
{
    if (out == NULL || idx < 0 || idx >= s_wifi_ap_count) {
        return false;
    }
    portENTER_CRITICAL(&s_scan_mux);
    *out = s_wifi_aps[idx];
    portEXIT_CRITICAL(&s_scan_mux);
    return true;
}

void net_infra_bt_set_name(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return;
    }
    config_store_set_str(CFG_BT_NAME, name);
    snprintf(s_bt_name, sizeof(s_bt_name), "%s", name);
    if (s_bt_active) {
        esp_bt_gap_set_device_name(s_bt_name);
    }
    ESP_LOGI(TAG, "bt name -> %s", s_bt_name);
}

void net_infra_bt_set_discoverable(bool on)
{
    s_bt_discoverable = on;
    config_store_set_bool("bt_disc", on);
    if (s_bt_active) {
        esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE,
                                 on ? ESP_BT_GENERAL_DISCOVERABLE
                                    : ESP_BT_NON_DISCOVERABLE);
    }
    ESP_LOGI(TAG, "bt discoverable -> %d", (int)on);
}

void net_infra_bt_scan_start(void)
{
    if (!s_bt_active) {
        ESP_LOGW(TAG, "bt scan ignored: BT is off");
        return;
    }
    /* 不清空旧结果：扫描过程中列表保持可见 */
    esp_err_t err = esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY,
                                               10, 0);
    if (err == ESP_OK) {
        s_bt_scanning = true;
        ESP_LOGI(TAG, "bt discovery started");
    } else {
        ESP_LOGW(TAG, "bt discovery start failed: %s", esp_err_to_name(err));
    }
}

void net_infra_bt_scan_stop(void)
{
    if (s_bt_active && s_bt_scanning) {
        esp_bt_gap_cancel_discovery();
    }
}

int net_infra_bt_scan_count(void)
{
    return s_bt_dev_count;
}

bool net_infra_bt_scan_get(int idx, net_bt_device_t *out)
{
    if (out == NULL || idx < 0 || idx >= s_bt_dev_count) {
        return false;
    }
    portENTER_CRITICAL(&s_scan_mux);
    *out = s_bt_devs[idx];
    portEXIT_CRITICAL(&s_scan_mux);
    return true;
}

int net_infra_bt_bond_count(void)
{
    if (!s_bt_active) {
        return 0;
    }
    return esp_bt_gap_get_bond_device_num();
}

bool net_infra_bt_bond_get(int idx, net_bt_device_t *out)
{
    if (out == NULL || !s_bt_active || idx < 0) {
        return false;
    }
    esp_bd_addr_t list[NET_SCAN_MAX];
    int n = NET_SCAN_MAX;
    if (esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK || idx >= n) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    memcpy(out->bda, list[idx], 6);
    out->rssi = -128;
    out->bonded = true;
    snprintf(out->name, sizeof(out->name), "已配对设备");
    /* 若扫描列表里有同名设备，补上名字 */
    for (int i = 0; i < s_bt_dev_count; i++) {
        if (memcmp(s_bt_devs[i].bda, out->bda, 6) == 0) {
            snprintf(out->name, sizeof(out->name), "%s", s_bt_devs[i].name);
            break;
        }
    }
    return true;
}

void net_infra_bt_forget(const uint8_t bda[6])
{
    if (!s_bt_active || bda == NULL) {
        return;
    }
    esp_bt_gap_remove_bond_device((uint8_t *)bda);
}
