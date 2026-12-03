/**
 * @file novel_cache.h
 * @brief 简单的文件缓存工具（SD 卡 / 任意已挂载路径）。
 *
 * 只做「键→文件」的读写与目录创建，不含业务语义。上层用它缓存
 * detail/toc/chapter/cover/shelf。跨板：依赖 POSIX stdio + mkdir。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 设置缓存根目录（如 "/sdcard/novel"）。不设置则读写全部失败。 */
void novel_cache_set_root(const char *root);
const char *novel_cache_root(void);

/** 由两段字符串生成稳定短 id（FNV-1a 64 位，16 字符 hex，malloc）。 */
char *novel_id_hex(const char *a, const char *b);

/** 读文件到堆缓冲（PSRAM 优先），*out 需 free。成功返回 0。 */
int novel_cache_read(const char *rel, void **out, size_t *len);

/** 写文件（自动建父目录）。成功返回 0。 */
int novel_cache_write(const char *rel, const void *data, size_t len);

bool novel_cache_exists(const char *rel);

/** 返回缓存根 + rel 的完整路径（malloc）。 */
char *novel_cache_full(const char *rel);

#ifdef __cplusplus
}
#endif
