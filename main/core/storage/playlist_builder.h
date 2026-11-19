#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 播放列表构建器：递归扫描 SD 卡，按 PLST 格式在 PSRAM 构建并写入 pldata
 *  ⚠ 耗时较长，须在大栈任务中调用 */

/** @brief 扫描构建阶段 */
typedef enum {
    PLAYLIST_BUILD_PHASE_SCAN  = 0,  /* 正在扫描 / 遍历目录并收集歌曲 */
    PLAYLIST_BUILD_PHASE_WRITE = 1,  /* 正在把数据写入 Flash 分区（持久化） */
} playlist_build_phase_t;

/** 扫描进度回调（可选） */
typedef void (*playlist_build_progress_cb)(playlist_build_phase_t phase,
                                           uint32_t song_count, void *user_ctx);

/** 构建结果统计 */
typedef struct {
    uint32_t dir_count;     /* 实际目录条目数（含歌曲的目录） */
    uint32_t song_count;    /* 实际歌曲数 */
    uint32_t str_len;       /* 字符串池已用长度 */
    uint32_t total_size;    /* 写入分区的总字节数（= 字符串池起点偏移 + 池长度） */
    bool     truncated;     /* 是否因目录/歌曲/字符串池容量被截断 */
    uint64_t signature;     /* 曲库指纹（音频文件与 .pl 的路径/大小/mtime 之和） */
    uint32_t file_count;    /* 物理音频文件数（不含 .pl 内引用） */
} playlist_build_stats_t;

/** 扫描 SD 卡并构建、保存播放列表 */
esp_err_t playlist_build_from_sd(playlist_build_stats_t *stats,
                                 playlist_build_progress_cb progress_cb,
                                 void *progress_ctx);

/** 快速计算当前 SD 卡曲库指纹（不写 flash、不读音频内容） */
esp_err_t playlist_builder_probe_signature(uint64_t *signature,
                                           uint32_t *file_count);

/** 仅扫描并构建到内存（不写回分区），返回 buffer 供内存解析测试 */
esp_err_t playlist_build_in_memory(playlist_build_stats_t *stats,
                                   const void **out_buf, uint32_t *out_size);

#ifdef __cplusplus
}
#endif
