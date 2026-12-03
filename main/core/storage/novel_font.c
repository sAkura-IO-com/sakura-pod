/**
 * @file novel_font.c
 * @brief dict 分区布局：[0] dict_pinyin.dat，[0x120000] 16B 头("NFNT"+len)+novel_font.bin
 */
#include "core/storage/novel_font.h"

#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"

#define TAG "novel_font"
#define DICT_LABEL "dict"
#define FONT_OFF 0x120000
#define HDR_SIZE 16

static lv_font_t *s_font;
static bool s_tried;

lv_font_t *novel_font_get(void)
{
    if (s_tried) {
        return s_font;
    }
    s_tried = true;

    const esp_partition_t *p = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, DICT_LABEL);
    if (p == NULL) {
        ESP_LOGW(TAG, "dict partition not found");
        return NULL;
    }
    uint8_t hdr[HDR_SIZE];
    if (esp_partition_read(p, FONT_OFF, hdr, sizeof(hdr)) != ESP_OK) {
        return NULL;
    }
    if (memcmp(hdr, "NFNT", 4) != 0) {
        ESP_LOGW(TAG, "no baked novel font in dict partition (flash packed dict?)");
        return NULL;
    }
    uint32_t len = 0;
    memcpy(&len, hdr + 4, sizeof(len));
    if (len == 0 || len > (uint32_t)(p->size - FONT_OFF - HDR_SIZE)) {
        ESP_LOGE(TAG, "bad novel font length %u", (unsigned)len);
        return NULL;
    }
    const void *map = NULL;
    esp_partition_mmap_handle_t handle;
    esp_err_t err = esp_partition_mmap(p, FONT_OFF, HDR_SIZE + len,
                                       ESP_PARTITION_MMAP_DATA, &map, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mmap novel font failed: %d", (int)err);
        return NULL;
    }
    s_font = lv_binfont_create_from_buffer((void *)((const uint8_t *)map + HDR_SIZE),
                                           len);
    if (s_font == NULL) {
        ESP_LOGE(TAG, "lv_binfont_create failed (%u B)", (unsigned)len);
    } else {
        ESP_LOGI(TAG, "novel baked font loaded: %u bytes", (unsigned)len);
    }
    return s_font;
}
