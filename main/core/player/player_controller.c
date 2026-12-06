#include "core/player/player_controller.h"

#include <stdio.h>
#include <string.h>
#include <stdatomic.h>

#include "core/api/pod_audio.h"
#include "core/player/shuffle_player.h"
#include "core/storage/config_store.h"
#include "core/storage/playlist.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "player_ctrl";

/* 完整播放路径缓冲大小（"/sdcard/" + 相对路径 + "/" + 文件名） */
#define PLAYER_PATH_MAX 512

/* 控制器任务参数：独立任务固定放 Core0。mp3_player_play 在切歌时会阻塞等待旧曲释放资源（最长 2s）… */
#define PLAYER_TASK_STACK 4096
#define PLAYER_TASK_PRIO  5
#define PLAYER_TASK_CORE  0

/* 连续坏曲自动跳过保护：坏曲（文件不存在/数据损坏/格式不支持）自然播完时自动切下一曲… */
#define PLAYER_BAD_SKIP_LIMIT 16u
static volatile uint32_t s_bad_skip_count = 0;   /* 连续坏曲计数（控制器任务上下文读写） */

/* 坏曲事件槽（UI 轮询拉取）：单槽、后写覆盖前写、拉取即清空 */
static portMUX_TYPE s_event_mux = portMUX_INITIALIZER_UNLOCKED;
static player_event_type_t s_bad_event = PLAYER_EVENT_NONE;   /* 当前待拉取事件 */
static int64_t s_bad_event_time_us = 0;                       /* 事件发生时刻（esp_timer us） */

/* 写入坏曲事件（后写覆盖前写；控制器任务上下文调用） */
static void player_set_bad_event(player_event_type_t ev)
{
    taskENTER_CRITICAL(&s_event_mux);
    s_bad_event = ev;
    s_bad_event_time_us = esp_timer_get_time();
    taskEXIT_CRITICAL(&s_event_mux);
}

/* 停止原因 → 坏曲事件类型（mp3_player 内部错误原因与 UI 展示类别对应） */
static player_event_type_t player_reason_to_event(mp3_player_stop_reason_t reason)
{
    switch (reason) {
    case MP3_STOP_FILE_MISSING:       return PLAYER_EVENT_FILE_MISSING;
    case MP3_STOP_FORMAT_UNSUPPORTED: return PLAYER_EVENT_FORMAT_UNSUPPORTED;
    case MP3_STOP_DATA_CORRUPT:
    default:                          return PLAYER_EVENT_DATA_CORRUPT;
    }
}

/* 命令队列长度（控制命令都很短，队列够深避免高频点按丢弃） */
#define PLAYER_QUEUE_LEN 8


/* ---------- 命令定义 ---------- */

typedef enum {
    CMD_PLAY = 0,   /* 播放：暂停中恢复 / 未播则从头播当前曲 */
    CMD_PAUSE,      /* 暂停 */
    CMD_TOGGLE,     /* 播放/暂停切换 */
    CMD_NEXT,       /* 下一曲（手动，按循环模式处理边界） */
    CMD_PREV,       /* 上一曲（手动） */
    CMD_SEEK,       /* 跳转（arg=秒） */
    CMD_PLAY_SONG,  /* 播放指定全局下标歌曲（arg=下标；随机模式下重新生成随机位置） */
    CMD_PLAY_SONG_RANDOM, /* 随机模式按指定随机位置播放（arg64=位置，不重新生成；
                             用于开机恢复随机序列现场） */
    CMD_SET_SHUFFLE,/* 设置随机播放开关（arg=0/1） */
    CMD_FINISHED,   /* 播放结束（自然播完/坏曲/无法播放，arg=mp3_player_stop_reason_t） */
    CMD_STOP,       /* 停止 */
    CMD_PUBLISH_TRACKS,
    CMD_RESTORE,     /* never an explicit playback intent */
    CMD_INTERRUPTED,
} player_cmd_t;

typedef struct {
    player_cmd_t cmd;
    uint32_t arg;    /* 通用 32 位参数 */
    uint64_t arg64;  /* 64 位参数（随机位置），仅在 CMD_PLAY_SONG_RANDOM 使用 */
    uint32_t epoch;  /* safety event generation at enqueue */
    uint32_t generation; /* track generation for CMD_FINISHED */
} player_cmd_msg_t;

/* ---------- 播放器状态（静态变量，供前端通过 get_status 读取） ---------- */

static volatile player_loop_mode_t s_loop = PLAYER_LOOP_LIST; /* 默认列表循环 */
static volatile bool s_ready = false;

/* 播放列表概览（初始化后固定） */
static uint32_t s_dir_count = 0;
static uint32_t s_song_count = 0;

/* 当前播放位置（由控制器任务在切歌时更新，UI 只读） */
static volatile uint32_t s_cur_global = 0;      /* 当前歌曲全局下标 */
static volatile bool s_has_current = false;     /* 是否已经选定过当前歌曲 */

/* 开机续播：歌曲 + 秒数位置（只在 init 时设置，play_global 消费一次） */
static uint32_t s_resume_global;
static uint32_t s_resume_pos;
static volatile uint32_t s_cur_dir = 0;         /* 当前目录/歌单下标 */
static volatile uint32_t s_cur_song_in_dir = 0; /* 当前歌曲在目录内序号 */
static volatile uint32_t s_dir_song_count = 0;  /* 当前目录歌曲总数 */

/* 当前曲目的名字/路径（仅控制器任务写入） */
static char s_dir_name[128];
static char s_song_name[256];
static char s_path_buf[PLAYER_PATH_MAX];

/* 当前曲目的元数据（来自 .npd 文件：标题/副标题，仅控制器任务写入；JPEG 封面不在此保留——解码放 UI 侧，需要时重新读文件） */
static char s_meta_title[128];
static char s_meta_subtitle[128];


/* 随机播放状态 s_shuffle 由 NVS 恢复；s_shuffle_pos 为随机序列的逻辑位置，仅控制器任务写入… */
static volatile bool     s_shuffle        = false; /* 随机播放开关 */
static volatile bool     s_shuffle_valid  = false; /* 随机位置是否已初始化 */
static volatile uint64_t s_shuffle_pos    = 0;     /* 当前随机逻辑位置（uint64 无限） */
static volatile uint32_t s_shuffle_dir    = 0;     /* 当前随机列表所在目录下标 */
static bool              s_shuffle_inited = false; /* shuffle_player 缓存已分配 */

