/**
 * @file pod_time.h
 * @brief 时间统一接口（PCF85063A）
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
    uint8_t weekday;   /* 0 = 周日 */
} pod_time_t;

bool pod_time_get(pod_time_t *out);
bool pod_time_valid(void);

#ifdef __cplusplus
}
#endif
