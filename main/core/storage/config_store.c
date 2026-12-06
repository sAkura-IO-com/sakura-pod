#include "core/storage/config_store.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "config_store";

/* NVS 命名空间与键名（键名 ≤ 15 字符） */
#define CONFIG_NVS_NS        "config"
#define KEY_VOLUME           "volume"
#define KEY_BRIGHTNESS       "bright"
#define KEY_LOOP_MODE        "loop"
#define KEY_SHUFFLE          "shuffle"
#define KEY_SHUFFLE_POS_HI   "shuf_pos_hi"
#define KEY_SHUFFLE_POS_LO   "shuf_pos_lo"
#define KEY_SHUFFLE_POS_VAL  "shuf_pos_val"
#define KEY_SLEEP_DEFAULT    "sleepdef"
#define KEY_SLEEP_DEF_ON     "sleepdefon"   /* 旧版布尔开关（只读，用于迁移） */
#define KEY_SLEEP_AUTO       "sleepauto"    /* 开机自动开启模式（0/1/2） */
#define KEY_SLEEP_RANGE_S    "slprange_s"   /* 时间段开始小时（0~23） */
#define KEY_SLEEP_RANGE_E    "slprange_e"   /* 时间段结束小时（0~23） */
#define KEY_SLEEP_AWAKE      "sleepawake"
#define KEY_SCREEN_OFF       "screenoff"
#define KEY_TZ_OFFSET        "tzoff"    /* 时区 UTC 偏移（分钟 + 1440 编码为 u32） */
#define KEY_TIME_24H         "time24h"  /* 时间制式：1=24h（默认），0=12h */
#define KEY_CLICK_WHEEL      "clkwheel"
#define KEY_CW_REVERSE       "clkwheel_rev"   /* 滑动方向：0=正常，1=反转 */
#define KEY_CW_SPEED         "clkwheel_spd"   /* 速度档位：0=普通，1=快速，2=极速 */
#define KEY_APP_LAYOUT       "app_layout"     /* 应用列表布局：0=列表式，1=网格式 */
#define KEY_BLIND_OP         "blindop"        /* 盲操模式：1=息屏触摸手势开 */
/* ⚠ 不兼容旧键 `clkwheel_fast`（旧版 bool 速度）：速度档位功能尚未发布… */
#define KEY_TOUCH_TEST       "touchtest"
#define KEY_WAS_PLAYING      "was_play"
#define KEY_LAST_GLOBAL      "last_glob"
#define KEY_LAST_VALID       "last_valid"
#define KEY_PLAY_POS         "play_pos"     /* 上次播放秒数（新键，避免与旧项目废弃的 last_pos 冲突） */
/* ⚠ 旧键 "last_pos"（播放秒数）已废弃：NightPlayer 机制只记"当前歌曲"，秒数位置恒为 0… */
#define KEY_BATT_CARE        "battcare"     /* 电池健康保护：1=软件限充到约 4.1V，0=4.2V */
#define KEY_REPLAY_GAIN      "rgain"        /* 回放增益：1=开（默认），0=关 */
#define KEY_DAC_FILTER       "dacflt"       /* CS43131 过采样滤波器（默认 0x02） */
#define KEY_VOLUME_UNLOCK    "volunlock"    /* 解除音量限制：1=开，0=关（默认） */
#define KEY_EQ_NAME          "eq_name"      /* EQ 预设文件名 */
#define KEY_EQ_DATA          "eq_data"      /* EQ 预设参数（eq_preset_t） */
#define KEY_SKIP_SILENCE     "skipsil"      /* 无缝播放：跳过首尾静音，1=开（默认） */

/* 变更回调容量（设置页 + 通知栏 + 应用列表等，够用） */
#define CONFIG_STORE_MAX_CB  6

/* ---------- 内存中的配置值（开机由 NVS 加载） ---------- */

static bool s_inited = false;
static nvs_handle_t s_nvs = 0;
static SemaphoreHandle_t s_cfg_mux;
static portMUX_TYPE s_cfg_init_mux = portMUX_INITIALIZER_UNLOCKED;

static void cfg_lock(void)
{
    if (s_cfg_mux == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_cfg_init_mux);
        if (s_cfg_mux == NULL) {
            s_cfg_mux = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_cfg_init_mux);
        if (m != NULL) vSemaphoreDelete(m);
    }
    if (s_cfg_mux != NULL) xSemaphoreTake(s_cfg_mux, portMAX_DELAY);
}

static void cfg_unlock(void)
{
    if (s_cfg_mux != NULL) xSemaphoreGive(s_cfg_mux);
}

/* 音量 / 循环 / 随机 / 播放位置：全部为全局配置，各自独立持久化 */
static uint8_t  s_volume      = CONFIG_STORE_VOLUME_DEFAULT;
static uint8_t  s_loop_mode   = CONFIG_STORE_LOOP_DEFAULT;
static bool     s_shuffle     = false;
static bool     s_shuf_pos_valid = false;
static uint64_t s_shuf_pos    = 0;
static bool     s_last_valid  = false;
static uint32_t s_last_global = 0;
static uint32_t s_last_pos    = 0;

