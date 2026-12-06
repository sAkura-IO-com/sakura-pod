#include "core/music/tag_reader.h"
#include "core/storage/fat_fast.h"

#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"

#define TAG_MAX_TEXT 192
#define TAG_BUF_MAX  (4u * 1024u * 1024u)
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
    const uint8_t flags = h[5];
    uint32_t size = syncsafe32(h + 6);
    if (size == 0) return false;
    if (size > TAG_BUF_MAX) size = TAG_BUF_MAX;
    const bool v22 = (ver == 2);
    const size_t hdr = v22 ? 6u : 10u;
    bool got_title = false, got_artist = false;

    size_t tag_off = 10;
    if (!v22 && (flags & 0x40)) {
        uint8_t eh[4];
        if (size < 4 || fread(eh, 1, 4, f) != 4) return false;
        uint32_t ext = (ver >= 4) ? syncsafe32(eh) : rd32be(eh);
        uint32_t skip = (ver >= 4) ? ext : (ext + 4u);
        if (skip < 6 || skip >= size) return false;
        if (fseek(f, (long)(tag_off + skip), SEEK_SET) != 0) return false;
        tag_off += skip;
        size -= skip;
    }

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
    if (fseek(f, (long)(tag_off + off), SEEK_SET) != 0) {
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
    uint8_t *pkt = tag_alloc(cap);
    if (pkt == NULL) return;
    fseek(f, 0, SEEK_SET);

    /* 按 OggS 页与 lacing 表拼包，正确处理跨多页的 Vorbis Comment 头包 */
    size_t pkt_len = 0;
    bool collecting = false;
    static const uint8_t sig[] = { 0x03, 'v', 'o', 'r', 'b', 'i', 's' };

    for (int page = 0; page < 32; page++) {
        uint8_t hdr[27];
        if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) ||
            memcmp(hdr, "OggS", 4) != 0) {
            break;
        }
        uint8_t nseg = hdr[26];
        uint8_t segs[255];
        if (nseg > 0 && fread(segs, 1, nseg, f) != nseg) {
            break;
        }
        size_t page_bytes = 0;
        for (uint8_t i = 0; i < nseg; i++) page_bytes += segs[i];
        if (page == 0) {
            /* 第 0 页为 identification header，直接跳过 */
            if (fseek(f, (long)page_bytes, SEEK_CUR) != 0) break;
            continue;
        }
        for (uint8_t i = 0; i < nseg; i++) {
            uint8_t slen = segs[i];
            if (slen > 0) {
                if (!collecting && pkt_len == 0) {
                    collecting = true;
                }
                size_t space = (pkt_len < cap) ? (cap - pkt_len) : 0;
                size_t rn = slen < space ? slen : space;
                if (rn > 0 && fread(pkt + pkt_len, 1, rn, f) != rn) {
                    free(pkt);
                    return;
                }
                pkt_len += rn;
                if (slen > rn && fseek(f, (long)(slen - rn), SEEK_CUR) != 0) {
                    free(pkt);
                    return;
                }
            }
            if (slen < 255) {
                /* 包结束 */
                if (pkt_len >= sizeof(sig) && memcmp(pkt, sig, sizeof(sig)) == 0) {
                    parse_vorbis_comments(pkt + sizeof(sig),
                                          pkt_len - sizeof(sig),
                                          title, title_len, artist, artist_len);
                    free(pkt);
                    return;
                }
                pkt_len = 0;
                collecting = false;
            }
        }
        if (pkt_len >= cap) {
            /* 若包截断也尝试解析前面已收到的标签字段 */
            if (pkt_len >= sizeof(sig) && memcmp(pkt, sig, sizeof(sig)) == 0) {
                parse_vorbis_comments(pkt + sizeof(sig),
                                      pkt_len - sizeof(sig),
                                      title, title_len, artist, artist_len);
            }
            break;
        }
    }
    free(pkt);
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

#define RG_UNITY_Q16 65536u

static uint32_t db_to_q16(float db)
{
    if (db < -36.0f) db = -36.0f;
    if (db > 12.0f) db = 12.0f;
    float lin = powf(10.0f, db / 20.0f) * (float)RG_UNITY_Q16;
    if (lin < 1024.0f) return 1024u;
    if (lin > (float)(RG_UNITY_Q16 * 4u)) return RG_UNITY_Q16 * 4u;
    return (uint32_t)(lin + 0.5f);
}

