/**
 * @file novel_http.h
 * @brief 极薄 HTTP 传输接口（默认用 esp_http_client + esp_crt_bundle 实现）
 *
 * 这是 novel_core 与「具体网络栈」之间唯一的耦合点。将来移植到别的平台时，
 * 只需提供一份同签名的实现即可，业务层/JSON 解析无需改动。
 */
#pragma once

#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 发起一次 GET 请求。
 *
 * @param url           完整 URL（https 走系统根证书校验）
 * @param api_key       非 NULL/空则加请求头 "x-api-key: <key>"
 * @param extra_headers 额外请求头，形如 "A: b\r\nC: d"，可为 NULL
 * @param out_body      成功/失败时回填响应体（由本函数 malloc，调用方 free）；可为 NULL
 * @param out_len       回填响应体长度；可为 NULL
 * @param out_status    回填 HTTP 状态码（连接失败为 0）；可为 NULL
 * @param timeout_ms    单请求总超时（毫秒）
 *
 * @return 仅当状态码 2xx 且无传输错误时返回 ESP_OK。
 */
esp_err_t novel_http_get(const char *url, const char *api_key,
                         const char *extra_headers,
                         char **out_body, size_t *out_len,
                         int *out_status, int timeout_ms);

#ifdef __cplusplus
}
#endif
