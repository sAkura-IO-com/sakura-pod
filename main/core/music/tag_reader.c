#include "core/music/tag_reader.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"

#define TAG_MAX_TEXT 192
#define TAG_BUF_MAX  (512u * 1024u)
#define TAG_COMMENT_MAX (128u * 1024u)

static uint8_t *tag_alloc(size_t n)
{
    uint8_t *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) p = heap_caps_malloc(n, MALLOC_CAP_8BIT);
    return p;
}

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t rd24be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static uint32_t syncsafe32(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7F) << 21) |
           ((uint32_t)(p[1] & 0x7F) << 14) |
           ((uint32_t)(p[2] & 0x7F) << 7) | (uint32_t)(p[3] & 0x7F);
}

static void trim_text(char *s)
{
    if (s == NULL) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\0' || s[n - 1] == ' ' || s[n - 1] == '\r' ||
                     s[n - 1] == '\n' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static void append_utf8(char *dst, size_t dst_len, size_t *used, uint32_t cp)
{
    if (*used + 4 >= dst_len) return;
    if (cp <= 0x7F) {
        dst[(*used)++] = (char)cp;
    } else if (cp <= 0x7FF) {
        dst[(*used)++] = (char)(0xC0 | (cp >> 6));
        dst[(*used)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp <= 0xFFFF) {
        dst[(*used)++] = (char)(0xE0 | (cp >> 12));
        dst[(*used)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[(*used)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        dst[(*used)++] = (char)(0xF0 | (cp >> 18));
        dst[(*used)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        dst[(*used)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[(*used)++] = (char)(0x80 | (cp & 0x3F));
    }
    dst[*used] = '\0';
}

/* enc: 0=Latin1, 1=UTF-16 with BOM, 2=UTF-16BE, 3=UTF-8 */
static void copy_encoded(char *dst, size_t dst_len, const uint8_t *src,
                         size_t src_len, uint8_t enc)
{
    if (dst == NULL || dst_len == 0) return;
    size_t used = 0;
    dst[0] = '\0';
    if (enc == 3) {
        size_t n = src_len;
        while (n > 0 && src[n - 1] == 0) n--;
        if (n >= dst_len) n = dst_len - 1;
        memcpy(dst, src, n);
        dst[n] = '\0';
        return;
    }
    if (enc == 0) {
        for (size_t i = 0; i < src_len && src[i] != 0; i++) {
            append_utf8(dst, dst_len, &used, src[i]);
        }
        return;
    }
    bool be = (enc == 2);
    size_t i = 0;
    if (enc == 1 && src_len >= 2) {
        if (src[0] == 0xFF && src[1] == 0xFE) {
            be = false;
            i = 2;
        } else if (src[0] == 0xFE && src[1] == 0xFF) {
            be = true;
            i = 2;
        }
    }
    for (; i + 1 < src_len; i += 2) {
        uint32_t cp = be ? ((uint32_t)src[i] << 8 | src[i + 1])
                         : ((uint32_t)src[i + 1] << 8 | src[i]);
        if (cp == 0) break;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < src_len) {
            uint32_t lo = be ? ((uint32_t)src[i + 2] << 8 | src[i + 3])
                             : ((uint32_t)src[i + 3] << 8 | src[i + 2]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        append_utf8(dst, dst_len, &used, cp);
    }
}

static void set_field(char *dst, size_t dst_len, const char *value)
{
    if (dst == NULL || dst_len == 0) return;
    snprintf(dst, dst_len, "%s", value != NULL ? value : "");
    trim_text(dst);
}

static uint32_t le32_at(const uint8_t *p, size_t len, size_t off)
{
    if (off + 4 > len) return 0;
    return rd32le(p + off);
}

/* Vorbis comment payload（不含 packet type/vendor 前缀） */
static void parse_vorbis_comments(const uint8_t *p, size_t len, char *title,
                                  size_t title_len, char *artist,
                                  size_t artist_len)
{
    if (p == NULL || len < 8) return;
    uint32_t vendor_len = le32_at(p, len, 0);
    if (vendor_len > len - 4) return;
    size_t off = 4 + vendor_len;
    if (off + 4 > len) return;
    uint32_t count = le32_at(p, len, off);
    off += 4;
    if (count > 4096) return;
    char value[TAG_MAX_TEXT];
    for (uint32_t i = 0; i < count; i++) {
        uint32_t n = le32_at(p, len, off);
        off += 4;
        if (n > len - off) break;
        const uint8_t *s = p + off;
        off += n;
        const uint8_t *eq = memchr(s, '=', n);
        if (eq == NULL) continue;
        size_t klen = (size_t)(eq - s);
        size_t vlen = n - klen - 1;
        if (vlen >= sizeof(value)) vlen = sizeof(value) - 1;
        memcpy(value, eq + 1, vlen);
        value[vlen] = '\0';
        if (klen == 5 && strncasecmp((const char *)s, "TITLE", 5) == 0) {
            set_field(title, title_len, value);
        } else if (klen == 6 &&
                   strncasecmp((const char *)s, "ARTIST", 6) == 0) {
            set_field(artist, artist_len, value);
        }
    }
}

static void id3_frame_text(char *out, size_t out_len, const uint8_t *data,
                           size_t len)
{
    if (data == NULL || len < 2) return;
    uint8_t enc = data[0];
    if (enc > 3) enc = 0;
    copy_encoded(out, out_len, data + 1, len - 1, enc);
    trim_text(out);
}

static bool parse_id3v2(FILE *f, char *title, size_t title_len, char *artist,
                        size_t artist_len)
{
    uint8_t h[10];
    if (fseek(f, 0, SEEK_SET) != 0 || fread(h, 1, sizeof(h), f) != sizeof(h)) {
        return false;
    }
    if (memcmp(h, "ID3", 3) != 0) return false;
    const uint8_t ver = h[3];
    uint32_t size = syncsafe32(h + 6);
    if (size == 0) return false;
    if (size > TAG_BUF_MAX) size = TAG_BUF_MAX;
    uint8_t *buf = tag_alloc(size);
    if (buf == NULL) return false;
    if (fread(buf, 1, size, f) != size) {
        free(buf);
        return false;
    }
    const bool v22 = (ver == 2);
    size_t off = 0;
    int guard = 0;
    bool got = false;
    while (off + (v22 ? 6u : 10u) <= size && guard++ < 4096) {
        char id[5] = { 0 };
        uint32_t fsz;
        if (v22) {
            memcpy(id, buf + off, 3);
            fsz = rd24be(buf + off + 3);
            off += 6;
        } else {
            memcpy(id, buf + off, 4);
            fsz = (ver >= 4) ? syncsafe32(buf + off + 4)
                             : rd32be(buf + off + 4);
            off += 10;
        }
        if (id[0] == 0) break;
        if (fsz == 0) break;
        if (fsz > size - off) break;
        if ((v22 && strcmp(id, "TT2") == 0) ||
            (!v22 && strcmp(id, "TIT2") == 0)) {
            id3_frame_text(title, title_len, buf + off, fsz);
            got = true;
        } else if ((v22 && strcmp(id, "TP1") == 0) ||
                   (!v22 && strcmp(id, "TPE1") == 0)) {
            id3_frame_text(artist, artist_len, buf + off, fsz);
            got = true;
        }
        off += fsz;
    }
    free(buf);
    return got;
}

static void parse_id3v1(FILE *f, char *title, size_t title_len, char *artist,
                        size_t artist_len)
{
    uint8_t b[128];
    if (fseek(f, -128, SEEK_END) != 0 || fread(b, 1, sizeof(b), f) != sizeof(b)) {
        return;
    }
    if (memcmp(b, "TAG", 3) != 0) return;
    char tmp[TAG_MAX_TEXT];
    if (title[0] == '\0') {
        copy_encoded(tmp, sizeof(tmp), b + 3, 30, 0);
        set_field(title, title_len, tmp);
    }
    if (artist[0] == '\0') {
        copy_encoded(tmp, sizeof(tmp), b + 33, 30, 0);
        set_field(artist, artist_len, tmp);
    }
}

static bool skip_id3_prefix(FILE *f)
{
    uint8_t h[10];
    if (fseek(f, 0, SEEK_SET) != 0 || fread(h, 1, sizeof(h), f) != sizeof(h)) {
        return false;
    }
    if (memcmp(h, "ID3", 3) != 0) {
        fseek(f, 0, SEEK_SET);
        return false;
    }
    const uint32_t size = syncsafe32(h + 6);
    fseek(f, (long)(10 + size), SEEK_SET);
    return true;
}

static void parse_flac(FILE *f, char *title, size_t title_len, char *artist,
                       size_t artist_len)
{
    (void)skip_id3_prefix(f);
    uint8_t magic[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "fLaC", 4) != 0) return;
    for (int guard = 0; guard < 64; guard++) {
        uint8_t h[4];
        if (fread(h, 1, 4, f) != 4) return;
        const bool last = (h[0] & 0x80) != 0;
        const uint8_t type = h[0] & 0x7F;
        const uint32_t len = rd24be(h + 1);
        if (type == 4) {
            if (len > TAG_COMMENT_MAX) return;
            uint8_t *buf = tag_alloc(len);
            if (buf == NULL) return;
            if (fread(buf, 1, len, f) != len) {
                free(buf);
                return;
            }
            parse_vorbis_comments(buf, len, title, title_len, artist,
                                  artist_len);
            free(buf);
            return;
        }
        if (last || fseek(f, (long)len, SEEK_CUR) != 0) return;
    }
}

static void parse_ogg(FILE *f, char *title, size_t title_len, char *artist,
                      size_t artist_len)
{
    const size_t cap = TAG_COMMENT_MAX;
    uint8_t *buf = tag_alloc(cap);
    if (buf == NULL) return;
    fseek(f, 0, SEEK_SET);
    size_t n = fread(buf, 1, cap, f);
    static const uint8_t sig[] = { 0x03, 'v', 'o', 'r', 'b', 'i', 's' };
    for (size_t i = 0; i + sizeof(sig) <= n; i++) {
        if (memcmp(buf + i, sig, sizeof(sig)) == 0) {
            parse_vorbis_comments(buf + i + sizeof(sig), n - i - sizeof(sig),
                                  title, title_len, artist, artist_len);
            break;
        }
    }
    free(buf);
}

void tag_reader_read(const char *path, char *title, size_t title_len,
                     char *artist, size_t artist_len)
{
    if (title != NULL && title_len > 0) title[0] = '\0';
    if (artist != NULL && artist_len > 0) artist[0] = '\0';
    if (path == NULL) return;

    FILE *f = fopen(path, "rb");
    if (f == NULL) return;

    const char *dot = strrchr(path, '.');
    const char *ext = (dot != NULL) ? dot + 1 : "";
    if (strcasecmp(ext, "mp3") == 0) {
        if (!parse_id3v2(f, title, title_len, artist, artist_len)) {
            parse_id3v1(f, title, title_len, artist, artist_len);
        }
    } else if (strcasecmp(ext, "flac") == 0) {
        parse_flac(f, title, title_len, artist, artist_len);
    } else if (strcasecmp(ext, "ogg") == 0) {
        parse_ogg(f, title, title_len, artist, artist_len);
    }
    fclose(f);
}
