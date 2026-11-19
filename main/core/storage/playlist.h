#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/storage/playlist_format.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 播放列表读取/解析 API（pldata mmap，省 RAM） */

/** 初始化播放列表（校验有效 + 内存映射 + 解析各分区指针） */
esp_err_t playlist_init(void);

/** 从内存 buffer 解析播放列表（不写回、不 mmap，用于测试内存内容） */
esp_err_t playlist_init_from_buffer(const void *data);

/** @brief 释放播放列表映射（可重复调用） */
void playlist_deinit(void);

/** @brief 目录条目总数 */
uint32_t playlist_dir_count(void);

/** @brief 歌曲总数（= 最后一个目录的 song_start + song_count，无目录时为 0） */
uint32_t playlist_song_count(void);

/** 判断目录/歌单条目是否是 .pl 文本歌单（只看名字后缀，忽略大小写） */
bool playlist_dir_is_pl(const char *name);

/** 歌曲总数（不含歌单目录，即只统计文件夹里的歌曲） */
uint32_t playlist_song_count_excluding_pl(void);

/** @brief 取第 i 个目录条目（i < playlist_dir_count()） */
const playlist_dir_entry_t *playlist_dir_at(uint32_t i);

/** @brief 取第 i 首歌曲条目（i < playlist_song_count()） */
const playlist_song_entry_t *playlist_song_at(uint32_t i);

/** @brief 取字符串池中索引为 idx 的 null-terminated 字符串 */
const char *playlist_get_string(uint32_t idx);

/** 构造第 song_idx 首歌曲的完整播放路径（含 /sdcard 前缀） */
size_t playlist_build_path(uint32_t song_idx, char *buf, size_t buf_size);

#ifdef __cplusplus
}
#endif
