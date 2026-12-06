#include "core/image/cover_jpeg.h"
#include "core/utils/mem_trace.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "jpeg_decoder.h"          /* 软件解码（espressif/esp_jpeg，tjpgd） */
#include "sdkconfig.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_MALLOC(sz)       heap_caps_malloc((sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_REALLOC(p, sz)   heap_caps_realloc((p), (sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_FREE(p)          heap_caps_free(p)
#include "../../managed_components/lvgl__lvgl/src/libs/gltf/stb_image/stb_image.h"
#pragma GCC diagnostic pop

/* 硬件 JPEG 解码器（ESP32-S31 内置 codec，esp_driver_jpeg）… */
#if CONFIG_UI_COVER_HW_JPEG && SOC_JPEG_DECODE_SUPPORTED
#include "driver/jpeg_decode.h"
#define COVER_JPEG_HW_ENABLED   1
#else
#define COVER_JPEG_HW_ENABLED   0
#endif

static const char *TAG = "cover_jpeg";
static SemaphoreHandle_t s_decode_lock = NULL;
static portMUX_TYPE s_decode_lock_mux = portMUX_INITIALIZER_UNLOCKED;

static void cover_decode_lock(void)
{
    if (s_decode_lock == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_decode_lock_mux);
        if (s_decode_lock == NULL) {
            s_decode_lock = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_decode_lock_mux);
        if (m != NULL) {
            vSemaphoreDelete(m);
        }
    }
    if (s_decode_lock != NULL) {
        xSemaphoreTake(s_decode_lock, portMAX_DELAY);
    }
}

static void cover_decode_unlock(void)
{
    if (s_decode_lock != NULL) {
        xSemaphoreGive(s_decode_lock);
    }
}

/* 像素缓冲分配：优先 PSRAM（8MB 充足，避免挤占内部 RAM），内部 RAM 兜底 */
#define COVER_PIXEL_ALIGN  64

/* 封面解码耗时 > 这个值就打 WARN（460x460 软解 100~300ms 是正常的，只在异常慢时提示）… */
#define COVER_DECODE_SLOW_MS   400

static uint8_t *cover_alloc(size_t size)
{
    uint8_t *buf = heap_caps_aligned_alloc(COVER_PIXEL_ALIGN, size,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        /* ⚠ PSRAM 分配失败时回退内部堆（内存诊断点 34） */
        ESP_LOGW(TAG, "PSRAM alloc %u B failed, fallback to default heap",
                 (unsigned)size);
        buf = heap_caps_aligned_alloc(COVER_PIXEL_ALIGN, size, MALLOC_CAP_8BIT);
    }
    /* 打印落点（CONFIG_MEM_TRACE）：460x460 RGB565 = 423KB 绝不能落内部 RAM */
    mem_trace_ptr(TAG, "pixel", size, buf);
    return buf;
}

/* 把解码产物封装成 LVGL 图片描述符（两条解码路径共用的收尾） */
static void cover_fill_image(lv_image_dsc_t *out, uint8_t *buf,
                             uint32_t width, uint32_t height)
{
    out->header.magic  = LV_IMAGE_HEADER_MAGIC;
    out->header.w      = width;
    out->header.h      = height;
    out->header.cf     = LV_COLOR_FORMAT_RGB565;
    out->header.flags  = 0;
    out->header.stride = width * 2;
    out->data_size     = (uint32_t)width * height * 2;
    out->data          = buf;
}

/* 解码结果签名：把图片稀疏采样后算 RGB 三通道均值并打印中心/左上角像素 */
static void cover_log_signature(const char *how, const lv_image_dsc_t *img)
{
    const uint16_t *px = (const uint16_t *)img->data;
    const uint32_t w = img->header.w;
    const uint32_t h = img->header.h;
    if (px == NULL || w == 0 || h == 0) {
        return;
    }
    uint32_t n = 0;
    uint64_t sum_r = 0, sum_g = 0, sum_b = 0;
    for (uint32_t y = 0; y < h; y += 29) {
        for (uint32_t x = 0; x < w; x += 29) {
            uint16_t v = px[(size_t)y * w + x];
            sum_r += (v >> 11) & 0x1F;
            sum_g += (v >> 5) & 0x3F;
            sum_b += v & 0x1F;
            n++;
        }
    }
    uint32_t c = px[(size_t)(h / 2) * w + (w / 2)];
    ESP_LOGD(TAG, "sig[%s] %ux%u samples=%u avgR=%u avgG=%u avgB=%u "
                  "center=0x%04x (r%u g%u b%u) tl=0x%04x",
             how, (unsigned)w, (unsigned)h, (unsigned)n,
             (unsigned)(sum_r / n), (unsigned)(sum_g / n), (unsigned)(sum_b / n),
             (unsigned)c, (unsigned)((c >> 11) & 0x1F),
             (unsigned)((c >> 5) & 0x3F), (unsigned)(c & 0x1F),
             (unsigned)px[0]);
}

