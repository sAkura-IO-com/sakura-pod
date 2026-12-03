/**
 * @file tag_reader.h
 * @brief 扫描期轻量标签读取：MP3 ID3 / FLAC Vorbis Comment / OGG Vorbis
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 读取文件内嵌 title/artist；没有标签时输出空串。失败不报错。 */
void tag_reader_read(const char *path, char *title, size_t title_len,
                     char *artist, size_t artist_len);

/* 读取文件内嵌 ReplayGain（16.16 定点线性增益，65536 = 1.0 = 0dB；无标签返回 65536） */
uint32_t tag_reader_read_replay_gain(const char *path);

#ifdef __cplusplus
}
#endif