/* 非播放类全局配置 */
static uint8_t  s_brightness  = CONFIG_STORE_BRIGHTNESS_DEFAULT;
static uint32_t s_sleep_default_min = CONFIG_STORE_SLEEP_DEFAULT_MIN;
static config_store_sleep_auto_t s_sleep_auto = (config_store_sleep_auto_t)CONFIG_STORE_SLEEP_AUTO_OFF_DEFAULT;
static uint8_t  s_sleep_range_start = CONFIG_STORE_SLEEP_RANGE_START_DEFAULT;
static uint8_t  s_sleep_range_end   = CONFIG_STORE_SLEEP_RANGE_END_DEFAULT;
static bool     s_sleep_awake = CONFIG_STORE_SLEEP_AWAKE_DEFAULT;
static uint32_t s_screen_off  = CONFIG_STORE_SCREEN_OFF_DEFAULT;
/* 时区（UTC 偏移分钟）：RTC 存本地墙钟时间，网络对时按 UTC + 本偏移写入 */
static int      s_tz_offset_min = CONFIG_STORE_TZ_OFFSET_DEFAULT;
/* 时间制式：默认 24 小时制；仅影响状态栏/下拉栏时钟显示 */
static bool     s_time_24h = (CONFIG_STORE_TIME_24H_DEFAULT != 0);
/* 虚拟 ClickWheel 速滑按钮（默认开）：设置菜单 →「虚拟 ClickWheel 选项」子页切换。三项配套配置… */
static bool     s_click_wheel = (CONFIG_STORE_CLICK_WHEEL_DEFAULT != 0);
static bool     s_cw_reverse  = (CONFIG_STORE_CW_REVERSE_DEFAULT != 0);
static uint8_t  s_cw_speed    = CONFIG_STORE_CW_SPEED_DEFAULT;
/* 应用列表布局（默认网格式）：设置菜单 →「应用列表布局」子页切换 */
static uint8_t  s_app_layout  = CONFIG_STORE_APP_LAYOUT_DEFAULT;
/* 盲操模式（默认关）：息屏下触摸手势控制播放，见 core/utils/blind_op */
static bool     s_blind_op    = (CONFIG_STORE_BLIND_OP_DEFAULT != 0);
/* 开发者选项（运行时开关，开机检查、重启生效）：触摸测试白点（默认关） */
static bool     s_touch_test  = (CONFIG_STORE_TOUCH_TEST_DEFAULT != 0);
/* 关机前播放状态：默认 true（无记录时开机自动播放，保持旧行为） */
static bool     s_was_playing = true;
/* 电池健康保护（默认关）：true=软件限充到约 4.1V（约 85~90% 电量），CV 仍为 4.2V */
static bool     s_batt_care = (CONFIG_STORE_BATT_CARE_DEFAULT != 0);
static bool     s_replay_gain = true;
static uint8_t  s_dac_filter = 0x02;
static bool     s_volume_unlock = false;
static char     s_eq_name[EQ_FILE_NAME_MAX];
static eq_preset_t s_eq_data;
static bool     s_eq_valid = false;
static eq_preset_t s_eq_custom[CONFIG_STORE_EQ_CUSTOM_SLOTS];
static bool     s_eq_custom_valid[CONFIG_STORE_EQ_CUSTOM_SLOTS];
static bool     s_skip_silence = true;

/* 延迟落盘（NVS 写预算，见 ideas_and_exps/NVS_WRITE_BUDGET.md） */
#define CONFIG_STORE_FLUSH_QUIET_US  (500 * 1000)   /* 静默 500ms 后保底落盘 */
static volatile bool s_bright_dirty = false;
static int64_t       s_bright_dirty_us = 0;   /* 最后一次亮度修改时刻（esp_timer） */
static volatile bool s_volume_dirty = false;
static int64_t       s_volume_dirty_us = 0;   /* 最后一次音量修改时刻（esp_timer） */

/* 变更回调表 */
typedef struct {
    config_store_cb_t cb;
    void *ctx;
} config_cb_entry_t;

static config_cb_entry_t s_cbs[CONFIG_STORE_MAX_CB];
static uint8_t s_cb_count = 0;

/* NVS 读写辅助 */

/* ⚠ 写 flash 的代价与“数据多大”无关：NVS 的写单位是页（4KB），每次 commit 都会把脏页刷盘并关外部缓存 5~20ms… */

