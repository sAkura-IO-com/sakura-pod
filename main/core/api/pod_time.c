/**
 * @file pod_time.c
 * @brief 时间统一接口实现
 */
#include "core/api/pod_time.h"

#include "core/hardware/rtc.h"

bool pod_time_get(pod_time_t *out)
{
    if (out == NULL || !rtc_is_ready()) {
        return false;
    }
    rtc_time_t t;
    if (rtc_get_time(&t) != ESP_OK) {
        return false;
    }
    out->year = t.year;
    out->month = t.month;
    out->day = t.day;
    out->hour = t.hour;
    out->minute = t.minute;
    out->second = t.second;
    out->weekday = t.weekday;
    return true;
}

bool pod_time_valid(void)
{
    bool valid = false;
    if (!rtc_is_ready() || rtc_is_valid(&valid) != ESP_OK) {
        return false;
    }
    return valid;
}