/* 软件解码（espressif/esp_jpeg / tjpgd）—— 兜底路径 */

/* 短边保留至少 240px，避免居中裁剪时放大低分辨率像素。 */
#define COVER_SW_TARGET_SIZE  240

/* 库的头部读取和 skip 回调缺少边界检查；先验证到 SOS，避免越界和尺寸乘法溢出。 */
static esp_err_t cover_sw_get_info(const uint8_t *jpeg, uint32_t len,
                                  esp_jpeg_image_output_t *info)
{
    if (len < 5) {
        return ESP_ERR_INVALID_ARG;
    }
    if (jpeg[0] != 0xFF || jpeg[1] != 0xD8) {
        return ESP_FAIL;
    }
    bool have_frame = false;
    uint32_t pos = 2;
    while (pos < len) {
        if (jpeg[pos] != 0xFF) {
            return ESP_FAIL;
        }
        while (pos < len && jpeg[pos] == 0xFF) {
            pos++;
        }
        if (pos >= len) {
            return ESP_FAIL;
        }
        uint8_t marker = jpeg[pos++];
        if (marker == 0x00 || marker == 0x01 || marker == 0xD8 ||
            (marker >= 0xD0 && marker <= 0xD7)) {
            continue;
        }
        if (marker == 0xD9 || len - pos < 2) {
            return ESP_FAIL;
        }
        uint32_t size = ((uint32_t)jpeg[pos] << 8) | jpeg[pos + 1];
        if (size <= 2 || size > len - pos) {
            return ESP_FAIL;
        }
        const uint8_t *payload = jpeg + pos + 2;
        if (marker == 0xC0) { /* SOF0: precision, H, W, components */
            if (have_frame || size < 8 || size != 8U + 3U * payload[5]) {
                return ESP_FAIL;
            }
            info->height = ((uint16_t)payload[1] << 8) | payload[2];
            info->width = ((uint16_t)payload[3] << 8) | payload[4];
            have_frame = true;
        } else if (marker == 0xDA) { /* SOS: components, selectors, scan params */
            return have_frame && size == 6U + 2U * payload[0] &&
                   pos + size < len ? ESP_OK : ESP_FAIL;
        }
        pos += size;
    }
    return ESP_FAIL;
}