/* 命令队列与控制器任务句柄 */
static QueueHandle_t s_queue = NULL;
static TaskHandle_t s_task = NULL;
static player_track_callback_t s_track_callback;
static player_track_window_t *s_track_window_storage;
#define s_track_window (*s_track_window_storage)
static bool s_track_publishing;
static bool s_track_stopping;
static pod_audio_session_t s_session;
static atomic_uint s_play_generation, s_active_epoch;
static atomic_bool s_interrupted, s_interrupt_pending, s_stop_pending, s_quiescing;
static atomic_bool s_controller_busy;
static atomic_bool s_autoplay;
static bool s_start_paused;

/* ------------------------------------------------------------------ */
/* 位置计算辅助                                                        */
/* ------------------------------------------------------------------ */

/* 由全局歌曲下标反查所在目录下标（顺序线性查找，目录数有限） */
static uint32_t player_find_dir(uint32_t global)
{
    for (uint32_t i = 0; i < s_dir_count; i++) {
        const playlist_dir_entry_t *d = playlist_dir_at(i);
        if (global >= d->song_start && global < d->song_start + d->song_count) {
            return i;
        }
    }
    return 0;
}

/* ---------- 随机播放位置辅助 ---------- */

/* 随机序列"下一曲"逻辑位置：无限序列直接 +1（永不越界）；位置未初始化时（异常防御）先生成随机起点 */
static uint64_t player_shuffle_next_pos(void)
{
    if (!s_shuffle_valid) {
        s_shuffle_pos = shuffle_player_random_start();
        s_shuffle_valid = true;
    }
    return s_shuffle_pos + 1;
}

/* 随机序列"上一曲"逻辑位置：后退一步；到达 0 后钳位（无限序列无"末尾"） */
static uint64_t player_shuffle_prev_pos(void)
{
    if (!s_shuffle_valid) {
        s_shuffle_pos = shuffle_player_random_start();
        s_shuffle_valid = true;
    }
    return (s_shuffle_pos > 0) ? s_shuffle_pos - 1 : 0;
}

/* 记录当前随机位置（播放新歌后调用，保证 position 与当前歌曲同步） */
static void player_shuffle_set_pos(uint64_t pos)
{
    s_shuffle_pos = pos;
    s_shuffle_valid = true;
}

/* 随机模式"下一曲"的歌曲全局下标：随机位置 +1 → 当前目录内索引 → 全局下标 */
static uint32_t player_shuffle_next_global(void)
{
    player_shuffle_set_pos(player_shuffle_next_pos());
    const playlist_dir_entry_t *dir = playlist_dir_at(s_shuffle_dir);
    uint32_t in_dir = (uint32_t)shuffle_player_get_index_at(s_shuffle_pos);
    if (in_dir >= dir->song_count) {
        return dir->song_start;   /* 防御：索引越界时退回目录第一首 */
    }
    return dir->song_start + in_dir;
}

/* 随机模式"上一曲"的歌曲全局下标（同下曲：基于当前目录） */
static uint32_t player_shuffle_prev_global(void)
{
    player_shuffle_set_pos(player_shuffle_prev_pos());
    const playlist_dir_entry_t *dir = playlist_dir_at(s_shuffle_dir);
    uint32_t in_dir = (uint32_t)shuffle_player_get_index_at(s_shuffle_pos);
    if (in_dir >= dir->song_count) {
        return dir->song_start;
    }
    return dir->song_start + in_dir;
}

/* 确保随机列表缓存基于指定目录（N = 该目录歌曲数） */
static esp_err_t player_shuffle_ensure_dir(uint32_t dir)
{
    if (dir >= s_dir_count) {
        return ESP_ERR_INVALID_ARG;
    }
    const playlist_dir_entry_t *d = playlist_dir_at(dir);
    if (d->song_count == 0) {
        return ESP_ERR_INVALID_ARG;   /* 空目录无法随机 */
    }
    if (!s_shuffle_inited || s_shuffle_dir != dir) {
        esp_err_t r = shuffle_player_init(d->song_count);
        if (r != ESP_OK) {
            return r;
        }
        s_shuffle_inited = true;
        s_shuffle_dir = dir;
        ESP_LOGI(TAG, "shuffle list -> dir %u (%u songs)",
                 (unsigned)dir, (unsigned)d->song_count);
    }
    return ESP_OK;
}


/* 重新生成随机位置并定位到指定歌曲：目标歌曲所在目录即"当前列表"（用户从该目录选歌）；若与当前随机列表目录不同… */
static void player_shuffle_relocate(uint32_t global)
{
    if (s_song_count == 0) {
        return;
    }
    uint32_t dir = player_find_dir(global);
    const playlist_dir_entry_t *dir_e = playlist_dir_at(dir);
    uint32_t dir_count = dir_e->song_count;
    uint32_t in_dir = global - dir_e->song_start;

    /* 列表目录变化（或缓存未初始化）时先切换随机列表 */
    if (!s_shuffle_inited || s_shuffle_dir != dir) {
        esp_err_t r = player_shuffle_ensure_dir(dir);
        if (r != ESP_OK) {
            /* 缓存不可用（空目录/内存不足）：降级为顺序播放 */
            ESP_LOGE(TAG, "shuffle relocate failed (%s), fallback to sequential",
                     esp_err_to_name(r));
            s_shuffle = false;
            config_store_set_shuffle(false);
            return;
        }
    }

    uint64_t start = shuffle_player_random_start();
    uint64_t block = start / dir_count;   /* 随机块索引（block*N ≤ start，无溢出） */
    int32_t offset = shuffle_player_find_in_block(block, in_dir);
    if (offset < 0) {
        /* 理论不可达（块内包含全部歌曲）；兜底：直接用随机起点 */
        ESP_LOGW(TAG, "shuffle relocate: song #%u not found in block, use random start",
                 (unsigned)global);
        s_shuffle_pos = start;
    } else {
        s_shuffle_pos = block * dir_count + (uint64_t)offset;
    }
    s_shuffle_valid = true;
    ESP_LOGI(TAG, "shuffle relocated: dir %u song #%u -> pos %llu",
             (unsigned)dir, (unsigned)global, (unsigned long long)s_shuffle_pos);
}

