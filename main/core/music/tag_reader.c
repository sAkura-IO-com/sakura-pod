#include "core/music/tag_reader.h"
#include "core/storage/fat_fast.h"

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
/* 扫描性能：标签文本几乎总在文件头部。先读小窗口，命中即停；
   只有窗口不够（大封面 APIC / 超长 Vorbis comment）才沿文件流继续，
   避免每首歌整段读入几百 KB 的封面/音频数据。 */
#define TAG_ID3_WINDOW (4u * 1024u)
#define TAG_OGG_INITIAL (4u * 1024u)
#define TAG_FRAME_MAX 1024u

static uint8_t *tag_alloc(size_t n)
{
    uint8_t *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT |
                                     MALLOC_CAP_CACHE_ALIGNED);
    if (p == NULL) p = heap_caps_malloc(n, MALLOC_CAP_8BIT | MALLOC_CAP_CACHE_ALIGNED);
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

/* Vorbis comment payload（不含 packet type/vendor 前缀）。
   返回 true = 可以停止读取：TITLE/ARTIST 都已拿到，或整个列表已解析完；
   false = 缓冲截断且字段不全，调用方可扩大读取后重试。
   内嵌封面（METADATA_BLOCK_PICTURE base64）可达几百 KB，只要两个字段
   先命中就不必读完整个 packet。 */
static bool parse_vorbis_comments(const uint8_t *p, size_t len, char *title,
                                  size_t title_len, char *artist,
                                  size_t artist_len)
{
    if (p == NULL || len < 8) return false;
    bool got_title = (title != NULL && title[0] != '\0');
    bool got_artist = (artist != NULL && artist[0] != '\0');
    uint32_t vendor_len = le32_at(p, len, 0);
    if (vendor_len > len - 4) return got_title && got_artist;
    size_t off = 4 + vendor_len;
    if (off + 4 > len) return got_title && got_artist;
    uint32_t count = le32_at(p, len, off);
    off += 4;
    if (count > 4096) return got_title && got_artist;
    char value[TAG_MAX_TEXT];
    for (uint32_t i = 0; i < count; i++) {
        if (off + 4 > len) return false;
        uint32_t n = le32_at(p, len, off);
        off += 4;
        if (n > len - off) return false;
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
            got_title = (title[0] != '\0');
        } else if (klen == 6 &&
                   strncasecmp((const char *)s, "ARTIST", 6) == 0) {
            set_field(artist, artist_len, value);
            got_artist = (artist[0] != '\0');
        }
        if (got_title && got_artist) return true;
    }
    return true;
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

