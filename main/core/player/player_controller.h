#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "core/hardware/audio/mp3_player.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 播放控制器（NightPlayer 播放系统的"第三部分"） */

/** 循环模式 */
typedef enum {
    PLAYER_LOOP_ALL = 0,   /* 全部循环：所有目录/歌单连成一条序列，首尾相接 */
    PLAYER_LOOP_SINGLE,    /* 单曲循环：当前歌曲循环播放（手动仍可切相邻曲目） */
    PLAYER_LOOP_LIST,      /* 列表循环：当前列表按顺序播放，播完回到本列表第一首 */
} player_loop_mode_t;

/** 供前端界面读取的播放器状态快照 */
typedef struct {
    mp3_player_state_t playing;   /* IDLE / PLAYING / PAUSED */
    player_loop_mode_t loop_mode; /* 当前循环模式 */
    bool has_song;                /* 曲库是否就绪且有歌 */
    bool has_current;             /* 是否已选定当前歌曲（未播放过为 false） */
    uint32_t cur_global;          /* 当前歌曲全局下标（0..total_song_count-1） */
    uint32_t cur_dir;             /* 当前目录/歌单下标 */
    uint32_t cur_song_in_dir;     /* 当前歌曲在目录内的序号（0 起） */
    uint32_t dir_song_count;      /* 当前目录的歌曲总数 */
    uint32_t dir_count;           /* 目录/歌单总数 */
    uint32_t total_song_count;    /* 歌曲总数 */
    uint32_t position_s;          /* 当前播放位置（秒） */
    uint32_t duration_s;          /* 当前歌曲总时长（秒，0=未知） */
    char dir_name[128];           /* 当前目录/歌单名 */
    char song_name[256];          /* 当前歌曲文件名（含扩展名） */
    char title[128];              /* 歌曲标题（来自 .npd 元数据，无则同 song_name） */
    char subtitle[128];           /* 副标题 = 艺术家 - 专辑（来自 .npd，无则同 dir_name） */

} player_controller_status_t;

/** 初始化播放控制器（创建 Core0 任务 + 命令队列 + 加载播放列表） */
esp_err_t player_controller_init(void);

/** @brief 控制器是否已就绪（初始化成功且已加载播放列表） */
bool player_controller_is_ready(void);

/** 释放控制器并注销媒体会话；停止超时保留队列/曲库映射，禁止强行卸卡。 */
void player_controller_deinit(void);

/* ---------- 音乐 UI 的显式用户命令（线程安全，非阻塞） ---------- */
/* 系统媒体键请用 pod_audio_media_command；开机恢复/自动续播不调用这些入口。 */

/** @brief 播放：暂停中恢复；未播放则从头播放当前曲 */
void player_controller_play(void);

/** @brief 暂停（若正在播放） */
void player_controller_pause(void);

/** @brief 播放/暂停切换 */
void player_controller_toggle(void);

/** @brief 下一曲（按循环模式在边界处表现） */
void player_controller_next(void);

/** @brief 上一曲（按循环模式在边界处表现） */
void player_controller_prev(void);

/** @brief 跳转到当前曲的指定位置（秒） */
void player_controller_seek(uint32_t target_s);

/** @brief 播放指定全局下标的歌曲（供未来播放列表 UI 直接选歌） */
void player_controller_play_song(uint32_t global_idx);

/** @brief 停止播放 */
void player_controller_stop(void);

/** 保存当前播放位置到 NVS（供伪关机/睡眠定时器关机前调用） */
void player_controller_save_last_position(void);

/** @brief 设置循环模式 */
void player_controller_set_loop_mode(player_loop_mode_t mode);

/** @brief 读取当前循环模式 */
player_loop_mode_t player_controller_get_loop_mode(void);

/** 设置随机播放开关（true=随机，false=顺序） */
void player_controller_set_shuffle(bool on);

/** @brief 读取当前随机播放开关（与 config_store 持久化值一致） */
bool player_controller_get_shuffle(void);


/** @brief 读取播放器状态快照（供前端界面刷新） */
void player_controller_get_status(player_controller_status_t *out);

/** 获取当前歌曲的完整播放路径（"/sdcard/..."） */
const char *player_controller_get_current_path(void);

#define PLAYER_TRACK_WINDOW_SIZE 4

typedef struct {
    uint32_t global;
    char path[512];
} player_track_ref_t;

typedef struct {
    player_track_ref_t tracks[PLAYER_TRACK_WINDOW_SIZE];
} player_track_window_t;

/* 控制任务内同步通知当前/手动下一首/上一首/自动下一首；NULL 表示曲库失效，回调不能阻塞或操作 UI。 */
typedef void (*player_track_callback_t)(const player_track_window_t *window);
void player_controller_set_track_callback(player_track_callback_t callback);

/** 播放器需要用户知晓的坏曲/异常事件（UI 轮询拉取展示 toast） */
typedef enum {
    PLAYER_EVENT_NONE = 0,           /* 无事件 */
    PLAYER_EVENT_FILE_MISSING,       /* 歌曲文件不存在 */
    PLAYER_EVENT_DATA_CORRUPT,       /* 歌曲数据损坏 */
    PLAYER_EVENT_FORMAT_UNSUPPORTED, /* 歌曲格式不支持 */
    PLAYER_EVENT_TOO_MANY_BAD,       /* 连续坏曲过多导致停止（请检查SD卡） */
} player_event_type_t;

/** 拉取到的事件：类型 + 发生时刻（esp_timer 单调微秒） */
typedef struct {
    player_event_type_t type;   /* 事件类型 */
    int64_t time_us;            /* 事件发生时刻（esp_timer_get_time，us） */
} player_event_t;

/** 拉取最新坏曲事件（单槽，后写覆盖前写；拉取即清空） */
bool player_controller_take_event(player_event_t *out);

#ifdef __cplusplus
}
#endif