/* 手动"下一曲"：总是前进到相邻曲目；仅在"全部循环"时到达整库末尾会绕回开头，其余模式（单曲/列表）在整库末尾则停在原地（不越界）… */
static uint32_t player_manual_next(void)
{
    if (s_song_count == 0) {
        return s_cur_global;
    }
    if (s_shuffle) {
        return player_shuffle_next_global();
    }
    if (s_cur_global < s_song_count - 1) {
        return s_cur_global + 1;
    }
    return (s_loop == PLAYER_LOOP_ALL) ? 0 : s_cur_global;
}

/* 手动"上一曲"：总是后退到相邻曲目；仅在"全部循环"时到达整库开头会绕回末尾，其余模式在整库开头则停在原地。跨列表后退是自然的 */
static uint32_t player_manual_prev(void)
{
    if (s_song_count == 0) {
        return s_cur_global;
    }
    if (s_shuffle) {
        return player_shuffle_prev_global();
    }
    if (s_cur_global > 0) {
        return s_cur_global - 1;
    }
    return (s_loop == PLAYER_LOOP_ALL) ? (s_song_count - 1) : s_cur_global;
}

/* 歌曲自然播完后的自动续播位置 */
static uint32_t player_auto_next(void)
{
    if (s_song_count == 0) {
        return s_cur_global;
    }
    if (s_shuffle) {
        if (s_loop == PLAYER_LOOP_SINGLE) {
            return s_cur_global;   /* 随机 + 单曲循环：原地重播 */
        }
        return player_shuffle_next_global();
    }
    if (s_loop == PLAYER_LOOP_SINGLE) {
        return s_cur_global;
    }
    if (s_loop == PLAYER_LOOP_LIST) {
        uint32_t d = player_find_dir(s_cur_global);
        const playlist_dir_entry_t *dir = playlist_dir_at(d);
        if (dir->song_count <= 1) {
            return s_cur_global;   /* 单首歌的列表：原地循环 */
        }
        uint32_t end = dir->song_start + dir->song_count - 1;
        return (s_cur_global >= end) ? dir->song_start : s_cur_global + 1;
    }
    /* 全部循环 */
    return player_manual_next();
}

static void player_publish_tracks(void)
{
    taskENTER_CRITICAL(&s_event_mux);
    player_track_callback_t callback = !s_track_stopping && s_ready && s_has_current
                                         ? s_track_callback : NULL;
    s_track_publishing = callback != NULL;
    taskEXIT_CRITICAL(&s_event_mux);
    if (callback == NULL) return;

    const player_loop_mode_t loop = s_loop;
    uint32_t next = s_cur_global < s_song_count - 1 ? s_cur_global + 1
                     : loop == PLAYER_LOOP_ALL ? 0 : s_cur_global;
    uint32_t prev = s_cur_global > 0 ? s_cur_global - 1
                     : loop == PLAYER_LOOP_ALL ? s_song_count - 1 : s_cur_global;
    uint32_t auto_next = next;
    if (s_shuffle && s_shuffle_valid) {
        const playlist_dir_entry_t *dir = playlist_dir_at(s_shuffle_dir);
        int32_t n = shuffle_player_get_index_at(s_shuffle_pos + 1);
        int32_t p = shuffle_player_get_index_at(s_shuffle_pos > 0 ? s_shuffle_pos - 1 : 0);
        next = dir->song_start + (n >= 0 && (uint32_t)n < dir->song_count ? (uint32_t)n : 0);
        prev = dir->song_start + (p >= 0 && (uint32_t)p < dir->song_count ? (uint32_t)p : 0);
        auto_next = next;
    } else if (loop == PLAYER_LOOP_LIST) {
        const playlist_dir_entry_t *dir = playlist_dir_at(s_cur_dir);
        auto_next = s_cur_global + 1 < dir->song_start + dir->song_count
                        ? s_cur_global + 1 : dir->song_start;
    }
    if (loop == PLAYER_LOOP_SINGLE) auto_next = s_cur_global;

    const uint32_t songs[PLAYER_TRACK_WINDOW_SIZE] = { s_cur_global, next, prev, auto_next };
    for (unsigned i = 0; i < PLAYER_TRACK_WINDOW_SIZE; i++) {
        s_track_window.tracks[i].global = songs[i];
        playlist_build_path(songs[i], s_track_window.tracks[i].path,
                            sizeof(s_track_window.tracks[i].path));
    }
    callback(&s_track_window);
    taskENTER_CRITICAL(&s_event_mux);
    s_track_publishing = false;
    taskEXIT_CRITICAL(&s_event_mux);
}

/* ------------------------------------------------------------------ */
/* 元信息与播放                                                         */
/* ------------------------------------------------------------------ */

/* 把指定全局下标对应的歌曲信息填入静态变量（目录名/歌曲名/路径/位置） */
static void player_update_meta(uint32_t global)
{
    const uint32_t cur_dir = player_find_dir(global);
    const playlist_dir_entry_t *dir = playlist_dir_at(cur_dir);
    const playlist_song_entry_t *song = playlist_song_at(global);
    const char *dn = (dir != NULL) ? playlist_get_string(dir->name_str) : NULL;
    const char *sn = (song != NULL) ? playlist_get_string(song->name_str) : NULL;
    const char *mt = (song != NULL) ? playlist_get_string(song->title_str) : NULL;
    const char *ma = (song != NULL) ? playlist_get_string(song->artist_str) : NULL;

    char path_tmp[sizeof(s_path_buf)];
    playlist_build_path(global, path_tmp, sizeof(path_tmp));

    taskENTER_CRITICAL(&s_event_mux);
    s_cur_global = global;
    s_has_current = true;
    s_cur_dir = cur_dir;
    s_cur_song_in_dir = (dir != NULL) ? (global - dir->song_start) : 0;
    s_dir_song_count = (dir != NULL) ? dir->song_count : 0;
    snprintf(s_dir_name, sizeof(s_dir_name), "%s", dn ? dn : "");
    snprintf(s_song_name, sizeof(s_song_name), "%s", sn ? sn : "");
    snprintf(s_path_buf, sizeof(s_path_buf), "%s", path_tmp);
    snprintf(s_meta_title, sizeof(s_meta_title), "%s",
             (mt != NULL && mt[0]) ? mt : (sn ? sn : ""));
    snprintf(s_meta_subtitle, sizeof(s_meta_subtitle), "%s",
             (ma != NULL && ma[0]) ? ma : "");
    taskEXIT_CRITICAL(&s_event_mux);
}

