/**
 * @file novel_cover.h
 * @brief 封面缓存/下载：返回图片字节（缓存优先），可无 SD 仅下载。
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 读取封面字节（PSRAM，调用方 free）。缓存命中直接返回；否则下载并尽力写缓存。
 * 成功返回 0；失败 <0。无需设置 cache root 也能下载（只是不落盘）。
 */
int novel_cover_load(const char *cover_url, void **out, size_t *len);

/** 兼容旧接口：确保已缓存/下载并返回本地路径（malloc）。失败 NULL。 */
char *novel_cover_get(const char *cover_url);

#ifdef __cplusplus
}
#endif