static esp_err_t cover_decode_sw(const uint8_t *jpeg, uint32_t len,
                                 lv_image_dsc_t *out)
{
    /* 先只解析头部拿尺寸（不分配大缓冲），确认图片信息合法 */
    esp_jpeg_image_cfg_t cfg = {
        .indata = (uint8_t *)jpeg,
        .indata_size = len,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
        .flags = {
            /* ⚠ 必须 0：v9 由 flush 回调统一交换字节序，这里再交换会错乱 */
            .swap_color_bytes = 0,
        },
    };
    esp_jpeg_image_output_t info = {0};
    esp_err_t r = cover_sw_get_info(jpeg, len, &info);
    if (r != ESP_OK || info.width == 0 || info.height == 0) {
        ESP_LOGE(TAG, "jpeg info failed: %s (w=%u h=%u)",
                 esp_err_to_name(r), (unsigned)info.width, (unsigned)info.height);
        return (r != ESP_OK) ? r : ESP_FAIL;
    }
    /* 防御异常尺寸；保持软件 4096、硬件 512 的上限不变。 */
    if (info.width > 4096 || info.height > 4096) {
        ESP_LOGE(TAG, "jpeg size too large: %ux%u", (unsigned)info.width, (unsigned)info.height);
        return ESP_ERR_INVALID_SIZE;
    }

    uint32_t min_dim = info.width < info.height ? info.width : info.height;
    uint32_t div = 1;
    if (min_dim / 8 >= COVER_SW_TARGET_SIZE) {
        cfg.out_scale = JPEG_IMAGE_SCALE_1_8;
        div = 8;
    } else if (min_dim / 4 >= COVER_SW_TARGET_SIZE) {
        cfg.out_scale = JPEG_IMAGE_SCALE_1_4;
        div = 4;
    } else if (min_dim / 2 >= COVER_SW_TARGET_SIZE) {
        cfg.out_scale = JPEG_IMAGE_SCALE_1_2;
        div = 2;
    }

    /* tjpgd 丢弃不足一个缩放像素的边界，输出紧凑且写满，无需 MCU 余量或清零。 */
    uint32_t out_w = info.width / div;
    uint32_t out_h = info.height / div;
    size_t pixel_bytes = (size_t)out_w * out_h * 2;
    uint8_t *buf = cover_alloc(pixel_bytes);
    if (buf == NULL) {
        ESP_LOGE(TAG, "alloc %u B failed", (unsigned)pixel_bytes);
        return ESP_ERR_NO_MEM;
    }
    cfg.outbuf = buf;
    cfg.outbuf_size = pixel_bytes;

    esp_jpeg_image_output_t outimg;
    r = esp_jpeg_decode(&cfg, &outimg);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "jpeg decode failed: %s", esp_err_to_name(r));
        free(buf);
        return r;
    }
    if (outimg.width != out_w || outimg.height != out_h ||
        outimg.output_len != pixel_bytes) {
        ESP_LOGE(TAG, "jpeg output size mismatch");
        free(buf);
        return ESP_FAIL;
    }

    cover_fill_image(out, buf, outimg.width, outimg.height);
    ESP_LOGD(TAG, "sw decoded %ux%u (%u B)",
             (unsigned)outimg.width, (unsigned)outimg.height,
             (unsigned)outimg.output_len);
    return ESP_OK;
}

/* 硬件解码（ESP32-S31 内置 JPEG codec + DMA2D） */

#if COVER_JPEG_HW_ENABLED

/* 解码引擎：进程内单实例，懒创建后常驻 */
static jpeg_decoder_handle_t s_engine       = NULL;
static bool                  s_engine_tried = false;

/* MCU 对齐尺寸：硬件按 MCU（最小编码单元）整块输出，YUV420/422 的宽度会被向上对齐到 16…
   ⚠ 这一步不能省 */
static void cover_hw_padded_size(jpeg_down_sampling_type_t sampling,
                                 uint32_t width, uint32_t height,
                                 uint32_t *padded_w, uint32_t *padded_h)
{
    uint32_t mcu_x = 8;
    uint32_t mcu_y = 8;
    if (sampling == JPEG_DOWN_SAMPLING_YUV422) {
        mcu_x = 16;     /* H=2 V=1 */
    } else if (sampling == JPEG_DOWN_SAMPLING_YUV420) {
        mcu_x = 16;     /* H=2 V=2 */
        mcu_y = 16;
    }
    *padded_w = (width + mcu_x - 1) / mcu_x * mcu_x;
    *padded_h = (height + mcu_y - 1) / mcu_y * mcu_y;
}

/* 硬件解码失败时的缓冲隔离区：DMA2D 停止后可能仍有残余写回，立刻 free 会让
   这块内存被重新分配并踩坏堆。先挂起，等下一次解码（通常 ≥100ms）再释放。 */
static uint8_t *s_hw_quarantine = NULL;

static void cover_hw_quarantine_release(void)
{
    if (s_hw_quarantine != NULL) {
        free(s_hw_quarantine);
        s_hw_quarantine = NULL;
    }
}

static void cover_hw_quarantine_put(uint8_t *buf)
{
    cover_hw_quarantine_release();
    s_hw_quarantine = buf;
}

/* 尾部 EOI 预检：部分内嵌封面缺少 FFD9，硬件解码会以 INVALID_STATE 失败，
   软件解码则能容忍。提前拦截这类图，避免进入失败清理路径。 */
