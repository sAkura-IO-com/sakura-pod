#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FS_SCAN_NAME_MAX  256

typedef struct {
    char name[FS_SCAN_NAME_MAX];
    bool is_dir;
    uint64_t size;
} fs_entry_t;

/** 扫描目录（目录在前、文件在后，各自按名称排序） */
int fs_scan_dir(const char *path, fs_entry_t *out, int max, bool audio_only);

/** 文件名是否是支持的音频扩展名（不区分大小写） */
bool fs_is_audio_name(const char *name);

/** 格式化文件大小（B/KB/MB/GB） */
void fs_format_size(uint64_t size, char *buf, size_t len);

#ifdef __cplusplus
}
#endif
