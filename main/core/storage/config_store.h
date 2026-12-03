#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/hardware/audio/eq.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 用户配置存储（NVS 封装） */

/** 各配置项默认值 */
#define CONFIG_STORE_VOLUME_DEFAULT     20u  /* 音量档位默认（NVS 无设置时） */
#define CONFIG_STORE_VOLUME_MIN         0u   /* 0 = 静音 */
#define CONFIG_STORE_VOLUME_MAX         30u  /* 上限：1~30 线性映射 20%~80% */
#define CONFIG_STORE_BRIGHTNESS_DEFAULT 0xFFu
#define CONFIG_STORE_BRIGHTNESS_MIN     16u  /* 亮度下限（0~255 总量程）：防止屏幕完全看不清 */
#define CONFIG_STORE_LOOP_DEFAULT       2u   /* PLAYER_LOOP_LIST */
#define CONFIG_STORE_SLEEP_DEFAULT_MIN  45u
#define CONFIG_STORE_SLEEP_AUTO_OFF_DEFAULT 0u  /* 开机默认不自动开启睡眠定时 */
#define CONFIG_STORE_SLEEP_RANGE_START_DEFAULT 22u  /* 时间段默认 22:00 */
#define CONFIG_STORE_SLEEP_RANGE_END_DEFAULT    6u  /* 时间段默认到 06:00（跨零点） */
#define CONFIG_STORE_SLEEP_AWAKE_DEFAULT 1u   /* 睡眠清醒感知默认开启（NightPlayer 行为） */
#define CONFIG_STORE_SCREEN_OFF_DEFAULT 30u  /* 自动息屏超时默认 30 秒 */
/* 时区（UTC 偏移，单位分钟）：默认 +480 = UTC+8（北京时间） */
#define CONFIG_STORE_TZ_OFFSET_DEFAULT  480
#define CONFIG_STORE_TZ_OFFSET_MIN     (-720)   /* UTC-12:00 */
#define CONFIG_STORE_TZ_OFFSET_MAX      840     /* UTC+14:00 */
#define CONFIG_STORE_CLICK_WHEEL_DEFAULT 1u  /* 虚拟 ClickWheel 默认启用 */
#define CONFIG_STORE_CW_REVERSE_DEFAULT  0u  /* 滑动方向默认"正常"（顺时针向下滚） */
#define CONFIG_STORE_CW_SPEED_DEFAULT    0u  /* 速度档位默认"普通"（圈数不折减） */
#define CONFIG_STORE_APP_LAYOUT_DEFAULT  1u  /* 应用列表布局默认"网格式" */
#define CONFIG_STORE_BLIND_OP_DEFAULT    0u  /* 盲操模式默认关 */

/** 虚拟 ClickWheel 速度档位（NVS 配置 clkwheel_spd）
 *  ⚠ 数值必须与 `core/ui/click_wheel.h` 的 `CLICK_WHEEL_SPEED_*` 一致 */
typedef enum {
    CONFIG_STORE_CW_SPEED_NORMAL = 0,  /* 普通：圈数按模型原值（不计算） */
    CONFIG_STORE_CW_SPEED_FAST   = 1,  /* 快速：圈数 × 0.75 */
    CONFIG_STORE_CW_SPEED_TURBO  = 2,  /* 极速：圈数 × 0.50 */
    CONFIG_STORE_CW_SPEED_COUNT  = 3,
} config_store_cw_speed_t;

/** 应用列表布局（NVS 配置 app_layout） */
typedef enum {
    CONFIG_STORE_APP_LAYOUT_LIST = 0,  /* 列表式：每行圆形图标 + 右侧标签 */
    CONFIG_STORE_APP_LAYOUT_GRID = 1,  /* 网格式：3 列圆形图标 + 下方标签 */
    CONFIG_STORE_APP_LAYOUT_COUNT = 2,
} config_store_app_layout_t;

/** 睡眠定时「开机自动开启」模式（NVS 键 sleepauto） */
typedef enum {
    CONFIG_STORE_SLEEP_AUTO_OFF   = 0,  /* 总是关闭：开机不自动开启定时 */
    CONFIG_STORE_SLEEP_AUTO_RANGE = 1,  /* 按时间段：开机时在时间段内才开启 */
    CONFIG_STORE_SLEEP_AUTO_ALWAYS = 2, /* 总是开启：每次开机都开启 */
    CONFIG_STORE_SLEEP_AUTO_COUNT = 3,
} config_store_sleep_auto_t;
#define CONFIG_STORE_TOUCH_TEST_DEFAULT   0u  /* 触摸测试白点默认关（开发者选项开启） */
#define CONFIG_STORE_BATT_CARE_DEFAULT    0u  /* 电池健康保护默认关（标准 4.2V 满电） */
#define CONFIG_STORE_TIME_24H_DEFAULT     1u  /* 时间显示默认 24 小时制 */

/** 配置变更回调（由 config_store_notify_dispatch 在 LVGL 任务上下文派发） */
typedef void (*config_store_cb_t)(void *ctx);

