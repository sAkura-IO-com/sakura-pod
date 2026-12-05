/**
 * @file assets.c
 * @brief assets 分区映射与字体长度解析
 *
 * 优先 esp_partition_mmap（零拷贝）；映射失败时退化为读入 PSRAM。
 * 字体长度从 sfnt 表目录计算（numTables + 每张表 offset/length 的最大值），
 * 这样即使分区比字体大，也不会把尾部的 0xFF 传给 stb。
 */
#include "core/storage/assets.h"

#include <stdbool.h>
#include <stdint.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"

static const char *TAG = "assets";

#define ASSETS_SUBTYPE 0x40
#define ASSETS_LABEL   "assets"

static const uint8_t *s_font = NULL;
static size_t s_font_size = 0;
static esp_partition_mmap_handle_t s_map_handle = 0;
static bool s_inited = false;

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* 解析 FPK1 字体包总长度；非 FPK1 格式返回 0。 */
static uint32_t fpk_length(const uint8_t *p, size_t avail)
{
    if (avail < 8 || p[0] != 'F' || p[1] != 'P' || p[2] != 'K' || p[3] != '1') {
        return 0;
    }
    const uint32_t cnt = rd_le32(p + 4);
    if (cnt == 0 || cnt > 32) {
        return 0;
    }
    const size_t hdr_size = 8 + (size_t)cnt * 12;
    if (avail < hdr_size) {
        return 0;
    }
    uint64_t end = hdr_size;
    for (uint32_t i = 0; i < cnt; i++) {
        const uint8_t *rec = p + 8 + (size_t)i * 12;
        const uint64_t off = rd_le32(rec + 4);
        const uint64_t len = rd_le32(rec + 8);
        if (off + len > end) {
            end = off + len;
        }
    }
    return (end > hdr_size && end <= UINT32_MAX) ? (uint32_t)end : 0;
}

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

/* 只读 sfnt 目录（前 12 + numTables*16 字节），返回所有表的结束偏移最大值。
 * 不对表体做边界校验，调用方需用分区大小再校验一次。 */
static uint32_t sfnt_length(const uint8_t *p, size_t dir_bytes)
{
    if (dir_bytes < 12) {
        return 0;
    }
    const uint32_t tag = rd_be32(p);
    if (tag != 0x4F54544Fu /* OTTO */ && tag != 0x00010000u /* TrueType */ &&
        tag != 0x74727565u /* true */) {
        return 0;
    }
    const uint16_t num_tables = (uint16_t)(((uint16_t)p[4] << 8) | p[5]);
    if (num_tables == 0 || num_tables > 64) {
        return 0;
    }
    const size_t dir_size = 12 + (size_t)num_tables * 16;
    if (dir_bytes < dir_size) {
        return 0;
    }
    uint64_t end = 0;
    for (uint16_t i = 0; i < num_tables; i++) {
        const uint8_t *rec = p + 12 + (size_t)i * 16;
        const uint64_t off = rd_be32(rec + 8);
        const uint64_t len = rd_be32(rec + 12);
        if (off + len > end) {
            end = off + len;
        }
    }
    return (end > 0 && end <= UINT32_MAX) ? (uint32_t)end : 0;
}

const void *assets_font_get(size_t *out_size)
{
    if (out_size != NULL) {
        *out_size = s_font_size;
    }
    return s_font;
}

const void *assets_binfont_get(uint32_t size_px, size_t *out_size)
{
    if (s_font == NULL || s_font_size < 8) {
        return NULL;
    }
    if (s_font[0] != 'F' || s_font[1] != 'P' || s_font[2] != 'K' ||
        s_font[3] != '1') {
        return NULL;
    }
    const uint32_t cnt = rd_le32(s_font + 4);
    if (cnt == 0 || cnt > 32 || s_font_size < 8 + (size_t)cnt * 12) {
        return NULL;
    }
    for (uint32_t i = 0; i < cnt; i++) {
        const uint8_t *rec = s_font + 8 + (size_t)i * 12;
        const uint32_t px = rd_le32(rec);
        const uint32_t off = rd_le32(rec + 4);
        const uint32_t len = rd_le32(rec + 8);
        if (px == size_px && (uint64_t)off + len <= s_font_size) {
            if (out_size != NULL) {
                *out_size = len;
            }
            return s_font + off;
        }
    }
    return NULL;
}

esp_err_t assets_init(void)
{
    if (s_inited) {
        return s_font != NULL ? ESP_OK : ESP_ERR_NOT_FOUND;
    }
    s_inited = true;

    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ASSETS_SUBTYPE, ASSETS_LABEL);
    if (part == NULL) {
        ESP_LOGW(TAG, "assets 分区不存在（先运行 tools/flash_assets.sh）");
        return ESP_ERR_NOT_FOUND;
    }

    const void *ptr = NULL;
    esp_err_t err = esp_partition_mmap(part, 0, part->size,
                                       ESP_PARTITION_MMAP_DATA, &ptr,
                                       &s_map_handle);
    if (err == ESP_OK) {
        uint32_t len = fpk_length((const uint8_t *)ptr, part->size);
        if (len == 0) {
            len = sfnt_length((const uint8_t *)ptr, part->size);
        }
        if (len >= 1024 && len <= part->size) {
            s_font = (const uint8_t *)ptr;
            s_font_size = len;
            ESP_LOGI(TAG, "assets mmap ok: %u B @%p", (unsigned)len, ptr);
            return ESP_OK;
        }
        ESP_LOGW(TAG, "assets 分区内容不是有效字体（mmap）");
        esp_partition_munmap(s_map_handle);
        s_map_handle = 0;
        return ESP_ERR_INVALID_SIZE;
    }

    /* mmap 不可用：读入 PSRAM（容量换兼容性） */
    ESP_LOGW(TAG, "mmap 失败(%s)，改用 PSRAM 拷贝", esp_err_to_name(err));
    uint8_t hdr[512];
    const size_t hdr_len = sizeof(hdr) < part->size ? sizeof(hdr) : part->size;
    err = esp_partition_read(part, 0, hdr, hdr_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取字体头失败: %s", esp_err_to_name(err));
        return err;
    }
    uint32_t len = fpk_length(hdr, hdr_len);
    if (len == 0) {
        len = sfnt_length(hdr, hdr_len);
    }
    if (len < 1024 || len > part->size) {
        ESP_LOGW(TAG, "assets 分区内容不是有效字体（read）");
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *buf = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = heap_caps_malloc(len, MALLOC_CAP_8BIT);
    }
    if (buf == NULL) {
        ESP_LOGE(TAG, "字体缓冲分配失败（%u B）", (unsigned)len);
        return ESP_ERR_NO_MEM;
    }
    err = esp_partition_read(part, 0, buf, len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取字体失败: %s", esp_err_to_name(err));
        heap_caps_free(buf);
        return err;
    }
    s_font = buf;
    s_font_size = len;
    ESP_LOGI(TAG, "font loaded to RAM: %u B", (unsigned)len);
    return ESP_OK;
}
