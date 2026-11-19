# SakuraPod 统一 API（core/api/pod.h）

应用只 include 一个头文件：

```c
#include "core/api/pod.h"
```

## 线程模型

| API | 可在哪些任务调用 | 说明 |
|---|---|---|
| `pod_power_*` | 任意任务 | 读缓存快照，不做 I2C |
| `pod_time_*` | 任意任务 | 读 RTC，短 I2C 事务 |
| `pod_fs_*` | 任意任务 | VFS/FATFS，线程安全 |
| `pod_audio_*` | 任意任务 | 内部串行化，首次调用懒加载 |
| `pod_ui_*` | **仅 LVGL 任务（持锁）** | 操作 lv_obj |

约定：所有 getter 不分配内存、不阻塞；需要缓冲区的接口由调用方提供。

## 电源 / 电池

```c
typedef struct {
    uint8_t percent;   // 0..100，0xFF = 未知
    uint16_t vbat_mv;
    bool charging;
    bool vbus;
    bool present;
} pod_battery_t;

esp_err_t pod_power_init(void);                 // 触摸 I2C0 就绪后调用，幂等
bool      pod_power_battery(pod_battery_t *out); // O(1) 缓存读取
void      pod_power_subscribe(cb, ctx);          // 5s 一次
esp_err_t pod_power_off(void);                   // 软件关机（先自行停播/落盘）
```

AXP2101 在 I2C0（0x34），电量 = E-Gauge 与电压 OCV 融合，充电阶段来自 0x01。

## 音频

```c
esp_err_t pod_audio_init(void);        // 懒加载 I2S1 + CS43131
bool      pod_audio_ready(void);
esp_err_t pod_audio_set_volume(uint8_t level);   // 0..30，持久化
uint8_t   pod_audio_volume(void);
esp_err_t pod_audio_beep(uint16_t hz, uint16_t ms);
esp_err_t pod_audio_play(const char *path);      // mp3/flac/ogg
void      pod_audio_pause/resume/stop/next/prev(void);
void      pod_audio_status(pod_audio_status_t *out);
```

内存：PCM 环形 16KB 在 PSRAM；I2S DMA 约 16KB 内部 RAM（懒加载后才占）；
解码任务栈 64KB 在 PSRAM；解码 stdio 缓冲 16KB（MP3/FLAC）/64KB（OGG）在 PSRAM。

## 文件系统

```c
esp_err_t   pod_fs_init(void);      // 挂载 /sdcard（幂等，无卡返回错误）
bool        pod_fs_ready(void);
const char *pod_fs_root(void);
esp_err_t   pod_fs_rescan(void);    // 标记播放列表失效，下次打开音乐重扫

typedef struct { char name[256]; bool is_dir; uint64_t size; } pod_file_t;

pod_dir_t *pod_dir_open(const char *path);      // 相对 /sdcard 或绝对路径
int        pod_dir_read(pod_dir_t *, pod_file_t *);
void       pod_dir_close(pod_dir_t *);
int        pod_fs_list(const char *path, pod_file_t *out, int max);
```

## 时间

```c
typedef struct { uint16_t year; uint8_t month, day, hour, minute, second, weekday; } pod_time_t;
bool pod_time_get(pod_time_t *out);
bool pod_time_valid(void);
```

## UI

```c
void pod_ui_toast(const char *text);
void pod_ui_toast_ms(const char *text, uint32_t ms);
bool pod_ui_open_app(const char *app_id);
void pod_ui_set_volume_overlay(bool show);
```

## 直接使用底层（不推荐）

`player_controller`、`playlist`、`config_store` 等模块仍然可用，但属于底座内部
接口；应用优先通过 `pod_*` 访问，避免把硬件/播放器细节扩散到 UI 层。
