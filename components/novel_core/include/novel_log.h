/**
 * @file novel_log.h
 * @brief 小说 App 日志宏。总开关：NOVEL_DEBUG_LOG（默认开，release 可改 0）。
 */
#pragma once

#include "esp_log.h"

#ifndef NOVEL_DEBUG_LOG
#define NOVEL_DEBUG_LOG 1
#endif

#if NOVEL_DEBUG_LOG
#define NOVEL_LOGI(tag, fmt, ...) ESP_LOGI(tag, fmt, ##__VA_ARGS__)
#define NOVEL_LOGW(tag, fmt, ...) ESP_LOGW(tag, fmt, ##__VA_ARGS__)
#define NOVEL_LOGE(tag, fmt, ...) ESP_LOGE(tag, fmt, ##__VA_ARGS__)
#else
#define NOVEL_LOGI(tag, fmt, ...) ((void)(tag), (void)0)
#define NOVEL_LOGW(tag, fmt, ...) ((void)(tag), (void)0)
#define NOVEL_LOGE(tag, fmt, ...) ((void)(tag), (void)0)
#endif