static bool parse_db_str(const char *s, float *out_db)
{
    if (s == NULL) return false;
    while (*s == ' ' || *s == '\t') s++;
    char *end = NULL;
    float v = strtof(s, &end);
    if (end == s || isnan(v) || isinf(v)) return false;
    *out_db = v;
    return true;
}

static uint32_t rg_from_id3_txxx(const uint8_t *data, size_t len)
{
    if (len < 2) return 0;
    uint8_t enc = data[0];
    const uint8_t *p = data + 1;
    size_t rem = len - 1;
    const uint8_t *val = NULL;
    size_t val_len = 0;

    char desc[64];
    if (enc == 1 || enc == 2) {
        size_t i = 0;
        while (i + 1 < rem) {
            if (p[i] == 0 && p[i + 1] == 0) {
                copy_encoded(desc, sizeof(desc), p, i, enc);
                val = p + i + 2;
                val_len = rem - i - 2;
                break;
            }
            i += 2;
        }
    } else {
        const uint8_t *z = memchr(p, 0, rem);
        if (z != NULL) {
            copy_encoded(desc, sizeof(desc), p, (size_t)(z - p), enc);
            val = z + 1;
            val_len = (size_t)((p + rem) - val);
        }
    }
    if (val == NULL || val_len == 0) return 0;
    trim_text(desc);
    if (strcasecmp(desc, "REPLAYGAIN_TRACK_GAIN") != 0 &&
        strcasecmp(desc, "replaygain_track_gain") != 0) {
        return 0;
    }
    char vbuf[64];
    copy_encoded(vbuf, sizeof(vbuf), val, val_len, enc);
    float db = 0.0f;
    return parse_db_str(vbuf, &db) ? db_to_q16(db) : 0;
}

static uint32_t rg_from_id3_rva2(const uint8_t *data, size_t len)
{
    const uint8_t *z = memchr(data, 0, len);
    if (z == NULL) return 0;
    const uint8_t *p = z + 1;
    size_t rem = (size_t)((data + len) - p);
    while (rem >= 4) {
        uint8_t ch = p[0];
        int16_t adj = (int16_t)(((uint16_t)p[1] << 8) | p[2]);
        uint8_t peak_bits = p[3];
        size_t step = 4u + (size_t)((peak_bits + 7u) / 8u);
        if (ch == 1) {
            return db_to_q16((float)adj / 512.0f);
        }
        if (step > rem) break;
        p += step;
        rem -= step;
    }
    return 0;
}

static uint32_t rg_parse_id3v2(FILE *f)
{
    uint8_t h[10];
    if (fread(h, 1, sizeof(h), f) != sizeof(h) || memcmp(h, "ID3", 3) != 0) {
        return 0;
    }
    uint8_t ver = h[3];
    if (ver < 3 || ver > 4) return 0;
    uint32_t size = syncsafe32(h + 6);
    if (size == 0 || size > TAG_BUF_MAX) return 0;

    size_t off = 0;
    if ((h[5] & 0x40) != 0) {
        uint8_t ext[4];
        if (fread(ext, 1, 4, f) != 4) return 0;
        uint32_t esz = (ver >= 4) ? syncsafe32(ext) : rd32be(ext);
        if (esz > 4 && esz < size) {
            fseek(f, (long)(esz - 4), SEEK_CUR);
            off = esz;
        }
    }
    uint8_t hb[10];
    uint8_t fb[256];
    int guard = 0;
    while (off + 10 <= size && guard++ < 4096) {
        if (fread(hb, 1, 10, f) != 10) break;
        if (hb[0] == 0) break;
        uint32_t fsz = (ver >= 4) ? syncsafe32(hb + 4) : rd32be(hb + 4);
        if (fsz == 0 || fsz > size - off - 10) break;
        if (memcmp(hb, "TXXX", 4) == 0 || memcmp(hb, "RVA2", 4) == 0) {
            size_t rn = fsz < sizeof(fb) ? fsz : sizeof(fb);
            if (fread(fb, 1, rn, f) != rn) break;
            uint32_t q16 = (hb[0] == 'T') ? rg_from_id3_txxx(fb, rn)
                                          : rg_from_id3_rva2(fb, rn);
            if (q16 != 0) return q16;
            if (fsz > rn && fseek(f, (long)(fsz - rn), SEEK_CUR) != 0) break;
        } else if (fseek(f, (long)fsz, SEEK_CUR) != 0) {
            break;
        }
        off += 10 + fsz;
    }
    return 0;
}

