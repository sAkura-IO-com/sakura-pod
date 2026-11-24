#pragma once
#include <stddef.h>
static inline void bt_test_log_consume(size_t tag_size, size_t format_size, ...)
{ (void)tag_size; (void)format_size; }
#define ESP_LOGI(tag, format, ...) bt_test_log_consume(sizeof(tag), sizeof(format), ##__VA_ARGS__)
