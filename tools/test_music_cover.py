#!/usr/bin/env python3
"""Real C cover/player regression with deterministic scheduling mocks, not hardware timing."""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
MUSIC = ROOT / "main/core/ui/apps/app_music.c"
PLAYER = ROOT / "main/core/player/player_controller.c"
SHUFFLE = ROOT / "main/core/player/shuffle_player.c"
NOISE = ROOT / "main/core/ui/gradient_noise.c"


def between(source, start, end, filename):
    """Extract exact source text, with original diagnostic line numbers."""
    begin = source.index(start)
    finish = source.index(end, begin)
    return f'#line {source.count(chr(10), 0, begin) + 1} "{filename}"\n' + source[begin:finish]


def function(source, name, filename):
    """Extract a complete function, ignoring braces inside C comments/strings."""
    match = re.search(r"^.*\b" + re.escape(name) + r"\([^;]*?\)\s*\{", source, re.M)
    if not match:
        raise ValueError(f"Function not found: {filename}:{name}")
    start = match.start()
    brace = match.end() - 1
    depth = 0
    tokens = re.finditer(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]',
                         source[brace:], re.S)
    for token in tokens:
        if token.group() == "{":
            depth += 1
        elif token.group() == "}":
            depth -= 1
            if depth == 0:
                end = brace + token.end()
                return f'#line {source.count(chr(10), 0, start) + 1} "{filename}"\n' + source[start:end] + "\n"
    raise ValueError(f"Unbalanced function: {name}")


STUBS = {
    "esp_err.h": """#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_TIMEOUT 0x107
static inline const char *esp_err_to_name(int r) { (void)r; return "mock"; }
""",
    "esp_log.h": """#pragma once
#include <stdio.h>
#define ESP_LOGI(tag, ...) do { (void)(tag); if (0) fprintf(stderr, __VA_ARGS__); } while (0)
#define ESP_LOGW ESP_LOGI
#define ESP_LOGE ESP_LOGI
""",
    "esp_random.h": "#pragma once\n#include <stdint.h>\nuint32_t esp_random(void);\n",
    "core/hardware/audio/mp3_player.h": """#pragma once
#include "esp_err.h"
typedef enum { MP3_STATE_IDLE, MP3_STATE_PLAYING, MP3_STATE_PAUSED } mp3_player_state_t;
""",
}

