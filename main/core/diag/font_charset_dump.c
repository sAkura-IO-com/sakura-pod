/**
 * @file font_charset_dump.c
 * @brief 从 pldata 播放列表提取实际用到的 Unicode 字符
 *
 * 用途：生成音乐列表专用的 2bpp 烘焙字体，字符集贴合用户曲库，
 * 避免把两万多个 CJK 字全部塞进 4MB app 分区。
 *
 * 输出格式：
 *   CHARSET_BEGIN
 *   CHARSET <一段 UTF-8 字符，<=180 字节>
 *   ...
 *   CHARSET_END
 */
#include "core/diag/font_charset_dump.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/storage/playlist.h"
#include "esp_log.h"

static const char *TAG = "charset_dump";

/* BMP 去重位图：0x20..0xFFFF → 8KB */
#define CP_BYTES ((0x10000 + 7) / 8)

static void mark_cp(uint8_t *bits, uint32_t cp)
{
    if (cp >= 0x20 && cp < 0x10000) {
        bits[cp >> 3] |= (uint8_t)(1u << (cp & 7));
    }
}

/* 解码一个 UTF-8 字符，返回码点并推进指针（非法字节按 ASCII 处理） */
static uint32_t utf8_next(const char **pp)
{
    const uint8_t *p = (const uint8_t *)*pp;
    if (*p == 0) {
        return 0;
    }
    uint32_t cp = 0;
    int len = 0;
    if (p[0] < 0x80) {
        cp = p[0];
        len = 1;
    } else if ((p[0] & 0xE0) == 0xC0) {
        cp = p[0] & 0x1F;
        len = 2;
    } else if ((p[0] & 0xF0) == 0xE0) {
        cp = p[0] & 0x0F;
        len = 3;
    } else if ((p[0] & 0xF8) == 0xF0) {
        cp = p[0] & 0x07;
        len = 4;
    } else {
        *pp += 1;
        return 0xFFFD;
    }
    for (int i = 1; i < len; i++) {
        if ((p[i] & 0xC0) != 0x80) {
            *pp += 1;
            return 0xFFFD;
        }
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    *pp += len;
    return cp;
}

static void mark_string(uint8_t *bits, const char *s)
{
    if (s == NULL) {
        return;
    }
    const char *p = s;
    while (*p != 0) {
        const uint32_t cp = utf8_next(&p);
        if (cp != 0) {
            mark_cp(bits, cp);
        }
    }
}

static size_t encode_utf8(uint32_t cp, char out[4])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

void font_charset_dump(void)
{
    uint8_t *bits = calloc(1, CP_BYTES);
    if (bits == NULL) {
        ESP_LOGE(TAG, "no memory");
        return;
    }

    /* ASCII 可见字符始终需要 */
    for (uint32_t c = 0x20; c <= 0x7E; c++) {
        mark_cp(bits, c);
    }

    if (playlist_init() != ESP_OK) {
        ESP_LOGE(TAG, "playlist not available (no valid pldata cache)");
        free(bits);
        return;
    }

    const uint32_t dirs = playlist_dir_count();
    const uint32_t songs = playlist_song_count();
    for (uint32_t i = 0; i < dirs; i++) {
        const playlist_dir_entry_t *d = playlist_dir_at(i);
        if (d != NULL) {
            mark_string(bits, playlist_get_string(d->name_str));
        }
    }
    for (uint32_t i = 0; i < songs; i++) {
        const playlist_song_entry_t *s = playlist_song_at(i);
        if (s != NULL) {
            mark_string(bits, playlist_get_string(s->name_str));
            mark_string(bits, playlist_get_string(s->path_str));
        }
    }

    uint32_t count = 0;
    for (uint32_t cp = 0x20; cp < 0x10000; cp++) {
        if (bits[cp >> 3] & (1u << (cp & 7))) {
            count++;
        }
    }
    ESP_LOGW(TAG, "CHARSET_BEGIN dirs=%u songs=%u chars=%u", (unsigned)dirs,
             (unsigned)songs, (unsigned)count);

    char buf[200];
    size_t pos = 0;
    for (uint32_t cp = 0x20; cp < 0x10000; cp++) {
        if ((bits[cp >> 3] & (1u << (cp & 7))) == 0) {
            continue;
        }
        char enc[4];
        const size_t n = encode_utf8(cp, enc);
        if (pos + n >= sizeof(buf) - 1) {
            buf[pos] = '\0';
            ESP_LOGW(TAG, "CHARSET %s", buf);
            pos = 0;
        }
        memcpy(buf + pos, enc, n);
        pos += n;
    }
    if (pos > 0) {
        buf[pos] = '\0';
        ESP_LOGW(TAG, "CHARSET %s", buf);
    }
    ESP_LOGW(TAG, "CHARSET_END");

    playlist_deinit();
    free(bits);
}