/* 播放指定全局下标歌曲（更新元信息并调用播放引擎） */
static void player_play_global(uint32_t global)
{
    if (global >= s_song_count) {
        ESP_LOGW(TAG, "play index %u out of range (total %u)",
                 (unsigned)global, (unsigned)s_song_count);
        return;
    }
    player_update_meta(global);
    player_publish_tracks();
    ESP_LOGI(TAG, "play #%u [%s] %s",
             (unsigned)global, s_dir_name, s_song_name);
    if (atomic_load(&s_quiescing)) return;
    const uint32_t pos = global == s_resume_global ? s_resume_pos : 0;
    s_resume_pos = 0;
    const uint32_t generation = atomic_fetch_add(&s_play_generation, 1) + 1;
    const uint32_t epoch = atomic_load(&s_active_epoch);
    const bool paused = s_start_paused || atomic_load(&s_interrupted) || epoch != pod_audio_intent_epoch();
    ESP_LOGI(TAG, "start gen=%u pos=%u epoch=%u paused=%d session=%u path=%s",
             (unsigned)generation, (unsigned)pos, (unsigned)epoch, (int)paused,
             (unsigned)s_session, s_path_buf);
    esp_err_t r = mp3_player_start(s_path_buf, s_session, paused, pos, generation, epoch);
    if (r != ESP_OK) {
        s_autoplay = false;
        ESP_LOGE(TAG, "mp3_player_start failed: %s", esp_err_to_name(r));
        return;
    }
    /* start can wait for the old decoder. A safety event in that interval wins. */
    if (atomic_load(&s_interrupted) || epoch != pod_audio_intent_epoch()) mp3_player_pause();
    if (atomic_load(&s_quiescing) || atomic_load(&s_stop_pending)) mp3_player_stop();
}

/* ------------------------------------------------------------------ */
/* 命令队列与任务                                                       */
/* ------------------------------------------------------------------ */

static void player_post_cmd(player_cmd_t cmd, uint32_t arg)
{
    if (s_queue == NULL) {
        return;
    }
    /* ⚠ 先整体清零再逐字段赋值：player_cmd_msg_t 里有会增长的联合体式字段（restore）… */
    player_cmd_msg_t m;
    memset(&m, 0, sizeof(m));
    m.cmd = cmd;
    m.epoch = pod_audio_intent_epoch();
    m.arg = arg;
    /* Also used by the 6KB service callback: enqueue only, no logging/Flash/waits.
     * Safety interruption/STOP use separate atomic latches when this queue is full. */
    xQueueSend(s_queue, &m, 0);
}

/* 带 64 位参数的投递（随机位置恢复） */
static void player_post_cmd64(player_cmd_t cmd, uint64_t arg64)
{
    if (s_queue == NULL) {
        return;
    }
    player_cmd_msg_t m;
    memset(&m, 0, sizeof(m));
    m.cmd = cmd;
    m.epoch = pod_audio_intent_epoch();
    m.arg64 = arg64;
    if (xQueueSend(s_queue, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "command queue full, drop cmd=%d", (int)cmd);
    }
}

/* 播放停止回调（在播放任务 Core1 上下文执行） */
static void player_stopped_cb(mp3_player_stop_reason_t reason, uint32_t generation)
{
    if (!s_queue || atomic_load(&s_quiescing)) return;
    player_cmd_msg_t msg = {
        .cmd = CMD_FINISHED, .arg = reason, .generation = generation,
        .epoch = atomic_load(&s_active_epoch),
    };
    /* Losing a finish must stop, not synthesize an automatic playback intent. */
    if (xQueueSend(s_queue, &msg, 0) != pdTRUE &&
        generation == atomic_load(&s_play_generation)) s_autoplay = false;
}

static void player_session_callback(const pod_audio_session_event_t *event, void *context)
{
    (void)context;
    if (!event) return;
    const audio_command_t command = event->command;
    if (command == AUDIO_COMMAND_INTERRUPTED || command == AUDIO_COMMAND_STOP) {
        /* Not queue-dependent: old commands/FINISHED cannot undo this latch.
         * Service has already gated streams; this callback never takes an audio
         * lock, waits for a producer, writes Flash or calls deep_worker. */
        atomic_store(&s_interrupted, true);
        mp3_player_interrupt();
        if (command == AUDIO_COMMAND_STOP) {
            atomic_store(&s_stop_pending, true);
            mp3_player_stop();
        }
        atomic_store(&s_interrupt_pending, true);
        player_post_cmd(CMD_INTERRUPTED, 0);
        return;
    }
    if (atomic_load(&s_quiescing)) return;
    player_cmd_t cmd;
    switch (command) {
    case AUDIO_COMMAND_PLAY: cmd = CMD_PLAY; break;
    case AUDIO_COMMAND_PAUSE: cmd = CMD_PAUSE; break;
    case AUDIO_COMMAND_TOGGLE: cmd = CMD_TOGGLE; break;
    case AUDIO_COMMAND_NEXT: cmd = CMD_NEXT; break;
    case AUDIO_COMMAND_PREVIOUS: cmd = CMD_PREV; break;
    default: return;
    }
    /* Preserve the service event's epoch, rather than sampling a newer one. */
    player_cmd_msg_t msg = { .cmd = cmd, .epoch = event->epoch };
    if (s_queue) xQueueSend(s_queue, &msg, 0);
}