PREFIX = r'''
#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdatomic.h>
#include "core/audio/audio_types.h"
typedef audio_session_t pod_audio_session_t;
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "core/player/player_controller.h"
#include "core/player/shuffle_player.h"
#include "core/storage/playlist.h"
#include "core/ui/gradient_noise.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)
#define UI_SCREEN_W 460
#define UI_SCREEN_H 460
#define MUSIC_PAGE_HOME 2
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define LV_IMAGE_HEADER_MAGIC 0x19
#define LV_COLOR_FORMAT_RGB565 0x12
#define LV_OBJ_FLAG_HIDDEN 1
#define LV_GRAD_DIR_VER 1
#define LV_OPA_COVER 255
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdMS_TO_TICKS(x) (x)
#define portMAX_DELAY UINT32_MAX
#define PLAYER_PATH_MAX 512

static const char *TAG = "host";
typedef struct {
    struct { uint32_t magic, w, h, cf, flags, stride; } header;
    uint32_t data_size;
    const uint8_t *data;
} lv_image_dsc_t;
typedef struct { bool hidden; const lv_image_dsc_t *src; } lv_obj_t;
typedef struct { void (*cb)(void *); } lv_timer_t;
typedef struct { bool mutex, taken, token; } host_sem_t;
typedef host_sem_t *SemaphoreHandle_t;
typedef void *QueueHandle_t;
typedef void *TaskHandle_t;
static unsigned critical_depth;
#define taskENTER_CRITICAL(p) do { (void)(p); CHECK(critical_depth++ == 0); } while (0)
#define taskEXIT_CRITICAL(p) do { (void)(p); CHECK(critical_depth-- == 1); } while (0)
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) taskENTER_CRITICAL(p)
#define portEXIT_CRITICAL(p) taskEXIT_CRITICAL(p)
static int s_event_mux;
static struct {
    int state;
    char err[64];
    bool task_running;
    lv_obj_t *home_cover_img, *home_cover_icon;
    lv_image_dsc_t cover_dsc;
    bool cover_valid;
    uint32_t cover_song;
} s_m;
static bool s_play_feedback_pending;
static void music_boot_task(void *arg);
static unsigned boot_creates;
static int xTaskCreatePinnedToCore(void (*fn)(void *), const char *name, unsigned stack,
                                   void *arg, int prio, void *handle, int core) {
    (void)fn; (void)name; (void)arg; (void)prio; (void)handle; (void)core;
    CHECK(stack >= 16384); boot_creates++; return pdPASS;
}
static lv_obj_t img_obj, icon_obj, bg_obj, page_obj;
static lv_obj_t *s_home_bg = &bg_obj, *s_home_page = &page_obj;
static lv_image_dsc_t s_home_bg_dsc;
static uint16_t default_bg[UI_SCREEN_W * UI_SCREEN_H];
static uint16_t *s_home_bg_px = default_bg;
static uint32_t s_page_idx = MUSIC_PAGE_HOME;
static unsigned home_ticks, ui_calls, cache_drops;
static void home_tick(void) { home_ticks++; }

enum context { MAIN, WORKER, CONTROLLER, UI };
static enum context context = MAIN;
static jmp_buf worker_idle;
static bool worker_running;
static void (*worker_fn)(void *);
static void (*timer_fn)(lv_timer_t *);
static unsigned task_creates, timer_creates, timer_period, steps;
static int64_t now_us;
static host_sem_t sem_pool[2];
static unsigned sem_count;
static int task_fail;
static int64_t esp_timer_get_time(void) { return now_us; }
static SemaphoreHandle_t xSemaphoreCreateBinary(void) {
    CHECK(sem_count < 2); return &sem_pool[sem_count++];
}
static SemaphoreHandle_t xSemaphoreCreateMutex(void) {
    SemaphoreHandle_t s = xSemaphoreCreateBinary(); s->mutex = true; return s;
}
static int xSemaphoreTake(SemaphoreHandle_t s, uint32_t ticks);
static int xSemaphoreGive(SemaphoreHandle_t s);
static int task_create_psram_stack(void (*fn)(void *), const char *name, unsigned stack,
                                  void *arg, int priority, void *handle, int core) {
    (void)name; (void)arg; (void)priority; (void)handle; (void)core;
    CHECK(stack >= 12 * 1024); task_creates++;
    if (task_fail) { task_fail--; return pdFALSE; }
    worker_fn = fn; return pdPASS;
}
static lv_timer_t *lv_timer_create(void (*fn)(lv_timer_t *), unsigned period, void *arg) {
    (void)arg; static lv_timer_t timer; timer_fn = fn;
    timer_creates++; timer_period = period; return &timer;
}

/* Model image decoder-cache references as well as object references. A free
 * while either still references pixel memory fails even without an ASan read. */
static struct { const lv_image_dsc_t *key; const uint8_t *pixels; } lv_cache[8];
static struct { void *ptr; size_t bytes; } allocations[128];
static size_t live_bytes, peak_bytes, live_blocks;
static unsigned allocation_calls, fail_at, bg_allocations;
static bool allocated(const void *p) {
    for (unsigned i = 0; i < 128; i++) if (allocations[i].ptr == p) return true;
    return false;
}
static void *host_alloc(size_t n) {
    allocation_calls++;
    if (fail_at && allocation_calls == fail_at) return NULL;
    void *p = malloc(n); CHECK(p != NULL);
    for (unsigned i = 0; i < 128; i++) if (!allocations[i].ptr) {
        allocations[i].ptr = p; allocations[i].bytes = n;
        live_bytes += n; live_blocks++;
        if (live_bytes > peak_bytes) peak_bytes = live_bytes;
        if (n == sizeof(default_bg)) bg_allocations++;
        return p;
    }
    abort();
}
static void host_free(void *p) {
    if (!p) return;
    for (unsigned i = 0; i < 8; i++) CHECK(lv_cache[i].pixels != p);
    lv_obj_t *objects[] = { &img_obj, &bg_obj };
    for (unsigned i = 0; i < 2; i++) CHECK(!objects[i]->src || objects[i]->src->data != p);
    for (unsigned i = 0; i < 128; i++) if (allocations[i].ptr == p) {
        live_bytes -= allocations[i].bytes; live_blocks--;
        allocations[i].ptr = NULL; free(p); return;
    }
    CHECK(!"free of untracked or already freed allocation");
}
static void *heap_caps_malloc(size_t n, unsigned caps) { (void)caps; return host_alloc(n); }
static void *heap_caps_calloc(size_t n, size_t size, unsigned caps) {
    void *p = heap_caps_malloc(n * size, caps); if (p) memset(p, 0, n * size); return p;
}
static void ui_check(void) { CHECK(context == UI || context == MAIN); ui_calls++; }
static void lv_image_cache_drop(const lv_image_dsc_t *src) {
    ui_check(); cache_drops++;
    for (unsigned i = 0; i < 8; i++) if (lv_cache[i].key == src) {
        CHECK(!lv_cache[i].pixels || lv_cache[i].pixels == (const uint8_t *)default_bg || allocated(lv_cache[i].pixels));
        memset(&lv_cache[i], 0, sizeof(lv_cache[i]));
    }
}
static void lv_image_set_src(lv_obj_t *obj, const lv_image_dsc_t *src) {
    ui_check(); CHECK(obj != NULL); obj->src = src;
    if (!src || !src->data) return;
    CHECK(src->data == (const uint8_t *)default_bg || allocated(src->data));
    for (unsigned i = 0; i < 8; i++) if (!lv_cache[i].key || lv_cache[i].key == src) {
        lv_cache[i].key = src; lv_cache[i].pixels = src->data; return;
    }
    abort();
}
static void lv_obj_add_flag(lv_obj_t *obj, int flag) { ui_check(); CHECK(obj && flag == 1); obj->hidden = true; }
static void lv_obj_clear_flag(lv_obj_t *obj, int flag) { ui_check(); CHECK(obj && flag == 1); obj->hidden = false; }
static void lv_obj_invalidate(lv_obj_t *obj) { ui_check(); CHECK(obj); }
static uint32_t lv_color_hex(uint32_t c) { return c; }
static void lv_obj_set_style_bg_color(lv_obj_t *o, uint32_t c, int s) { (void)o; (void)c; (void)s; ui_check(); }
#define lv_obj_set_style_bg_grad_color lv_obj_set_style_bg_color
#define lv_obj_set_style_bg_grad_dir lv_obj_set_style_bg_color
#define lv_obj_set_style_bg_opa lv_obj_set_style_bg_color

static unsigned reads[512], decodes[512], read_order[4096], read_total;
static bool missing[512], corrupt[512];
static int decode_w = 240, decode_h = 240;
enum event { NO_EVENT, READ_EVENT, DECODE_EVENT, PREFETCH_EVENT };
static enum event hook_event;
static unsigned hook_song;
static void (*hook_fn)(void);
static unsigned hook_calls, wait_count;
static void event(enum event ev, unsigned song) {
    if (hook_event == ev && (ev == PREFETCH_EVENT || hook_song == song)) {
        void (*fn)(void) = hook_fn; hook_event = NO_EVENT; hook_calls++; fn();
    }
}
static uint16_t fixture_pixel(unsigned id, int x, int y) {
    return (uint16_t)(id * 131u + (unsigned)x * 17u + (unsigned)y * 227u);
}
static lv_image_dsc_t fixture_image(int w, int h, unsigned id) {
    uint16_t *p = host_alloc((size_t)w * h * 2); CHECK(p);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) p[y * w + x] = fixture_pixel(id, x, y);
    lv_image_dsc_t img = { .header = { .magic = LV_IMAGE_HEADER_MAGIC, .w = w, .h = h,
        .cf = LV_COLOR_FORMAT_RGB565, .stride = w * 2 }, .data_size = (uint32_t)w * h * 2,
        .data = (const uint8_t *)p };
    return img;
}
static esp_err_t cover_art_find(const char *path, uint8_t **data, uint32_t *len) {
    CHECK(context == WORKER); unsigned id;
    CHECK(sscanf(path, "/sdcard/%u.mp3", &id) == 1 && id < 512);
    reads[id]++; CHECK(read_total < 4096); read_order[read_total++] = id;
    *data = NULL; *len = 0;
    if (!missing[id]) { *data = host_alloc(sizeof(id)); CHECK(*data); memcpy(*data, &id, sizeof(id)); *len = sizeof(id); }
    now_us += 7000; event(READ_EVENT, id);
    return missing[id] ? ESP_ERR_NOT_FOUND : ESP_OK;
}
static void cover_art_free(void *p) { host_free(p); }
static esp_err_t cover_jpeg_decode(const uint8_t *data, uint32_t len, lv_image_dsc_t *img) {
    CHECK(context == WORKER && len == sizeof(unsigned)); unsigned id; memcpy(&id, data, sizeof(id));
    decodes[id]++;
    if (!corrupt[id]) *img = fixture_image(decode_w, decode_h, id);
    now_us += 11000; event(DECODE_EVENT, id);
    return corrupt[id] ? ESP_FAIL : ESP_OK;
}
static void cover_jpeg_free(lv_image_dsc_t *img) { host_free((void *)img->data); memset(img, 0, sizeof(*img)); }

static playlist_dir_entry_t dirs[3] = {
    { .song_start = 0, .song_count = 3 }, { .song_start = 3, .song_count = 3 },
    { .song_start = 6, .song_count = 1 }
};
static playlist_song_entry_t songs_fixture[512];
static bool duplicate_paths, playlist_unmapped;
static unsigned random_calls, audio_calls, queue_calls, stop_calls, suspend_calls;
static void (*audio_hook)(void);
uint32_t esp_random(void) { random_calls++; return 0x12345678u + random_calls; }
const playlist_dir_entry_t *playlist_dir_at(uint32_t i) { CHECK(!playlist_unmapped && i < 3); return &dirs[i]; }
const playlist_song_entry_t *playlist_song_at(uint32_t i) { CHECK(!playlist_unmapped && i < 512); return &songs_fixture[i]; }
const char *playlist_get_string(uint32_t i) { (void)i; CHECK(!playlist_unmapped); return "fixture"; }
size_t playlist_build_path(uint32_t id, char *buf, size_t n) {
    CHECK(!playlist_unmapped && id < 512);
    return (size_t)snprintf(buf, n, "/sdcard/%u.mp3", duplicate_paths ? 0 : id);
}
static void config_store_set_shuffle(bool b) { (void)b; }
static esp_err_t mp3_player_play(const char *path) {
    CHECK(context == CONTROLLER && path[0]); audio_calls++; if (audio_hook) audio_hook(); return ESP_OK;
}
static esp_err_t mp3_player_seek(uint32_t pos) { (void)pos; return ESP_OK; }
static esp_err_t mp3_player_start(const char *path, audio_session_t session, bool paused,
                                   uint32_t position, uint32_t generation, uint32_t epoch) {
    (void)session; (void)paused; (void)generation; (void)epoch;
    mp3_player_seek(position); return mp3_player_play(path);
}
static void mp3_player_pause(void) {}
static esp_err_t mp3_player_wait_stopped(uint32_t timeout) { (void)timeout; return ESP_OK; }
static void pod_audio_session_unregister(pod_audio_session_t session) { (void)session; }
static uint32_t pod_audio_intent_epoch(void) { return 0; }
static mp3_player_state_t mp3_player_get_state(void) { return MP3_STATE_IDLE; }
static void mp3_player_stop(void) { stop_calls++; }
static void mp3_player_set_stopped_callback(void *cb) { CHECK(cb == NULL); }
static bool delay_allowed;
static void vTaskDelay(unsigned ticks) { now_us += ticks * 1000; CHECK(delay_allowed || !"unexpected blocking deinit"); }
static void vTaskSuspend(void *task) { CHECK(task); suspend_calls++; }
static void vTaskDelete(void *task) { CHECK(task); }
static void vQueueDelete(void *queue) { CHECK(queue); }
static int xQueueSend(void *q, const void *msg, unsigned ticks);
void playlist_deinit(void);
#define free host_free
'''