static esp_err_t cfg_set_u8(const char *key, uint8_t value)
{
    if (s_nvs == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = nvs_set_u8(s_nvs, key, value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_set_u8(%s) failed: %s", key, esp_err_to_name(err));
    }
    return err;
}

static esp_err_t cfg_set_u32(const char *key, uint32_t value)
{
    if (s_nvs == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = nvs_set_u32(s_nvs, key, value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_set_u32(%s) failed: %s", key, esp_err_to_name(err));
    }
    return err;
}

/* 提交所有脏页（一次 flash 写，与脏了多少键无关） */
static void cfg_commit(void)
{
    if (s_nvs == 0) {
        return;
    }
    esp_err_t err = nvs_commit(s_nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_commit failed: %s", esp_err_to_name(err));
    }
}

/* 单键写入 + 立即提交（频次低的场景用；批量场景用 cfg_set_* + cfg_commit） */
static void cfg_write_u8(const char *key, uint8_t value)
{
    if (cfg_set_u8(key, value) == ESP_OK) {
        cfg_commit();
    }
}

static void cfg_write_u32(const char *key, uint32_t value)
{
    if (cfg_set_u32(key, value) == ESP_OK) {
        cfg_commit();
    }
}

/* 变更通知（延迟派发） */

/* 待派发的变更通知标志（多任务写、LVGL 任务读并清） */
static volatile bool s_notify_pending = false;

/* 请求一次变更通知（只置标志，绝不在这里调回调） */
static void config_notify(void)
{
    s_notify_pending = true;
}

bool config_store_notify_pending(void)
{
    return s_notify_pending;
}

void config_store_notify_dispatch(void)
{
    if (!s_notify_pending) {
        return;
    }
    /* 先清标志再回调：回调里若又发生 set_xxx，会在下一轮再派发一次，不会丢通知也不会无限递归 */
    s_notify_pending = false;
    for (uint8_t i = 0; i < s_cb_count; i++) {
        if (s_cbs[i].cb != NULL) {
            s_cbs[i].cb(s_cbs[i].ctx);
        }
    }
}

/* ------------------------------------------------------------------ */
/* 对外接口                                                            */
/* ------------------------------------------------------------------ */

void config_store_init(void)
{
    if (s_inited) {
        return;
    }

    /* 初始化 NVS flash（首次烧录无分区时自动格式化） */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* NVS 分区损坏/版本不兼容：擦除后重新初始化（用户配置会丢失，仅首次） */
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init failed: %s, config stays default",
                 esp_err_to_name(err));
        return;
    }

    err = nvs_open(CONFIG_NVS_NS, NVS_READWRITE, &s_nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(%s) failed: %s, config stays default",
                 CONFIG_NVS_NS, esp_err_to_name(err));
        return;
    }

    /* 逐个加载配置；缺失或类型不匹配时保持默认值 */
    if (nvs_get_u8(s_nvs, KEY_VOLUME, &s_volume) != ESP_OK) {
        s_volume = CONFIG_STORE_VOLUME_DEFAULT;
    } else if (s_volume > CONFIG_STORE_VOLUME_MAX) {
        uint8_t old_pct = s_volume;   /* 旧版本存储的 0~100 百分比 */
        if (old_pct == 0) {
            s_volume = CONFIG_STORE_VOLUME_MIN;
        } else if (old_pct <= 20) {
            s_volume = 1;             /* 旧 1~20% 全部归到最小档 1（原配置下几乎无声） */
        } else if (old_pct >= 80) {
            s_volume = CONFIG_STORE_VOLUME_MAX;
        } else {
            s_volume = (uint8_t)(((uint32_t)(old_pct - 20) * 29u / 60u) + 1u);
        }
        cfg_write_u8(KEY_VOLUME, s_volume);   /* 写回迁移结果，下次直接读到新档位 */
    }
    if (nvs_get_u8(s_nvs, KEY_BRIGHTNESS, &s_brightness) != ESP_OK) {
        s_brightness = CONFIG_STORE_BRIGHTNESS_DEFAULT;
    }
    /* 亮度下限：历史 NVS 可能存过极低亮度（如调试期滑到 0），钳制到 CONFIG_STORE_BRIGHTNESS_MIN… */
    if (s_brightness < CONFIG_STORE_BRIGHTNESS_MIN) {
        s_brightness = CONFIG_STORE_BRIGHTNESS_MIN;
    }
    if (nvs_get_u8(s_nvs, KEY_LOOP_MODE, &s_loop_mode) != ESP_OK) {
        s_loop_mode = CONFIG_STORE_LOOP_DEFAULT;
    }
    uint8_t shuffle = 0;
    if (nvs_get_u8(s_nvs, KEY_SHUFFLE, &shuffle) != ESP_OK) {
        s_shuffle = false;
    } else {
        s_shuffle = (shuffle != 0);
    }
    /* 随机播放位置：valid 标志为 1 才读取高/低 32 位 */
    uint8_t shuf_pos_valid = 0;
    if (nvs_get_u8(s_nvs, KEY_SHUFFLE_POS_VAL, &shuf_pos_valid) == ESP_OK
            && shuf_pos_valid != 0) {
        uint32_t hi = 0, lo = 0;
        s_shuf_pos_valid = true;
        if (nvs_get_u32(s_nvs, KEY_SHUFFLE_POS_HI, &hi) != ESP_OK) {
            hi = 0;
        }
        if (nvs_get_u32(s_nvs, KEY_SHUFFLE_POS_LO, &lo) != ESP_OK) {
            lo = 0;
        }
        s_shuf_pos = ((uint64_t)hi << 32) | lo;
    } else {
        s_shuf_pos_valid = false;
        s_shuf_pos = 0;
    }
    /* 睡眠定时时长 */
    if (nvs_get_u32(s_nvs, KEY_SLEEP_DEFAULT, &s_sleep_default_min) != ESP_OK) {
        s_sleep_default_min = CONFIG_STORE_SLEEP_DEFAULT_MIN;
    }
    /* 睡眠定时：开机自动开启模式 + 时间段 */
    uint8_t sleep_auto = 0;
    if (nvs_get_u8(s_nvs, KEY_SLEEP_AUTO, &sleep_auto) != ESP_OK) {
        uint8_t legacy_on = 0;
        if (nvs_get_u8(s_nvs, KEY_SLEEP_DEF_ON, &legacy_on) != ESP_OK) {
            s_sleep_auto = (config_store_sleep_auto_t)CONFIG_STORE_SLEEP_AUTO_OFF_DEFAULT;
        } else {
            s_sleep_auto = legacy_on ? CONFIG_STORE_SLEEP_AUTO_ALWAYS
                                     : CONFIG_STORE_SLEEP_AUTO_OFF;
        }
    } else if (sleep_auto >= CONFIG_STORE_SLEEP_AUTO_COUNT) {
        s_sleep_auto = CONFIG_STORE_SLEEP_AUTO_OFF;   /* 脏数据钳回默认 */
    } else {
        s_sleep_auto = (config_store_sleep_auto_t)sleep_auto;
    }
    uint8_t range_start = (uint8_t)CONFIG_STORE_SLEEP_RANGE_START_DEFAULT;
    if (nvs_get_u8(s_nvs, KEY_SLEEP_RANGE_S, &range_start) != ESP_OK || range_start > 23) {
        range_start = (uint8_t)CONFIG_STORE_SLEEP_RANGE_START_DEFAULT;
    }
    uint8_t range_end = (uint8_t)CONFIG_STORE_SLEEP_RANGE_END_DEFAULT;
    if (nvs_get_u8(s_nvs, KEY_SLEEP_RANGE_E, &range_end) != ESP_OK || range_end > 23) {
        range_end = (uint8_t)CONFIG_STORE_SLEEP_RANGE_END_DEFAULT;
    }
    if (range_start == range_end) {
        /* 非法（时间段不可为空）：收敛到合法默认区间 */
        range_start = (uint8_t)CONFIG_STORE_SLEEP_RANGE_START_DEFAULT;
        range_end   = (uint8_t)CONFIG_STORE_SLEEP_RANGE_END_DEFAULT;
    }
    s_sleep_range_start = range_start;
    s_sleep_range_end   = range_end;
    uint8_t sleep_awake = 1;
    if (nvs_get_u8(s_nvs, KEY_SLEEP_AWAKE, &sleep_awake) != ESP_OK) {
        s_sleep_awake = (CONFIG_STORE_SLEEP_AWAKE_DEFAULT != 0);
    } else {
        s_sleep_awake = (sleep_awake != 0);
    }
    if (nvs_get_u32(s_nvs, KEY_SCREEN_OFF, &s_screen_off) != ESP_OK) {
        s_screen_off = CONFIG_STORE_SCREEN_OFF_DEFAULT;
    }
    /* 时区：无记录时用默认 UTC+8；越界/脏数据钳回默认值 */
    uint32_t tz_raw = 0;
    if (nvs_get_u32(s_nvs, KEY_TZ_OFFSET, &tz_raw) != ESP_OK) {
        s_tz_offset_min = CONFIG_STORE_TZ_OFFSET_DEFAULT;
    } else {
        s_tz_offset_min = (int)tz_raw - 1440;
        if (s_tz_offset_min < CONFIG_STORE_TZ_OFFSET_MIN
                || s_tz_offset_min > CONFIG_STORE_TZ_OFFSET_MAX) {
            s_tz_offset_min = CONFIG_STORE_TZ_OFFSET_DEFAULT;
        }
    }
    /* 时间制式：无记录时默认 24h；只有显式 0 才是 12h */
    uint8_t time_24h = CONFIG_STORE_TIME_24H_DEFAULT;
    if (nvs_get_u8(s_nvs, KEY_TIME_24H, &time_24h) != ESP_OK) {
        s_time_24h = (CONFIG_STORE_TIME_24H_DEFAULT != 0);
    } else {
        s_time_24h = (time_24h != 0);
    }
    /* 虚拟 ClickWheel：无记录（首次烧录/升级）时默认启用 */
    uint8_t click_wheel = 0;
    if (nvs_get_u8(s_nvs, KEY_CLICK_WHEEL, &click_wheel) != ESP_OK) {
        s_click_wheel = (CONFIG_STORE_CLICK_WHEEL_DEFAULT != 0);
    } else {
        s_click_wheel = (click_wheel != 0);
    }
    /* 滑动方向（正常/反转）与速度档位（普通/快速/极速）：无记录时用默认值 */
    uint8_t cw_reverse = 0;
    if (nvs_get_u8(s_nvs, KEY_CW_REVERSE, &cw_reverse) != ESP_OK) {
        s_cw_reverse = (CONFIG_STORE_CW_REVERSE_DEFAULT != 0);
    } else {
        s_cw_reverse = (cw_reverse != 0);
    }
    /* 速度档位：无记录时用默认值；越界按脏数据钳到"普通" */
    if (nvs_get_u8(s_nvs, KEY_CW_SPEED, &s_cw_speed) != ESP_OK) {
        s_cw_speed = CONFIG_STORE_CW_SPEED_DEFAULT;
    }
    if (s_cw_speed >= CONFIG_STORE_CW_SPEED_COUNT) {
        s_cw_speed = CONFIG_STORE_CW_SPEED_DEFAULT;
    }
    /* 应用列表布局：无记录时用默认值；越界按脏数据钳到默认 */
    if (nvs_get_u8(s_nvs, KEY_APP_LAYOUT, &s_app_layout) != ESP_OK) {
        s_app_layout = CONFIG_STORE_APP_LAYOUT_DEFAULT;
    }
    if (s_app_layout >= CONFIG_STORE_APP_LAYOUT_COUNT) {
        s_app_layout = CONFIG_STORE_APP_LAYOUT_DEFAULT;
    }
    /* 盲操模式：无记录（首次烧录/升级）时默认关闭 */
    uint8_t blind_op = 0;
    if (nvs_get_u8(s_nvs, KEY_BLIND_OP, &blind_op) != ESP_OK) {
        s_blind_op = (CONFIG_STORE_BLIND_OP_DEFAULT != 0);
    } else {
        s_blind_op = (blind_op != 0);
    }
    /* 开发者选项：无记录（首次烧录/升级）时默认关闭 */
    uint8_t touch_test = 0;
    if (nvs_get_u8(s_nvs, KEY_TOUCH_TEST, &touch_test) != ESP_OK) {
        s_touch_test = (CONFIG_STORE_TOUCH_TEST_DEFAULT != 0);
    } else {
        s_touch_test = (touch_test != 0);
    }
    /* 电池健康保护：无记录（首次烧录/升级）时默认关闭（标准 4.2V 满电） */
    uint8_t batt_care = 0;
    if (nvs_get_u8(s_nvs, KEY_BATT_CARE, &batt_care) != ESP_OK) {
        s_batt_care = (CONFIG_STORE_BATT_CARE_DEFAULT != 0);
    } else {
        s_batt_care = (batt_care != 0);
    }
    uint8_t rgain = 1;
    s_replay_gain = (nvs_get_u8(s_nvs, KEY_REPLAY_GAIN, &rgain) != ESP_OK) ? true : (rgain != 0);
    uint8_t dacflt = 0x02;
    s_dac_filter = (nvs_get_u8(s_nvs, KEY_DAC_FILTER, &dacflt) == ESP_OK) ? dacflt : 0x02;
    uint8_t vol_unlock = 0;
    s_volume_unlock = (nvs_get_u8(s_nvs, KEY_VOLUME_UNLOCK, &vol_unlock) == ESP_OK) ? (vol_unlock != 0) : false;
    size_t eq_name_len = sizeof(s_eq_name);
    size_t eq_data_len = sizeof(s_eq_data);
    if (nvs_get_str(s_nvs, KEY_EQ_NAME, s_eq_name, &eq_name_len) == ESP_OK &&
        s_eq_name[0] != '\0' &&
        nvs_get_blob(s_nvs, KEY_EQ_DATA, &s_eq_data, &eq_data_len) == ESP_OK &&
        eq_data_len == sizeof(s_eq_data) && s_eq_data.band_count > 0 &&
        s_eq_data.band_count <= EQ_MAX_BANDS) {
        s_eq_valid = true;
    } else {
        s_eq_name[0] = '\0';
        memset(&s_eq_data, 0, sizeof(s_eq_data));
        s_eq_valid = false;
    }
    for (int i = 0; i < CONFIG_STORE_EQ_CUSTOM_SLOTS; i++) {
        char k[8];
        snprintf(k, sizeof(k), "eq_c%d", i);
        size_t clen = sizeof(eq_preset_t);
        if (nvs_get_blob(s_nvs, k, &s_eq_custom[i], &clen) == ESP_OK &&
            clen == sizeof(eq_preset_t) &&
            s_eq_custom[i].band_count > 0 &&
            s_eq_custom[i].band_count <= EQ_MAX_BANDS) {
            s_eq_custom_valid[i] = true;
        } else {
            memset(&s_eq_custom[i], 0, sizeof(eq_preset_t));
            s_eq_custom_valid[i] = false;
        }
    }
    uint8_t skipsil = 1;
    s_skip_silence = (nvs_get_u8(s_nvs, KEY_SKIP_SILENCE, &skipsil) != ESP_OK) ? true : (skipsil != 0);
    /* 关机前播放状态：无记录（首次烧录/升级）时保持默认 true（自动播放） */
    uint8_t was_play = 1;
    if (nvs_get_u8(s_nvs, KEY_WAS_PLAYING, &was_play) != ESP_OK) {
        s_was_playing = true;
    } else {
        s_was_playing = (was_play != 0);
    }
    /* 上次播放歌曲：valid 标志为 1 才读取下标 */
    uint8_t last_valid = 0;
    if (nvs_get_u8(s_nvs, KEY_LAST_VALID, &last_valid) != ESP_OK || last_valid == 0) {
        s_last_valid = false;
        s_last_pos = 0;
    } else {
        s_last_valid = true;
        if (nvs_get_u32(s_nvs, KEY_LAST_GLOBAL, &s_last_global) != ESP_OK) {
            s_last_global = 0;
        }
        if (nvs_get_u32(s_nvs, KEY_PLAY_POS, &s_last_pos) != ESP_OK) {
            s_last_pos = 0;
        }
    }

    s_inited = true;
    ESP_LOGI(TAG, "config loaded: vol=%u bright=%u loop=%u shuffle=%d "
                  "sleep_def=%u min auto=%d range=%02u-%02u awake=%d screen_off=%u s "
                  "clkwheel=%d(rev=%d spd=%d) touch_test=%d was_playing=%d "
                  "last=%s(global=%u pos=%u) shuf_pos=%s batt_care=%d",
             (unsigned)s_volume, (unsigned)s_brightness, (unsigned)s_loop_mode,
             (int)s_shuffle, (unsigned)s_sleep_default_min, (int)s_sleep_auto,
             (unsigned)s_sleep_range_start, (unsigned)s_sleep_range_end,
             (int)s_sleep_awake, (unsigned)s_screen_off,
             (int)s_click_wheel, (int)s_cw_reverse, (unsigned)s_cw_speed,
             (int)s_touch_test, (int)s_was_playing,
             s_last_valid ? "yes" : "no", (unsigned)s_last_global,
             (unsigned)s_last_pos,
             s_shuf_pos_valid ? "yes" : "no", (int)s_batt_care);
}