/* Only call for a real user play/resume/track selection, never restoration or EOF. */
static bool player_activate(uint32_t epoch)
{
    if (atomic_load(&s_quiescing) || epoch != pod_audio_intent_epoch()) return false;
    pod_audio_system_status_t system;
    pod_audio_system_status(&system);
    if (system.shutting_down) return false;
    if (pod_audio_session_activate_at(s_session, epoch) != ESP_OK) return false;
    if (epoch != pod_audio_intent_epoch()) return false;
    atomic_store(&s_interrupted, false);
    if (epoch != pod_audio_intent_epoch()) {
        atomic_store(&s_interrupted, true);
        return false;
    }
    atomic_store(&s_active_epoch, epoch);
    s_autoplay = true;
    s_start_paused = false;
    s_bad_skip_count = 0;
    return true;
}

/* 前向声明：暂停/停止在下面的命令处理里用到（定义见 player_persist_position 之后） */
static void player_persist_position(void);

static void player_cmd_play(uint32_t epoch)
{
    mp3_player_state_t st = mp3_player_get_state();
    ESP_LOGI(TAG, "play command: state=%d epoch=%u song=#%u",
             (int)st, (unsigned)epoch, (unsigned)s_cur_global);
    if (st == MP3_STATE_IDLE) player_play_global(s_cur_global);
    else mp3_player_resume_at(epoch); /* explicit PLAY also releases a not-yet-observed boot gate */
}

static void player_cmd_pause(void)
{
    s_autoplay = false;
    ESP_LOGI(TAG, "pause command: state=%d pos=%us song=#%u",
             (int)mp3_player_get_state(), (unsigned)mp3_player_get_position_s(),
             (unsigned)s_cur_global);
    mp3_player_pause();
    player_persist_position();
    config_store_set_was_playing(false);
}

/* 把当前播放现场落盘（暂停/停止时用）：歌曲下标与随机位置各自持久化，两个 setter 内部都做了"值未变直接返回"的短路 */
static void player_persist_position(void)
{
    if (!s_ready || s_song_count == 0) {
        return;
    }
    config_store_set_last_song(s_cur_global);
    config_store_set_last_pos(mp3_player_get_position_s());
    if (s_shuffle) {
        config_store_set_shuffle_pos(s_shuffle_pos);
    }
}

/* 切换随机播放开关（控制器任务上下文） */
static void player_cmd_set_shuffle(bool on)
{
    if (on == s_shuffle) {
        return;   /* 状态未变：无需处理 */
    }
    if (on) {
        s_shuffle = true;
        /* 重新生成随机位置并定位到当前歌曲（内部按当前目录切换随机列表） */
        player_shuffle_relocate(s_cur_global);
        if (!s_shuffle) {
            /* relocate 内部降级（空目录/内存不足）：持久化保持关闭，UI 同步 */
            ESP_LOGE(TAG, "shuffle enable failed, keep sequential");
            config_store_set_shuffle(false);
            return;
        }
        config_store_set_shuffle_pos(s_shuffle_pos);
    } else {
        s_shuffle = false;
    }
    config_store_set_shuffle(on);
    ESP_LOGI(TAG, "shuffle -> %d", (int)on);
}

