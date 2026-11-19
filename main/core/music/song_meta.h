#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 歌曲元数据（上位机扫描生成的 .npd 文件解析，见 .ecov 目录） */

/** 歌曲元数据（解析结果，字段为独立分配的内存，用完调 song_meta_free） */
typedef struct {
    char *title;         /* 标题（UTF-8，malloc，可能为 NULL） */
    char *subtitle;      /* 副标题 = 艺术家 - 专辑（UTF-8，malloc，可能为 NULL） */

    uint8_t *jpeg_data;  /* JPEG 封面数据（malloc，无封面为 NULL） */
    uint32_t jpeg_len;   /* JPEG 数据长度（无封面为 0） */
} song_meta_t;

/** 由歌曲完整播放路径构造对应的 .npd 元数据文件路径 */
size_t song_meta_build_npd_path(const char *song_path, char *buf, size_t buf_size);

/** 读取并解析歌曲元数据文件 */
esp_err_t song_meta_load(const char *song_path, song_meta_t *out);

/** @brief 释放 song_meta_load 分配的内存（安全；m 可为 NULL 或全零结构） */
void song_meta_free(song_meta_t *m);

#ifdef __cplusplus
}
#endif