uint8_t config_store_get_volume(void)
{
    return s_volume;
}

uint8_t config_store_get_brightness(void)
{
    return s_brightness;
}

uint8_t config_store_get_loop_mode(void)
{
    return s_loop_mode;
}

bool config_store_get_shuffle(void)
{
    return s_shuffle;
}

bool config_store_get_shuffle_pos(uint64_t *pos)
{
    if (!s_shuf_pos_valid) {
        return false;
    }
    if (pos != NULL) {
        *pos = s_shuf_pos;
    }
    return true;
}

uint32_t config_store_get_sleep_default_min(void)
{
    return s_sleep_default_min;
}

config_store_sleep_auto_t config_store_get_sleep_auto_mode(void)
{
    return s_sleep_auto;
}

uint8_t config_store_get_sleep_range_start_hour(void)
{
    return s_sleep_range_start;
}

uint8_t config_store_get_sleep_range_end_hour(void)
{
    return s_sleep_range_end;
}

bool config_store_get_sleep_awake(void)
{
    return s_sleep_awake;
}

uint32_t config_store_get_screen_off_s(void)
{
    return s_screen_off;
}

int config_store_get_tz_offset_min(void)
{
    return s_tz_offset_min;
}

bool config_store_get_time_24h(void)
{
    return s_time_24h;
}