/* 控制器任务：串行处理命令队列中的所有控制请求 */
static void player_task(void *arg)
{
    (void)arg;
    player_cmd_msg_t msg;

    while (true) {
        atomic_store(&s_controller_busy, true);
        if (atomic_load(&s_quiescing)) {
            atomic_store(&s_controller_busy, false);
            vTaskDelay(1);
            continue;
        }
        /* Poll a reliable latch even if the ordinary control queue is full. */
        if (atomic_exchange(&s_interrupt_pending, false)) {
            s_autoplay = false;
            bool stop = atomic_exchange(&s_stop_pending, false);
            ESP_LOGW(TAG, "interrupt latch: stop=%d state=%d pos=%us",
                     (int)stop, (int)mp3_player_get_state(),
                     (unsigned)mp3_player_get_position_s());
            if (stop) mp3_player_stop();
            else mp3_player_pause();
            pod_audio_system_status_t system;
            pod_audio_system_status(&system);
            /* Shutdown already saved the pre-stop intent. Do not overwrite it. */
            if (!system.shutting_down) {
                player_persist_position();
                config_store_set_was_playing(false);
            }
        }
        /* Keep the controllable session through pause/automatic track gaps; only
         * stop/close yields the media-key target, not a temporary lack of PCM. */
        pod_audio_session_set_state(s_session, s_autoplay || mp3_player_get_state() != MP3_STATE_IDLE);
        atomic_store(&s_controller_busy, false);
        BaseType_t received = xQueueReceive(s_queue, &msg, pdMS_TO_TICKS(50));
        atomic_store(&s_controller_busy, true);
        if (atomic_load(&s_quiescing)) continue;
        if (received != pdTRUE) {
            /* 空闲周期：每 30s 把播放进度落盘（掉电/硬件关机也能续播） */
            static int64_t s_last_autosave_us;
            if (s_ready && mp3_player_get_state() == MP3_STATE_PLAYING) {
                const int64_t now = esp_timer_get_time();
                if (now - s_last_autosave_us >= 30LL * 1000000LL) {
                    s_last_autosave_us = now;
                    player_persist_position();
                }
            }
            continue;
        }
        if (atomic_load(&s_quiescing)) continue;
        bool stale_epoch = (msg.epoch != pod_audio_intent_epoch());
        if (stale_epoch &&
            (msg.cmd == CMD_PLAY || msg.cmd == CMD_TOGGLE ||
             msg.cmd == CMD_NEXT || msg.cmd == CMD_PREV ||
             msg.cmd == CMD_PLAY_SONG)) {
            continue;
        }
        pod_audio_system_status_t system;
        pod_audio_system_status(&system);
        if (system.shutting_down) { mp3_player_stop(); continue; }
        switch (msg.cmd) {
        case CMD_PLAY:
            if (player_activate(msg.epoch)) player_cmd_play(msg.epoch);
            break;
        case CMD_PAUSE: player_cmd_pause(); break;
        case CMD_TOGGLE:
            if (mp3_player_get_state() == MP3_STATE_PLAYING) player_cmd_pause();
            else if (player_activate(msg.epoch)) player_cmd_play(msg.epoch);
            break;
        case CMD_NEXT:
            if (player_activate(msg.epoch)) player_play_global(player_manual_next());
            break;
        case CMD_PREV:
            if (player_activate(msg.epoch)) player_play_global(player_manual_prev());
            break;
        case CMD_SEEK: {
            esp_err_t seek_err = mp3_player_seek(msg.arg); /* seek is not a resume intent */
            ESP_LOGI(TAG, "seek command: target=%us result=%s", (unsigned)msg.arg,
                     esp_err_to_name(seek_err));
            break;
        }
        case CMD_PLAY_SONG:
            if (msg.arg >= s_song_count || !player_activate(msg.epoch)) break;
            if (s_shuffle) player_shuffle_relocate(msg.arg);
            player_play_global(msg.arg);
            break;
        case CMD_RESTORE:
            s_autoplay = !s_start_paused && !atomic_load(&s_interrupted);
            player_play_global(msg.arg);
            break;
        case CMD_PLAY_SONG_RANDOM: {
            s_autoplay = !s_start_paused && !atomic_load(&s_interrupted);
            /* 随机模式恢复现场：按保存的随机位置播放（不重新生成、不激活会话） */
            if (s_shuffle && s_shuffle_inited && s_shuffle_dir < s_dir_count) {
                const playlist_dir_entry_t *dir = playlist_dir_at(s_shuffle_dir);
                int32_t in_dir = shuffle_player_get_index_at(msg.arg64);
                if (in_dir >= 0 && (uint32_t)in_dir < dir->song_count) {
                    s_shuffle_pos = msg.arg64;
                    s_shuffle_valid = true;
                    player_play_global(dir->song_start + (uint32_t)in_dir);
                } else {
                    ESP_LOGW(TAG, "resume shuffle pos invalid, play first song");
                    player_play_global(0);
                }
            } else {
                player_play_global(0);
            }
            break;
        }
        case CMD_SET_SHUFFLE:
            player_cmd_set_shuffle(msg.arg != 0);
            player_publish_tracks();
            break;
        case CMD_PUBLISH_TRACKS: player_publish_tracks(); break;
        case CMD_FINISHED: {
            /* Completion belongs to one producer, not whichever song is current now.
             * USER/output cancellation must never enter the bad-track skip path. */
            mp3_player_stop_reason_t reason = (mp3_player_stop_reason_t)msg.arg;
            ESP_LOGI(TAG, "finished: reason=%d gen=%u current_gen=%u autoplay=%d "
                          "interrupted=%d blocked=%d",
                     (int)reason, (unsigned)msg.generation,
                     (unsigned)atomic_load(&s_play_generation), (int)s_autoplay,
                     (int)atomic_load(&s_interrupted), (int)pod_audio_media_blocked());
            if (msg.generation != atomic_load(&s_play_generation)) break;
            if (reason == MP3_STOP_USER || reason == MP3_STOP_OUTPUT_ERROR) {
                s_autoplay = false;
                break;
            }
            if (!s_autoplay || atomic_load(&s_interrupted) || pod_audio_media_blocked()) break;
            if (reason == MP3_STOP_NATURAL) {
                s_bad_skip_count = 0;
                player_play_global(player_auto_next());
                break;
            }
            /* 坏曲：上报事件（后写覆盖前写；UI 每 500ms 拉取一次并展示，拉取即清空 → 用户看到的是最近一次坏曲类别） */
            player_set_bad_event(player_reason_to_event(reason));
            if (++s_bad_skip_count >= PLAYER_BAD_SKIP_LIMIT) {
                s_bad_skip_count = 0;
                ESP_LOGE(TAG, "%u 首连续坏曲，疑似整目录/整卡文件损坏，"
                              "停止自动续播（reason=%d）",
                         (unsigned)PLAYER_BAD_SKIP_LIMIT, (int)reason);
                /* 覆盖为"连续坏曲过多"事件：无论何时被 UI 拉取都提示 */
                player_set_bad_event(PLAYER_EVENT_TOO_MANY_BAD);
                config_store_set_was_playing(false);
                s_autoplay = false;
                break;   /* 保持 IDLE，不再续播 */
            }
            ESP_LOGW(TAG, "bad track (reason=%d), auto skip next (#%u/%u)",
                     (int)reason, (unsigned)s_bad_skip_count,
                     (unsigned)PLAYER_BAD_SKIP_LIMIT);
            player_play_global(player_auto_next());
            break;
        }
        case CMD_INTERRUPTED: break; /* handled by the lossless latch at loop top */
        case CMD_STOP:
            s_autoplay = false;
            ESP_LOGI(TAG, "stop command: state=%d pos=%us song=#%u",
                     (int)mp3_player_get_state(), (unsigned)mp3_player_get_position_s(),
                     (unsigned)s_cur_global);
            config_store_set_was_playing(false);
            /* Stop preserves position, but explicitly disables automatic continuation. */
            if (mp3_player_get_state() != MP3_STATE_IDLE) {
                player_persist_position();
            }
            mp3_player_stop();
            break;
        default: break;
        }
        if (msg.cmd != CMD_STOP && msg.cmd != CMD_PAUSE &&
            msg.epoch != pod_audio_intent_epoch()) {
            s_autoplay = false;
            mp3_player_pause();
        }
    }
}

/* ------------------------------------------------------------------ */
/* 对外接口                                                             */
/* ------------------------------------------------------------------ */