# Inserted AFTER unmodified production sections, so mocks can inspect real state.
SUPPORT = r'''
#undef free
#line 1 "host_support.c"
static cover_request_t host_cover_request;
typedef cover_cache_entry_t host_cover_cache_t[COVER_CACHE_SIZE];
static host_cover_cache_t host_cover_cache;
static player_track_window_t host_track_window;
static void host_cover_storage_init(void) {
    s_track_window_storage = &host_track_window;
    s_cover_request_storage = &host_cover_request;
    s_cover_cache_storage = &host_cover_cache;
}
static player_cmd_msg_t last_message;
static int xQueueSend(void *q, const void *msg, unsigned ticks) {
    CHECK(q && ticks == 0); memcpy(&last_message, msg, sizeof(last_message)); queue_calls++; return pdTRUE;
}
void playlist_deinit(void) {
    CHECK(s_track_stopping && !s_track_publishing);
    CHECK(s_cover_pending && s_cover_pending_frame == NULL);
    CHECK(s_cover_request.window.tracks[0].global == UINT32_MAX);
    playlist_unmapped = true;
}
static int xSemaphoreTake(SemaphoreHandle_t s, uint32_t ticks) {
    CHECK(s && ++steps < 500000);
    if (s->mutex) {
        if (s->taken) { CHECK(ticks == 0); return pdFALSE; }
        s->taken = true; return pdTRUE;
    }
    if (ticks && ticks != portMAX_DELAY) {
        CHECK(context == WORKER && !s_cover_lock->taken);
        CHECK(ticks == 120); wait_count++; event(PREFETCH_EVENT, 0);
    }
    if (s->token) { s->token = false; return pdTRUE; }
    if (ticks == portMAX_DELAY) {
        CHECK(worker_running && context == WORKER && !s_cover_lock->taken);
        longjmp(worker_idle, 1); /* only the outer, idle wait; no live local frame */
    }
    now_us += (int64_t)ticks * 1000; return pdFALSE;
}
static int xSemaphoreGive(SemaphoreHandle_t s) {
    CHECK(s);
    if (s->mutex) { CHECK(s->taken); s->taken = false; }
    else s->token = true;
    return pdTRUE;
}
static void run_worker(void) {
    CHECK(!worker_running && worker_fn); enum context old = context;
    worker_running = true; context = WORKER;
    if (!setjmp(worker_idle)) worker_fn(NULL);
    worker_running = false; context = old;
}
static void tick(void) {
    enum context old = context; context = UI; CHECK(timer_fn); timer_fn(NULL); context = old;
}
static void notify(const player_track_window_t *w) {
    enum context old = context; context = CONTROLLER;
    unsigned u = ui_calls, r = read_total, a = allocation_calls;
    CHECK(s_track_callback); s_track_callback(w);
    CHECK(ui_calls == u && read_total == r && allocation_calls == a);
    context = old;
}
static player_track_window_t window(unsigned a, unsigned b, unsigned c, unsigned d) {
    unsigned ids[] = { a, b, c, d }; player_track_window_t w = {0};
    for (unsigned i = 0; i < PLAYER_TRACK_WINDOW_SIZE; i++) {
        w.tracks[i].global = ids[i];
        snprintf(w.tracks[i].path, sizeof(w.tracks[i].path), "/sdcard/%u.mp3", ids[i]);
    }
    return w;
}
static void one(unsigned id) { player_track_window_t w = window(id, id, id, id); notify(&w); }
static unsigned cache_count(void) {
    unsigned n = 0; for (unsigned i = 0; i < COVER_CACHE_SIZE; i++) n += s_cover_cache[i].frame != NULL; return n;
}
static cover_frame_t *cached(unsigned id) {
    char path[512]; snprintf(path, sizeof(path), "/sdcard/%u.mp3", id);
    for (unsigned i = 0; i < COVER_CACHE_SIZE; i++) if (s_cover_cache[i].frame &&
        s_cover_cache[i].epoch == s_cover_request.epoch && !strcmp(path, s_cover_cache[i].path)) return s_cover_cache[i].frame;
    return NULL;
}
static void check_refs(void) {
    CHECK(COVER_CACHE_SIZE == 4 && COVER_SIZE == 240 && cache_count() <= 4);
    cover_frame_t *owners[COVER_CACHE_SIZE + 2];
    for (unsigned i = 0; i < COVER_CACHE_SIZE; i++) owners[i] = s_cover_cache[i].frame;
    owners[COVER_CACHE_SIZE] = s_cover_active; owners[COVER_CACHE_SIZE + 1] = s_cover_pending_frame;
    for (unsigned i = 0; i < COVER_CACHE_SIZE + 2; i++) if (owners[i]) {
        CHECK(allocated(owners[i])); unsigned n = 0;
        for (unsigned j = 0; j < COVER_CACHE_SIZE + 2; j++) n += owners[j] == owners[i];
        CHECK(owners[i]->refs == n);
    }
}
static void setup(void) {
    s_m.home_cover_img = &img_obj; s_m.home_cover_icon = &icon_obj;
    s_home_bg_dsc.header.w = UI_SCREEN_W; s_home_bg_dsc.header.h = UI_SCREEN_H;
    s_home_bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_home_bg_dsc.data_size = sizeof(default_bg);
    cover_task_ensure();
    CHECK(s_cover_task_started && task_creates == 1 && timer_creates == 1 && timer_period == 20);
    CHECK(s_track_callback == cover_tracks_changed);
    s_dir_count = 2; s_song_count = 6; s_ready = true; s_has_current = true;
}
static void cleanup(void) {
    hook_event = NO_EVENT; context = MAIN; fail_at = 0;
    if (s_cover_lock) {
        check_refs(); cover_set_display(NULL, UINT32_MAX);
        cover_frame_release(s_cover_pending_frame); s_cover_pending_frame = NULL;
        for (unsigned i = 0; i < COVER_CACHE_SIZE; i++) {
            cover_frame_release(s_cover_cache[i].frame); s_cover_cache[i].frame = NULL;
        }
    }
    shuffle_player_deinit();
    CHECK(live_bytes == 0 && live_blocks == 0 && critical_depth == 0);
}
static player_track_window_t replacement;
static void change_to_replacement(void) { notify(&replacement); }
static void set_hook(enum event ev, unsigned id, void (*fn)(void)) {
    hook_event = ev; hook_song = id; hook_fn = fn;
}
static void assert_display(unsigned id, bool valid) {
    CHECK(s_m.cover_song == id && s_m.cover_valid == valid);
    CHECK(img_obj.hidden == !valid && icon_obj.hidden == valid);
    CHECK(valid ? img_obj.src && img_obj.src->data : img_obj.src == NULL);
    CHECK(s_home_bg_dsc.data == (const uint8_t *)(valid && s_cover_active->background ? s_cover_active->background : default_bg));
    check_refs();
}

static void test_registration(void) {
    setup(); cover_task_ensure(); CHECK(task_creates == 1 && timer_creates == 1);
    s_queue = (void *)1; player_controller_set_track_callback(cover_tracks_changed);
    CHECK(queue_calls == 1 && last_message.cmd == CMD_PUBLISH_TRACKS);
    s_cur_global = 2; s_cur_dir = 0; player_publish_tracks();
    CHECK(s_cover_request.window.tracks[0].global == 2 && read_total == 0);
    run_worker(); tick(); assert_display(2, true);
}
static void test_task_create_retry(void) {
    task_fail = 1; cover_task_ensure();
    CHECK(!s_cover_task_started && timer_creates == 0 && s_track_callback == NULL);
    cover_task_ensure(); CHECK(s_cover_task_started && task_creates == 2 && timer_creates == 1);
    s_m.home_cover_img = &img_obj; s_m.home_cover_icon = &icon_obj;
}
static void before_audio(void) {
    CHECK(s_cover_request.window.tracks[0].global == s_cur_global);
    CHECK(s_cover_request.revision == audio_calls);
    CHECK(!s_track_publishing);
}
static void test_notification_off_home_before_audio(void) {
    setup(); audio_hook = before_audio;
    for (unsigned page = 0; page < 4; page++) {
        s_page_idx = page; context = CONTROLLER;
        unsigned r = read_total, u = ui_calls;
        player_play_global(page);
        CHECK(read_total == r && ui_calls == u);
        context = MAIN; run_worker(); tick(); assert_display(page, true);
    }
    CHECK(home_ticks == 4);
}
static void first_prefetch(void) {
    CHECK(read_total == 1 && read_order[0] == 10 && s_cover_pending);
    CHECK(s_cover_pending_frame == cached(10)); tick(); assert_display(10, true);
}
static void test_current_next_prev_auto_order(void) {
    setup(); player_track_window_t w = window(10, 11, 9, 1); notify(&w);
    set_hook(PREFETCH_EVENT, 0, first_prefetch); run_worker();
    unsigned expected[] = {10, 11, 9, 1}; CHECK(read_total == 4 && wait_count == 3);
    CHECK(!memcmp(read_order, expected, sizeof(expected)) && hook_calls == 1);
}
static void hit_during_prefetch(void) {
    CHECK(worker_running && context == WORKER); unsigned r = read_total, a = allocation_calls;
    int64_t t = now_us; one(10);
    CHECK(s_cover_pending && s_cover_pending_frame == cached(10));
    CHECK(read_total == r && allocation_calls == a && now_us == t);
    tick(); assert_display(10, true);
}
static void test_cache_hit_during_prefetch(void) {
    setup(); player_track_window_t w = window(10, 11, 9, 1); notify(&w);
    set_hook(READ_EVENT, 11, hit_during_prefetch); run_worker();
    CHECK(hook_calls == 1 && reads[10] == 1 && decodes[11] == 0 && !cached(11));
}
static void test_prefetch_wait_preempted(void) {
    setup(); player_track_window_t w = window(10, 11, 9, 1); notify(&w);
    replacement = window(20, 20, 20, 20);
    set_hook(PREFETCH_EVENT, 0, change_to_replacement); run_worker(); tick();
    CHECK(read_total == 2 && reads[11] == 0 && hook_calls == 1); assert_display(20, true);
}
static void test_rapid_notifications(void) {
    setup(); for (unsigned i = 0; i < 200; i++) one(i);
    CHECK(s_cover_request.revision == 200 && !s_cover_pending && read_total == 0);
    run_worker(); tick(); CHECK(read_total == 1 && reads[199] == 1); assert_display(199, true);
}
static void stale(enum event ev) {
    setup(); one(10); replacement = window(20, 20, 20, 20);
    set_hook(ev, 10, change_to_replacement); run_worker(); tick();
    CHECK(hook_calls == 1 && !cached(10) && reads[10] == 1 && reads[20] == 1);
    CHECK(decodes[10] == (ev == DECODE_EVENT) && bg_allocations == 1); assert_display(20, true);
}
static void test_switch_during_read(void) { stale(READ_EVENT); }
static void test_switch_during_decode(void) { stale(DECODE_EVENT); }
static void switch_back(void) { one(20); one(10); }
static void test_switch_away_and_back(void) {
    setup(); one(10); set_hook(READ_EVENT, 10, switch_back); run_worker(); tick();
    CHECK(reads[10] == 2 && decodes[10] == 1 && reads[20] == 0); assert_display(10, true);
}
static void test_negative_cache_placeholder(void) {
    setup(); one(1); run_worker(); tick(); assert_display(1, true);
    missing[10] = true; one(10); run_worker(); tick(); assert_display(10, false);
    CHECK(cached(10) && !cached(10)->image.data && decodes[10] == 0);
    one(10); CHECK(s_cover_pending && s_cover_pending_frame == cached(10));
    tick(); run_worker(); CHECK(reads[10] == 1); assert_display(10, false);
}
static void test_decode_failure_placeholder(void) {
    setup(); corrupt[10] = true; one(10); run_worker(); tick(); assert_display(10, false);
    one(10); run_worker(); tick(); CHECK(reads[10] == 1 && decodes[10] == 1);
}
static void negative_hit(void) {
    one(10); CHECK(s_cover_pending && s_cover_pending_frame && !s_cover_pending_frame->image.data);
    tick(); assert_display(10, false);
}
static void test_negative_hit_during_prefetch(void) {
    setup(); missing[10] = true; player_track_window_t w = window(10, 11, 9, 1); notify(&w);
    set_hook(DECODE_EVENT, 11, negative_hit); run_worker(); CHECK(hook_calls == 1 && !cached(11));
}
static void clear_and_reload(void) {
    notify(NULL); CHECK(s_cover_request.epoch == 1 && s_cover_pending_frame == NULL);
    tick(); assert_display(UINT32_MAX, false); one(10);
}
static void epoch(enum event ev) {
    setup(); one(1); run_worker(); tick();
    one(10); set_hook(ev, 10, clear_and_reload); run_worker(); tick();
    CHECK(hook_calls == 1 && reads[10] == 2 && decodes[10] == 1 + (ev == DECODE_EVENT));
    CHECK(!cached(1) && cache_count() == 1); assert_display(10, true);
}
static void test_epoch_during_read_same_path(void) { epoch(READ_EVENT); }
static void test_epoch_during_decode_same_path(void) { epoch(DECODE_EVENT); }
static void test_epoch_retries_negative(void) {
    setup(); missing[10] = true; one(10); run_worker(); tick();
    missing[10] = false; notify(NULL); one(10);
    CHECK(!s_cover_pending); run_worker(); tick(); CHECK(reads[10] == 2); assert_display(10, true);
}
static void test_cache_limit_and_display_lifetime(void) {
    setup(); player_track_window_t w = window(1, 2, 3, 4); notify(&w); run_worker(); tick();
    cover_frame_t *active = s_cover_active;
    w = window(5, 6, 7, 8); notify(&w); run_worker();
    CHECK(cache_count() == 4 && !cached(1) && active->refs == 1);
    CHECK(s_cover_pending_frame == cached(5) && cached(5)->refs == 2); check_refs();
    /* Draw from the evicted-but-displayed image to exercise ASan. */
    CHECK(((const uint16_t *)img_obj.src->data)[0] == fixture_pixel(1, 0, 0));
    tick(); assert_display(5, true); CHECK(!allocated(active));
    w = window(9, 10, 11, 12); notify(&w); run_worker();
    cover_frame_t *pending = s_cover_pending_frame; CHECK(pending->refs == 2);
    one(10); CHECK(pending->refs == 1); tick(); assert_display(10, true);
    run_worker(); CHECK(cache_count() == 4); check_refs();
    CHECK(peak_bytes < 7 * (sizeof(default_bg) + 240 * 240 * 2 + sizeof(cover_frame_t) + 16));
}
static void test_lru_hit_protects_entry(void) {
    setup(); player_track_window_t w = window(1, 2, 3, 4); notify(&w); run_worker(); tick();
    one(1); tick(); run_worker(); one(5); run_worker();
    CHECK(cached(1) && !cached(2) && cached(3) && cached(4) && cached(5));
}
static void test_same_path_distinct_global(void) {
    setup(); player_track_window_t w = window(1, 1, 1, 1);
    for (unsigned i = 0; i < 4; i++) w.tracks[i].global = 100 + i;
    notify(&w); run_worker(); tick(); CHECK(read_total == 1 && cache_count() == 1); assert_display(100, true);
    cover_frame_t *frame = s_cover_active; w.tracks[0].global = 200; notify(&w);
    CHECK(s_cover_pending_frame == frame && frame->refs == 3);
    tick(); run_worker(); CHECK(frame->refs == 2 && read_total == 1); assert_display(200, true);
}
static void test_repeated_pending_replacement(void) {
    setup(); one(1); run_worker(); cover_frame_t *frame = s_cover_pending_frame;
    for (unsigned i = 0; i < 500; i++) { one(1); CHECK(frame->refs == 2); check_refs(); }
    tick(); CHECK(frame->refs == 2); one(1); CHECK(frame->refs == 3);
    tick(); CHECK(frame->refs == 2); run_worker(); CHECK(read_total == 1);
}
static void test_pending_stale_revision_and_busy_lock(void) {
    setup(); one(1); run_worker(); s_cover_pending_revision--;
    tick(); CHECK(!s_cover_active && s_cover_pending); /* stale never applied */
    one(1); CHECK(xSemaphoreTake(s_cover_lock, 0)); tick();
    CHECK(s_cover_pending && s_cover_changed && !s_cover_active);
    xSemaphoreGive(s_cover_lock); tick(); assert_display(1, true);
}
static void test_frame_allocation_failure_retries(void) {
    setup(); player_track_window_t w = window(1, 1, 1, 1);
    /* No neighbours: isolate a failed current load from same-path retry below. */
    memset(&w.tracks[1], 0, sizeof(w.tracks) - sizeof(w.tracks[0])); notify(&w);
    fail_at = allocation_calls + 1; run_worker();
    CHECK(s_cover_pending && !s_cover_pending_frame && cache_count() == 0 && read_total == 0);
    tick(); assert_display(1, false); fail_at = 0; one(1); run_worker(); tick(); assert_display(1, true);
}
static void test_duplicate_prefetch_recovers_failed_current(void) {
    setup(); s_dir_count = 1; s_song_count = 1; dirs[0].song_count = 1;
    s_cur_global = 0; s_cur_dir = 0; player_publish_tracks();
    fail_at = allocation_calls + 1; run_worker();
    /* Actual one-song player windows repeat the path in all four slots. Only
     * the first frame allocation fails; the neighbour retry decodes correctly.
     * Regression: the revision was already marked published with a NULL frame,
     * so the successful same-path prefetch never replaces the placeholder. */
    CHECK(reads[0] == 1 && decodes[0] == 1 && cached(0) && cached(0)->image.data);
    CHECK(s_cover_pending_frame == cached(0) &&
          "successful same-path prefetch must replace failed current pending");
    tick(); assert_display(0, true);
}
static void fail_next_allocation(void) { fail_at = allocation_calls + 1; }
static void test_resize_allocation_failure_placeholder(void) {
    setup(); decode_w = 320; decode_h = 180; one(1);
    set_hook(DECODE_EVENT, 1, fail_next_allocation); run_worker(); tick(); assert_display(1, false);
    CHECK(cached(1) && !cached(1)->image.data && bg_allocations == 0);
}
static void test_gradient_allocation_failure_fallback(void) {
    setup(); one(1); set_hook(DECODE_EVENT, 1, fail_next_allocation); run_worker(); tick();
    assert_display(1, true); CHECK(!s_cover_active->background);
}
static void test_lifecycle_stress(void) {
    setup();
    for (unsigned i = 0; i < 160; i++) {
        unsigned id = i % 29; missing[id] = id % 5 == 0;
        if (i % 17 == 0) notify(NULL);
        player_track_window_t w = window(id, (id + 1) % 29, (id + 28) % 29, (id + 9) % 29);
        notify(&w);
        if (i % 7 == 0) { replacement = window(40, 41, 39, 40); set_hook(DECODE_EVENT, id, change_to_replacement); }
        run_worker(); hook_event = NO_EVENT; check_refs();
        if (i % 3) tick();
        check_refs(); CHECK(cache_count() <= 4);
    }
    notify(NULL); run_worker(); tick(); CHECK(cache_count() == 0 && live_bytes == 0);
}

static void resize_case(int w, int h) {
    lv_image_dsc_t img = fixture_image(w, h, 7); const uint8_t *old = img.data;
    unsigned calls = allocation_calls; CHECK(cover_resize_square(&img, 240));
    CHECK(img.header.w == 240 && img.header.h == 240 && img.header.stride == 480);
    CHECK(img.header.magic == LV_IMAGE_HEADER_MAGIC && img.header.cf == LV_COLOR_FORMAT_RGB565);
    CHECK(img.data_size == 240 * 240 * 2);
    if (w == 240 && h == 240) CHECK(img.data == old && allocation_calls == calls);
    else CHECK(!allocated(old));
    /* Geometric oracle samples the fixture itself, never runs a copied resize. */
    int side = w < h ? w : h;
    for (int y = 0; y < 240; y++) for (int x = 0; x < 240; x++) {
        int sx = (w - side) / 2 + x * side / 240, sy = (h - side) / 2 + y * side / 240;
        CHECK(((const uint16_t *)img.data)[y * 240 + x] == fixture_pixel(7, sx, sy));
    }
    cover_jpeg_free(&img);
}
static void test_resize_240_identity(void) { resize_case(240, 240); }
static void test_resize_wide(void) { resize_case(320, 180); }
static void test_resize_tall(void) { resize_case(180, 320); }
static void test_resize_odd_and_tiny(void) { resize_case(241, 239); resize_case(7, 5); resize_case(1, 1); }
static void test_resize_failure_preserves_input(void) {
    lv_image_dsc_t img = fixture_image(30, 20, 1), old = img; fail_at = allocation_calls + 1;
    CHECK(!cover_resize_square(&img, 240) && !memcmp(&old, &img, sizeof(img)));
    cover_jpeg_free(&img);
}
typedef struct {
    double mean_error[3];
    double max_block_error[3];
    int levels[3];
    int block_levels[3];
    int max_vertical_band;
    double lag4_equal;
} gradient_quality_t;

static int gradient_raw(const uint16_t *pixels, int x, int y, int channel)
{
    const uint16_t value = pixels[y * UI_SCREEN_W + x];
    if (channel == 0) return (value >> 11) & 31;
    if (channel == 1) return (value >> 5) & 63;
    return value & 31;
}

static int64_t gradient_abs(int64_t value) { return value < 0 ? -value : value; }

static uint32_t gradient_reference_position(double y)
{
    return (uint32_t)lround(sqrt(y / (UI_SCREEN_H - 1)) * 65535.0);
}

static int gradient_reference_raw(int top, int bottom, int y, bool sqrt_curve)
{
    const uint32_t position = sqrt_curve
        ? gradient_reference_position(y)
        : (uint32_t)lround((double)y * 65535.0 / (UI_SCREEN_H - 1));
    return (int)(((int64_t)top * (65535 - position) + (int64_t)bottom * position) * 16 / 65535);
}

static gradient_quality_t gradient_measure(const uint16_t *pixels, uint32_t top, uint32_t bottom,
                                           bool sqrt_curve)
{
    gradient_quality_t quality = {0};
    const int shifts[3] = {16, 8, 0}, maxima[3] = {31, 63, 31};
    const int blocks_x = (UI_SCREEN_W + 7) / 8, blocks_y = (UI_SCREEN_H + 7) / 8;
    bool levels[3][64] = {0}, block_levels[3][65] = {0};
    int64_t error[3] = {0};
    double block_error[3] = {0};
    int previous[3][58], runs[3][58] = {{0}};
    unsigned lag4_equal = 0, lag4_count = 0;
    for (int c = 0; c < 3; c++) {
        const int t = ((top >> shifts[c]) & 255) >> (c == 1 ? 2 : 3);
        const int b = ((bottom >> shifts[c]) & 255) >> (c == 1 ? 2 : 3);
        for (int y = 0; y < UI_SCREEN_H; y++) {
            for (int x = 0; x < UI_SCREEN_W; x++) {
                const int actual = gradient_raw(pixels, x, y, c);
                const int reference = gradient_reference_raw(t, b, y, sqrt_curve);
                error[c] += actual * 16 - reference;
                levels[c][actual] = true;
                if (x + 4 < UI_SCREEN_W) {
                    lag4_equal += actual == gradient_raw(pixels, x + 4, y, c);
                    lag4_count++;
                }
            }
        }
        quality.mean_error[c] = (double)gradient_abs(error[c]) /
                                (UI_SCREEN_W * UI_SCREEN_H * 16.0);
    }
    for (int by = 0; by < blocks_y; by++) {
        for (int c = 0; c < 3; c++) {
            const int t = ((top >> shifts[c]) & 255) >> (c == 1 ? 2 : 3);
            const int b = ((bottom >> shifts[c]) & 255) >> (c == 1 ? 2 : 3);
            for (int bx = 0; bx < blocks_x; bx++) {
                const int x0 = bx * 8, y0 = by * 8;
                const int x1 = x0 + 8 < UI_SCREEN_W ? x0 + 8 : UI_SCREEN_W;
                const int y1 = y0 + 8 < UI_SCREEN_H ? y0 + 8 : UI_SCREEN_H;
                int64_t actual = 0, reference = 0;
                for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
                    actual += gradient_raw(pixels, x, y, c);
                    reference += gradient_reference_raw(t, b, y, sqrt_curve);
                }
                const int count = (x1 - x0) * (y1 - y0);
                const double deviation = (double)gradient_abs(actual * 16 - reference) /
                                         (count * 16.0);
                if (deviation > block_error[c]) block_error[c] = deviation;
                const int mean = actual / count;
                block_levels[c][mean] = true;
                if (by == 0) {
                    previous[c][bx] = mean;
                    runs[c][bx] = 1;
                } else if (mean == previous[c][bx]) {
                    runs[c][bx]++;
                } else {
                    runs[c][bx] = 1;
                    previous[c][bx] = mean;
                }
                CHECK(runs[c][bx] <= blocks_y);
                if (runs[c][bx] > quality.max_vertical_band) quality.max_vertical_band = runs[c][bx];
            }
        }
    }
    for (int c = 0; c < 3; c++) {
        quality.max_block_error[c] = block_error[c];
        for (int i = 0; i < 64; i++) quality.levels[c] += levels[c][i];
        for (int i = 0; i < 65; i++) quality.block_levels[c] += block_levels[c][i];
    }
    quality.lag4_equal = (double)lag4_equal / lag4_count;
    return quality;
}

typedef struct {
    double luma_mae;
    double rgb_mae;
} gradient_perception_t;

static int gradient_expand_code(int code, int shift)
{
    return (code << shift) | (code >> (8 - 2 * shift));
}

static int gradient_expand(int value, int shift)
{
    return gradient_expand_code(value >> shift, shift);
}

static double gradient_luma(double r, double g, double b)
{
    return (54 * r + 183 * g + 19 * b) / 256.0;
}

static gradient_perception_t gradient_perception_measure(const uint16_t *pixels,
                                                         uint32_t top, uint32_t bottom,
                                                         bool sqrt_curve)
{
    const int shifts[3] = {3, 2, 3};
    const int tops[3] = {gradient_expand((top >> 16) & 255, shifts[0]),
                         gradient_expand((top >> 8) & 255, shifts[1]),
                         gradient_expand(top & 255, shifts[2])};
    const int bottoms[3] = {gradient_expand((bottom >> 16) & 255, shifts[0]),
                            gradient_expand((bottom >> 8) & 255, shifts[1]),
                            gradient_expand(bottom & 255, shifts[2])};
    double luma_error = 0, rgb_error = 0;
    unsigned blocks = 0;
    for (int y0 = 0; y0 < UI_SCREEN_H; y0 += 6) {
        const int y1 = y0 + 6 < UI_SCREEN_H ? y0 + 6 : UI_SCREEN_H;
        for (int x0 = 0; x0 < UI_SCREEN_W; x0 += 6) {
            const int x1 = x0 + 6 < UI_SCREEN_W ? x0 + 6 : UI_SCREEN_W;
            const int count = (x1 - x0) * (y1 - y0);
            double actual[3] = {0}, reference[3] = {0};
            const double center = (y0 + y1 - 1) / 2.0;
            const uint32_t position = sqrt_curve
                ? gradient_reference_position(center)
                : (uint32_t)lround(center * 65535.0 / (UI_SCREEN_H - 1));
            for (int c = 0; c < 3; c++) {
                reference[c] = tops[c] + (double)(bottoms[c] - tops[c]) * position / 65535.0;
                for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
                    actual[c] += gradient_expand_code(gradient_raw(pixels, x, y, c), shifts[c]);
                }
                actual[c] /= count;
            }
            luma_error += fabs(gradient_luma(actual[0], actual[1], actual[2]) -
                               gradient_luma(reference[0], reference[1], reference[2]));
            rgb_error += fmax(fabs(actual[0] - reference[0]),
                              fmax(fabs(actual[1] - reference[1]),
                                   fabs(actual[2] - reference[2])));
            blocks++;
        }
    }
    return (gradient_perception_t){luma_error / blocks, rgb_error / blocks};
}

static void test_gradient_perceptual_smoothness(void) {
    uint16_t *pixels = host_alloc(sizeof(default_bg));
    const uint32_t edges[][2] = {{0xE8D8C8, 0x05060A}, {0, 0xFFFFFF},
                                 {0xB8A0C8, 0x030305}};
    for (unsigned i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        baseline_home_set_gradient(edges[i][0], edges[i][1]);
        const gradient_perception_t old = gradient_perception_measure(default_bg, edges[i][0], edges[i][1], false);
        cover_render_gradient(pixels, edges[i][0], edges[i][1]);
        const gradient_perception_t quality = gradient_perception_measure(pixels, edges[i][0], edges[i][1], true);
        printf("perception %06x->%06x: L* %.4f (old %.4f), RGB %.4f (old %.4f)\n",
               edges[i][0], edges[i][1], quality.luma_mae, old.luma_mae,
               quality.rgb_mae, old.rgb_mae);
        CHECK(quality.luma_mae < old.luma_mae * 0.75);
        CHECK(quality.rgb_mae < old.rgb_mae * 0.75);
    }
    host_free(pixels);
}

static double noise_correlation(unsigned channel, unsigned other, int dx, int dy)
{
    double covariance = 0, variance_a = 0, variance_b = 0;
    for (unsigned y = 0; y < GRADIENT_NOISE_SIZE; y++) {
        for (unsigned x = 0; x < GRADIENT_NOISE_SIZE; x++) {
            const double a = gradient_noise_sample(channel, x, y) - 127.5;
            const double b = gradient_noise_sample(other, (x + dx) & 255, (y + dy) & 255) - 127.5;
            covariance += a * b;
            variance_a += a * a;
            variance_b += b * b;
        }
    }
    return covariance / sqrt(variance_a * variance_b);
}

static void test_gradient_noise_quality(void) {
    unsigned counts[256] = {0};
    for (unsigned i = 0; i < GRADIENT_NOISE_SIZE * GRADIENT_NOISE_SIZE; i++) counts[gradient_noise[i]]++;
    for (unsigned i = 0; i < 256; i++) CHECK(counts[i] == GRADIENT_NOISE_SIZE);
    CHECK(noise_correlation(0, 0, 1, 0) < -0.2);
    CHECK(noise_correlation(0, 0, 0, 1) < -0.2);
    CHECK(fabs(noise_correlation(0, 1, 0, 0)) < 0.05);
    CHECK(fabs(noise_correlation(0, 2, 0, 0)) < 0.05);
    CHECK(fabs(noise_correlation(1, 2, 0, 0)) < 0.05);
    for (unsigned c = 0; c < 3; c++) {
        CHECK(gradient_noise_sample(c, 0, 0) == gradient_noise_sample(c, 256, 256));
    }
}

static void test_gradient_constant_and_endpoints(void) {
    uint16_t *pixels = host_alloc(sizeof(default_bg));
    const uint32_t colors[] = {0, 0xFFFFFF, 0x181420, 0x804020, 0xFF0000, 0x00FF00, 0x0000FF};
    for (unsigned i = 0; i < sizeof(colors) / sizeof(colors[0]); i++) {
        cover_render_gradient(pixels, colors[i], colors[i]);
        const uint16_t expected = (uint16_t)(((colors[i] >> 19) << 11) |
                                             (((colors[i] >> 10) & 63) << 5) |
                                             ((colors[i] >> 3) & 31));
        for (unsigned j = 0; j < UI_SCREEN_W * UI_SCREEN_H; j++) CHECK(pixels[j] == expected);
    }
    const uint32_t edges[][2] = {{0, 0xFFFFFF}, {0xFFFFFF, 0}, {0xFF0000, 0x00FFFF},
                                 {0x804020, 0x101820}};
    for (unsigned i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        cover_render_gradient(pixels, edges[i][0], edges[i][1]);
        const uint32_t first = edges[i][0], last = edges[i][1];
        const int first_code[3] = {(first >> 19) & 31, (first >> 10) & 63, (first >> 3) & 31};
        const int last_code[3] = {(last >> 19) & 31, (last >> 10) & 63, (last >> 3) & 31};
        for (int c = 0; c < 3; c++) {
            int64_t first_sum = 0, last_sum = 0;
            for (int x = 0; x < UI_SCREEN_W; x++) {
                const int a = gradient_raw(pixels, x, 0, c);
                const int b = gradient_raw(pixels, x, UI_SCREEN_H - 1, c);
                CHECK(abs(a - first_code[c]) <= 1);
                CHECK(abs(b - last_code[c]) <= 1);
                first_sum += a;
                last_sum += b;
            }
            CHECK(gradient_abs(first_sum - (int64_t)first_code[c] * UI_SCREEN_W) < UI_SCREEN_W * 0.05);
            CHECK(gradient_abs(last_sum - (int64_t)last_code[c] * UI_SCREEN_W) < UI_SCREEN_W * 0.05);
        }
    }
    host_free(pixels);
}

static void test_gradient_preserves_color_accuracy(void) {
    uint16_t *pixels = host_alloc(sizeof(default_bg));
    const uint32_t edges[][2] = {{0, 0xFFFFFF}, {0xFFFFFF, 0}, {0x1A1626, 0x030305},
                                 {0x243448, 0x080C10}, {0xFF0000, 0x00FFFF},
                                 {0x804020, 0x101820}, {0x000008, 0xFFFFF8},
                                 {0xE8D8C8, 0x05060A}, {0xB8A0C8, 0x030305}};
    for (unsigned i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        baseline_home_set_gradient(edges[i][0], edges[i][1]);
        const gradient_quality_t old = gradient_measure(default_bg, edges[i][0], edges[i][1], false);
        cover_render_gradient(pixels, edges[i][0], edges[i][1]);
        const gradient_quality_t quality = gradient_measure(pixels, edges[i][0], edges[i][1], true);
        printf("gradient %06x->%06x: mean %.4f/%.4f/%.4f, block max %.4f/%.4f/%.4f, "
               "block levels %d/%d/%d (old %d/%d/%d), old block max %.4f/%.4f/%.4f, "
               "band %d (old %d), lag4 %.4f (old %.4f)\n",
               edges[i][0], edges[i][1], quality.mean_error[0], quality.mean_error[1],
               quality.mean_error[2], quality.max_block_error[0], quality.max_block_error[1],
               quality.max_block_error[2], quality.block_levels[0], quality.block_levels[1],
               quality.block_levels[2], old.block_levels[0], old.block_levels[1], old.block_levels[2],
               old.max_block_error[0], old.max_block_error[1], old.max_block_error[2],
               quality.max_vertical_band, old.max_vertical_band, quality.lag4_equal, old.lag4_equal);
        for (int c = 0; c < 3; c++) {
            CHECK(quality.mean_error[c] < 0.05);
            CHECK(quality.max_block_error[c] < 0.25);
            CHECK(quality.max_block_error[c] <= old.max_block_error[c] + 0.05);
        }
        CHECK(quality.lag4_equal + 0.2 < old.lag4_equal);
    }
    host_free(pixels);
}
static void test_gradient_block_balance(void) {
    uint16_t *pixels = host_alloc(sizeof(default_bg));
    const uint32_t edges[][2] = {{0, 0xFFFFFF}, {0xE8D8C8, 0x05060A},
                                 {0x1A1626, 0x030305}, {0xFFFFFF, 0}};
    const int shifts[3] = {16, 8, 0};
    for (unsigned i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        cover_render_gradient(pixels, edges[i][0], edges[i][1]);
        for (int c = 0; c < 3; c++) {
            const int t = ((edges[i][0] >> shifts[c]) & 255) >> (c == 1 ? 2 : 3);
            const int b = ((edges[i][1] >> shifts[c]) & 255) >> (c == 1 ? 2 : 3);
            for (int y0 = 0; y0 < UI_SCREEN_H; y0 += 6) {
                const int y1 = y0 + 6 < UI_SCREEN_H ? y0 + 6 : UI_SCREEN_H;
                for (int x0 = 0; x0 < UI_SCREEN_W; x0 += 6) {
                    const int x1 = x0 + 6 < UI_SCREEN_W ? x0 + 6 : UI_SCREEN_W;
                    int64_t actual = 0, reference = 0;
                    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
                        actual += gradient_raw(pixels, x, y, c);
                        reference += gradient_reference_raw(t, b, y, true);
                    }
                    const int count = (x1 - x0) * (y1 - y0);
                    const double error = (double)gradient_abs(actual * 16 - reference) /
                                         (count * 16.0);
                    CHECK(error < 0.2);
                }
            }
        }
    }
    host_free(pixels);
}

static double gradient_block_mean(const uint16_t *pixels, int channel, int shift,
                                  int x0, int y0, int x1, int y1)
{
    int64_t sum = 0;
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
        sum += gradient_expand_code(gradient_raw(pixels, x, y, channel), shift);
    }
    return (double)sum / ((x1 - x0) * (y1 - y0));
}

static void test_gradient_no_block_grid(void) {
    uint16_t *pixels = host_alloc(sizeof(default_bg));
    const uint32_t top = 0xE8D8C8, bottom = 0x05060A;
    const int shifts[3] = {3, 2, 3};
    const int tops[3] = {gradient_expand((top >> 16) & 255, shifts[0]),
                         gradient_expand((top >> 8) & 255, shifts[1]),
                         gradient_expand(top & 255, shifts[2])};
    const int bottoms[3] = {gradient_expand((bottom >> 16) & 255, shifts[0]),
                            gradient_expand((bottom >> 8) & 255, shifts[1]),
                            gradient_expand(bottom & 255, shifts[2])};
    cover_render_gradient(pixels, top, bottom);
    for (int axis = 0; axis < 2; axis++) {
        double jump_error = 0;
        unsigned blocks = 0;
        for (int y0 = 0; y0 < UI_SCREEN_H; y0 += 6) {
            const int y1 = y0 + 6 < UI_SCREEN_H ? y0 + 6 : UI_SCREEN_H;
            for (int x0 = 0; x0 < UI_SCREEN_W; x0 += 6) {
                const int x1 = x0 + 6 < UI_SCREEN_W ? x0 + 6 : UI_SCREEN_W;
                if ((axis == 0 && x0 == 0) || (axis == 1 && y0 == 0)) continue;
                for (int c = 0; c < 3; c++) {
                    const double current = gradient_block_mean(pixels, c, shifts[c], x0, y0, x1, y1);
                    const double previous = axis == 0
                        ? gradient_block_mean(pixels, c, shifts[c], x0 - 6, y0, x0, y1)
                        : gradient_block_mean(pixels, c, shifts[c], x0, y0 - 6, x1, y0);
                    const double expected = axis == 0 ? 0
                        : fabs((double)(tops[c] - bottoms[c]) *
                               (gradient_reference_position(y0) -
                                gradient_reference_position(y0 - 6)) / 65535.0);
                    jump_error += fabs(fabs(current - previous) - expected);
                }
                blocks++;
            }
        }
        CHECK(jump_error / (blocks * 3) < 0.35);
    }
    for (int axis = 0; axis < 2; axis++) {
        int64_t interior = 0, boundary = 0;
        unsigned interior_count = 0, boundary_count = 0;
        for (int y = 1; y < UI_SCREEN_H - 1; y++) {
            for (int x = 1; x < UI_SCREEN_W - 1; x++) {
                const bool edge = axis == 0 ? ((x + 1) % 6) == 0 : ((y + 1) % 6) == 0;
                const uint16_t current = pixels[y * UI_SCREEN_W + x];
                const uint16_t next = axis == 0 ? pixels[y * UI_SCREEN_W + x + 1]
                                                : pixels[(y + 1) * UI_SCREEN_W + x];
                int64_t *sum = edge ? &boundary : &interior;
                unsigned *count = edge ? &boundary_count : &interior_count;
                for (int c = 0; c < 3; c++) {
                    *sum += abs(gradient_expand_code(gradient_raw(&current, 0, 0, c), shifts[c]) -
                                gradient_expand_code(gradient_raw(&next, 0, 0, c), shifts[c]));
                }
                (*count)++;
            }
        }
        CHECK((long double)boundary / boundary_count <
              (long double)interior / interior_count * 1.1L);
    }
    host_free(pixels);
}

static void test_gradient_randomized_cover_colors(void) {
    uint16_t *pixels = host_alloc(sizeof(default_bg));
    uint32_t rng = 0xC0FFEE;
    double worst_mean = 0, worst_block = 0;
    for (unsigned i = 0; i < 80; i++) {
        uint32_t top;
        if (i < 64) {
            rng = rng * 1664525u + 1013904223u;
            const uint32_t r = 14 + (rng >> 16) % 141;
            rng = rng * 1664525u + 1013904223u;
            const uint32_t g = 14 + (rng >> 16) % 141;
            rng = rng * 1664525u + 1013904223u;
            const uint32_t b = 22 + (rng >> 16) % 141;
            top = (r << 16) | (g << 8) | b;
        } else {
            rng = rng * 1664525u + 1013904223u;
            top = rng & 0xFFFFFF;
        }
        cover_render_gradient(pixels, top, 0x05060A);
        const gradient_quality_t quality = gradient_measure(pixels, top, 0x05060A, true);
        bool varied = false;
        for (int c = 0; c < 3; c++) {
            CHECK(quality.mean_error[c] < 0.05);
            CHECK(quality.max_block_error[c] < 0.25);
            if (quality.mean_error[c] > worst_mean) worst_mean = quality.mean_error[c];
            if (quality.max_block_error[c] > worst_block) worst_block = quality.max_block_error[c];
            varied |= quality.levels[c] > 4;
        }
        if (varied) CHECK(quality.lag4_equal < 0.95);
    }
    printf("80 random gradients: worst mean %.4f, block %.4f\n", worst_mean, worst_block);
    host_free(pixels);
}

static void test_gradient_cover_colors_avoid_banding(void) {
    uint16_t *pixels = host_alloc(sizeof(default_bg));
    for (unsigned i = 0; i < 12; i++) {
        lv_image_dsc_t img = fixture_image(i == 0 ? 1 : 240, i == 0 ? 1 : 240, i * 13);
        if (i == 1 || i == 2) memset((void *)img.data, i == 1 ? 0 : 255, img.data_size);
        baseline_home_apply_cover_gradient(&img);
        const gradient_quality_t old = gradient_measure(default_bg, cover_gradient_color(&img), 0x05060A, false);
        cover_render_gradient(pixels, cover_gradient_color(&img), 0x05060A);
        const gradient_quality_t quality = gradient_measure(pixels, cover_gradient_color(&img), 0x05060A, true);
        for (int c = 0; c < 3; c++) {
            CHECK(quality.mean_error[c] < 0.05);
            CHECK(quality.max_block_error[c] < 0.25);
            CHECK(quality.max_block_error[c] <= old.max_block_error[c] + 0.05);
        }
        CHECK(quality.lag4_equal + 0.2 < old.lag4_equal);
        cover_jpeg_free(&img);
    }
    host_free(pixels);
}

static player_track_window_t captured;
static unsigned callback_calls;
static void capture(const player_track_window_t *w) {
    CHECK(w && s_track_publishing && critical_depth == 0); captured = *w; callback_calls++;
}
static void select_song(unsigned id, player_loop_mode_t mode) {
    s_cur_global = id; s_cur_dir = player_find_dir(id); s_loop = mode;
}
static void expected_window(unsigned a, unsigned b, unsigned c, unsigned d) {
    unsigned expected[] = {a, b, c, d}; player_publish_tracks(); CHECK(!s_track_publishing);
    for (unsigned i = 0; i < 4; i++) {
        CHECK(captured.tracks[i].global == expected[i]); char path[512];
        playlist_build_path(expected[i], path, sizeof(path)); CHECK(!strcmp(path, captured.tracks[i].path));
    }
}
static void test_player_sequential_navigation(void) {
    setup(); s_track_callback = capture;
    for (unsigned mode = 0; mode < 3; mode++) for (unsigned id = 0; id < 6; id++) {
        select_song(id, mode);
        unsigned n = player_manual_next(), p = player_manual_prev(), a = player_auto_next();
        expected_window(id, n, p, a); CHECK(s_cur_global == id && !s_shuffle_valid);
    }
    CHECK(callback_calls == 18 && random_calls == 0);
}
static void test_player_list_tail_auto_differs(void) {
    setup(); s_track_callback = capture; select_song(2, PLAYER_LOOP_LIST); expected_window(2, 3, 1, 0);
    select_song(5, PLAYER_LOOP_LIST); expected_window(5, 5, 4, 3);
}
static void test_player_all_wrap(void) {
    setup(); s_track_callback = capture; select_song(0, PLAYER_LOOP_ALL); expected_window(0, 1, 5, 1);
    select_song(5, PLAYER_LOOP_ALL); expected_window(5, 0, 4, 0);
}
static void test_player_single_and_one_song(void) {
    setup(); s_track_callback = capture; select_song(2, PLAYER_LOOP_SINGLE); expected_window(2, 3, 1, 2);
    s_dir_count = 3; s_song_count = 7; select_song(6, PLAYER_LOOP_LIST); expected_window(6, 6, 5, 6);
    s_dir_count = 1; s_song_count = 1; dirs[0].song_count = 1;
    for (unsigned mode = 0; mode < 3; mode++) { select_song(0, mode); expected_window(0, 0, 0, 0); }
}
static void test_player_publication_guards(void) {
    setup(); s_track_callback = capture; s_ready = false; player_publish_tracks();
    s_ready = true; s_has_current = false; player_publish_tracks();
    s_has_current = true; s_track_stopping = true; player_publish_tracks();
    CHECK(callback_calls == 0 && !s_track_publishing);
    s_track_stopping = false; s_track_callback = NULL; player_publish_tracks();
    CHECK(!s_track_publishing);
}
static void test_player_shuffle_peek_does_not_advance(void) {
    setup(); s_track_callback = capture; s_shuffle = true; CHECK(player_shuffle_ensure_dir(1) == ESP_OK);
    uint64_t positions[] = {0, 1, 2, 3, 4, 5, 6, 77, UINT64_C(0x100000000), UINT64_MAX - 1, UINT64_MAX};
    for (unsigned mode = 0; mode < 3; mode++) for (unsigned i = 0; i < sizeof(positions) / sizeof(*positions); i++) {
        uint64_t pos = positions[i]; s_shuffle_pos = pos; s_shuffle_valid = true;
        select_song(3 + shuffle_player_get_index_at(pos), mode);
        unsigned current = s_cur_global;
        /* Oracle: actual navigation helpers, each starting at the same pos. */
        unsigned n = player_manual_next(); s_shuffle_pos = pos;
        unsigned p = player_manual_prev(); s_shuffle_pos = pos;
        unsigned a = player_auto_next(); s_shuffle_pos = pos;
        for (unsigned repeat = 0; repeat < 5; repeat++) {
            expected_window(current, n, p, a);
            CHECK(s_shuffle_pos == pos && s_shuffle_valid && s_cur_global == current);
            CHECK(shuffle_player_get_index_at(pos) == (int32_t)(current - 3));
        }
        CHECK(player_manual_next() == n); s_shuffle_pos = pos;
    }
    CHECK(random_calls == 0);
}
static void test_player_duplicate_paths_preserve_indices(void) {
    setup(); duplicate_paths = true; select_song(2, PLAYER_LOOP_LIST);
    player_publish_tracks(); run_worker(); tick(); CHECK(read_total == 1); assert_display(2, true);
    select_song(3, PLAYER_LOOP_LIST); player_publish_tracks();
    CHECK(s_cover_pending); tick(); run_worker(); CHECK(read_total == 1); assert_display(3, true);
}
static void deinit_during_read(void) {
    enum context old = context; context = CONTROLLER; player_controller_deinit(); context = old;
    CHECK(playlist_unmapped && !s_ready && !s_has_current && s_cover_request.epoch == 1);
}
static void test_deinit_invalidates_before_unmap(void) {
    setup(); one(1); run_worker(); tick(); one(10);
    s_task = (void *)1; s_queue = (void *)1;
    set_hook(READ_EVENT, 10, deinit_during_read); run_worker(); tick();
    CHECK(hook_calls == 1 && suspend_calls == 1 && decodes[10] == 0 && cache_count() == 0);
    CHECK(live_bytes == 0); assert_display(UINT32_MAX, false);
}
static void music_boot_task(void *arg) { (void)arg; CHECK(!"host harness must not run the boot task"); }
static void test_quiesce_blocks_new_reads(void) {
    setup(); one(10); run_worker(); tick();
    CHECK(read_total == 1);
    CHECK(music_background_quiesce(100) == ESP_OK);
    CHECK(s_bg_stopping && !s_cover_io_active);
    one(20); run_worker();
    CHECK(read_total == 1 && reads[20] == 0);
    music_boot_start();
    CHECK(boot_creates == 0 && !s_m.task_running);
    CHECK(music_background_quiesce(0) == ESP_OK);
}
static void quiesce_during_read(void) {
    CHECK(context == WORKER && s_cover_io_active);
    delay_allowed = true;
    /* Active SD read cannot finish in time: caller must keep the card mounted. */
    CHECK(music_background_quiesce(50) == ESP_ERR_TIMEOUT);
    CHECK(s_bg_stopping && s_cover_io_active);
    delay_allowed = false;
}
static void test_quiesce_waits_active_read(void) {
    setup(); one(10);
    set_hook(READ_EVENT, 10, quiesce_during_read); run_worker();
    CHECK(hook_calls == 1 && reads[10] == 1 && !s_cover_io_active);
    CHECK(music_background_quiesce(100) == ESP_OK);
    one(20); run_worker();
    CHECK(read_total == 1 && reads[20] == 0);
}
static void test_quiesce_scan_timeout(void) {
    setup();
    music_boot_start();
    CHECK(boot_creates == 1 && s_m.task_running);
    delay_allowed = true;
    CHECK(music_background_quiesce(30) == ESP_ERR_TIMEOUT);
    delay_allowed = false;
    CHECK(s_bg_stopping);
    music_boot_start(); CHECK(boot_creates == 1);
    one(10); run_worker(); CHECK(read_total == 0);
    s_m.task_running = false;
    CHECK(music_background_quiesce(100) == ESP_OK);
}
'''

