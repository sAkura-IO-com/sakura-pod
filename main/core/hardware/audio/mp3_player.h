#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "core/audio/audio_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 本地播放器（MP3/FLAC/OGG Vorbis 流式解码 + 播放控制） */

/** 播放状态 */
typedef enum {
    MP3_STATE_IDLE = 0,     /* 未在播放 */
    MP3_STATE_PLAYING,      /* 播放中 */
    MP3_STATE_PAUSED,       /* 已暂停 */
} mp3_player_state_t;

/** 播放停止原因（供上层区分用户停止 / 自然播完 / 坏曲类别） */
typedef enum {
    MP3_STOP_USER = 0,             /* 用户主动停止（手动切歌/暂停后停止） */
    MP3_STOP_NATURAL,              /* 自然播完 */
    MP3_STOP_FILE_MISSING,         /* 文件不存在/打开失败 */
    MP3_STOP_DATA_CORRUPT,         /* 音频数据损坏（无有效帧/无音频数据/读取失败） */
    MP3_STOP_FORMAT_UNSUPPORTED,   /* 音频格式不支持（采样率不在支持表等） */
    MP3_STOP_OUTPUT_ERROR,         /* 流/资源不可用；不是坏曲，不自动跳过 */
} mp3_player_stop_reason_t;

/** 播放停止回调（在播放任务上下文调用，用于自动播放下一曲等） */
typedef void (*mp3_player_stopped_cb_t)(mp3_player_stop_reason_t reason, uint32_t generation);

/** Controller start: open paused atomically and seek before submitting any PCM.
 * generation is returned unchanged with completion, to reject obsolete tracks. */
esp_err_t mp3_player_start(const char *path, audio_session_t session, bool paused,
                           uint32_t position_s, uint32_t generation, uint32_t intent_epoch);

/** Preserve the original service epoch when resuming from queued user work. */
esp_err_t mp3_player_resume_at(uint32_t intent_epoch);

/** Nonblocking, atomic-only safety pause for an already-gated service callback. */
void mp3_player_interrupt(void);

/** Wait for producer/file/stream cleanup; never call from a session callback. */
esp_err_t mp3_player_wait_stopped(uint32_t timeout_ms);

/** 开始播放指定音频（MP3/FLAC/OGG，Core1 后台任务，非阻塞） */
esp_err_t mp3_player_play(const char *path);

/** @brief 暂停播放（若正在播放） */
esp_err_t mp3_player_pause(void);

/** @brief 恢复播放（若已暂停） */
esp_err_t mp3_player_resume(void);

/** @brief 停止播放并释放资源 */
esp_err_t mp3_player_stop(void);

/** 跳转到指定播放位置（秒） */
esp_err_t mp3_player_seek(uint32_t target_s);

/** @brief 获取当前播放状态 */
mp3_player_state_t mp3_player_get_state(void);

/** 获取已提交到 sink 的本流位置（秒），不等同于耳机实际播放完成。 */
uint32_t mp3_player_get_position_s(void);

/** @brief 获取总时长（秒，由文件大小 / 码率估算） */
uint32_t mp3_player_get_duration_s(void);

/** 设置播放停止回调 */
void mp3_player_set_stopped_callback(mp3_player_stopped_cb_t cb);

/** @brief 请求合成提示音（转发 pod_audio_beep_ex，任意任务可调）。
 *  常驻输出任务立即消费：播放中混音 duck，暂停/切歌间隙/空闲独播，不依赖播放任务。
 *  @param freq_hz 频率；ms 时长；decay true=指数衰减"叮"，false=平直短包络 */
esp_err_t mp3_player_beep(uint16_t freq_hz, uint16_t ms, bool decay);


#ifdef __cplusplus
}
#endif