bool config_store_get_click_wheel(void)
{
    return s_click_wheel;
}

bool config_store_get_click_wheel_reverse(void)
{
    return s_cw_reverse;
}

uint8_t config_store_get_click_wheel_speed(void)
{
    return s_cw_speed;
}

uint8_t config_store_get_app_layout(void)
{
    return s_app_layout;
}

bool config_store_get_blind_op(void)
{
    return s_blind_op;
}

bool config_store_get_batt_care(void)
{
    return s_batt_care;
}

bool config_store_get_touch_test(void)
{
    return s_touch_test;
}

bool config_store_get_was_playing(void)
{
    return s_was_playing;
}

bool config_store_get_last_song(uint32_t *global)
{
    if (!s_last_valid) {
        return false;
    }
    if (global != NULL) {
        *global = s_last_global;
    }
    return true;
}

void config_store_set_volume(uint8_t vol)
{
    if (vol > CONFIG_STORE_VOLUME_MAX) {
        vol = CONFIG_STORE_VOLUME_MAX;
    }
    /* 值没变且没有挂着的延迟落盘 → 无事可做；若挂着延迟标记（拖动中刚改过内存），则本次调用正是"立即落盘"的时机，继续往下走 */
    if (vol == s_volume && !s_volume_dirty) {
        return;
    }
    const bool changed = (vol != s_volume);
    s_volume = vol;
    s_volume_dirty = false;   /* 本函数立即落盘 */
    cfg_write_u8(KEY_VOLUME, s_volume);
    if (changed) {
        config_notify();
    }
}

/* 延迟版：只改内存 + 置脏（拖动中每帧调用），落盘交给 flush_pending */
void config_store_set_volume_deferred(uint8_t vol)
{
    if (vol > CONFIG_STORE_VOLUME_MAX) {
        vol = CONFIG_STORE_VOLUME_MAX;
    }
    if (vol == s_volume) {
        return;
    }
    s_volume = vol;
    s_volume_dirty = true;
    s_volume_dirty_us = esp_timer_get_time();
    config_notify();
}

/* 亮度钳位（下限防全黑看不清） */
static uint8_t brightness_clamp(uint8_t brightness)
{
    return (brightness < CONFIG_STORE_BRIGHTNESS_MIN)
               ? (uint8_t)CONFIG_STORE_BRIGHTNESS_MIN
               : brightness;
}

void config_store_set_brightness(uint8_t brightness)
{
    /* 亮度下限：不允许存到 CONFIG_STORE_BRIGHTNESS_MIN 以下（防全黑看不清） */
    brightness = brightness_clamp(brightness);
    if (brightness == s_brightness && !s_bright_dirty) {
        return;
    }
    const bool changed = (brightness != s_brightness);
    s_brightness = brightness;
    s_bright_dirty = false;   /* 本函数立即落盘 */
    cfg_write_u8(KEY_BRIGHTNESS, brightness);
    if (changed) {
        config_notify();
    }
}

/* 延迟版：只改内存 + 置脏（亮度条拖动中调用），落盘交给 flush_pending */
void config_store_set_brightness_deferred(uint8_t brightness)
{
    brightness = brightness_clamp(brightness);
    if (brightness == s_brightness) {
        return;
    }
    s_brightness = brightness;
    s_bright_dirty = true;
    s_bright_dirty_us = esp_timer_get_time();
    config_notify();
}

/* 把延迟落盘的字段写入 NVS
   ⚠ 必须在栈位于内部 RAM 的任务里调用 写 flash 会关外部缓存 */