CASES = [
    "registration", "task_create_retry", "notification_off_home_before_audio",
    "current_next_prev_auto_order", "cache_hit_during_prefetch", "prefetch_wait_preempted",
    "rapid_notifications", "switch_during_read", "switch_during_decode", "switch_away_and_back",
    "negative_cache_placeholder", "decode_failure_placeholder", "negative_hit_during_prefetch",
    "epoch_during_read_same_path", "epoch_during_decode_same_path", "epoch_retries_negative",
    "cache_limit_and_display_lifetime", "lru_hit_protects_entry", "same_path_distinct_global",
    "repeated_pending_replacement", "pending_stale_revision_and_busy_lock",
    "frame_allocation_failure_retries", "duplicate_prefetch_recovers_failed_current",
    "resize_allocation_failure_placeholder",
    "gradient_allocation_failure_fallback", "lifecycle_stress", "resize_240_identity",
    "resize_wide", "resize_tall", "resize_odd_and_tiny", "resize_failure_preserves_input",
    "gradient_noise_quality", "gradient_perceptual_smoothness",
    "gradient_constant_and_endpoints", "gradient_preserves_color_accuracy", "gradient_block_balance",
    "gradient_no_block_grid", "gradient_randomized_cover_colors", "gradient_cover_colors_avoid_banding",
    "player_sequential_navigation", "player_list_tail_auto_differs", "player_all_wrap",
    "player_single_and_one_song", "player_publication_guards",
    "player_shuffle_peek_does_not_advance", "player_duplicate_paths_preserve_indices",
    "deinit_invalidates_before_unmap",
    "quiesce_blocks_new_reads", "quiesce_waits_active_read", "quiesce_scan_timeout",
]