/** 初始化配置存储：打开 NVS 并加载全部配置到内存 */
void config_store_init(void);

/* ---------- 读取（内存值，开机时已从 NVS 加载） ---------- */

/** @brief 当前音量档位（0~30，0=静音） */
uint8_t config_store_get_volume(void);

/** @brief 当前亮度（0~255） */
uint8_t config_store_get_brightness(void);

/** @brief 当前循环模式（uint8，取值对应 player_loop_mode_t） */
uint8_t config_store_get_loop_mode(void);

/** @brief 随机播放开关（true=随机播放，false=顺序播放） */
bool config_store_get_shuffle(void);

/** 读取保存的随机播放位置（无限随机序列的逻辑位置） */
bool config_store_get_shuffle_pos(uint64_t *pos);

/** @brief 睡眠定时的默认时长（分钟，0=无默认）；是否自动开启由 sleep_auto 决定 */
uint32_t config_store_get_sleep_default_min(void);

/** @brief 睡眠定时「开机自动开启」模式（总是关闭 / 按时间段 / 总是开启） */
config_store_sleep_auto_t config_store_get_sleep_auto_mode(void);

/** @brief 睡眠定时时间段-开始小时（0~23；仅「按时间段」模式生效） */
uint8_t config_store_get_sleep_range_start_hour(void);

/** @brief 睡眠定时时间段-结束小时（0~23；左闭右开，可与开始小时构成跨零点区间） */
uint8_t config_store_get_sleep_range_end_hour(void);

/** @brief 睡眠定时清醒感知开关（true=切歌/调音量等动作按 NightPlayer 算法加时） */
bool config_store_get_sleep_awake(void);

/** @brief 自动息屏超时（秒，0=不自动息屏；默认 30） */
uint32_t config_store_get_screen_off_s(void);

/** 时区（UTC 偏移，单位分钟；默认 +480 = UTC+8） */
int config_store_get_tz_offset_min(void);

/** @brief 虚拟 ClickWheel 速滑按钮开关（true=长列表显示速滑按钮；默认开） */
bool config_store_get_click_wheel(void);

/** @brief 虚拟 ClickWheel 滑动方向（true=反转：顺时针向上滚；默认正常） */
bool config_store_get_click_wheel_reverse(void);

/** @brief 虚拟 ClickWheel 速度档位（取值见 config_store_cw_speed_t，默认普通） */
uint8_t config_store_get_click_wheel_speed(void);

/** @brief 应用列表布局（取值见 config_store_app_layout_t，默认网格式） */
uint8_t config_store_get_app_layout(void);

/** @brief 盲操模式开关（true=息屏下触摸手势控制播放；默认关） */
bool config_store_get_blind_op(void);

/** @brief 触摸测试白点开关（true=开机创建跟随手指的白色圆点；默认关） */
bool config_store_get_touch_test(void);

/** 电池健康保护开关（true=软件限充到约 4.1V（CV 仍 4.2V）；默认关） */
bool config_store_get_batt_care(void);

/** @brief 时间显示是否 24 小时制（true=24h，默认；false=12h，不显示上下午） */
bool config_store_get_time_24h(void);

/** 关机前是否在播放 true=播放中，开机自动续播；false=已暂停/停止 */
bool config_store_get_was_playing(void);

/** 读取上次播放歌曲（只记歌曲，不记秒数位置） */
bool config_store_get_last_song(uint32_t *global);

/* ---------- 写入（更新内存 + 写 NVS + 通知变更回调） ---------- */

/** @brief 设置音量档位并持久化（0~30，0=静音，越界自动钳位） */
void config_store_set_volume(uint8_t vol);

/** @brief 设置亮度并持久化（0~255，低于 CONFIG_STORE_BRIGHTNESS_MIN 自动钳位） */
void config_store_set_brightness(uint8_t brightness);

/* 延迟落盘（高频 UI 调节专用，见 NVS_WRITE_BUDGET.md） */

/** 设置亮度：只改内存 + 通知，不写 NVS（高频拖动专用） */
void config_store_set_brightness_deferred(uint8_t brightness);

/** 设置音量：只改内存 + 通知，不写 NVS（高频拖动专用） */
void config_store_set_volume_deferred(uint8_t vol);

/** 把“延迟落盘”的字段写入 NVS（亮度和音量） */
void config_store_flush_pending(bool force);

/** @brief 设置循环模式并持久化（uint8，对应 player_loop_mode_t） */
void config_store_set_loop_mode(uint8_t mode);

/** @brief 设置随机播放开关并持久化 */
void config_store_set_shuffle(bool on);

/** 保存随机播放位置并持久化（由 player_controller 调用） */
void config_store_set_shuffle_pos(uint64_t pos);

/** 设置睡眠定时的默认时长并持久化（分钟，0=关闭） */
void config_store_set_sleep_default_min(uint32_t minutes);

/** @brief 设置睡眠定时「开机自动开启」模式并持久化 */
void config_store_set_sleep_auto_mode(config_store_sleep_auto_t mode);

/** 设置睡眠定时时间段的开始/结束小时并持久化 */
void config_store_set_sleep_range_hours(uint8_t start_hour, uint8_t end_hour);