static bool cover_jpeg_has_eoi(const uint8_t *jpeg, uint32_t len)
{
    uint32_t tail = len < 128 ? len : 128;
    for (uint32_t i = tail; i >= 2; i--) {
        if (jpeg[len - i] == 0xFF && jpeg[len - i + 1] == 0xD9) {
            return true;
        }
    }
    return false;
}

/* 懒创建解码引擎。返回 NULL 表示硬件路径不可用（此后一直走软件解码）。 */
static jpeg_decoder_handle_t cover_hw_engine(void)
{
    if (s_engine != NULL) {
        return s_engine;
    }
    if (s_engine_tried) {
        return NULL;
    }
    s_engine_tried = true;

    jpeg_decode_engine_cfg_t cfg = {
        .intr_priority = 0,     /* 0 = 驱动自选（JPEG 允许 LowMed） */
        .timeout_ms    = 500,   /* 460x460 实测 10ms 量级，500ms 足够宽松 */
        .flags = { .allow_pd = 0 },   /* 不进睡眠保持（本项目不做 deep sleep） */
    };
    esp_err_t r = jpeg_new_decoder_engine(&cfg, &s_engine);
    if (r != ESP_OK) {
        ESP_LOGW(TAG, "hw jpeg engine create failed: %s，改用软件解码",
                 esp_err_to_name(r));
        s_engine = NULL;
        return NULL;
    }
    ESP_LOGI(TAG, "hw jpeg decoder ready (ESP32-S31 JPEG codec)");
    return s_engine;
}

static esp_err_t cover_decode_hw(const uint8_t *jpeg, uint32_t len,
                                 lv_image_dsc_t *out)
{
    /* 上一轮失败缓冲此时已静置至少一次软件解码的时长，DMA 早已结束 */
    cover_hw_quarantine_release();

    jpeg_decoder_handle_t engine = cover_hw_engine();
    if (engine == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    /* 1. 先读头部（纯解析、不用硬件），拿尺寸与采样方式 */
    jpeg_decode_picture_info_t info;
    esp_err_t r = jpeg_decoder_get_info(jpeg, len, &info);
    if (r != ESP_OK || info.width == 0 || info.height == 0) {
        ESP_LOGW(TAG, "hw jpeg info failed: %s", esp_err_to_name(r));
        return (r != ESP_OK) ? r : ESP_FAIL;
    }
    /* 与软件路径一致的防御；另外硬件只支持"总像素数能被 8 整除"的图 */
    if (info.width > 512 || info.height > 512 ||
        (info.width * info.height) % 8 != 0) {
        ESP_LOGW(TAG, "hw jpeg unsupported size: %ux%u",
                 (unsigned)info.width, (unsigned)info.height);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!cover_jpeg_has_eoi(jpeg, len)) {
        ESP_LOGD(TAG, "hw jpeg missing EOI, use sw");
        return ESP_ERR_NOT_SUPPORTED;
    }

    /* 2. 按 MCU 对齐尺寸分配输出缓冲
       ⚠ 必须用 jpeg_alloc_decoder_mem */
    uint32_t padded_w = 0;
    uint32_t padded_h = 0;
    cover_hw_padded_size(info.sample_method, info.width, info.height,
                         &padded_w, &padded_h);

    jpeg_decode_memory_alloc_cfg_t mem_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    size_t alloc_size = 0;
    uint8_t *buf = jpeg_alloc_decoder_mem((size_t)padded_w * padded_h * 2,
                                          &mem_cfg, &alloc_size);
    if (buf == NULL) {
        ESP_LOGE(TAG, "hw alloc %u B failed",
                 (unsigned)((size_t)padded_w * padded_h * 2));
        return ESP_ERR_NO_MEM;
    }
    mem_trace_ptr(TAG, "pixel(hw)", alloc_size, buf);

    /* 3. 解码：输出 RGB565 */
    jpeg_decode_cfg_t dec_cfg = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order     = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
        .conv_std      = JPEG_YUV_RGB_CONV_STD_BT601,
    };
    uint32_t out_size = 0;
    r = jpeg_decoder_process(engine, &dec_cfg, jpeg, len, buf, alloc_size,
                             &out_size);
    if (r != ESP_OK) {
        ESP_LOGW(TAG, "hw jpeg decode failed: %s，本次退回软件解码",
                 esp_err_to_name(r));
        cover_hw_quarantine_put(buf);
        return r;
    }

    /* 4. 压实每行：硬件按 padded_w 宽输出（460 → 464），而 LVGL 的绘制路径要求紧凑布局… */
    if (padded_w != info.width) {
        const size_t row   = (size_t)info.width * 2;
        const size_t pitch = (size_t)padded_w * 2;
        for (uint32_t y = 1; y < info.height; y++) {
            memmove(buf + (size_t)y * row, buf + (size_t)y * pitch, row);
        }
    }

    cover_fill_image(out, buf, info.width, info.height);
    ESP_LOGD(TAG, "hw decoded %ux%u (padded %ux%u, %u B)",
             (unsigned)info.width, (unsigned)info.height,
             (unsigned)padded_w, (unsigned)padded_h, (unsigned)out_size);
    return ESP_OK;
}