void config_store_flush_pending(bool force)
{
    const int64_t now = esp_timer_get_time();

    if (s_bright_dirty &&
        (force || (now - s_bright_dirty_us) >= CONFIG_STORE_FLUSH_QUIET_US)) {
        /* 先清标志再写：写的过程中若有新的 deferred 调用，会重新置脏，下一轮再写，不会丢 */
        s_bright_dirty = false;
        ESP_LOGI(TAG, "flush deferred brightness=%u (%s)",
                 (unsigned)s_brightness, force ? "force" : "quiet");
        cfg_write_u8(KEY_BRIGHTNESS, s_brightness);
    }

    if (s_volume_dirty &&
        (force || (now - s_volume_dirty_us) >= CONFIG_STORE_FLUSH_QUIET_US)) {
        s_volume_dirty = false;
        ESP_LOGI(TAG, "flush deferred volume=%u (%s)",
                 (unsigned)s_volume, force ? "force" : "quiet");
        cfg_write_u8(KEY_VOLUME, s_volume);
    }
}

void config_store_set_loop_mode(uint8_t mode)
{
    if (mode == s_loop_mode) {
        return;
    }
    s_loop_mode = mode;
    cfg_write_u8(KEY_LOOP_MODE, mode);
    config_notify();
}

void config_store_set_shuffle(bool on)
{
    if (on == s_shuffle) {
        return;
    }
    s_shuffle = on;
    cfg_write_u8(KEY_SHUFFLE, on ? 1 : 0);
    config_notify();
}

void config_store_set_shuffle_pos(uint64_t pos)
{
    /* 值+有效标志都没变就直接返回：暂停/关机会反复调本接口，没必要每次重写 NVS */
    if (s_shuf_pos_valid && s_shuf_pos == pos) {
        return;
    }
    s_shuf_pos = pos;
    s_shuf_pos_valid = true;

    /* 64 位位置拆成高低两个 u32 存入 NVS，一次提交。*/
    cfg_set_u32(KEY_SHUFFLE_POS_HI, (uint32_t)(pos >> 32));
    cfg_set_u32(KEY_SHUFFLE_POS_LO, (uint32_t)(pos & 0xFFFFFFFFu));
    cfg_set_u8(KEY_SHUFFLE_POS_VAL, 1u);
    cfg_commit();
    /* 内部状态（随机序列现场），UI 不展示，无需通知回调 */
}

void config_store_set_sleep_default_min(uint32_t minutes)
{
    if (minutes == s_sleep_default_min) {
        return;
    }
    s_sleep_default_min = minutes;
    cfg_write_u32(KEY_SLEEP_DEFAULT, minutes);
    config_notify();
}

void config_store_set_sleep_auto_mode(config_store_sleep_auto_t mode)
{
    if (mode >= CONFIG_STORE_SLEEP_AUTO_COUNT) {
        mode = CONFIG_STORE_SLEEP_AUTO_OFF;
    }
    if (mode == s_sleep_auto) {
        return;
    }
    s_sleep_auto = mode;
    cfg_write_u8(KEY_SLEEP_AUTO, (uint8_t)mode);
    config_notify();
}

void config_store_set_sleep_range_hours(uint8_t start_hour, uint8_t end_hour)
{
    if (start_hour > 23) {
        start_hour = 23;
    }
    if (end_hour > 23) {
        end_hour = 23;
    }
    if (start_hour == end_hour) {
        /* 时间段不可为空：结束小时后移一小时（允许跨零点，如 23 → 0） */
        end_hour = (uint8_t)((start_hour + 1) % 24);
    }
    if (start_hour == s_sleep_range_start && end_hour == s_sleep_range_end) {
        return;
    }
    s_sleep_range_start = start_hour;
    s_sleep_range_end = end_hour;
    cfg_write_u8(KEY_SLEEP_RANGE_S, start_hour);
    cfg_write_u8(KEY_SLEEP_RANGE_E, end_hour);
    config_notify();
}

void config_store_set_sleep_awake(bool on)
{
    if (on == s_sleep_awake) {
        return;
    }
    s_sleep_awake = on;
    cfg_write_u8(KEY_SLEEP_AWAKE, on ? 1 : 0);
    config_notify();
}

void config_store_set_screen_off_s(uint32_t seconds)
{
    /* 收敛到合理范围：5 秒 ~ 1 小时；0 表示不自动息屏 */
    if (seconds != 0) {
        if (seconds < 5) seconds = 5;
        if (seconds > 3600) seconds = 3600;
    }
    if (seconds == s_screen_off) {
        return;
    }
    s_screen_off = seconds;
    cfg_write_u32(KEY_SCREEN_OFF, seconds);
    config_notify();
}

void config_store_set_tz_offset_min(int minutes)
{
    /* 收敛到 UTC-12:00 ~ UTC+14:00，并按 15 分钟取整（与滚轮档位一致） */
    if (minutes < CONFIG_STORE_TZ_OFFSET_MIN) {
        minutes = CONFIG_STORE_TZ_OFFSET_MIN;
    }
    if (minutes > CONFIG_STORE_TZ_OFFSET_MAX) {
        minutes = CONFIG_STORE_TZ_OFFSET_MAX;
    }
    minutes = (minutes >= 0) ? ((minutes + 7) / 15 * 15)
                             : -(((-minutes) + 7) / 15 * 15);
    if (minutes == s_tz_offset_min) {
        return;
    }
    s_tz_offset_min = minutes;
    cfg_write_u32(KEY_TZ_OFFSET, (uint32_t)(minutes + 1440));
    config_notify();
}

void config_store_set_time_24h(bool on)
{
    if (on == s_time_24h) {
        return;
    }
    s_time_24h = on;
    cfg_write_u8(KEY_TIME_24H, on ? 1 : 0);
    /* 通知回调：状态栏/下拉栏的时钟立即按新制式刷新，不必等下一次 1s 定时 */
    config_notify();
}

/* 开发者选项 setter：只写内存 + NVS，不通知回调——开关是"开机检查、重启生效"的启动项… */

void config_store_set_touch_test(bool on)
{
    if (on == s_touch_test) {
        return;
    }
    s_touch_test = on;
    cfg_write_u8(KEY_TOUCH_TEST, on ? 1 : 0);
}

/* 电池健康保护（设置菜单「电源选项」）：只存 NVS，不通知回调——页面自身的状态文字由点击回调就地刷新；PMU 的 CV 写入由调用方随后 */
void config_store_set_batt_care(bool on)
{
    if (on == s_batt_care) {
        return;
    }
    s_batt_care = on;
    cfg_write_u8(KEY_BATT_CARE, on ? 1 : 0);
}

/* 虚拟 ClickWheel 开关：立即生效（UI 侧回调隐藏/显示速滑按钮），故通知回调 */
void config_store_set_click_wheel(bool on)
{
    if (on == s_click_wheel) {
        return;
    }
    s_click_wheel = on;
    cfg_write_u8(KEY_CLICK_WHEEL, on ? 1 : 0);
    config_notify();
}

