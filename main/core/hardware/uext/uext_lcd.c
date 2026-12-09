/**
 * @file uext_lcd.c
 * @brief 副屏视频输出：ESP32-S31 硬件 JPEG 解码 + QSPI AMOLED 整帧直写
 *
 * 移植自 xkk6663/uext_screen 的 app_lcd_s31.c，改动：
 *  - 目标是 460×460 QSPI AMOLED（不是 RGB 面板），整帧走
 *    display_draw_frame_raw()（自带 DMA 完成等待）；
 *  - Windows 端 xfz1986 IDD 驱动的模式表是固定的（480×480 在表里、
 *    460×460 不在），所以设备上报 480×480：面板 GRAM 也是 480×480，
 *    可见区 x=10..469 / y=0..459，把整幅 480 宽画面写进 GRAM 0..479、
 *    源图纵向偏移 10 行 → 等效于桌面居中裁 460×460；
 *  - QSPI 面板要的是大端 RGB565，输出前逐像素交换高低字节。
 */
#include "core/hardware/uext/uext_lcd.h"

#include <string.h>

#include "core/hardware/display.h"
#include "core/hardware/uext/uext_usb.h"
#include "driver/jpeg_decode.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "uext_lcd";

/* 480×480 解码缓冲（PSRAM）：480 已是 16 的倍数，任何采样方式都不需要
   额外 MCU padding。 */
#define UEXT_DECODE_W UEXT_STREAM_W
#define UEXT_DECODE_H UEXT_STREAM_H
#define UEXT_DECODE_BYTES ((size_t)UEXT_DECODE_W * UEXT_DECODE_H * 2)
/* 可见窗：480 宽 × 460 高，纵向从源图第 10 行开始 */
#define UEXT_DRAW_H UEXT_PANEL_VISIBLE_H
#define UEXT_DRAW_Y_OFF ((UEXT_DECODE_H - UEXT_DRAW_H) / 2)
#define UEXT_DRAW_PITCH ((size_t)UEXT_DECODE_W * 2)

static jpeg_decoder_handle_t s_engine;
static uint8_t *s_buf;

static const jpeg_decode_cfg_t s_dec_cfg = {
    .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
    .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
    .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
};

esp_err_t uext_lcd_init(void)
{
    if (s_engine == NULL) {
        const jpeg_decode_engine_cfg_t eng_cfg = {
            .intr_priority = 0,   /* 0 = 驱动自选 */
            .timeout_ms = 200,
            .flags = { .allow_pd = 0 },
        };
        esp_err_t err = jpeg_new_decoder_engine(&eng_cfg, &s_engine);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "create jpeg decoder failed: %s", esp_err_to_name(err));
            s_engine = NULL;
            return err;
        }
    }
    if (s_buf == NULL) {
        /* 64B 对齐：SPI DMA 直读 PSRAM 要求地址与长度都按 cache line 对齐 */
        s_buf = heap_caps_aligned_alloc(64, UEXT_DECODE_BYTES,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_buf == NULL) {
            ESP_LOGE(TAG, "alloc %u B decode buffer failed",
                     (unsigned)UEXT_DECODE_BYTES);
            jpeg_del_decoder_engine(s_engine);
            s_engine = NULL;
            return ESP_ERR_NO_MEM;
        }
    }
    ESP_LOGI(TAG, "ready: 480x480 -> visible 460x460, buffer %u B",
             (unsigned)UEXT_DECODE_BYTES);
    return ESP_OK;
}

void uext_lcd_deinit(void)
{
    if (s_buf != NULL) {
        heap_caps_free(s_buf);
        s_buf = NULL;
    }
    if (s_engine != NULL) {
        jpeg_del_decoder_engine(s_engine);
        s_engine = NULL;
    }
}

bool uext_lcd_show_jpeg(const uint8_t *jpg, uint32_t len, uint16_t width,
                        uint16_t height)
{
    if (s_engine == NULL || s_buf == NULL || jpg == NULL || len == 0) {
        return false;
    }
    if (width != UEXT_DECODE_W || height != UEXT_DECODE_H) {
        return false;
    }

    uint32_t out_size = 0;
    esp_err_t err = jpeg_decoder_process(s_engine, &s_dec_cfg, jpg, len, s_buf,
                                         UEXT_DECODE_BYTES, &out_size);
    if (err != ESP_OK) {
        ESP_LOGD(TAG, "jpeg decode failed: %s", esp_err_to_name(err));
        return false;
    }

    /* 交换字节序（QSPI 面板要大端 RGB565），只处理要显示的那 460 行 */
    uint16_t *rows = (uint16_t *)(s_buf + (size_t)UEXT_DRAW_Y_OFF * UEXT_DRAW_PITCH);
    const size_t count = (size_t)UEXT_DRAW_H * UEXT_DECODE_W;
    for (size_t i = 0; i < count; i++) {
        const uint16_t v = rows[i];
        rows[i] = (uint16_t)((v >> 8) | (v << 8));
    }

    err = display_draw_frame_raw(rows, -(int)((UEXT_DECODE_W - UEXT_PANEL_VISIBLE_W) / 2),
                                 0, UEXT_DECODE_W, UEXT_DRAW_H);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "panel draw failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}
