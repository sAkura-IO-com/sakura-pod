/**
 * @file pod_fs.h
 * @brief 文件系统统一接口（SD 卡 + 目录迭代）
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char name[256];
    bool is_dir;
    uint64_t size;
} pod_file_t;

/** 挂载 SD 卡（幂等；无卡返回错误但不崩溃）。 */
esp_err_t pod_fs_init(void);
bool pod_fs_ready(void);
const char *pod_fs_root(void);

/** 标记播放列表失效；下次打开音乐 App 会重新扫描。 */
esp_err_t pod_fs_rescan(void);

typedef struct pod_dir pod_dir_t;

/** 打开目录迭代器（唯一一次分配）。path 可为绝对路径或 /sdcard 相对路径。 */
pod_dir_t *pod_dir_open(const char *path);
/** 读取下一项：1=有，0=结束，<0=错误。out->name 复用调用方缓冲。 */
int pod_dir_read(pod_dir_t *d, pod_file_t *out);
void pod_dir_close(pod_dir_t *d);

/** 便捷版：一次列出最多 max 项，返回数量或负错误码。 */
int pod_fs_list(const char *path, pod_file_t *out, int max);

#ifdef __cplusplus
}
#endif
