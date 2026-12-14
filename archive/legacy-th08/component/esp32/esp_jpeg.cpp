#include <cstdint>
#include <cstring>
#include <vector>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "jpeg_decoder.h"

extern "C" bool th08_jpeg_decode_rgb565(const uint8_t* data, uint32_t len,
                                        uint32_t* width, uint32_t* height,
                                        uint8_t** pixels,
                                        uint32_t* pixels_size) {
    (void)data; (void)len; (void)width; (void)height; (void)pixels;
    (void)pixels_size; return false;
}

extern "C" bool th08_jpeg_decode_rgb565_into(const uint8_t* data, uint32_t len,
                                             uint32_t* width, uint32_t* height,
                                             std::vector<uint8_t>* out) {
    if (data == nullptr || len == 0 || width == nullptr || height == nullptr ||
        out == nullptr) {
        return false;
    }
    esp_jpeg_image_cfg_t cfg{};
    cfg.indata = const_cast<uint8_t*>(data);
    cfg.indata_size = len;
    cfg.out_format = JPEG_IMAGE_FORMAT_RGB565;
    cfg.out_scale = JPEG_IMAGE_SCALE_0;
    esp_jpeg_image_output_t info{};
    if (esp_jpeg_get_image_info(&cfg, &info) != ESP_OK || info.width == 0 ||
        info.height == 0) {
        return false;
    }
    const size_t bytes = size_t(info.width) * info.height * 2u;
    out->assign(bytes, 0);
    auto* work = static_cast<uint8_t*>(
        heap_caps_malloc(128 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (work == nullptr) {
        return false;
    }
    cfg.outbuf = out->data();
    cfg.outbuf_size = uint32_t(bytes < UINT32_MAX ? bytes : UINT32_MAX);
    cfg.advanced.working_buffer = work;
    cfg.advanced.working_buffer_size = 128 * 1024;
    esp_jpeg_image_output_t decoded{};
    const esp_err_t err = esp_jpeg_decode(&cfg, &decoded);
    heap_caps_free(work);
    if (err != ESP_OK || decoded.width == 0 || decoded.height == 0 ||
        decoded.output_len > bytes) {
        ESP_LOGW("th08_jpeg", "decode failed: %s", esp_err_to_name(err));
        out->clear();
        return false;
    }
    *width = decoded.width;
    *height = decoded.height;
    out->resize(decoded.output_len);
    return true;
}
