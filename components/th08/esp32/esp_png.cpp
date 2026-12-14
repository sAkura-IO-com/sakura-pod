// Streaming PNG decoder for the TH08 platform layer.
//
// stb_image needs the full source image (W*H*4) before the game can upload it,
// which does not fit next to a 4 MB title atlas in 16 MB PSRAM. The PNGs in the
// original archives are plain 8-bit non-interlaced images, so this decoder
// feeds puff byte by byte, reverses the PNG scanline filters as rows complete
// and writes RGB565 directly into the destination surface.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

extern "C" {
#include "../third_party/puff/puff.h"
}
#include "esp_log.h"

namespace {
constexpr const char* TAG = "th08_png";

uint32_t read_be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline int paeth(int a, int b, int c) {
    const int p = a + b - c;
    const int pa = p > a ? p - a : a - p;
    const int pb = p > b ? p - b : b - p;
    const int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) {
        return a;
    }
    return pb <= pc ? b : c;
}

struct RowSink {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t row_bytes = 0;
    uint32_t stride = 0;
    uint32_t out_width = 0;
    uint8_t scale = 1;
    uint8_t channels = 0;
    uint8_t* output = nullptr;
    std::vector<uint8_t> current;
    std::vector<uint8_t> previous;
    size_t position = 0;
    uint32_t y = 0;
    bool failed = false;

    bool flush() {
        if (y >= height) {
            failed = true;
            return false;
        }
        const uint8_t filter = current[0];
        uint8_t* row = current.data() + 1;
        const uint8_t* up = previous.data();
        const int bpp = int(channels);
        for (uint32_t i = 0; i < row_bytes; ++i) {
            const int a = i >= uint32_t(bpp) ? row[i - bpp] : 0;
            const int b = up[i];
            const int c = i >= uint32_t(bpp) ? up[i - bpp] : 0;
            int value = row[i];
            switch (filter) {
                case 0: break;
                case 1: value += a; break;
                case 2: value += b; break;
                case 3: value += (a + b) >> 1; break;
                case 4: value += paeth(a, b, c); break;
                default:
                    failed = true;
                    return false;
            }
            row[i] = uint8_t(value);
        }
        if (y % scale == 0) {
            uint8_t* destination = output + size_t(y / scale) * out_width * 2u;
            for (uint32_t x = 0; x < out_width; ++x) {
                const uint8_t* pixel = row + size_t(x * scale) * channels;
                uint8_t red;
                uint8_t green;
                uint8_t blue;
                if (channels >= 3) {
                    red = pixel[0];
                    green = pixel[1];
                    blue = pixel[2];
                } else {
                    red = green = blue = pixel[0];
                }
                const uint16_t value = uint16_t(((red >> 3) << 11) |
                                                ((green >> 2) << 5) | (blue >> 3));
                destination[x * 2] = uint8_t(value & 0xff);
                destination[x * 2 + 1] = uint8_t(value >> 8);
            }
        }
        // Keep the filter byte out of the previous-row history. Swapping the
        // vectors would also leave current one byte shorter than stride and
        // make the next scanline write past its buffer.
        std::memcpy(previous.data(), row, row_bytes);
        position = 0;
        ++y;
        return true;
    }
};

void sink(void* user, unsigned char byte) {
    auto* state = static_cast<RowSink*>(user);
    if (state->failed || state->position >= state->current.size()) {
        state->failed = true;
        return;
    }
    state->current[state->position++] = byte;
    if (state->position == state->stride) {
        state->flush();
    }
}

}  // namespace

extern "C" bool th08_png_decode_rgb565_into(const uint8_t* data, uint32_t length,
                                            uint32_t* width, uint32_t* height,
                                            std::vector<uint8_t>* out) {
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (data == nullptr || out == nullptr || width == nullptr || height == nullptr ||
        length < 8 || std::memcmp(data, signature, 8) != 0) {
        return false;
    }
    uint32_t w = 0;
    uint32_t h = 0;
    uint8_t depth = 0;
    uint8_t color = 0;
    uint8_t interlace = 0;
    const uint8_t* idat = nullptr;
    uint32_t idat_size = 0;
    std::vector<uint8_t> joined;
    uint32_t cursor = 8;
    bool have_header = false;
    while (cursor + 8 <= length) {
        const uint32_t size = read_be32(data + cursor);
        if (size > length - cursor - 8) {
            return false;
        }
        const uint8_t* type = data + cursor + 4;
        const uint8_t* body = data + cursor + 8;
        if (std::memcmp(type, "IHDR", 4) == 0) {
            if (size < 13) {
                return false;
            }
            w = read_be32(body);
            h = read_be32(body + 4);
            depth = body[8];
            color = body[9];
            interlace = body[12];
            have_header = true;
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            if (idat == nullptr) {
                idat = body;
                idat_size = size;
            } else {
                if (joined.empty()) {
                    joined.insert(joined.end(), idat, idat + idat_size);
                }
                joined.insert(joined.end(), body, body + size);
                idat = joined.data();
                idat_size = uint32_t(joined.size());
            }
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        cursor += 12 + size;
    }
    if (!have_header || idat == nullptr || w == 0 || h == 0 || depth != 8 ||
        interlace != 0 || w > 4096 || h > 4096) {
        ESP_LOGW(TAG, "unsupported header=%d idat=%u %ux%u depth=%u interlace=%u",
                 int(have_header), unsigned(idat_size), unsigned(w), unsigned(h),
                 unsigned(depth), unsigned(interlace));
        return false;
    }
    uint8_t channels = 0;
    switch (color) {
        case 0: channels = 1; break;
        case 2: channels = 3; break;
        case 4: channels = 2; break;
        case 6: channels = 4; break;
        default:
            ESP_LOGW(TAG, "unsupported color type %u", unsigned(color));
            return false;  // palette and other layouts fall back to stb
    }
    // RFC 1950 header: CMF/FLG precede the raw deflate stream puff expects.
    if (idat_size < 6 || (idat[0] & 0x0f) != 8) {
        return false;
    }
    const uint32_t scale = (w > 320 || h > 240) ? 2 : 1;
    const uint32_t out_width = w / scale;
    const uint32_t out_height = h / scale;
    out->assign(size_t(out_width) * out_height * 2u, 0);
    RowSink state;
    state.width = w;
    state.height = h;
    state.out_width = out_width;
    state.scale = uint8_t(scale);
    state.channels = channels;
    state.row_bytes = w * channels;
    state.stride = state.row_bytes + 1;
    state.output = out->data();
    state.current.assign(state.stride, 0);
    state.previous.assign(state.row_bytes, 0);
    unsigned long source_size = idat_size - 2;
    const int status = puff_stream(sink, &state, idat + 2, &source_size);
    if (status != 0 || state.failed || state.y != h) {
        ESP_LOGW(TAG, "inflate status=%d y=%u/%u", status, unsigned(state.y),
                 unsigned(h));
        out->clear();
        return false;
    }
    *width = out_width;
    *height = out_height;
    return true;
}