#endif /* COVER_JPEG_HW_ENABLED */

/* ------------------------------------------------------------------ */
/* 对外接口                                                            */
/* ------------------------------------------------------------------ */

static esp_err_t cover_decode_stbi(const uint8_t *jpeg, uint32_t len, lv_image_dsc_t *out)
{
    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory(jpeg, (int)len, &w, &h, &comp) ||
        w <= 0 || h <= 0 || w > 4096 || h > 4096) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *rgb = stbi_load_from_memory(jpeg, (int)len, &w, &h, &comp, 3);
    if (rgb == NULL || w <= 0 || h <= 0) {
        if (rgb) stbi_image_free(rgb);
        return ESP_FAIL;
    }
    const size_t px_cnt = (size_t)w * (size_t)h;
    uint8_t *buf = cover_alloc(px_cnt * 2);
    if (buf == NULL) {
        stbi_image_free(rgb);
        return ESP_ERR_NO_MEM;
    }
    uint16_t *dst = (uint16_t *)buf;
    for (size_t i = 0; i < px_cnt; i++) {
        uint8_t r = rgb[i * 3 + 0];
        uint8_t g = rgb[i * 3 + 1];
        uint8_t b = rgb[i * 3 + 2];
        dst[i] = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    }
    stbi_image_free(rgb);
    cover_fill_image(out, buf, (uint32_t)w, (uint32_t)h);
    return ESP_OK;
}

esp_err_t cover_jpeg_decode(const uint8_t *jpeg, uint32_t len, lv_image_dsc_t *out)
{
    if (jpeg == NULL || len == 0 || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    int64_t t0 = esp_timer_get_time();
    esp_err_t r = ESP_ERR_NOT_SUPPORTED;
    const char *how = "sw";

    cover_decode_lock();
#if COVER_JPEG_HW_ENABLED
    /* 硬件优先；任何失败都退回软件解码（封面不能因为硬件路径出问题而消失） */
    r = cover_decode_hw(jpeg, len, out);
    if (r == ESP_OK) {
        how = "hw";
    } else {
        memset(out, 0, sizeof(*out));
        r = cover_decode_sw(jpeg, len, out);
    }
#else
    r = cover_decode_sw(jpeg, len, out);
#endif
    if (r != ESP_OK) {
        memset(out, 0, sizeof(*out));
        r = cover_decode_stbi(jpeg, len, out);
        if (r == ESP_OK) {
            how = "stbi";
        }
    }
    cover_decode_unlock();

    if (r == ESP_OK) {
        int32_t ms = (int32_t)((esp_timer_get_time() - t0) / 1000);
        ESP_LOGI(TAG, "decoded %ux%u (%u B) in %d ms [%s]",
                 (unsigned)out->header.w, (unsigned)out->header.h,
                 (unsigned)out->data_size, (int)ms, how);
        if (ms > COVER_DECODE_SLOW_MS) {
            ESP_LOGW(TAG, "cover decode slow: %d ms（软解 100~300ms 属正常）", (int)ms);
        }
        cover_log_signature(how, out);
    }
    return r;
}

void cover_jpeg_free(lv_image_dsc_t *img)
{
    if (img == NULL) {
        return;
    }
    if (img->data != NULL) {
        heap_caps_free((void *)img->data);
    }
    memset(img, 0, sizeof(*img));
}
