/**
 * @file pod_config.h
 * @brief 应用配置持久化接口（NVS）
 *
 * 适合保存小配置：WiFi SSID/密码、蓝牙名、界面选项、播放进度等。
 * 大文件（播放列表、封面缓存）请放 TF 卡 / pldata 分区。
 *
 * 键名限制 1..15 字符（NVS 限制）；建议用短前缀：wifi_ssid、bt_name、app_xxx。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

bool pod_config_has(const char *key);

int32_t pod_config_get_int(const char *key, int32_t def);
void pod_config_set_int(const char *key, int32_t value);

bool pod_config_get_bool(const char *key, bool def);
void pod_config_set_bool(const char *key, bool value);

/** 读取字符串；不存在时写入 def（可为 NULL），返回是否读到了已保存值。 */
bool pod_config_get_str(const char *key, char *out, size_t len,
                        const char *def);
void pod_config_set_str(const char *key, const char *value);

/** blob：*len 传入缓冲大小，返回实际长度。 */
esp_err_t pod_config_get_blob(const char *key, void *out, size_t *len);
void pod_config_set_blob(const char *key, const void *data, size_t len);

void pod_config_erase(const char *key);

#ifdef __cplusplus
}
#endif