esp_err_t player_controller_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }
    if (s_track_window_storage == NULL) {
        s_track_window_storage = heap_caps_calloc(1, sizeof(*s_track_window_storage),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_track_window_storage == NULL) return ESP_ERR_NO_MEM;
    }

    /* 初始化播放列表读取（内存映射 pldata 分区） */
    esp_err_t r = playlist_init();
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "playlist_init failed: %s", esp_err_to_name(r));
        return r;
    }
    s_dir_count = playlist_dir_count();
    s_song_count = playlist_song_count();
    if (s_song_count == 0) {
        ESP_LOGW(TAG, "no songs in playlist");
        playlist_deinit();
        return ESP_ERR_NOT_FOUND;
    }

    /* 创建命令队列与控制器任务（Core0） */
    s_queue = xQueueCreate(PLAYER_QUEUE_LEN, sizeof(player_cmd_msg_t));
    if (s_queue == NULL) {
        ESP_LOGE(TAG, "create command queue failed");
        playlist_deinit();
        return ESP_ERR_NO_MEM;
    }
    atomic_store(&s_quiescing, false);
    atomic_store(&s_interrupted, false);
    atomic_store(&s_interrupt_pending, false);
    atomic_store(&s_stop_pending, false);
    atomic_store(&s_active_epoch, pod_audio_intent_epoch());
    s_autoplay = false;
    s_start_paused = !config_store_get_was_playing();
    s_session = pod_audio_session_register(player_session_callback, NULL);
    if (!s_session) {
        vQueueDelete(s_queue);
        s_queue = NULL;
        playlist_deinit();
        return ESP_ERR_INVALID_STATE;
    }
    BaseType_t ret = xTaskCreatePinnedToCore(player_task, "player_ctrl",
                                             PLAYER_TASK_STACK, NULL,
                                             PLAYER_TASK_PRIO, &s_task,
                                             PLAYER_TASK_CORE);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "create controller task failed");
        pod_audio_session_unregister(s_session);
        s_session = 0;
        vQueueDelete(s_queue);
        s_queue = NULL;
        playlist_deinit();
        return ESP_ERR_NO_MEM;
    }

    /* 注册"自然播完"回调 */
    mp3_player_set_stopped_callback(player_stopped_cb);

    /* 恢复用户循环模式（NVS 持久化） */
    uint8_t saved_loop = config_store_get_loop_mode();
    if (saved_loop <= PLAYER_LOOP_LIST) {
        s_loop = (player_loop_mode_t)saved_loop;
    } else {
        s_loop = PLAYER_LOOP_LIST;
    }

    taskENTER_CRITICAL(&s_event_mux);
    s_track_stopping = false;
    taskEXIT_CRITICAL(&s_event_mux);
    s_ready = true;
    s_bad_skip_count = 0;   /* 每次初始化清空坏曲计数 */

    /* 读取上次播放歌曲（NVS 持久化），供恢复随机列表目录 / 恢复播放用 */
    uint32_t last_global = 0;
    bool has_last = config_store_get_last_song(&last_global);
    const uint32_t saved_sec = config_store_get_last_pos();
    s_resume_global = 0;
    s_resume_pos = 0;

    /* This flag is supplied at stream open: no play-then-pause leakage. */
    const bool resume_paused = s_start_paused;

    /* 恢复随机播放开关（NVS）：开启时按"当前列表"（上次播放歌曲所在目录） */
    s_shuffle = config_store_get_shuffle();
    if (s_shuffle) {
        /* 确定随机列表目录：优先用上次播放歌曲所在目录（保存现场一致）；无记录时用第一个目录 */
        uint32_t shuffle_dir = 0;
        if (has_last && last_global < s_song_count) {
            shuffle_dir = player_find_dir(last_global);
        }
        if (player_shuffle_ensure_dir(shuffle_dir) != ESP_OK) {
            ESP_LOGE(TAG, "shuffle list init failed (dir %u), disable shuffle",
                     (unsigned)shuffle_dir);
            s_shuffle = false;
            config_store_set_shuffle(false);
        }
    }

    /* 默认从上次播放歌曲 + 秒数位置恢复（NVS 持久化） */
    ESP_LOGI(TAG, "controller ready, dirs=%u songs=%u, loop=%d, shuffle=%d",
             (unsigned)s_dir_count, (unsigned)s_song_count, (int)s_loop,
             (int)s_shuffle);

    if (s_shuffle) {
        const playlist_dir_entry_t *dir = playlist_dir_at(s_shuffle_dir);
        uint64_t saved_pos = 0;
        bool has_pos = config_store_get_shuffle_pos(&saved_pos);
        int32_t in_dir = has_pos ? shuffle_player_get_index_at(saved_pos) : -1;
        if (in_dir >= 0 && (uint32_t)in_dir < dir->song_count) {
            /* 恢复保存的随机位置（不重新生成，序列与现场完全一致） */
            s_shuffle_valid = true;
            s_shuffle_pos = saved_pos;
            s_resume_global = dir->song_start + (uint32_t)in_dir;
            s_resume_pos = saved_sec;
            ESP_LOGI(TAG, "resume shuffle pos %llu -> dir %u song #%u (pos %u s)",
                     (unsigned long long)saved_pos, (unsigned)s_shuffle_dir,
                     (unsigned)(dir->song_start + (uint32_t)in_dir),
                     (unsigned)s_resume_pos);
            player_post_cmd64(CMD_PLAY_SONG_RANDOM, saved_pos);
        } else {
            /* 无记录或位置越界（SD 卡换过）：生成随机起点并立即保存 */
            s_shuffle_pos = shuffle_player_random_start();
            s_shuffle_valid = true;
            ESP_LOGI(TAG, "shuffle new random start pos %llu (dir %u)",
                     (unsigned long long)s_shuffle_pos, (unsigned)s_shuffle_dir);
            player_post_cmd64(CMD_PLAY_SONG_RANDOM, s_shuffle_pos);
            config_store_set_shuffle_pos(s_shuffle_pos);
        }
    } else if (has_last && last_global < s_song_count) {
        s_resume_global = last_global;
        s_resume_pos = saved_sec;
        ESP_LOGI(TAG, "resume last song #%u (pos %u s)%s",
                 (unsigned)last_global, (unsigned)s_resume_pos,
                 resume_paused ? " (paused, no auto play)" : "");
        player_post_cmd(CMD_RESTORE, last_global);
    } else {
        ESP_LOGI(TAG, "no last song record, play first song");
        player_post_cmd(CMD_RESTORE, 0);
    }
    return ESP_OK;
}

bool player_controller_is_ready(void)
{
    return s_ready;
}

/* 顺序（不可颠倒）：1. 停止播放并等待解码任务退出（释放文件句柄/I2S）… 否则正在跑的任务会访问失效映射
   否则正在跑的任务会访问失效映射 */
