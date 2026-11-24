#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core/audio/audio_service.h"
#include "esp_timer.h"

#define CHECK(x) do { if (!(x)) host_fail(__FILE__, __LINE__, #x); } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
/* Predicates execute without fixture locks, including service getters. A short
 * timed cond wait also observes service-only state changes with no mock event. */
#define WAIT_MS(x, ms) do { \
    int64_t deadline_ = esp_timer_get_time() + (int64_t)(ms) * 1000; \
    while (!(x)) { \
        if (esp_timer_get_time() >= deadline_) host_fail(__FILE__, __LINE__, "deadline: " #x); \
        host_wait_event(2); \
    } \
} while (0)
#define WAIT(x) WAIT_MS(x, 1500)
#define REMAINS(x, ms) do { \
    int64_t deadline_ = esp_timer_get_time() + (int64_t)(ms) * 1000; \
    do { CHECK(x); host_wait_event(2); } while (esp_timer_get_time() < deadline_); \
} while (0)

_Noreturn void host_fail(const char *file, int line, const char *what);
void host_signal(void);
void host_wait_event(unsigned ms);
void host_release_renderer(void);
bool host_is_renderer(void);
extern atomic_uint host_binary_waiters;
extern atomic_uint host_mutex_waiters;

enum { WIRED, BT, SINK_COUNT };
typedef struct {
    uint64_t submitted, completed, captured;
    uint32_t epoch;
    unsigned stops, flushes, starts, blocked, writes, volume_calls, requests, releases;
    uint8_t volume;
    bool ready, requested;
} sink_view_t;
void host_setup(void);
void host_bt_register(void);
void host_bt_status(bool connected, bool configured, bool streaming, uint32_t generation);
void host_bt_auto_flush(void); /* real bridge pcm_callback(len=-1): both counters zero */
sink_view_t host_sink(int which);
void host_sink_grant(int which, size_t frames);
void host_sink_complete(int which, uint64_t watermark);
void host_sink_max_write(int which, size_t frames);
void host_sink_autocomplete(int which, bool enabled);
void host_capture(int which, size_t start, size_t frames, int16_t *out);
void host_assert_quiet(int which, size_t start);
void host_dump(void);
extern atomic_uint host_config_calls, host_config_flushes, host_config_volume;
extern atomic_uint host_power_on, host_power_off;
