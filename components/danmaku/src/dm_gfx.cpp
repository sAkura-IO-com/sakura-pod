#include "dm_gfx.h"

#include <string.h>

namespace dm {
namespace {

uint16_t *s_fb = nullptr;

inline uint16_t blend565(uint16_t dst, uint16_t src, int alpha256)
{
    // Both words are big-endian RGB565. Work on the host value.
    const uint16_t d = uint16_t((dst >> 8) | (dst << 8));
    const uint16_t s = uint16_t((src >> 8) | (src << 8));
    const int ia = 256 - alpha256;
    const int r = (((d >> 11) & 31) * ia + ((s >> 11) & 31) * alpha256) >> 8;
    const int g = (((d >> 5) & 63) * ia + ((s >> 5) & 63) * alpha256) >> 8;
    const int b = ((d & 31) * ia + (s & 31) * alpha256) >> 8;
    const uint16_t v = uint16_t((r << 11) | (g << 5) | b);
    return uint16_t((v >> 8) | (v << 8));
}

inline uint16_t add565(uint16_t dst, uint16_t src)
{
    const uint16_t d = uint16_t((dst >> 8) | (dst << 8));
    const uint16_t s = uint16_t((src >> 8) | (src << 8));
    const int r = ((d >> 11) & 31) + ((s >> 11) & 31);
    const int g = ((d >> 5) & 63) + ((s >> 5) & 63);
    const int b = (d & 31) + (s & 31);
    return rgb(uint8_t((r > 31 ? 31 : r) << 3), uint8_t((g > 63 ? 63 : g) << 2),
               uint8_t((b > 31 ? 31 : b) << 3));
}

// Copy a run of opaque pixels, using 32-bit stores whenever alignment allows.
inline void copy_run(uint16_t *dst, const uint16_t *src, int n)
{
    int i = 0;
    if ((reinterpret_cast<uintptr_t>(dst) & 3u) == 0) {
        for (; i + 1 < n; i += 2) {
            *reinterpret_cast<uint32_t *>(dst + i) =
                *reinterpret_cast<const uint32_t *>(src + i);
        }
    }
    for (; i < n; ++i) {
        dst[i] = src[i];
    }
}

struct Clip {
    int x, y, w, h;  // destination rect
    int sx, sy;      // source offset
};

inline bool clip_sprite(const Sprite &s, int x, int y, Clip &c)
{
    if (x >= kScreenW || y >= kScreenH || x + int(s.w) <= 0 || y + int(s.h) <= 0) {
        return false;
    }
    c.x = x;
    c.y = y;
    c.sx = 0;
    c.sy = 0;
    c.w = s.w;
    c.h = s.h;
    if (c.x < 0) {
        c.sx = -c.x;
        c.w += c.x;
        c.x = 0;
    }
    if (c.y < 0) {
        c.sy = -c.y;
        c.h += c.y;
        c.y = 0;
    }
    if (c.x + c.w > kScreenW) c.w = kScreenW - c.x;
    if (c.y + c.h > kScreenH) c.h = kScreenH - c.y;
    return c.w > 0 && c.h > 0;
}

}  // namespace

void gfx_bind(uint16_t *framebuffer) { s_fb = framebuffer; }
uint16_t *gfx_framebuffer(void) { return s_fb; }

void gfx_copy_rows(const uint16_t *src, int y0, int y1)
{
    if (s_fb == nullptr || src == nullptr) return;
    if (y0 < 0) y0 = 0;
    if (y1 > kScreenH) y1 = kScreenH;
    const uint16_t *s = src + size_t(y0) * kScreenW;
    uint32_t *d = reinterpret_cast<uint32_t *>(s_fb + size_t(y0) * kScreenW);
    // 460 pixels = 230 words per row; both surfaces are 64-byte aligned.
    const int words = kScreenW / 2;
    for (int y = y0; y < y1; ++y, s += kScreenW, d += words) {
        const uint32_t *row = reinterpret_cast<const uint32_t *>(s);
        for (int i = 0; i < words; ++i) d[i] = row[i];
    }
}

void gfx_copy_strip(const uint16_t *src, int src_stride, int y, int h)
{
    if (s_fb == nullptr || src == nullptr) return;
    if (y < 0) { src += size_t(-y) * src_stride; h += y; y = 0; }
    if (y + h > kScreenH) h = kScreenH - y;
    const int words = kScreenW / 2;
    uint32_t *d = reinterpret_cast<uint32_t *>(s_fb + size_t(y) * kScreenW);
    for (int row = 0; row < h; ++row) {
        const uint32_t *s = reinterpret_cast<const uint32_t *>(src + size_t(row) * src_stride);
        for (int i = 0; i < words; ++i) d[i] = s[i];
        d += words;
    }
}

void gfx_clear(uint16_t color)
{
    if (s_fb == nullptr) return;
    if (color == 0) {
        memset(s_fb, 0, size_t(kScreenW) * kScreenH * 2);
        return;
    }
    for (int i = 0; i < kScreenW * kScreenH; ++i) s_fb[i] = color;
}

void gfx_fill(int x, int y, int w, int h, uint16_t color)
{
    if (s_fb == nullptr) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > kScreenW) w = kScreenW - x;
    if (y + h > kScreenH) h = kScreenH - y;
    for (int row = 0; row < h; ++row) {
        uint16_t *dst = s_fb + (y + row) * kScreenW + x;
        for (int i = 0; i < w; ++i) dst[i] = color;
    }
}