void player_controller_deinit(void)
{
    atomic_store(&s_quiescing, true);
    pod_audio_session_unregister(s_session); /* joins in-flight callbacks before queue deletion */
    s_session = 0;
    mp3_player_stop();
    unsigned waited = 0;
    while (atomic_load(&s_controller_busy) && waited < 3500) {
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }
    if (atomic_load(&s_controller_busy) || mp3_player_wait_stopped(3000) != ESP_OK) {
        ESP_LOGE(TAG, "deinit timeout: keep queue and playlist mapped until producers exit");
        return;
    }
    /* No producer or callback can now access the queue or SD metadata. */
    mp3_player_set_stopped_callback(NULL);

    /* 不能把控制任务挂起在通知回调持有的锁内。 */
    taskENTER_CRITICAL(&s_event_mux);
    s_track_stopping = true;
    taskEXIT_CRITICAL(&s_event_mux);
    for (;;) {
        taskENTER_CRITICAL(&s_event_mux);
        bool publishing = s_track_publishing;
        taskEXIT_CRITICAL(&s_event_mux);
        if (!publishing) break;
        vTaskDelay(1);
    }

    /* 3. 挂起控制器任务（Core0，可能阻塞在 xQueueReceive） */
    if (s_task != NULL) {
        vTaskSuspend(s_task);
        vTaskDelete(s_task);
        s_task = NULL;
    }

    /* 4. 删除命令队列 */
    if (s_queue != NULL) {
        vQueueDelete(s_queue);
        s_queue = NULL;
    }

    taskENTER_CRITICAL(&s_event_mux);
    player_track_callback_t callback = s_track_callback;
    taskEXIT_CRITICAL(&s_event_mux);
    if (callback != NULL) callback(NULL);

    /* 5. 卸载播放列表（munmap + 清空指针） */
    playlist_deinit();

    s_ready = false;
    s_has_current = false;
    ESP_LOGI(TAG, "player controller released (playback stopped, task suspended, "
                  "queue deleted, playlist unmapped)");
}

void player_controller_play(void)
{
    player_post_cmd(CMD_PLAY, 0);
}

void player_controller_pause(void)
{
    player_post_cmd(CMD_PAUSE, 0);
}

void player_controller_toggle(void)
{
    player_post_cmd(CMD_TOGGLE, 0);
}

void player_controller_next(void)
{
    player_post_cmd(CMD_NEXT, 0);
}

void player_controller_prev(void)
{
    player_post_cmd(CMD_PREV, 0);
}

void player_controller_seek(uint32_t target_s)
{
    player_post_cmd(CMD_SEEK, target_s);
}

void player_controller_play_song(uint32_t global_idx)
{
    player_post_cmd(CMD_PLAY_SONG, global_idx);
}

void player_controller_stop(void)
{
    player_post_cmd(CMD_STOP, 0);
}

void player_controller_set_loop_mode(player_loop_mode_t mode)
{
    if (mode > PLAYER_LOOP_LIST) {
        mode = PLAYER_LOOP_LIST;
    }
    s_loop = mode;
    /* 同步持久化到 NVS，开机自动恢复 */
    config_store_set_loop_mode((uint8_t)mode);
    player_post_cmd(CMD_PUBLISH_TRACKS, 0);
}

player_loop_mode_t player_controller_get_loop_mode(void)
{
    return s_loop;
}

void player_controller_set_shuffle(bool on)
{
    player_post_cmd(CMD_SET_SHUFFLE, on ? 1 : 0);
}

bool player_controller_get_shuffle(void)
{
    return s_shuffle;
}

void player_controller_save_last_position(void)
{
    if (!s_ready) {
        return;
    }
/* ⚠ NightPlayer 原版机制：只记忆当前歌曲，不记忆秒数位置（pos 恒为 0，开机从歌曲开头开始） */
    player_persist_position();
    /* 记录关机前播放状态（NVS）：true=当时在播放（开机自动播放） */
    config_store_set_was_playing(mp3_player_get_state() == MP3_STATE_PLAYING);
    ESP_LOGI(TAG, "save last position: song #%u was_playing=%d%s",
             (unsigned)s_cur_global,
             (int)(mp3_player_get_state() == MP3_STATE_PLAYING),
             s_shuffle ? " (shuffle)" : "");
}

void player_controller_get_status(player_controller_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));

    taskENTER_CRITICAL(&s_event_mux);
    out->loop_mode = s_loop;
    out->dir_count = s_dir_count;
    out->total_song_count = s_song_count;
    out->cur_global = s_cur_global;
    out->cur_dir = s_cur_dir;
    out->cur_song_in_dir = s_cur_song_in_dir;
    out->dir_song_count = s_dir_song_count;
    out->has_song = (s_ready && s_song_count > 0);
    out->has_current = s_ready && s_has_current;

    snprintf(out->dir_name, sizeof(out->dir_name), "%s", s_dir_name);
    snprintf(out->song_name, sizeof(out->song_name), "%s", s_song_name);
    /* 标题回退文件名；无作曲家时留空（不再用目录名冒充） */
    snprintf(out->title, sizeof(out->title), "%s",
             s_meta_title[0] ? s_meta_title : s_song_name);
    snprintf(out->subtitle, sizeof(out->subtitle), "%s", s_meta_subtitle);
    taskEXIT_CRITICAL(&s_event_mux);

    out->playing = mp3_player_get_state();
    out->position_s = mp3_player_get_position_s();
    out->duration_s = mp3_player_get_duration_s();
}

const char *player_controller_get_current_path(void)
{
    return s_path_buf;
}

void player_controller_set_track_callback(player_track_callback_t callback)
{
    taskENTER_CRITICAL(&s_event_mux);
    s_track_callback = callback;
    taskEXIT_CRITICAL(&s_event_mux);
    if (s_ready) player_post_cmd(CMD_PUBLISH_TRACKS, 0);
}

bool player_controller_take_event(player_event_t *out)
{
    if (out == NULL) {
        return false;
    }
    taskENTER_CRITICAL(&s_event_mux);
    const bool has = (s_bad_event != PLAYER_EVENT_NONE);
    if (has) {
        out->type = s_bad_event;
        out->time_us = s_bad_event_time_us;
        s_bad_event = PLAYER_EVENT_NONE;   /* 拉取即清空（单槽） */
    }
    taskEXIT_CRITICAL(&s_event_mux);
    return has;
}
