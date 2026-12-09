/**
 * @file uext_frame.c
 * @brief 副屏 USB 视频帧池实现
 */
#include "core/hardware/uext/uext_frame.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

static const char *TAG = "uext_frame";

#define UEXT_FRAMES_MAX 8

static QueueHandle_t s_empty_q;
static QueueHandle_t s_filled_q;
static uext_frame_t s_frames[UEXT_FRAMES_MAX];

esp_err_t uext_frames_init(int count, size_t cap)
{
    if (count <= 0 || count > UEXT_FRAMES_MAX || cap == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(s_frames, 0, sizeof(s_frames));
    s_empty_q = xQueueCreate(count, sizeof(uext_frame_t *));
    s_filled_q = xQueueCreate(count, sizeof(uext_frame_t *));
    if (s_empty_q == NULL || s_filled_q == NULL) {
        ESP_LOGE(TAG, "queue create failed");
        goto fail;
    }
    for (int i = 0; i < count; i++) {
        uint8_t *buf = heap_caps_aligned_alloc(64, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf == NULL) {
            ESP_LOGE(TAG, "psram alloc %u B failed (frame %d)",
                     (unsigned)cap, i);
            goto fail;
        }
        s_frames[i].cap = cap;
        s_frames[i].data = buf;
        uext_frame_t *f = &s_frames[i];
        if (xQueueSend(s_empty_q, &f, 0) != pdPASS) {
            goto fail;
        }
    }
    ESP_LOGI(TAG, "frame pool: %d x %u KB (PSRAM)", count, (unsigned)(cap / 1024));
    return ESP_OK;

fail:
    uext_frames_deinit();
    return ESP_ERR_NO_MEM;
}

void uext_frames_deinit(void)
{
    for (int i = 0; i < UEXT_FRAMES_MAX; i++) {
        if (s_frames[i].data != NULL) {
            heap_caps_free(s_frames[i].data);
            s_frames[i].data = NULL;
        }
    }
    if (s_empty_q != NULL) {
        vQueueDelete(s_empty_q);
        s_empty_q = NULL;
    }
    if (s_filled_q != NULL) {
        vQueueDelete(s_filled_q);
        s_filled_q = NULL;
    }
}

uext_frame_t *uext_frame_get_empty(void)
{
    uext_frame_t *f = NULL;
    if (s_empty_q != NULL && xQueueReceive(s_empty_q, &f, 0) == pdPASS) {
        return f;
    }
    return NULL;
}

uext_frame_t *uext_frame_get_filled(uint32_t timeout_ms)
{
    uext_frame_t *f = NULL;
    if (s_filled_q == NULL) {
        return NULL;
    }
    TickType_t ticks = (timeout_ms == 0) ? 0 : pdMS_TO_TICKS(timeout_ms);
    if (xQueueReceive(s_filled_q, &f, ticks) == pdPASS) {
        return f;
    }
    return NULL;
}

esp_err_t uext_frame_return_empty(uext_frame_t *frame)
{
    if (frame == NULL || s_empty_q == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    frame->info.received = 0;
    frame->info.total = 0;
    if (xQueueSend(s_empty_q, &frame, 0) != pdPASS) {
        ESP_LOGE(TAG, "empty queue full");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t uext_frame_send_filled(uext_frame_t *frame)
{
    if (frame == NULL || s_filled_q == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xQueueSend(s_filled_q, &frame, 0) != pdPASS) {
        ESP_LOGW(TAG, "filled queue full, drop frame");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
