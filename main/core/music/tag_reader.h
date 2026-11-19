/**
 * @file tag_reader.h
 * @brief 扫描期轻量标签读取：MP3 ID3 / FLAC Vorbis Comment / OGG Vorbis
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 读取文件内嵌 title/artist；没有标签时输出空串。失败不报错。 */
void tag_reader_read(const char *path, char *title, size_t title_len,
                     char *artist, size_t artist_len);

#ifdef __cplusplus
}
#endif
