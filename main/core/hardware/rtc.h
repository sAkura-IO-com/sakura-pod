#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** PCF85063A 实时时钟（I²C0 共享总线） */

#define RTC_I2C_ADDR            0x51   /* 7-bit 地址 1010 001（datasheet Table 38） */
#define RTC_I2C_TIMEOUT_MS      100

/* 寄存器地址（00h~11h，共 18 个；高位未用，地址自增、11h 后回绕 00h） */
#define RTC_REG_CONTROL_1       0x00
#define RTC_REG_CONTROL_2       0x01
#define RTC_REG_OFFSET          0x02
#define RTC_REG_RAM_BYTE        0x03
#define RTC_REG_SECONDS         0x04
#define RTC_REG_MINUTES         0x05
#define RTC_REG_HOURS           0x06
#define RTC_REG_DAYS            0x07
#define RTC_REG_WEEKDAYS        0x08
#define RTC_REG_MONTHS          0x09
#define RTC_REG_YEARS           0x0A
#define RTC_REG_SECOND_ALARM    0x0B
#define RTC_REG_MINUTE_ALARM    0x0C
#define RTC_REG_HOUR_ALARM      0x0D
#define RTC_REG_DAY_ALARM       0x0E
#define RTC_REG_WEEKDAY_ALARM   0x0F
#define RTC_REG_TIMER_VALUE     0x10
#define RTC_REG_TIMER_MODE      0x11

/* Control_1（00h）位定义 —— datasheet Table 5 */
#define RTC_C1_EXT_TEST         (1u << 7)   /* 外部时钟测试（默认 0） */
#define RTC_C1_STOP             (1u << 5)   /* 1 = 停走时（写时间时用） */
#define RTC_C1_SR               (1u << 4)   /* 软件复位（读恒 0；会清时间，勿用） */
#define RTC_C1_CIE              (1u << 2)   /* 校正中断使能 */
#define RTC_C1_12_24            (1u << 1)   /* 1 = 12 小时制（本项目固定 0 = 24h） */
#define RTC_C1_CAP_SEL          (1u << 0)   /* 0 = 7pF / 1 = 12.5pF（保持默认） */

/* Control_2（01h）位定义 —— datasheet Table 8 */
#define RTC_C2_AIE              (1u << 7)
#define RTC_C2_AF               (1u << 6)   /* 写 0 清除，写 1 不变 */
#define RTC_C2_MI               (1u << 5)
#define RTC_C2_HMI              (1u << 4)
#define RTC_C2_TF               (1u << 3)   /* 写 0 清除 */
#define RTC_C2_COF_MASK         0x07u       /* CLKOUT 频率：[2:0]，111 = 关闭 */

/* Seconds（04h）bit7：振荡停止标志，1 = 时间可能无效 */
#define RTC_SEC_OS              (1u << 7)

/** 时间结构体（语义对齐 Linux struct tm，只保留 RTC 能表达的字段） */
typedef struct {
    uint16_t year;      /* 公元年，如 2026（芯片只有 00~99，固定按 2000+ 解释） */
    uint8_t  month;     /* 1~12 */
    uint8_t  day;       /* 1~31 */
    uint8_t  hour;      /* 0~23（固定 24 小时制） */
    uint8_t  minute;    /* 0~59 */
    uint8_t  second;    /* 0~59 */
    uint8_t  weekday;   /* 0 = 周日 … 6 = 周六（与 tm_wday 一致） */
} rtc_time_t;

/** 初始化 PCF85063A（复用触摸驱动建立的 I²C0 总线） */
esp_err_t rtc_init(void);

/** @brief 驱动是否已就绪（init 成功且芯片应答过） */
bool rtc_is_ready(void);

/** 一次 burst 读 7 字节（04h~0Ah）解析时间
 *  ⚠ 必须一次事务读完 */
esp_err_t rtc_get_time(rtc_time_t *out);

/** @brief 写时间：STOP=1 → 一次事务写 7 字节 → STOP=0（清 OS 位） */
esp_err_t rtc_set_time(const rtc_time_t *t);

/** 时间有效性：OS=0 且字段合理且年份 ≥ 2024 */
esp_err_t rtc_is_valid(bool *valid);

/** @brief 单独读 / 清 OS（振荡停止）标志 */
esp_err_t rtc_get_osf(bool *osf);
esp_err_t rtc_clear_osf(void);

/** 若时间无效则做首次校时（写入"项目诞生日"） */
esp_err_t rtc_init_time_if_invalid(bool *did_write);

/** @brief 寄存器级读写（alarm / timer / offset / RAM_byte 等） */
esp_err_t rtc_read_reg(uint8_t reg, uint8_t *val);
esp_err_t rtc_write_reg(uint8_t reg, uint8_t val);

/** @brief 写 Offset（频率微调）：offset_lsb 为 -64~+63，fast_mode = MODE 位 */
esp_err_t rtc_set_offset(int offset_lsb, bool fast_mode);

/** @brief 与 Linux struct tm 互转（tm_mon 0 基、tm_year 自 1900、tm_wday 0=周日） */
void rtc_time_to_tm(const rtc_time_t *t, struct tm *out);
void rtc_time_from_tm(const struct tm *in, rtc_time_t *t);

/* ---------------------------- 纯函数（可自检） -------------------------- */

/** @brief BCD ↔ 十进制（秒/分/时/日/月/年与全部 alarm 是 BCD；Timer/星期不是） */
uint8_t rtc_bcd_to_bin(uint8_t bcd);
uint8_t rtc_bin_to_bcd(uint8_t bin);

/** @brief 由公历日期算星期（Sakamoto 公式；0=周日，与芯片寄存器一致） */
uint8_t rtc_weekday_from_date(uint16_t year, uint8_t month, uint8_t day);

/** @brief 字段范围 + 当月天数（含闰年）校验；月份 1~12、年份 2000~2099 */
bool rtc_time_is_sane(const rtc_time_t *t);

/** @brief 从 7 字节原始寄存器值（04h~0Ah）解析时间；BCD/范围非法返回错误 */
esp_err_t rtc_decode_time(const uint8_t raw[7], rtc_time_t *out);

#ifdef __cplusplus
}
#endif