def build_harness(directory, baseline_ref, sanitize):
    music = MUSIC.read_text()
    player = PLAYER.read_text()
    baseline = subprocess.run(
        ["git", "-C", str(ROOT), "show", f"{baseline_ref}:main/core/ui/apps/app_music.c"],
        check=True, capture_output=True, text=True).stdout
    chunks = [PREFIX]
    chunks.append(between(player, "typedef enum {\n    CMD_PLAY", "/* ---------- 播放器状态", PLAYER))
    chunks.append(between(player, "static volatile player_loop_mode_t s_loop", "/* ------------------------------------------------------------------ */\n/* 位置计算辅助", PLAYER))
    chunks.append(between(player, "static uint32_t player_find_dir(", "/* ------------------------------------------------------------------ */\n/* 命令队列与任务", PLAYER))
    for name in ("player_post_cmd", "player_controller_set_track_callback", "player_controller_deinit"):
        chunks.append(function(player, name, PLAYER))
    chunks.append(between(music, "typedef enum {\n    M_IDLE", "static struct {", MUSIC))
    chunks.append(between(music, "/* 关机屏障", "#define COVER_CACHE_SIZE", MUSIC))
    chunks.append(between(music, "#define COVER_CACHE_SIZE", "static void home_tick(void);", MUSIC))
    chunks.append(between(music, "static bool cover_resize_square(", "/* ------------------------------------------------------------------ */\n/* 首页", MUSIC))
    for name in ("home_set_gradient", "home_default_gradient", "home_apply_cover_gradient"):
        old = function(baseline, name, f"{baseline_ref}/app_music.c")
        for symbol in ("home_set_gradient", "home_default_gradient", "home_apply_cover_gradient"):
            old = old.replace(symbol, "baseline_" + symbol)
        chunks.append(old)
    for name in ("music_fail", "music_boot_start", "music_background_quiesce"):
        chunks.append(function(music, name, MUSIC))
    chunks.append(SUPPORT)
    dispatch = "\n".join(f'    if (!strcmp(argv[1], "{name}")) {{ test_{name}(); cleanup(); return 0; }}' for name in CASES)
    chunks.append('int main(int argc, char **argv) { host_cover_storage_init(); CHECK(argc == 2);\n' + dispatch + '\n    return 2;\n}\n')
    for name, text in STUBS.items():
        dest = directory / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(text)
    harness = directory / "harness.c"
    harness.write_text("\n".join(chunks))
    exe = directory / "test_music_cover"
    command = shlex.split(os.environ.get("CC", "cc")) + [
        "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-function", "-Wno-unused-variable", "-fno-omit-frame-pointer",
        "-I", str(directory), "-I", str(ROOT / "main"), str(harness), str(SHUFFLE), str(NOISE), "-o", str(exe), "-lm",
    ]
    if sanitize:
        # Non-PIE avoids intermittent GCC ASan shadow mapping collisions on Linux.
        command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-pie", "-no-pie"]
    subprocess.run(command, check=True, capture_output=True, text=True)
    return exe