static uint32_t rg_from_vorbis(const uint8_t *buf, size_t len)
{
    if (len < 8) return 0;
    uint32_t vlen = rd32le(buf);
    if (4u + vlen + 4u > len) return 0;
    size_t pos = 4u + vlen;
    uint32_t count = rd32le(buf + pos);
    pos += 4u;
    if (count > 2048) count = 2048;
    for (uint32_t i = 0; i < count && pos + 4u <= len; i++) {
        uint32_t clen = rd32le(buf + pos);
        pos += 4u;
        if (clen > len - pos) break;
        const char *s = (const char *)(buf + pos);
        static const char k_key[] = "REPLAYGAIN_TRACK_GAIN=";
        if (clen > sizeof(k_key) - 1 &&
            strncasecmp(s, k_key, sizeof(k_key) - 1) == 0) {
            char vbuf[64];
            size_t n = clen - (sizeof(k_key) - 1);
            if (n >= sizeof(vbuf)) n = sizeof(vbuf) - 1;
            memcpy(vbuf, s + sizeof(k_key) - 1, n);
            vbuf[n] = '\0';
            float db = 0.0f;
            if (parse_db_str(vbuf, &db)) return db_to_q16(db);
        }
        pos += clen;
    }
    return 0;
}

static uint32_t rg_parse_flac(FILE *f)
{
    (void)skip_id3_prefix(f);
    uint8_t magic[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "fLaC", 4) != 0) return 0;
    for (int guard = 0; guard < 64; guard++) {
        uint8_t h[4];
        if (fread(h, 1, 4, f) != 4) return 0;
        bool last = (h[0] & 0x80) != 0;
        uint8_t type = h[0] & 0x7F;
        uint32_t len = rd24be(h + 1);
        if (type == 4) {
            if (len > TAG_COMMENT_MAX) return 0;
            uint8_t *buf = tag_alloc(len);
            if (buf == NULL) return 0;
            uint32_t q16 = 0;
            if (fread(buf, 1, len, f) == len) q16 = rg_from_vorbis(buf, len);
            free(buf);
            return q16;
        }
        if (last || fseek(f, (long)len, SEEK_CUR) != 0) return 0;
    }
    return 0;
}

static uint32_t rg_parse_ogg(FILE *f)
{
    uint8_t *buf = tag_alloc(TAG_COMMENT_MAX);
    if (buf == NULL) return 0;
    fseek(f, 0, SEEK_SET);
    size_t n = fread(buf, 1, TAG_OGG_INITIAL, f);
    static const uint8_t sig[] = { 0x03, 'v', 'o', 'r', 'b', 'i', 's' };
    uint32_t q16 = 0;
    for (;;) {
        for (size_t i = 0; i + sizeof(sig) <= n; i++) {
            if (memcmp(buf + i, sig, sizeof(sig)) == 0) {
                q16 = rg_from_vorbis(buf + i + sizeof(sig), n - i - sizeof(sig));
                if (q16 != 0) {
                    free(buf);
                    return q16;
                }
                break;
            }
        }
        if (n >= TAG_COMMENT_MAX) break;
        size_t more = fread(buf + n, 1, TAG_COMMENT_MAX - n, f);
        if (more == 0) break;
        n += more;
    }
    free(buf);
    return 0;
}

uint32_t tag_reader_read_replay_gain(const char *path)
{
    if (path == NULL) return RG_UNITY_Q16;
    FILE *f = fat_fast_open(path);
    if (f == NULL) f = fopen(path, "rb");
    if (f == NULL) return RG_UNITY_Q16;

    const char *dot = strrchr(path, '.');
    const char *ext = (dot != NULL) ? dot + 1 : "";
    uint32_t q16 = 0;
    if (strcasecmp(ext, "mp3") == 0) {
        q16 = rg_parse_id3v2(f);
    } else if (strcasecmp(ext, "flac") == 0) {
        q16 = rg_parse_flac(f);
    } else if (strcasecmp(ext, "ogg") == 0) {
        q16 = rg_parse_ogg(f);
    }
    fclose(f);
    return q16 != 0 ? q16 : RG_UNITY_Q16;
}