/** @brief 设置睡眠清醒感知开关并持久化 */
void config_store_set_sleep_awake(bool on);

/** @brief 设置自动息屏超时并持久化（秒，自动收敛到 5~3600，0=不自动息屏） */
void config_store_set_screen_off_s(uint32_t seconds);

/** 设置时区偏移并持久化（分钟，自动收敛到 -720~840，按 15 分钟取整） */
void config_store_set_tz_offset_min(int minutes);

/** 设置虚拟 ClickWheel 开关并持久化（设置菜单 → 虚拟 ClickWheel 子页） */
void config_store_set_click_wheel(bool on);

/** 设置虚拟 ClickWheel 滑动方向并持久化（true=反转） */
void config_store_set_click_wheel_reverse(bool reverse);

/** 设置虚拟 ClickWheel 速度档位并持久化取值见 config_store_cw_speed_t */
void config_store_set_click_wheel_speed(uint8_t speed);

/** 设置应用列表布局并持久化（取值见 config_store_app_layout_t） */
void config_store_set_app_layout(uint8_t layout);

/** 设置盲操模式开关并持久化（设置菜单「盲操模式」子页） */
void config_store_set_blind_op(bool on);

/** 设置触摸测试白点开关并持久化开发者选项；开机检查，重启生效 */
void config_store_set_touch_test(bool on);

/** 设置电池健康保护开关并持久化（设置菜单「电源选项」） */
void config_store_set_batt_care(bool on);

/** 回放增益开关（默认开） */
bool config_store_get_replay_gain(void);
void config_store_set_replay_gain(bool on);

/** DAC 过采样滤波器（默认 0x02 = FAST_LL） */
uint8_t config_store_get_dac_filter(void);
void config_store_set_dac_filter(uint8_t filter);

/** 解除音量限制（默认关） */
bool config_store_get_volume_unlock(void);
void config_store_set_volume_unlock(bool unlock);

/** EQ 预设名称与参数（无 EQ 时返回 false，name_out 置空） */
bool config_store_get_eq(char *name_out, size_t name_size, eq_preset_t *preset_out);
void config_store_set_eq(const char *name, const eq_preset_t *preset);

/** 机内自定义 EQ 槽位（0..2） */
#define CONFIG_STORE_EQ_CUSTOM_SLOTS 3
bool config_store_get_custom_eq(int slot, eq_preset_t *preset_out);
void config_store_set_custom_eq(int slot, const eq_preset_t *preset);

/** 无缝播放：跳过歌曲首尾静音片段（默认开） */
bool config_store_get_skip_silence(void);
void config_store_set_skip_silence(bool on);

/** @brief 设置时间显示制式并持久化（true=24h，false=12h；状态栏/下拉栏立即刷新） */
void config_store_set_time_24h(bool on);

/** 设置关机前播放状态并持久化由 player_controller 在伪关机保存 */
void config_store_set_was_playing(bool playing);

/** 保存上次播放歌曲并持久化（由 player_controller 调用） */
void config_store_set_last_song(uint32_t global);

/** 清除"上次播放位置"与"随机播放位置"记录 failsafe 界面"重置歌曲位置" */
void config_store_reset_position(void);

/** 是否有尚未派发的配置变更通知（调试/可选查询用） */
bool config_store_notify_pending(void);

/** 派发待处理的配置变更通知（必须在 LVGL 任务上下文调用） */
void config_store_notify_dispatch(void);

/** 注册配置变更回调（最多 6 个，重复注册会覆盖同名项） */
void config_store_register_cb(config_store_cb_t cb, void *ctx);

/* ---------------- 通用键值配置（app 用，持久化在 NVS） ----------------
 * 键名 ≤15 字符；建议用短前缀：wifi_ssid / music_pos ...
 * 小配置放 NVS；大文件（播放列表、封面缓存）放 TF/pldata，不要塞这里。
 */

/** 键是否存在 */
bool config_store_has(const char *key);

/** 读取 int32（不存在时返回 def 并返回 false） */
bool config_store_get_int(const char *key, int32_t *out, int32_t def);
void config_store_set_int(const char *key, int32_t value);

/** 读取字符串（不存在时拷贝 def，返回 false；out 始终 NUL 结尾） */
bool config_store_get_str(const char *key, char *out, size_t len,
                          const char *def);
void config_store_set_str(const char *key, const char *value);

/** 读取 blob（*len 输入缓冲大小，输出实际长度） */
bool config_store_get_blob(const char *key, void *out, size_t *len);
void config_store_set_blob(const char *key, const void *data, size_t len);

/** 删除键（不存在也返回成功） */
void config_store_erase(const char *key);

/** 通用 getter 的便捷布尔封装（存为 int32 0/1） */
bool config_store_get_bool(const char *key, bool def);
void config_store_set_bool(const char *key, bool value);

/* ---------------- 播放进度续播（秒） ---------------- */
uint32_t config_store_get_last_pos(void);
void config_store_set_last_pos(uint32_t seconds);

#ifdef __cplusplus
}
#endif