// A private stb_image instance with PSRAM-backed allocations. The LVGL copy in
// main uses malloc(), which only has tens of kilobytes of internal RAM left on
// this target; decoding a 640x480 title bitmap there would fail.
#include "esp_heap_caps.h"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_MALLOC(size) heap_caps_malloc((size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_REALLOC(ptr, size) heap_caps_realloc((ptr), (size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_FREE(ptr) heap_caps_free((ptr))
#include "../third_party/stb_image.h"

extern "C" unsigned char* th08_stbi_load_from_memory(
    const unsigned char* buffer, int len, int* x, int* y, int* channels_in_file,
    int desired_channels) {
    return stbi_load_from_memory(buffer, len, x, y, channels_in_file,
                                 desired_channels);
}

extern "C" void th08_stbi_image_free(void* value) { stbi_image_free(value); }

extern "C" const char* th08_stbi_failure_reason(void) {
    return stbi_failure_reason();
}