void gfx_fill_blend(int x, int y, int w, int h, uint16_t color, int alpha256)
{
    if (s_fb == nullptr || alpha256 <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > kScreenW) w = kScreenW - x;
    if (y + h > kScreenH) h = kScreenH - y;
    if (alpha256 > 256) alpha256 = 256;
    for (int row = 0; row < h; ++row) {
        uint16_t *dst = s_fb + (y + row) * kScreenW + x;
        for (int i = 0; i < w; ++i) dst[i] = blend565(dst[i], color, alpha256);
    }
}

void gfx_px(int x, int y, uint16_t color)
{
    if (x < 0 || y < 0 || x >= kScreenW || y >= kScreenH) return;
    s_fb[y * kScreenW + x] = color;
}

void gfx_add_px(int x, int y, uint16_t color)
{
    if (x < 0 || y < 0 || x >= kScreenW || y >= kScreenH) return;
    uint16_t &dst = s_fb[y * kScreenW + x];
    dst = add565(dst, color);
}

void gfx_blit(const Sprite &s, int x, int y)
{
    if (s_fb == nullptr || s.pix == nullptr) return;
    Clip c;
    if (!clip_sprite(s, x, y, c)) return;
    const uint16_t *src = s.pix + c.sy * s.w + c.sx;
    uint16_t *dst = s_fb + c.y * kScreenW + c.x;
    if (s.mask == nullptr) {
        for (int row = 0; row < c.h; ++row) {
            memcpy(dst, src, size_t(c.w) * 2);
            src += s.w;
            dst += kScreenW;
        }
        return;
    }
    const uint8_t *mask = s.mask + c.sy * s.w + c.sx;
    for (int row = 0; row < c.h; ++row) {
        int i = 0;
        while (i < c.w) {
            while (i < c.w && !mask[i]) ++i;
            if (i >= c.w) break;
            const int start = i;
            while (i < c.w && mask[i]) ++i;
            copy_run(dst + start, src + start, i - start);
        }
        src += s.w;
        mask += s.w;
        dst += kScreenW;
    }
}

void gfx_blit_dim(const Sprite &s, int x, int y, int alpha256)
{
    if (s_fb == nullptr || s.pix == nullptr) return;
    if (alpha256 >= 255) {
        gfx_blit(s, x, y);
        return;
    }
    if (alpha256 <= 0) return;
    Clip c;
    if (!clip_sprite(s, x, y, c)) return;
    const uint16_t *src = s.pix + c.sy * s.w + c.sx;
    uint16_t *dst = s_fb + c.y * kScreenW + c.x;
    const uint8_t *mask = s.mask ? s.mask + c.sy * s.w + c.sx : nullptr;
    for (int row = 0; row < c.h; ++row) {
        if (mask != nullptr) {
            for (int i = 0; i < c.w; ++i) {
                if (mask[i]) dst[i] = blend565(dst[i], src[i], alpha256);
            }
            mask += s.w;
        } else {
            for (int i = 0; i < c.w; ++i) dst[i] = blend565(dst[i], src[i], alpha256);
        }
        src += s.w;
        dst += kScreenW;
    }
}