/* 滑动方向（true=反转）：立即生效（UI 侧回调 click_wheel_set_reverse），通知回调 */
void config_store_set_click_wheel_reverse(bool reverse)
{
    if (reverse == s_cw_reverse) {
        return;
    }
    s_cw_reverse = reverse;
    cfg_write_u8(KEY_CW_REVERSE, reverse ? 1 : 0);
    config_notify();
}

/* 速度档位（普通/快速/极速）：立即生效（UI 侧回调 click_wheel_set_speed），通知回调 */
void config_store_set_click_wheel_speed(uint8_t speed)
{
    if (speed >= CONFIG_STORE_CW_SPEED_COUNT) {
        speed = CONFIG_STORE_CW_SPEED_DEFAULT;   /* 越界钳到"普通" */
    }
    if (speed == s_cw_speed) {
        return;
    }
    s_cw_speed = speed;
    cfg_write_u8(KEY_CW_SPEED, speed);
    config_notify();
}

/* 应用列表布局（列表式/网格式）：立即生效（app_list 监听重建），通知回调 */
void config_store_set_app_layout(uint8_t layout)
{
    if (layout >= CONFIG_STORE_APP_LAYOUT_COUNT) {
        layout = CONFIG_STORE_APP_LAYOUT_DEFAULT;
    }
    if (layout == s_app_layout) {
        return;
    }
    s_app_layout = layout;
    cfg_write_u8(KEY_APP_LAYOUT, layout);
    config_notify();
}

/* 盲操模式开关：下次息屏生效（power_service 息屏时读取），通知回调 */
void config_store_set_blind_op(bool on)
{
    if (on == s_blind_op) {
        return;
    }
    s_blind_op = on;
    cfg_write_u8(KEY_BLIND_OP, on ? 1 : 0);
    config_notify();
}

void config_store_set_was_playing(bool playing)
{
    if (playing == s_was_playing) {
        return;
    }
    s_was_playing = playing;
    cfg_write_u8(KEY_WAS_PLAYING, playing ? 1 : 0);
}

void config_store_set_last_song(uint32_t global)
{
    /* 值+有效标志都没变就直接返回：暂停/关机会反复调本接口，没必要每次重写 NVS */
    if (s_last_valid && s_last_global == global) {
        return;
    }
    s_last_global = global;
    s_last_valid = true;

    /* 歌曲下标 + valid 标志一次提交；位置类记录无 UI 展示，不通知回调 */
    cfg_set_u32(KEY_LAST_GLOBAL, global);
    cfg_set_u8(KEY_LAST_VALID, 1u);
    cfg_commit();
}

void config_store_reset_position(void)
{
    /* 内存标志全部置"无记录"，下次开机走"从第一首/重新随机"分支 */
    s_last_valid = false;
    s_last_global = 0;
    s_shuf_pos_valid = false;
    s_shuf_pos = 0;
    /* 只把 valid 标志写 0；旧值保留可在误操作后人工找回，不影响行为 */
    s_last_pos = 0;
    cfg_set_u8(KEY_LAST_VALID, 0u);
    cfg_set_u8(KEY_SHUFFLE_POS_VAL, 0u);
    cfg_set_u32(KEY_PLAY_POS, 0u);
    cfg_commit();
    ESP_LOGI(TAG, "position reset: last song & shuffle pos cleared");
}

void config_store_register_cb(config_store_cb_t cb, void *ctx)
{
    if (cb == NULL || s_cb_count >= CONFIG_STORE_MAX_CB) {
        return;
    }
    /* 同名回调+上下文重复注册：覆盖旧项，避免重复通知 */
    for (uint8_t i = 0; i < s_cb_count; i++) {
        if (s_cbs[i].cb == cb && s_cbs[i].ctx == ctx) {
            return;
        }
    }
    s_cbs[s_cb_count].cb = cb;
    s_cbs[s_cb_count].ctx = ctx;
    s_cb_count++;
}

/* ------------------------------------------------------------------ */
/* 播放进度（秒）                                                      */
/* ------------------------------------------------------------------ */

uint32_t config_store_get_last_pos(void)
{
    return s_last_pos;
}

void config_store_set_last_pos(uint32_t seconds)
{
    if (seconds == s_last_pos) {
        return;
    }
    s_last_pos = seconds;
    cfg_write_u32(KEY_PLAY_POS, seconds);
}

/* ------------------------------------------------------------------ */
/* 通用键值配置（app 用）                                               */
/* ------------------------------------------------------------------ */

static bool cfg_key_valid(const char *key)
{
    if (key == NULL) {
        return false;
    }
    const size_t n = strlen(key);
    if (n == 0 || n > 15) {
        ESP_LOGE(TAG, "invalid config key \"%s\" (must be 1..15 chars)",
                 key != NULL ? key : "");
        return false;
    }
    return true;
}

bool config_store_has(const char *key)
{
    if (s_nvs == 0 || !cfg_key_valid(key)) {
        return false;
    }
    nvs_type_t type;
    return nvs_find_key(s_nvs, key, &type) == ESP_OK;
}

bool config_store_get_int(const char *key, int32_t *out, int32_t def)
{
    if (out != NULL) {
        *out = def;
    }
    if (s_nvs == 0 || out == NULL || !cfg_key_valid(key)) {
        return false;
    }
    int32_t v = 0;
    if (nvs_get_i32(s_nvs, key, &v) != ESP_OK) {
        return false;
    }
    *out = v;
    return true;
}

void config_store_set_int(const char *key, int32_t value)
{
    if (s_nvs == 0 || !cfg_key_valid(key)) {
        return;
    }
    int32_t old = 0;
    if (nvs_get_i32(s_nvs, key, &old) == ESP_OK && old == value) {
        return;
    }
    if (nvs_set_i32(s_nvs, key, value) == ESP_OK) {
        cfg_commit();
        config_notify();
    }
}

bool config_store_get_bool(const char *key, bool def)
{
    int32_t v = def ? 1 : 0;
    config_store_get_int(key, &v, def ? 1 : 0);
    return v != 0;
}

void config_store_set_bool(const char *key, bool value)
{
    config_store_set_int(key, value ? 1 : 0);
}

