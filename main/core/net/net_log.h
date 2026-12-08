#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 网络日志：通过 WiFi/UDP 把 ESP_LOG 推送到电脑端。
 * 开关状态持久化到 NVS，默认关闭；仅当开关开启且 WiFi 已连接时发送。 */
void net_log_init(void);

bool net_log_get_enabled(void);
void net_log_set_enabled(bool on);

/* 目标主机/端口（来自 Kconfig） */
const char *net_log_target_host(void);
int net_log_target_port(void);

#ifdef __cplusplus
}
#endif