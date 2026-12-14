// The TH08 runtime is a C++ object graph (std::map/vector/string) whose live
// set is measured in megabytes. ESP-IDF's default operator new allocates from
// internal SRAM, where only a few dozen kilobytes remain while the music UI is
// resident. Route the game's heap to PSRAM, with an internal fallback for
// objects that must live in DMA-capable memory.
#include <cstddef>
#include <cstdlib>
#include <new>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_debug_helpers.h"
#include "multi_heap.h"

namespace {
multi_heap_handle_t g_arena;
uint8_t* g_arena_base;
size_t g_arena_size;
bool g_arena_enabled;
bool in_arena(const void* p);
void* allocate(std::size_t size) {
    if (size >= 64 * 1024) {
        ESP_LOGI("th08_alloc", "large new %u (psram free %u) ra=%p",
                 unsigned(size),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                 __builtin_return_address(0));
    }
    void* p = nullptr;
    if (g_arena_enabled && g_arena != nullptr) {
        p = multi_heap_malloc(g_arena, size);
    }
    if (p == nullptr) {
        p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (p == nullptr) {
        p = heap_caps_malloc(size, MALLOC_CAP_8BIT);
    }
    if (p == nullptr) {
        ESP_LOGE("th08_alloc", "new %u failed: psram=%u largest=%u arena=%u internal=%u enabled=%d",
                 unsigned(size),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                 unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
                 unsigned(g_arena != nullptr ? multi_heap_free_size(g_arena) : 0),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 int(g_arena_enabled));
        esp_backtrace_print(16);
        std::abort();
    }
    return p;
}
}  // namespace

void* operator new(std::size_t size) { return allocate(size); }
void* operator new[](std::size_t size) { return allocate(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    if (size >= 64 * 1024) {
        ESP_LOGI("th08_alloc", "large new %u (psram free %u) ra=%p",
                 unsigned(size),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                 __builtin_return_address(0));
    }
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p != nullptr ? p : heap_caps_malloc(size, MALLOC_CAP_8BIT);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return operator new(size, std::nothrow);
}
static void release(void* p) noexcept {
    if (p == nullptr) return;
    if (in_arena(p)) {
        multi_heap_free(g_arena, p);
    } else {
        heap_caps_free(p);
    }
}
void operator delete(void* p) noexcept { release(p); }
void operator delete[](void* p) noexcept { release(p); }
void operator delete(void* p, std::size_t) noexcept { release(p); }
void operator delete[](void* p, std::size_t) noexcept { release(p); }

// ---- Optional dedicated arena -------------------------------------------------
// The game's texture/atlas allocations are large and varied. Allocating them
// from the general PSRAM heap eventually fragments the remaining blocks, even
// when the total free size looks sufficient. Reserve one contiguous PSRAM
// region at session start and serve the game's C++ allocations from a
// multi_heap over it. The arena is released only after the Runtime destructor.

namespace {
bool in_arena(const void* p) {
    const auto address = reinterpret_cast<uintptr_t>(p);
    const auto base = reinterpret_cast<uintptr_t>(g_arena_base);
    return g_arena_base != nullptr && address >= base &&
           address < base + g_arena_size;
}
}  // namespace

bool esp_alloc_arena_reserve(size_t bytes) {
    if (g_arena != nullptr) {
        return true;
    }
    g_arena_base = static_cast<uint8_t*>(
        heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (g_arena_base == nullptr) {
        ESP_LOGW("th08_alloc", "arena reserve %u failed: free=%u largest=%u",
                 unsigned(bytes),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                 unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
        return false;
    }
    g_arena = multi_heap_register(g_arena_base, bytes);
    if (g_arena == nullptr) {
        heap_caps_free(g_arena_base);
        g_arena_base = nullptr;
        return false;
    }
    g_arena_size = bytes;
    ESP_LOGI("th08_alloc", "arena %u bytes @%p", unsigned(bytes),
             g_arena_base);
    return true;
}

void esp_alloc_arena_enable(bool enabled) { g_arena_enabled = enabled; }

// Reserve the contiguous block that will hold the game's large texture atlases.
// It is taken before the runtime object and its backbuffer are created, while
// the 7 MB class block still exists, but stays disabled until the title atlas
// is streamed so the engine allocations keep using the general heap.
bool esp_th08_texture_arena_prepare(void) {
    if (g_arena_base != nullptr) {
        return true;
    }
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    size_t want = largest > 512 * 1024 ? largest - 256 * 1024 : 0;
    if (want > 7800u * 1024u) {
        want = 7800u * 1024u;
    }
    want &= ~(size_t)4095;
    ESP_LOGW("th08_alloc", "texture arena want=%u largest=%u free=%u",
             unsigned(want), unsigned(largest),
             unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    if (want >= 5u * 1024u * 1024u && esp_alloc_arena_reserve(want)) {
        return true;
    }
    return false;
}

void esp_alloc_arena_release(void) {
    g_arena_enabled = false;
    g_arena = nullptr;
    if (g_arena_base != nullptr) {
        heap_caps_free(g_arena_base);
        g_arena_base = nullptr;
    }
    g_arena_size = 0;
}