bool config_store_get_str(const char *key, char *out, size_t len,
                          const char *def)
{
    if (out == NULL || len == 0) {
        return false;
    }
    if (s_nvs == 0 || !cfg_key_valid(key)) {
        if (def != NULL) {
            snprintf(out, len, "%s", def);
        } else {
            out[0] = '\0';
        }
        return false;
    }
    size_t need = len;
    if (nvs_get_str(s_nvs, key, out, &need) != ESP_OK) {
        if (def != NULL) {
            snprintf(out, len, "%s", def);
        } else {
            out[0] = '\0';
        }
        return false;
    }
    return true;
}

void config_store_set_str(const char *key, const char *value)
{
    if (s_nvs == 0 || value == NULL || !cfg_key_valid(key)) {
        return;
    }
    if (nvs_set_str(s_nvs, key, value) == ESP_OK) {
        cfg_commit();
        config_notify();
    }
}

bool config_store_get_blob(const char *key, void *out, size_t *len)
{
    if (s_nvs == 0 || out == NULL || len == NULL || !cfg_key_valid(key)) {
        return false;
    }
    size_t need = *len;
    if (nvs_get_blob(s_nvs, key, out, &need) != ESP_OK) {
        return false;
    }
    *len = need;
    return true;
}

void config_store_set_blob(const char *key, const void *data, size_t len)
{
    if (s_nvs == 0 || data == NULL || len == 0 || !cfg_key_valid(key)) {
        return;
    }
    if (nvs_set_blob(s_nvs, key, data, len) == ESP_OK) {
        cfg_commit();
        config_notify();
    }
}

void config_store_erase(const char *key)
{
    if (s_nvs == 0 || !cfg_key_valid(key)) {
        return;
    }
    if (nvs_erase_key(s_nvs, key) == ESP_OK) {
        cfg_commit();
        config_notify();
    }
}

bool config_store_get_replay_gain(void) { return s_replay_gain; }

void config_store_set_replay_gain(bool on)
{
    if (s_replay_gain == on) return;
    s_replay_gain = on;
    if (cfg_set_u8(KEY_REPLAY_GAIN, on ? 1 : 0) == ESP_OK) {
        cfg_commit();
    }
    config_notify();
}

uint8_t config_store_get_dac_filter(void) { return s_dac_filter; }

void config_store_set_dac_filter(uint8_t filter)
{
    if (s_dac_filter == filter) return;
    s_dac_filter = filter;
    if (cfg_set_u8(KEY_DAC_FILTER, filter) == ESP_OK) {
        cfg_commit();
    }
    config_notify();
}

bool config_store_get_volume_unlock(void) { return s_volume_unlock; }

void config_store_set_volume_unlock(bool unlock)
{
    if (s_volume_unlock == unlock) return;
    s_volume_unlock = unlock;
    if (cfg_set_u8(KEY_VOLUME_UNLOCK, unlock ? 1 : 0) == ESP_OK) {
        cfg_commit();
    }
    config_notify();
}

bool config_store_get_eq(char *name_out, size_t name_size, eq_preset_t *preset_out)
{
    cfg_lock();
    if (!s_eq_valid) {
        cfg_unlock();
        if (name_out != NULL && name_size > 0) name_out[0] = '\0';
        if (preset_out != NULL) memset(preset_out, 0, sizeof(*preset_out));
        return false;
    }
    if (name_out != NULL && name_size > 0) {
        snprintf(name_out, name_size, "%s", s_eq_name);
    }
    if (preset_out != NULL) {
        *preset_out = s_eq_data;
    }
    cfg_unlock();
    return true;
}

void config_store_set_eq(const char *name, const eq_preset_t *preset)
{
    cfg_lock();
    if (name == NULL || name[0] == '\0' || preset == NULL ||
        preset->band_count == 0 || preset->band_count > EQ_MAX_BANDS) {
        s_eq_valid = false;
        s_eq_name[0] = '\0';
        memset(&s_eq_data, 0, sizeof(s_eq_data));
        if (s_nvs != 0) {
            nvs_erase_key(s_nvs, KEY_EQ_NAME);
            nvs_erase_key(s_nvs, KEY_EQ_DATA);
            cfg_commit();
        }
        cfg_unlock();
        config_notify();
        return;
    }
    snprintf(s_eq_name, sizeof(s_eq_name), "%s", name);
    s_eq_data = *preset;
    s_eq_valid = true;
    if (s_nvs != 0 &&
        nvs_set_str(s_nvs, KEY_EQ_NAME, s_eq_name) == ESP_OK &&
        nvs_set_blob(s_nvs, KEY_EQ_DATA, &s_eq_data, sizeof(s_eq_data)) == ESP_OK) {
        cfg_commit();
    }
    cfg_unlock();
    config_notify();
}

bool config_store_get_custom_eq(int slot, eq_preset_t *preset_out)
{
    cfg_lock();
    if (slot < 0 || slot >= CONFIG_STORE_EQ_CUSTOM_SLOTS || !s_eq_custom_valid[slot]) {
        cfg_unlock();
        if (preset_out != NULL) memset(preset_out, 0, sizeof(*preset_out));
        return false;
    }
    if (preset_out != NULL) *preset_out = s_eq_custom[slot];
    cfg_unlock();
    return true;
}

void config_store_set_custom_eq(int slot, const eq_preset_t *preset)
{
    if (slot < 0 || slot >= CONFIG_STORE_EQ_CUSTOM_SLOTS) return;
    char k[8];
    snprintf(k, sizeof(k), "eq_c%d", slot);
    cfg_lock();
    if (preset == NULL || preset->band_count == 0 || preset->band_count > EQ_MAX_BANDS) {
        s_eq_custom_valid[slot] = false;
        memset(&s_eq_custom[slot], 0, sizeof(eq_preset_t));
        if (s_nvs != 0) {
            nvs_erase_key(s_nvs, k);
            cfg_commit();
        }
        cfg_unlock();
        config_notify();
        return;
    }
    s_eq_custom[slot] = *preset;
    s_eq_custom_valid[slot] = true;
    if (s_nvs != 0 && nvs_set_blob(s_nvs, k, &s_eq_custom[slot], sizeof(eq_preset_t)) == ESP_OK) {
        cfg_commit();
    }
    cfg_unlock();
    config_notify();
}

bool config_store_get_skip_silence(void) { return s_skip_silence; }

void config_store_set_skip_silence(bool on)
{
    if (s_skip_silence == on) return;
    s_skip_silence = on;
    if (cfg_set_u8(KEY_SKIP_SILENCE, on ? 1 : 0) == ESP_OK) {
        cfg_commit();
    }
    config_notify();
}
