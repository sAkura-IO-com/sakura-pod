#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 查找歌曲封面（内嵌图片优先，其次同目录封面图片） */
esp_err_t cover_art_find(const char *song_path, uint8_t **jpeg_out,
                         uint32_t *len_out);

/** @brief 释放 cover_art_find 返回的缓冲（安全；p 可为 NULL） */
void cover_art_free(void *p);

#ifdef __cplusplus
}
#endif