static bool id3_text_frame(const char *id, bool v22, bool *is_title)
{
    if (v22) {
        if (strcmp(id, "TT2") == 0) { *is_title = true; return true; }
        if (strcmp(id, "TP1") == 0) { *is_title = false; return true; }
    } else {
        if (strcmp(id, "TIT2") == 0) { *is_title = true; return true; }
        if (strcmp(id, "TPE1") == 0) { *is_title = false; return true; }
    }
    return false;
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
    const bool v22 = (ver == 2);
    const size_t hdr = v22 ? 6u : 10u;
    bool got_title = false, got_artist = false;

    const size_t win = size < TAG_ID3_WINDOW ? size : TAG_ID3_WINDOW;
    uint8_t *buf = tag_alloc(win);
    if (buf == NULL) return false;
    if (fread(buf, 1, win, f) != win) {
        free(buf);
        return false;
    }
    size_t off = 0;
    int guard = 0;
    while (off + hdr <= win && guard++ < 4096) {
        char id[5] = { 0 };
        uint32_t fsz;
        if (v22) {
            memcpy(id, buf + off, 3);
            fsz = rd24be(buf + off + 3);
        } else {
            memcpy(id, buf + off, 4);
            fsz = (ver >= 4) ? syncsafe32(buf + off + 4)
                             : rd32be(buf + off + 4);
        }
        if (id[0] == 0 || fsz == 0) break;
        if (off + hdr + fsz > win) break;
        if (fsz > size - off - hdr) break;
        bool is_title;
        if (id3_text_frame(id, v22, &is_title)) {
            if (is_title) {
                id3_frame_text(title, title_len, buf + off + hdr, fsz);
                got_title = true;
            } else {
                id3_frame_text(artist, artist_len, buf + off + hdr, fsz);
                got_artist = true;
            }
        }
        off += hdr + fsz;
        if (got_title && got_artist) {
            free(buf);
            return true;
        }
    }
    free(buf);

    /* 窗口未覆盖整个 tag（常见于文本帧后跟着大封面 APIC）：沿文件流逐帧
       继续，文本帧只读头部，其余帧直接 seek 跳过，不读图像数据。 */
    if (fseek(f, (long)(10 + off), SEEK_SET) != 0) {
        return got_title || got_artist;
    }
    uint8_t hb[10];
    uint8_t fb[TAG_FRAME_MAX];
    size_t pos = off;
    while (pos + hdr <= size && guard++ < 4096) {
        if (fread(hb, 1, hdr, f) != hdr) break;
        char id[5] = { 0 };
        uint32_t fsz;
        if (v22) {
            memcpy(id, hb, 3);
            fsz = rd24be(hb + 3);
        } else {
            memcpy(id, hb, 4);
            fsz = (ver >= 4) ? syncsafe32(hb + 4) : rd32be(hb + 4);
        }
        if (id[0] == 0 || fsz == 0) break;
        if (fsz > size - pos - hdr) break;
        bool is_title;
        if (id3_text_frame(id, v22, &is_title)) {
            size_t rn = fsz < sizeof(fb) ? fsz : sizeof(fb);
            if (fread(fb, 1, rn, f) != rn) break;
            if (is_title) {
                id3_frame_text(title, title_len, fb, rn);
                got_title = true;
            } else {
                id3_frame_text(artist, artist_len, fb, rn);
                got_artist = true;
            }
            if (fsz > rn && fseek(f, (long)(fsz - rn), SEEK_CUR) != 0) break;
        } else if (fseek(f, (long)fsz, SEEK_CUR) != 0) {
            break;
        }
        pos += hdr + fsz;
        if (got_title && got_artist) break;
    }
    return got_title || got_artist;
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
    /* comment 头在第二个 Ogg page，通常几 KB；先读小窗口，
       只有签名未命中或 comment 列表被截断时才继续读到上限。 */
    size_t n = fread(buf, 1, TAG_OGG_INITIAL, f);
    static const uint8_t sig[] = { 0x03, 'v', 'o', 'r', 'b', 'i', 's' };
    size_t sig_off = SIZE_MAX;
    for (;;) {
        if (sig_off == SIZE_MAX) {
            for (size_t i = 0; i + sizeof(sig) <= n; i++) {
                if (memcmp(buf + i, sig, sizeof(sig)) == 0) {
                    sig_off = i;
                    break;
                }
            }
        }
        bool complete = false;
        if (sig_off != SIZE_MAX) {
            complete = parse_vorbis_comments(buf + sig_off + sizeof(sig),
                                             n - sig_off - sizeof(sig),
                                             title, title_len, artist,
                                             artist_len);
        }
        if (complete || n >= cap) break;
        size_t more = fread(buf + n, 1, cap - n, f);
        if (more == 0) break;
        n += more;
    }
    free(buf);
}

void tag_reader_read(const char *path, char *title, size_t title_len,
                     char *artist, size_t artist_len)
{
    if (title != NULL && title_len > 0) title[0] = '\0';
    if (artist != NULL && artist_len > 0) artist[0] = '\0';
    if (path == NULL) return;

    FILE *f = fat_fast_open(path);
    if (f == NULL) f = fopen(path, "rb");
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