class MusicCoverTests(unittest.TestCase):
    executable = None


def make_test(name):
    def test(self):
        env = os.environ.copy()
        env["ASAN_OPTIONS"] = "detect_leaks=1:halt_on_error=1:abort_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
        result = subprocess.run([str(self.executable), name], capture_output=True, text=True,
                                timeout=30, env=env)
        self.assertEqual(result.returncode, 0, f"{name}\n{result.stdout}{result.stderr}")
    return test


for case in CASES:
    setattr(MusicCoverTests, "test_" + case, make_test(case))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--baseline-ref", default="1048feb")
    parser.add_argument("--no-sanitize", action="store_true")
    # Accept the convention of the other cover tests; sanitizers already default on.
    parser.add_argument("--sanitize", action="store_true", help=argparse.SUPPRESS)
    args, remaining = parser.parse_known_args()
    with tempfile.TemporaryDirectory(prefix="music-cover-test-") as tmp:
        try:
            MusicCoverTests.executable = build_harness(Path(tmp), args.baseline_ref, not args.no_sanitize)
        except subprocess.CalledProcessError as exc:
            print(exc.stdout or "", file=sys.stderr)
            print(exc.stderr or "", file=sys.stderr)
            return 1
        result = unittest.main(argv=[sys.argv[0]] + remaining, exit=False).result
        print(f"Real C cases: {result.testsRun}; sanitizers: {'off' if args.no_sanitize else 'ASan+UBSan+LSan'}; "
              "deterministic mocks only, no hardware/UI performance claim.")
        return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