void gfx_blit_add(const Sprite &s, int x, int y)
{
    if (s_fb == nullptr || s.pix == nullptr) return;
    Clip c;
    if (!clip_sprite(s, x, y, c)) return;
    const uint16_t *src = s.pix + c.sy * s.w + c.sx;
    uint16_t *dst = s_fb + c.y * kScreenW + c.x;
    const uint8_t *mask = s.mask ? s.mask + c.sy * s.w + c.sx : nullptr;
    for (int row = 0; row < c.h; ++row) {
        if (mask != nullptr) {
            for (int i = 0; i < c.w; ++i) {
                if (mask[i]) dst[i] = add565(dst[i], src[i]);
            }
            mask += s.w;
        } else {
            for (int i = 0; i < c.w; ++i) dst[i] = add565(dst[i], src[i]);
        }
        src += s.w;
        dst += kScreenW;
    }
}

void gfx_blit_rot90(const Sprite &s, int x, int y)
{
    // Draws the sprite rotated 90 degrees clockwise. Used for side-swapped
    // boss sprites; only opaque pixels are copied.
    if (s_fb == nullptr || s.pix == nullptr) return;
    for (int sy = 0; sy < s.h; ++sy) {
        for (int sx = 0; sx < s.w; ++sx) {
            if (s.mask != nullptr && !s.mask[sy * s.w + sx]) continue;
            gfx_px(x + (s.h - 1 - sy), y + sx, s.pix[sy * s.w + sx]);
        }
    }
}

void gfx_text(const Font &font, const char *text, int x, int y, uint16_t color,
              int scale)
{
    if (font.glyphs == nullptr || text == nullptr) return;
    if (scale < 1) scale = 1;
    int cx = x;
    const int cell = int(font.w) * int(font.h);
    for (const char *p = text; *p != '\0'; ++p) {
        const unsigned char ch = static_cast<unsigned char>(*p);
        if (ch == '\n') {
            cx = x;
            y += font.h * scale;
            continue;
        }
        if (ch < font.first || ch >= font.first + font.count) {
            cx += font.w * scale;
            continue;
        }
        const uint8_t *glyph = font.glyphs + size_t(ch - font.first) * cell;
        if (scale == 1 && cx >= 0 && cx + font.w <= kScreenW && y >= 0 &&
            y + font.h <= kScreenH) {
            for (int gy = 0; gy < font.h; ++gy) {
                uint16_t *dst = s_fb + (y + gy) * kScreenW + cx;
                const uint8_t *row = glyph + gy * font.w;
                for (int gx = 0; gx < font.w; ++gx) {
                    if (row[gx]) dst[gx] = color;
                }
            }
        } else {
            for (int gy = 0; gy < font.h; ++gy) {
                for (int gx = 0; gx < font.w; ++gx) {
                    if (!glyph[gy * font.w + gx]) continue;
                    if (scale == 1) {
                        gfx_px(cx + gx, y + gy, color);
                    } else {
                        gfx_fill(cx + gx * scale, y + gy * scale, scale, scale, color);
                    }
                }
            }
        }
        cx += font.w * scale;
    }
}

void gfx_text_center(const Font &font, const char *text, int cx, int y,
                     uint16_t color, int scale)
{
    const int width = gfx_text_width(font, text, scale);
    gfx_text(font, text, cx - width / 2, y, color, scale);
}

void gfx_text_shadow(const Font &font, const char *text, int x, int y,
                     uint16_t color, int scale)
{
    gfx_text(font, text, x + scale, y + scale, rgb(0, 0, 0), scale);
    gfx_text(font, text, x, y, color, scale);
}

int gfx_text_width(const Font &font, const char *text, int scale)
{
    if (font.glyphs == nullptr || text == nullptr) return 0;
    int best = 0;
    int width = 0;
    for (const char *p = text; *p != '\0'; ++p) {
        if (*p == '\n') {
            if (width > best) best = width;
            width = 0;
            continue;
        }
        width += font.w * scale;
    }
    return width > best ? width : best;
}

}  // namespace dm
