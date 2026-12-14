/**
 * @file app_music.c
 * @brief 音乐根页面：全屏首页 + 文件夹 / 歌曲 / 播放设置四页
 *
 * 页面顺序（无动画横向切换）：
 *   文件夹(0) ← 歌曲(1) ← 首页(2) → 播放设置(3)
 * 首页是系统首页；仅首页允许下拉控制中心/上滑应用列表。
 */
#include "core/ui/apps/app_music.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/api/pod.h"
#include "core/api/pod_audio.h"
#include "core/hardware/sd_card.h"
#include "core/image/cover_jpeg.h"
#include "core/music/cover_art.h"
#include "core/player/player_controller.h"
#include "core/storage/playlist.h"
#include "core/storage/playlist_builder.h"
#include "core/storage/playlist_store.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_font.h"
#include "core/ui/gradient_noise.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_status_bar.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_page.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_vlist.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#include "esp_heap_caps.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "music";

/* 临时运行时自测开关：验证索引/圆环/定位/对象属性；证据采集后置 0 */
#define MUSIC_UI_SELFTEST 0
#define MUSIC_COVER_SELFTEST 0

#define ROW_H UI_LIST_PITCH

#define MUSIC_PAGE_FOLDERS  0
#define MUSIC_PAGE_SONGS    1
#define MUSIC_PAGE_HOME     2
#define MUSIC_PAGE_SETTINGS 3

typedef enum {
    M_IDLE = 0,
    M_SCANNING,
    M_READY,
    M_ERROR,
} music_state_t;

static struct {
    music_state_t state;
    volatile uint32_t scan_count;
    volatile uint8_t scan_phase;
    uint32_t song_count;
    char err[64];
    bool task_running;

    lv_obj_t *home_title;
    lv_obj_t *home_artist;
    lv_obj_t *home_time_cur;
    lv_obj_t *home_time_total;
    lv_obj_t *home_bar;
    lv_obj_t *home_play_btn;
    lv_obj_t *home_play_icon;
    lv_obj_t *home_cover_img;
    lv_obj_t *home_cover_icon;
    lv_image_dsc_t cover_dsc;
    bool cover_valid;
    uint32_t cover_song;

    lv_timer_t *tick;
} s_m;

/* 关机屏障一旦锁存不解除：即使关机失败重试，也不恢复后台 SD 读取。 */
static portMUX_TYPE s_bg_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_bg_stopping;
static bool s_cover_io_active;

#define COVER_CACHE_SIZE 4
#define COVER_SIZE 240

/* 缓存、待显示和当前显示共享不可变像素；引用计数仅在 s_cover_lock 内修改。 */
typedef struct {
    lv_image_dsc_t image;
    uint16_t *background;
    unsigned refs;
} cover_frame_t;

typedef struct {
    char path[512];
    uint32_t epoch;
    uint64_t used;
    cover_frame_t *frame;
} cover_cache_entry_t;

typedef struct {
    player_track_window_t window;
    uint32_t revision;
    uint32_t epoch;
    int64_t requested_us;
} cover_request_t;

static SemaphoreHandle_t s_cover_sem;
static SemaphoreHandle_t s_cover_lock;
static cover_request_t *s_cover_request_storage;
static cover_cache_entry_t (*s_cover_cache_storage)[COVER_CACHE_SIZE];
#define s_cover_request (*s_cover_request_storage)
#define s_cover_cache (*s_cover_cache_storage)
static uint64_t s_cover_cache_clock;
static cover_frame_t *s_cover_pending_frame;
static cover_frame_t *s_cover_active;
static bool s_cover_pending;
static bool s_cover_changed;
static uint32_t s_cover_pending_revision;
static uint32_t s_cover_published_revision;
static bool s_cover_task_started;

static void home_tick(void);

static lv_obj_t *s_root;
static lv_obj_t *s_page[4];
static bool s_page_built[4];
static lv_obj_t *s_home_bg;
static lv_image_dsc_t s_home_bg_dsc;
static uint16_t *s_home_bg_px;
static uint32_t s_page_idx = MUSIC_PAGE_HOME;
static uint32_t s_selected_dir = UINT32_MAX;

static lv_obj_t *s_dir_status;
static ui_vlist_t *s_dir_v;

static lv_obj_t *s_song_header;
static lv_obj_t *s_song_status;
static ui_vlist_t *s_song_v;
static uint32_t *s_song_map;          /* display -> in-dir index */
static uint32_t s_song_map_count;
static uint32_t s_song_map_dir = UINT32_MAX;
static uint32_t *s_song_scroll;      /* 每个文件夹歌曲列表上次滚动位置 */
static uint32_t s_song_scroll_n;
static uint32_t s_dir_total = UINT32_MAX;
static int16_t s_group_start[27];     /* A-Z/# -> display index */
static int32_t s_current_display = -1;
static lv_obj_t *s_index_bar;
static lv_obj_t *s_index_labels[27];
static int s_index_active = -1;
static bool s_index_dragging;
static lv_obj_t *s_ring_btn;
static lv_obj_t *s_locate_btn;
static lv_obj_t *s_home_prev_btn;
static lv_obj_t *s_home_next_btn;
static uint32_t s_marquee_sets;
static bool s_ring_dragging;
static float s_ring_last_angle;
static float s_ring_accum;
static lv_obj_t *s_ring_dots[12];

static void update_current_display(void);

#define INDEX_BAR_W 24
#define RING_SIZE 72
#define LOCATE_W 160
#define LOCATE_H 44

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static lv_obj_t *s_loop_row;
static lv_obj_t *s_shuffle_row;
static lv_obj_t *s_vol_slider;
static lv_obj_t *s_vol_unlock_row;
static lv_obj_t *s_vol_unlock_sw;
static lv_obj_t *s_rg_row;
static lv_obj_t *s_rg_sw;
static lv_obj_t *s_dac_flt_row;
static lv_obj_t *s_eq_row;
static lv_obj_t *s_gapless_row;
static lv_obj_t *s_gapless_sw;
static lv_timer_t *s_set_tick;

static music_state_t s_last_state = M_IDLE;
static uint32_t s_last_song_count = UINT32_MAX;
static uint32_t s_last_scan_count = UINT32_MAX;
static uint8_t s_last_scan_phase = UINT8_MAX;
static uint32_t s_last_cur_global = UINT32_MAX;
static char s_last_home_title[256];
static char s_last_home_artist[256];
static char s_last_home_cur[16];
static char s_last_home_total[16];
static int32_t s_last_bar_max = -1;
static int32_t s_last_bar_val = -1;
static const char *s_last_play_icon;
static int8_t s_last_play_enabled = -1;
static int s_last_vol_slider = -1;
static bool s_ring_moved;
static bool s_play_feedback_pending;
static bool s_play_feedback_playing;
static int64_t s_play_feedback_us;
static bool s_dir_click_pending;
static bool s_user_selected_dir;

/* ------------------------------------------------------------------ */
/* 工具                                                                */
/* ------------------------------------------------------------------ */

static void strip_ext(const char *in, char *out, size_t n)
{
    snprintf(out, n, "%s", in != NULL ? in : "");
    char *dot = strrchr(out, '.');
    if (dot != NULL && dot != out) {
        *dot = '\0';
    }
}

static void fmt_time(uint32_t s, char *buf, size_t n)
{
    snprintf(buf, n, "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

static const char *loop_name(player_loop_mode_t m)
{
    switch (m) {
    case PLAYER_LOOP_ALL: return "全部循环";
    case PLAYER_LOOP_SINGLE: return "单曲循环";
    case PLAYER_LOOP_LIST: return "列表循环";
    default: return "?";
    }
}

/* ------------------------------------------------------------------ */
/* 曲库后台加载                                                        */
/* ------------------------------------------------------------------ */

static void scan_progress(playlist_build_phase_t phase, uint32_t song_count,
                          void *ctx)
{
    (void)ctx;
    s_m.scan_count = song_count;
    s_m.scan_phase = (uint8_t)phase;
}

static void music_fail(const char *msg)
{
    snprintf(s_m.err, sizeof(s_m.err), "%s", msg);
    s_m.state = M_ERROR;
    ESP_LOGE(TAG, "music boot failed: %s", msg);
}

static void music_boot_task(void *arg)
{
    (void)arg;
    s_m.state = M_SCANNING;
    s_m.scan_count = 0;
    s_m.scan_phase = PLAYLIST_BUILD_PHASE_SCAN;
    if (s_bg_stopping) goto done;

    if (pod_fs_init() != ESP_OK) {
        music_fail("没有找到 SD 卡");
        goto done;
    }
    if (pod_audio_init() != ESP_OK) {
        ESP_LOGW(TAG, "audio unavailable, browsing only");
    }

    bool valid = playlist_store_is_valid();
    if (valid) {
        playlist_store_meta_t meta;
        if (!playlist_store_get_meta(&meta)) {
            valid = false;
        } else {
            const uint64_t card_now = sd_card_get_id();
            uint64_t sig = 0;
            uint32_t files = 0;
            const esp_err_t probe =
                playlist_builder_probe_signature(&sig, &files);
            valid = (card_now == meta.card_id) &&
                    (probe == ESP_OK && sig == meta.signature &&
                     files == meta.file_count);
        }
    }

    if (valid) {
        if (s_bg_stopping) goto done;
        if (playlist_init() == ESP_OK && player_controller_init() == ESP_OK) {
            ESP_LOGI(TAG, "playlist cache reused (no SD rescan)");
            goto ready;
        }
        ESP_LOGW(TAG, "cache valid but open failed, rebuilding");
    }

    ESP_LOGI(TAG, "playlist cache invalid, scanning SD...");
    if (s_bg_stopping) goto done;
    playlist_store_invalidate();
    playlist_build_stats_t stats;
    if (playlist_build_from_sd(&stats, scan_progress, NULL) != ESP_OK) {
        music_fail("扫描音乐失败");
        goto done;
    }
    if (s_bg_stopping) goto done;
    if (playlist_init() != ESP_OK) {
        music_fail("读取播放列表失败");
        goto done;
    }
    if (player_controller_init() != ESP_OK) {
        music_fail("播放器初始化失败");
        goto done;
    }

ready:
    s_m.song_count = playlist_song_count();
    s_m.state = M_READY;
    ESP_LOGI(TAG, "music ready: %u dirs, %u songs",
             (unsigned)playlist_dir_count(), (unsigned)s_m.song_count);
    if (playlist_song_count() > 0) {
        const playlist_song_entry_t *s0 = playlist_song_at(0);
        ESP_LOGI(TAG, "tag sample: title='%s' artist='%s' letter=%u",
                 playlist_get_string(s0->title_str),
                 playlist_get_string(s0->artist_str),
                 (unsigned)s0->index_letter);
        uint32_t hist[27] = { 0 };
        for (uint32_t i = 0; i < playlist_song_count(); i++) {
            const playlist_song_entry_t *s = playlist_song_at(i);
            uint8_t l = s->index_letter;
            if (l >= 27) l = 26;
            hist[l]++;
        }
        char hbuf[160];
        int off = 0;
        for (int i = 0; i < 27 && off < (int)sizeof(hbuf) - 8; i++) {
            if (hist[i] == 0) continue;
            off += snprintf(hbuf + off, sizeof(hbuf) - off, "%c:%u ",
                            i < 26 ? (char)('A' + i) : '#', (unsigned)hist[i]);
        }
        ESP_LOGI(TAG, "index histogram: %s", hbuf);
        bool seen_mp3 = false, seen_flac = false, seen_ogg = false;
        for (uint32_t i = 0; i < playlist_song_count(); i++) {
            const playlist_song_entry_t *s = playlist_song_at(i);
            const char *fn = playlist_get_string(s->name_str);
            const char *dot = strrchr(fn, '.');
            if (dot == NULL) continue;
            const char *ext = dot + 1;
            bool *seen = NULL;
            if (strcasecmp(ext, "mp3") == 0) seen = &seen_mp3;
            else if (strcasecmp(ext, "flac") == 0) seen = &seen_flac;
            else if (strcasecmp(ext, "ogg") == 0) seen = &seen_ogg;
            if (seen == NULL || *seen) continue;
            *seen = true;
            ESP_LOGI(TAG, "tag sample %s: title='%s' artist='%s' letter=%u",
                     ext, playlist_get_string(s->title_str),
                     playlist_get_string(s->artist_str),
                     (unsigned)s->index_letter);
        }
    }

done:
    portENTER_CRITICAL(&s_bg_mux);
    s_m.task_running = false;
    portEXIT_CRITICAL(&s_bg_mux);
    vTaskDelete(NULL);
}

static void music_boot_start(void)
{
    portENTER_CRITICAL(&s_bg_mux);
    bool blocked = s_bg_stopping || s_m.task_running || s_m.state == M_SCANNING;
    if (!blocked) s_m.task_running = true;
    portEXIT_CRITICAL(&s_bg_mux);
    if (blocked) return;
    /* Core0：避开 Core1 上的 LVGL，扫描期 SD/CPU 争用更小 */
    if (xTaskCreatePinnedToCore(music_boot_task, "music_boot", 16384, NULL, 5,
                                NULL, 0) != pdPASS) {
        s_m.task_running = false;
        music_fail("无法创建扫描任务");
    }
}

esp_err_t music_background_quiesce(uint32_t timeout_ms)
{
    portENTER_CRITICAL(&s_bg_mux);
    s_bg_stopping = true;
    portEXIT_CRITICAL(&s_bg_mux);
    if (s_cover_sem != NULL) xSemaphoreGive(s_cover_sem);
    const int64_t deadline = esp_timer_get_time() / 1000 + timeout_ms;
    for (;;) {
        portENTER_CRITICAL(&s_bg_mux);
        bool idle = !s_m.task_running && !s_cover_io_active;
        portEXIT_CRITICAL(&s_bg_mux);
        if (idle) return ESP_OK;
        if (esp_timer_get_time() / 1000 >= deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void music_background_resume(void)
{
    portENTER_CRITICAL(&s_bg_mux);
    s_bg_stopping = false;
    portEXIT_CRITICAL(&s_bg_mux);
}

static void cover_frame_release(cover_frame_t *frame);

void music_release_covers(void)
{
    if (music_background_quiesce(1500) != ESP_OK) {
        ESP_LOGW("music", "cover background did not quiesce");
    }
    if (s_cover_lock == NULL || s_cover_cache_storage == NULL) {
        return;
    }
    xSemaphoreTake(s_cover_lock, portMAX_DELAY);
    for (unsigned i = 0; i < COVER_CACHE_SIZE; i++) {
        cover_frame_release(s_cover_cache[i].frame);
        memset(&s_cover_cache[i], 0, sizeof(s_cover_cache[i]));
    }
    cover_frame_release(s_cover_pending_frame);
    s_cover_pending_frame = NULL;
    s_cover_pending = false;
    xSemaphoreGive(s_cover_lock);
    ESP_LOGI("music", "cover cache released");
}

/* ------------------------------------------------------------------ */
/* 封面                                                                */
/* ------------------------------------------------------------------ */

static bool cover_resize_square(lv_image_dsc_t *img, int target)
{
    const int w = img->header.w;
    const int h = img->header.h;
    if (w == target && h == target) return true;

    uint16_t *dst = heap_caps_malloc((size_t)target * target * 2,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (dst == NULL) return false;
    const int crop = (w < h) ? w : h;
    const int ox = (w - crop) / 2;
    const int oy = (h - crop) / 2;
    const uint16_t *src = (const uint16_t *)img->data;
    for (int y = 0; y < target; y++) {
        const int sy = oy + y * crop / target;
        for (int x = 0; x < target; x++) {
            const int sx = ox + x * crop / target;
            dst[y * target + x] = src[sy * w + sx];
        }
    }
    cover_jpeg_free(img);
    memset(img, 0, sizeof(*img));
    img->header.magic = LV_IMAGE_HEADER_MAGIC;
    img->header.w = target;
    img->header.h = target;
    img->header.cf = LV_COLOR_FORMAT_RGB565;
    img->header.stride = target * 2;
    img->data_size = (uint32_t)target * target * 2;
    img->data = (const uint8_t *)dst;
    return true;
}

static void cover_frame_release(cover_frame_t *frame)
{
    if (frame == NULL || --frame->refs != 0) return;
    cover_jpeg_free(&frame->image);
    free(frame->background);
    free(frame);
}

static cover_frame_t *cover_cache_find(const char *path, uint32_t epoch)
{
    for (unsigned i = 0; i < COVER_CACHE_SIZE; i++) {
        cover_cache_entry_t *entry = &s_cover_cache[i];
        if (entry->frame != NULL && entry->epoch == epoch && strcmp(entry->path, path) == 0) {
            entry->used = ++s_cover_cache_clock;
            return entry->frame;
        }
    }
    return NULL;
}

static void cover_publish(cover_frame_t *frame)
{
    if (frame != NULL) frame->refs++;
    cover_frame_release(s_cover_pending_frame);
    s_cover_pending_frame = frame;
    s_cover_pending_revision = s_cover_request.revision;
    if (frame != NULL) s_cover_published_revision = s_cover_request.revision;
    s_cover_pending = true;
}

static void cover_tracks_changed(const player_track_window_t *window)
{
    xSemaphoreTake(s_cover_lock, portMAX_DELAY);
    s_cover_request.revision++;
    s_cover_request.requested_us = esp_timer_get_time();
    s_cover_changed = true;
    cover_frame_release(s_cover_pending_frame);
    s_cover_pending_frame = NULL;
    s_cover_pending = false;
    if (window == NULL) {
        s_cover_request.epoch++;
        memset(&s_cover_request.window, 0, sizeof(s_cover_request.window));
        s_cover_request.window.tracks[0].global = UINT32_MAX;
        cover_publish(NULL);
    } else {
        s_cover_request.window = *window;
        cover_frame_t *frame = cover_cache_find(window->tracks[0].path, s_cover_request.epoch);
        if (frame != NULL) cover_publish(frame);
    }
    xSemaphoreGive(s_cover_sem);
    xSemaphoreGive(s_cover_lock);
}

static bool cover_request_current(uint32_t revision)
{
    if (s_bg_stopping) return false;
    xSemaphoreTake(s_cover_lock, portMAX_DELAY);
    bool current = s_cover_request.revision == revision;
    xSemaphoreGive(s_cover_lock);
    return current;
}

static uint32_t gradient_position(int y)
{
    return (uint32_t)lround(sqrt((double)y / (UI_SCREEN_H - 1)) * 65535.0);
}

static void cover_render_gradient(uint16_t *pixels, uint32_t top, uint32_t bottom)
{
    const int tr = ((top >> 16) & 0xFF) & ~7;
    const int tg = ((top >> 8) & 0xFF) & ~3;
    const int tb = (top & 0xFF) & ~7;
    const int br = ((bottom >> 16) & 0xFF) & ~7;
    const int bg = ((bottom >> 8) & 0xFF) & ~3;
    const int bb = (bottom & 0xFF) & ~7;
    if (tr == br && tg == bg && tb == bb) {
        const uint16_t color = (uint16_t)((tr >> 3) << 11 | (tg >> 2) << 5 | (tb >> 3));
        for (int i = 0; i < UI_SCREEN_W * UI_SCREEN_H; i++) pixels[i] = color;
        return;
    }
    enum { BLOCK = 6, AREA = BLOCK * BLOCK };
    const int steps[3] = {8, 4, 8};
    const int shifts[3] = {3, 2, 3};
    const int top_values[3] = {tr, tg, tb};
    const int bottom_values[3] = {br, bg, bb};
    /* 块内配平保证感知平均色，同时保留蓝噪声的高频无方向分布。 */
    for (int y0 = 0; y0 < UI_SCREEN_H; y0 += BLOCK) {
        const int y1 = y0 + BLOCK < UI_SCREEN_H ? y0 + BLOCK : UI_SCREEN_H;
        int row_ideal[BLOCK][3];
        for (int y = y0; y < y1; y++) {
            const uint32_t position = gradient_position(y);
            for (int c = 0; c < 3; c++) {
                const int64_t blend = (int64_t)top_values[c] * (65535 - position) +
                                      (int64_t)bottom_values[c] * position;
                row_ideal[y - y0][c] = (int)(blend * 256 / 65535);
            }
        }
        for (int x0 = 0; x0 < UI_SCREEN_W; x0 += BLOCK) {
            const int x1 = x0 + BLOCK < UI_SCREEN_W ? x0 + BLOCK : UI_SCREEN_W;
            const int count = (x1 - x0) * (y1 - y0);
            uint16_t block_pixels[AREA] = {0};
            for (int c = 0; c < 3; c++) {
                uint8_t values[AREA], priority[AREA];
                bool selected[AREA] = {0};
                int64_t actual = 0, target = 0;
                int index = 0;
                for (int y = y0; y < y1; y++) {
                    const int ideal = row_ideal[y - y0][c];
                    target += (int64_t)ideal * (x1 - x0);
                    for (int x = x0; x < x1; x++, index++) {
                        const uint8_t noise = gradient_noise_sample(c, x, y);
                        int value = (ideal + noise * steps[c]) >> 8;
                        value &= ~(steps[c] - 1);
                        values[index] = (uint8_t)value;
                        priority[index] = noise;
                        actual += (int64_t)value * 256;
                    }
                }
                const int64_t diff = target - actual;
                const int64_t magnitude = diff < 0 ? -diff : diff;
                const int adjust = (int)((magnitude + steps[c] * 128) /
                                         (steps[c] * 256));
                for (int n = 0; n < adjust; n++) {
                    int best = -1;
                    for (int i = 0; i < count; i++) {
                        if (selected[i]) continue;
                        if (diff > 0 && values[i] > 255 - steps[c]) continue;
                        if (diff < 0 && values[i] < steps[c]) continue;
                        if (best < 0 || (diff > 0 ? priority[i] > priority[best]
                                                 : priority[i] < priority[best])) best = i;
                    }
                    if (best < 0) break;
                    values[best] = (uint8_t)(diff > 0 ? values[best] + steps[c]
                                                    : values[best] - steps[c]);
                    selected[best] = true;
                }
                index = 0;
                for (int y = y0; y < y1; y++) {
                    for (int x = x0; x < x1; x++, index++) {
                        block_pixels[index] |= (uint16_t)(values[index] >> shifts[c]) <<
                                               (c == 0 ? 11 : c == 1 ? 5 : 0);
                    }
                }
            }
            int index = 0;
            for (int y = y0; y < y1; y++) {
                for (int x = x0; x < x1; x++, index++) {
                    pixels[y * UI_SCREEN_W + x] = block_pixels[index];
                }
            }
        }
    }
}

static void home_default_gradient(void)
{
    if (s_home_bg != NULL) {
        lv_image_cache_drop(&s_home_bg_dsc);
        s_home_bg_dsc.data = (const uint8_t *)s_home_bg_px;
        lv_image_set_src(s_home_bg, &s_home_bg_dsc);
    }
}

static uint32_t cover_gradient_color(const lv_image_dsc_t *img)
{
    const uint16_t *p = (const uint16_t *)img->data;
    const int w = img->header.w;
    const int h = img->header.h;
    const int total = w * h;
    const int step = total / 1024 + 1;
    uint64_t r = 0, g = 0, b = 0;
    uint32_t n = 0;
    for (int i = 0; i < total; i += step) {
        const uint16_t v = p[i];
        r += (v >> 11) & 0x1F;
        g += (v >> 5) & 0x3F;
        b += v & 0x1F;
        n++;
    }
    r = (r / n) * 255 / 31;
    g = (g / n) * 255 / 63;
    b = (b / n) * 255 / 31;
    return ((uint32_t)(r * 55 / 100 + 14) << 16) |
           ((uint32_t)(g * 55 / 100 + 14) << 8) |
           (uint32_t)(b * 55 / 100 + 22);
}

static cover_frame_t *cover_load(const player_track_ref_t *track, uint32_t revision)
{
    cover_frame_t *frame = heap_caps_calloc(1, sizeof(*frame), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (frame == NULL) return NULL;
    frame->refs = 1;
    const int64_t start = esp_timer_get_time();
    uint8_t *jpeg = NULL;
    uint32_t len = 0;
    esp_err_t found = cover_art_find(track->path, &jpeg, &len);
    const int64_t extracted = esp_timer_get_time();
    if (found == ESP_OK && cover_request_current(revision)) {
        if (cover_jpeg_decode(jpeg, len, &frame->image) == ESP_OK &&
            !cover_resize_square(&frame->image, COVER_SIZE)) {
            cover_jpeg_free(&frame->image);
        }
    }
    cover_art_free(jpeg);
    if (frame->image.data != NULL && cover_request_current(revision)) {
        frame->background = heap_caps_malloc((size_t)UI_SCREEN_W * UI_SCREEN_H * 2,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (frame->background != NULL) {
            cover_render_gradient(frame->background, cover_gradient_color(&frame->image), 0x05060A);
        }
    }
    ESP_LOGI(TAG, "cover prepared #%u: extract=%ld ms total=%ld ms image=%d",
             (unsigned)track->global, (long)((extracted - start) / 1000),
             (long)((esp_timer_get_time() - start) / 1000), frame->image.data != NULL);
    return frame;
}

static void cover_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_cover_sem, portMAX_DELAY);
        for (;;) {
            cover_request_t request;
            xSemaphoreTake(s_cover_lock, portMAX_DELAY);
            request = s_cover_request;
            xSemaphoreTake(s_cover_sem, 0);
            for (unsigned i = 0; i < COVER_CACHE_SIZE; i++) {
                if (s_cover_cache[i].epoch != request.epoch) {
                    cover_frame_release(s_cover_cache[i].frame);
                    memset(&s_cover_cache[i], 0, sizeof(s_cover_cache[i]));
                }
            }
            xSemaphoreGive(s_cover_lock);

            for (unsigned i = 0; i < PLAYER_TRACK_WINDOW_SIZE; i++) {
                const player_track_ref_t *track = &request.window.tracks[i];
                if (track->path[0] == '\0' || !cover_request_current(request.revision)) break;
                xSemaphoreTake(s_cover_lock, portMAX_DELAY);
                cover_frame_t *frame = cover_cache_find(track->path, request.epoch);
                xSemaphoreGive(s_cover_lock);
                if (frame == NULL) {
                    if (i != 0 && xSemaphoreTake(s_cover_sem, pdMS_TO_TICKS(120)) == pdTRUE) break;
                    if (!cover_request_current(request.revision)) break;
                    portENTER_CRITICAL(&s_bg_mux);
                    bool allowed = !s_bg_stopping;
                    if (allowed) s_cover_io_active = true;
                    portEXIT_CRITICAL(&s_bg_mux);
                    if (!allowed) break;
                    frame = cover_load(track, request.revision);
                    portENTER_CRITICAL(&s_bg_mux);
                    s_cover_io_active = false;
                    portEXIT_CRITICAL(&s_bg_mux);
                    xSemaphoreTake(s_cover_lock, portMAX_DELAY);
                    if (request.revision != s_cover_request.revision) {
                        cover_frame_release(frame);
                        xSemaphoreGive(s_cover_lock);
                        break;
                    }
                    if (frame != NULL) {
                        unsigned slot = 0;
                        for (unsigned j = 0; j < COVER_CACHE_SIZE; j++) {
                            if (s_cover_cache[j].frame == NULL) { slot = j; break; }
                            if (s_cover_cache[j].used < s_cover_cache[slot].used) slot = j;
                        }
                        cover_cache_entry_t *entry = &s_cover_cache[slot];
                        cover_frame_release(entry->frame);
                        entry->frame = frame;
                        entry->epoch = request.epoch;
                        entry->used = ++s_cover_cache_clock;
                        snprintf(entry->path, sizeof(entry->path), "%s", track->path);
                    }
                    xSemaphoreGive(s_cover_lock);
                }
                if (strcmp(track->path, request.window.tracks[0].path) == 0) {
                    xSemaphoreTake(s_cover_lock, portMAX_DELAY);
                    if (request.revision == s_cover_request.revision &&
                        s_cover_published_revision != request.revision) cover_publish(frame);
                    xSemaphoreGive(s_cover_lock);
                }
            }
            /* stopping 时 cover_request_current 恒 false，必须显式退出避免自旋。 */
            if (s_bg_stopping || cover_request_current(request.revision)) break;
        }
    }
    task_psram_exit();
}

static void cover_ui_tick(lv_timer_t *timer);

static void cover_task_ensure(void)
{
    if (s_cover_task_started || s_bg_stopping) return;
    if (s_cover_sem == NULL) s_cover_sem = xSemaphoreCreateBinary();
    if (s_cover_lock == NULL) s_cover_lock = xSemaphoreCreateMutex();
    if (s_cover_sem == NULL || s_cover_lock == NULL) return;
    if (task_create_psram_stack(cover_task, "cover_load", 12 * 1024, NULL, 1,
                                NULL, 1) != pdPASS) {
        ESP_LOGW(TAG, "cover task create failed");
        return;
    }
    s_cover_task_started = true;
    lv_timer_create(cover_ui_tick, 50, NULL);
    player_controller_set_track_callback(cover_tracks_changed);
}

static void home_clear_cover(void)
{
    if (s_m.home_cover_img != NULL) {
        lv_obj_add_flag(s_m.home_cover_img, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_m.home_cover_icon != NULL) {
        lv_obj_clear_flag(s_m.home_cover_icon, LV_OBJ_FLAG_HIDDEN);
    }
    home_default_gradient();
}

static void cover_set_display(cover_frame_t *frame, uint32_t song)
{
    cover_frame_t *old = s_cover_active;
    lv_image_cache_drop(&s_m.cover_dsc);
    lv_image_cache_drop(&s_home_bg_dsc);
    s_cover_active = frame;
    s_m.cover_song = song;
    s_m.cover_valid = frame != NULL && frame->image.data != NULL;
    if (s_m.cover_valid) {
        s_m.cover_dsc = frame->image;
        if (s_home_bg != NULL) {
            s_home_bg_dsc.data = (const uint8_t *)(frame->background != NULL
                                                  ? frame->background : s_home_bg_px);
            lv_image_set_src(s_home_bg, &s_home_bg_dsc);
        }
        lv_image_set_src(s_m.home_cover_img, &s_m.cover_dsc);
        lv_obj_clear_flag(s_m.home_cover_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_m.home_cover_icon, LV_OBJ_FLAG_HIDDEN);
    } else {
        memset(&s_m.cover_dsc, 0, sizeof(s_m.cover_dsc));
        lv_image_set_src(s_m.home_cover_img, NULL);
        home_clear_cover();
    }
    if (old != NULL) {
        xSemaphoreTake(s_cover_lock, portMAX_DELAY);
        cover_frame_release(old);
        xSemaphoreGive(s_cover_lock);
    }
}

static bool cover_apply_pending(void)
{
    if (s_cover_lock == NULL || xSemaphoreTake(s_cover_lock, 0) != pdTRUE) return false;
    if (!s_cover_pending || s_cover_pending_revision != s_cover_request.revision) {
        xSemaphoreGive(s_cover_lock);
        return false;
    }
    cover_frame_t *frame = s_cover_pending_frame;
    uint32_t song = s_cover_request.window.tracks[0].global;
    int64_t requested_us = s_cover_request.requested_us;
    s_cover_pending_frame = NULL;
    s_cover_pending = false;
    xSemaphoreGive(s_cover_lock);

    cover_set_display(frame, song);
    ESP_LOGI(TAG, "cover applied #%u in %ld ms (page=%u)", (unsigned)song,
             (long)((esp_timer_get_time() - requested_us) / 1000), (unsigned)s_page_idx);
    return true;
}

static void cover_ui_tick(lv_timer_t *timer)
{
    (void)timer;
    bool changed = false;
    if (xSemaphoreTake(s_cover_lock, 0) == pdTRUE) {
        changed = s_cover_changed;
        s_cover_changed = false;
        xSemaphoreGive(s_cover_lock);
    }
    if (cover_apply_pending() || changed || s_play_feedback_pending) home_tick();
}

/* ------------------------------------------------------------------ */
/* 首页                                                                */
/* ------------------------------------------------------------------ */

static void home_prev_cb(lv_event_t *e)
{
    (void)e;
    s_play_feedback_pending = false;
    player_controller_prev();
}

static void home_play_cb(lv_event_t *e)
{
    (void)e;
    if (s_m.home_play_icon != NULL) {
        s_play_feedback_playing =
            strcmp(lv_label_get_text(s_m.home_play_icon), LV_SYMBOL_PLAY) == 0;
        s_play_feedback_us = esp_timer_get_time();
        s_play_feedback_pending = true;
        lv_label_set_text(s_m.home_play_icon,
                          s_play_feedback_playing ? LV_SYMBOL_PAUSE
                                                  : LV_SYMBOL_PLAY);
    }
    player_controller_toggle();
}

static void home_next_cb(lv_event_t *e)
{
    (void)e;
    s_play_feedback_pending = false;
    player_controller_next();
}

static lv_obj_t *home_round_button(lv_obj_t *parent, const char *symbol,
                                   lv_event_cb_t cb, int32_t dia, int32_t x,
                                   int32_t y)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, dia, dia);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    ui_clickable_bind(btn, cb);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, symbol);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_obj_center(lbl);
    return lbl;
}

static void home_build(lv_obj_t *page)
{
    lv_obj_set_style_bg_color(page, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);

    s_home_bg_px = heap_caps_malloc((size_t)UI_SCREEN_W * UI_SCREEN_H * 2,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_home_bg_px != NULL) {
        cover_render_gradient(s_home_bg_px, 0x1A1626, 0x030305);
        memset(&s_home_bg_dsc, 0, sizeof(s_home_bg_dsc));
        s_home_bg_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_home_bg_dsc.header.w = UI_SCREEN_W;
        s_home_bg_dsc.header.h = UI_SCREEN_H;
        s_home_bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_home_bg_dsc.header.stride = UI_SCREEN_W * 2;
        s_home_bg_dsc.data_size = (uint32_t)UI_SCREEN_W * UI_SCREEN_H * 2;
        s_home_bg_dsc.data = (const uint8_t *)s_home_bg_px;
        s_home_bg = lv_image_create(page);
        lv_obj_set_size(s_home_bg, UI_SCREEN_W, UI_SCREEN_H);
        lv_obj_set_pos(s_home_bg, 0, 0);
        lv_image_set_src(s_home_bg, &s_home_bg_dsc);
        lv_obj_remove_flag(s_home_bg, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_move_background(s_home_bg);
    }
    home_default_gradient();

    lv_obj_t *cover = lv_obj_create(page);
    lv_obj_remove_flag(cover, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(cover, 240, 240);
    lv_obj_set_pos(cover, 110, 20);
    lv_obj_set_style_radius(cover, 28, 0);
    lv_obj_set_style_bg_color(cover, lv_color_hex(0x1A1A1A), 0);
    lv_obj_set_style_bg_opa(cover, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cover, 0, 0);
    lv_obj_set_style_clip_corner(cover, true, 0);

    s_m.home_cover_icon = lv_label_create(cover);
    lv_label_set_text(s_m.home_cover_icon, LV_SYMBOL_AUDIO);
    lv_obj_set_style_text_font(s_m.home_cover_icon, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_m.home_cover_icon,
                                lv_color_hex(UI_COLOR_TEXT_2), 0);
    lv_obj_center(s_m.home_cover_icon);

    s_m.home_cover_img = lv_image_create(cover);
    lv_obj_set_size(s_m.home_cover_img, 240, 240);
    lv_image_set_inner_align(s_m.home_cover_img, LV_IMAGE_ALIGN_CENTER);
    lv_obj_remove_flag(s_m.home_cover_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(s_m.home_cover_img);
    lv_obj_add_flag(s_m.home_cover_img, LV_OBJ_FLAG_HIDDEN);

    s_m.home_title = ui_label(page, "未在播放", ui_font_content_title(),
                              UI_COLOR_TEXT);
    lv_obj_set_pos(s_m.home_title, 20, 266);
    lv_obj_set_width(s_m.home_title, 420);
    lv_obj_set_style_text_align(s_m.home_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_m.home_title, LV_LABEL_LONG_SCROLL_CIRCULAR);

    s_m.home_artist = ui_label(page, "", ui_font_content(), UI_COLOR_TEXT_2);
    lv_obj_set_pos(s_m.home_artist, 20, 308);
    lv_obj_set_width(s_m.home_artist, 420);
    lv_obj_set_style_text_align(s_m.home_artist, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_m.home_artist, LV_LABEL_LONG_SCROLL_CIRCULAR);

    s_m.home_bar = lv_bar_create(page);
    lv_obj_set_size(s_m.home_bar, 360, 4);
    lv_obj_set_pos(s_m.home_bar, 50, 346);
    lv_bar_set_range(s_m.home_bar, 0, 1);
    lv_bar_set_value(s_m.home_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_m.home_bar, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_m.home_bar, LV_OPA_20, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_m.home_bar, lv_color_white(),
                              LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_m.home_bar, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_m.home_bar, 2, LV_PART_INDICATOR);

    s_m.home_time_cur = ui_label(page, "00:00", ui_font_caption(),
                                 UI_COLOR_TEXT_2);
    lv_obj_set_pos(s_m.home_time_cur, 50, 354);

    s_m.home_time_total = ui_label(page, "00:00", ui_font_caption(),
                                   UI_COLOR_TEXT_2);
    lv_obj_set_width(s_m.home_time_total, 100);
    lv_obj_set_style_text_align(s_m.home_time_total, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(s_m.home_time_total, 310, 354);

    s_m.home_play_icon = home_round_button(page, LV_SYMBOL_PLAY,
                                           home_play_cb, 68, 196, 382);
    s_m.home_play_btn = lv_obj_get_parent(s_m.home_play_icon);
    s_home_prev_btn = lv_obj_get_parent(
        home_round_button(page, LV_SYMBOL_PREV, home_prev_cb, 64, 106, 388));
    s_home_next_btn = lv_obj_get_parent(
        home_round_button(page, LV_SYMBOL_NEXT, home_next_cb, 64, 290, 388));
}

static void label_set_if_changed(lv_obj_t *label, const char *text,
                                 char *cache, size_t cache_len)
{
    if (label == NULL || text == NULL) return;
    if (strcmp(cache, text) == 0) return;
    snprintf(cache, cache_len, "%s", text);
    s_marquee_sets++;
    lv_label_set_text(label, text);
}

static void home_set_marquee(bool on)
{
    if (s_m.home_title != NULL) {
        lv_label_set_long_mode(s_m.home_title,
                               on ? LV_LABEL_LONG_SCROLL_CIRCULAR
                                  : LV_LABEL_LONG_CLIP);
    }
    if (s_m.home_artist != NULL) {
        lv_label_set_long_mode(s_m.home_artist,
                               on ? LV_LABEL_LONG_SCROLL_CIRCULAR
                                  : LV_LABEL_LONG_CLIP);
    }
}

static void home_show_idle(void)
{
    s_play_feedback_pending = false;
    if (s_m.home_title) {
        label_set_if_changed(s_m.home_title, "未在播放",
                             s_last_home_title, sizeof(s_last_home_title));
    }
    if (s_m.home_artist) {
        label_set_if_changed(s_m.home_artist, "",
                             s_last_home_artist, sizeof(s_last_home_artist));
    }
    if (s_m.home_time_cur && strcmp(s_last_home_cur, "00:00") != 0) {
        snprintf(s_last_home_cur, sizeof(s_last_home_cur), "%s", "00:00");
        lv_label_set_text(s_m.home_time_cur, "00:00");
    }
    if (s_m.home_time_total && strcmp(s_last_home_total, "00:00") != 0) {
        snprintf(s_last_home_total, sizeof(s_last_home_total), "%s", "00:00");
        lv_label_set_text(s_m.home_time_total, "00:00");
    }
    if (s_m.home_bar) {
        if (s_last_bar_max != 1) {
            s_last_bar_max = 1;
            lv_bar_set_range(s_m.home_bar, 0, 1);
        }
        if (s_last_bar_val != 0) {
            s_last_bar_val = 0;
            lv_bar_set_value(s_m.home_bar, 0, LV_ANIM_OFF);
        }
    }
    if (s_m.home_play_icon && s_last_play_icon != (const char *)LV_SYMBOL_PLAY) {
        s_last_play_icon = LV_SYMBOL_PLAY;
        lv_label_set_text(s_m.home_play_icon, LV_SYMBOL_PLAY);
    }
    if (s_m.home_play_btn && s_last_play_enabled != 0) {
        s_last_play_enabled = 0;
        lv_obj_set_style_opa(s_m.home_play_btn, LV_OPA_40, 0);
        lv_obj_add_state(s_m.home_play_btn, LV_STATE_DISABLED);
    }
    if (s_m.cover_song != UINT32_MAX) cover_set_display(NULL, UINT32_MAX);
}

static void home_tick(void)
{
    cover_apply_pending();
    if (!player_controller_is_ready()) {
        if (s_page_idx == MUSIC_PAGE_HOME) home_show_idle();
        return;
    }
    player_controller_status_t st;
    player_controller_get_status(&st);

    if (!st.has_song || !st.has_current) {
        if (s_page_idx == MUSIC_PAGE_HOME) home_show_idle();
        return;
    }

    /* 当前曲目变化即使不在首页也要刷新列表高亮/定位 */
    if (st.cur_global != s_last_cur_global) {
        s_last_cur_global = st.cur_global;
        update_current_display();
        if (s_song_v) ui_vlist_refresh(s_song_v);
        if (s_dir_v) ui_vlist_refresh(s_dir_v);
        if (s_locate_btn != NULL) {
            if (s_current_display < 0) lv_obj_add_flag(s_locate_btn, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_clear_flag(s_locate_btn, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_page_idx != MUSIC_PAGE_HOME) return;

    if (s_m.home_play_btn && s_last_play_enabled != 1) {
        s_last_play_enabled = 1;
        lv_obj_set_style_opa(s_m.home_play_btn, LV_OPA_COVER, 0);
        lv_obj_clear_state(s_m.home_play_btn, LV_STATE_DISABLED);
    }
    if (s_m.home_title) {
        label_set_if_changed(s_m.home_title,
                             st.title[0] ? st.title : st.song_name,
                             s_last_home_title, sizeof(s_last_home_title));
    }
    if (s_m.home_artist) {
        label_set_if_changed(s_m.home_artist, st.subtitle,
                             s_last_home_artist, sizeof(s_last_home_artist));
    }
    char a[16], b[16];
    fmt_time(st.position_s, a, sizeof(a));
    fmt_time(st.duration_s, b, sizeof(b));
    if (s_m.home_time_cur && strcmp(s_last_home_cur, a) != 0) {
        snprintf(s_last_home_cur, sizeof(s_last_home_cur), "%s", a);
        lv_label_set_text(s_m.home_time_cur, a);
    }
    if (s_m.home_time_total && strcmp(s_last_home_total, b) != 0) {
        snprintf(s_last_home_total, sizeof(s_last_home_total), "%s", b);
        lv_label_set_text(s_m.home_time_total, b);
    }
    if (s_m.home_bar) {
        int32_t bar_max = st.duration_s > 0 ? (int32_t)st.duration_s : 1;
        int32_t bar_val = (int32_t)st.position_s;
        if (s_last_bar_max != bar_max) {
            s_last_bar_max = bar_max;
            lv_bar_set_range(s_m.home_bar, 0, bar_max);
        }
        if (s_last_bar_val != bar_val) {
            s_last_bar_val = bar_val;
            lv_bar_set_value(s_m.home_bar, bar_val, LV_ANIM_OFF);
        }
    }
    bool update_play_icon = true;
    if (s_play_feedback_pending) {
        const bool playing = st.playing == MP3_STATE_PLAYING;
        if (playing == s_play_feedback_playing ||
            esp_timer_get_time() - s_play_feedback_us >= 1500000) {
            s_play_feedback_pending = false;
        } else {
            update_play_icon = false;
        }
    }
    if (s_m.home_play_icon && update_play_icon) {
        const char *sym = (st.playing == MP3_STATE_PLAYING) ? LV_SYMBOL_PAUSE
                                                            : LV_SYMBOL_PLAY;
        if (s_last_play_icon != sym) {
            s_last_play_icon = sym;
            lv_label_set_text(s_m.home_play_icon, sym);
        }
    }
}

/* ------------------------------------------------------------------ */
/* 文件夹 / 歌曲页                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t in_dir;
    uint8_t letter;
} song_sort_t;

static int song_sort_cmp(const void *a, const void *b)
{
    const song_sort_t *x = (const song_sort_t *)a;
    const song_sort_t *y = (const song_sort_t *)b;
    if (x->letter != y->letter) return (x->letter < y->letter) ? -1 : 1;
    const playlist_dir_entry_t *d = playlist_dir_at(s_selected_dir);
    if (d == NULL) return 0;
    const playlist_song_entry_t *sx = playlist_song_at(d->song_start + x->in_dir);
    const playlist_song_entry_t *sy = playlist_song_at(d->song_start + y->in_dir);
    const char *tx = (sx != NULL) ? playlist_get_string(sx->title_str) : "";
    const char *ty = (sy != NULL) ? playlist_get_string(sy->title_str) : "";
    return strcasecmp(tx, ty);
}

static void song_map_free(void)
{
    free(s_song_map);
    s_song_map = NULL;
    s_song_map_count = 0;
    s_song_map_dir = UINT32_MAX;
    for (int i = 0; i < 27; i++) s_group_start[i] = -1;
}

static void song_map_build(uint32_t dir_idx, uint32_t count)
{
    song_map_free();
    const playlist_dir_entry_t *d = playlist_dir_at(dir_idx);
    if (d == NULL || count == 0) return;
    song_sort_t *tmp = heap_caps_calloc(count, sizeof(*tmp),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_song_map = heap_caps_calloc(count, sizeof(*s_song_map),
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tmp == NULL || s_song_map == NULL) {
        free(tmp);
        song_map_free();
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        const playlist_song_entry_t *s = playlist_song_at(d->song_start + i);
        tmp[i].in_dir = i;
        uint8_t l = (s != NULL) ? s->index_letter : PLS_INDEX_OTHER;
        if (l >= 27) l = PLS_INDEX_OTHER;
        tmp[i].letter = l;
    }
    qsort(tmp, count, sizeof(*tmp), song_sort_cmp);
    for (uint32_t i = 0; i < count; i++) {
        s_song_map[i] = tmp[i].in_dir;
        if (s_group_start[tmp[i].letter] < 0) {
            s_group_start[tmp[i].letter] = (int16_t)i;
        }
    }
    free(tmp);
    s_song_map_count = count;
    s_song_map_dir = dir_idx;
}

static void dir_bind(lv_obj_t *row, uint32_t idx, void *ctx)
{
    (void)ctx;
    const playlist_dir_entry_t *d = playlist_dir_at(idx);
    if (d == NULL) {
        ui_vlist_set_text2(row, "--", "", NULL);
        return;
    }
    char sub[32];
    snprintf(sub, sizeof(sub), "%u 首", (unsigned)d->song_count);
    ui_vlist_set_text2(row, playlist_get_string(d->name_str), sub, NULL);

    player_controller_status_t st;
    player_controller_get_status(&st);
    ui_vlist_row_set_highlight(row, st.has_current && st.cur_dir == idx);
}

static void song_scroll_save(void)
{
    if (s_song_v == NULL || s_song_scroll == NULL ||
        s_selected_dir >= s_song_scroll_n) {
        return;
    }
    s_song_scroll[s_selected_dir] = ui_vlist_first_index(s_song_v);
}

static void dir_click(uint32_t idx, void *ctx)
{
    (void)ctx;
    song_scroll_save();
    s_selected_dir = idx;
    s_user_selected_dir = true;
    s_dir_click_pending = true;
    ui_gesture_pager_scroll_to(MUSIC_PAGE_SONGS, false);
}

static void song_bind(lv_obj_t *row, uint32_t idx, void *ctx)
{
    (void)ctx;
    const playlist_dir_entry_t *d = playlist_dir_at(s_selected_dir);
    if (d == NULL) {
        ui_vlist_set_text2(row, "--", "", NULL);
        return;
    }
    uint32_t in_dir = idx;
    if (s_song_map != NULL && idx < s_song_map_count) in_dir = s_song_map[idx];
    const playlist_song_entry_t *s = playlist_song_at(d->song_start + in_dir);
    if (s == NULL) {
        ui_vlist_set_text2(row, "--", "", NULL);
        return;
    }
    char title[192];
    const char *tag_title = playlist_get_string(s->title_str);
    if (tag_title != NULL && tag_title[0] != '\0') {
        snprintf(title, sizeof(title), "%s", tag_title);
    } else {
        strip_ext(playlist_get_string(s->name_str), title, sizeof(title));
    }
    const char *artist = playlist_get_string(s->artist_str);
    ui_vlist_set_text2(row, title,
                       (artist != NULL && artist[0] != '\0') ? artist : NULL,
                       NULL);

    player_controller_status_t st;
    player_controller_get_status(&st);
    ui_vlist_row_set_highlight(row, st.has_current &&
                                     st.cur_global == d->song_start + in_dir);
}

static void song_click(uint32_t idx, void *ctx)
{
    (void)ctx;
    const playlist_dir_entry_t *d = playlist_dir_at(s_selected_dir);
    if (d == NULL || !player_controller_is_ready()) return;
    uint32_t in_dir = idx;
    if (s_song_map != NULL && idx < s_song_map_count) in_dir = s_song_map[idx];
    player_controller_play_song(d->song_start + in_dir);
}

static void music_refresh_dirs(void)
{
    if (s_dir_v == NULL) return;
    uint32_t n = (s_m.state == M_READY) ? playlist_dir_count() : 0;
    if (n != s_dir_total) {
        s_dir_total = n;
        ui_vlist_set_count(s_dir_v, n);
    }
    if (s_dir_status != NULL) {
        if (s_m.state == M_SCANNING) {
            char buf[48];
            if (s_m.scan_phase == PLAYLIST_BUILD_PHASE_WRITE) {
                snprintf(buf, sizeof(buf), "正在保存曲库…");
            } else {
                snprintf(buf, sizeof(buf), "正在扫描曲库… %u 首",
                         (unsigned)s_m.scan_count);
            }
            lv_label_set_text(s_dir_status, buf);
            lv_obj_clear_flag(s_dir_status, LV_OBJ_FLAG_HIDDEN);
        } else if (n == 0) {
            lv_label_set_text(s_dir_status, "没有找到音乐文件夹");
            lv_obj_clear_flag(s_dir_status, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_dir_status, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void music_select_default_dir(void)
{
    if (s_selected_dir != UINT32_MAX) {
        const playlist_dir_entry_t *d = playlist_dir_at(s_selected_dir);
        if (d != NULL) return;
    }
    player_controller_status_t st;
    player_controller_get_status(&st);
    if (st.has_current) {
        s_selected_dir = st.cur_dir;
    } else if (!s_user_selected_dir) {
        s_selected_dir = UINT32_MAX;
    }
}

static void music_refresh_songs(void)
{
    if (s_song_v == NULL) return;
    music_select_default_dir();
    const uint32_t dcount = playlist_dir_count();
    if (dcount != s_song_scroll_n) {
        free(s_song_scroll);
        s_song_scroll = (dcount > 0)
                            ? heap_caps_calloc(dcount, sizeof(uint32_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                            : NULL;
        s_song_scroll_n = dcount;
    }
    const playlist_dir_entry_t *d = playlist_dir_at(s_selected_dir);
    uint32_t n = 0;
    bool reset = false;
    if (s_m.state == M_READY && d != NULL) {
        n = d->song_count;
        if (s_song_header != NULL) {
            ui_header_set_title(s_song_header,
                                playlist_get_string(d->name_str));
        }
        if (s_song_map_dir != s_selected_dir || s_song_map_count != n ||
            ui_vlist_count(s_song_v) != n) {
            song_map_build(s_selected_dir, n);
            reset = true;
        }
    } else {
        song_map_free();
        if (s_song_header != NULL) ui_header_set_title(s_song_header, "音乐");
        reset = (ui_vlist_count(s_song_v) != 0);
    }

    update_current_display();
    if (reset) {
        ui_vlist_set_count(s_song_v, n);
        /* 回到同一文件夹/切到另一个文件夹时恢复各自上次的位置 */
        if (s_song_scroll != NULL && s_selected_dir < s_song_scroll_n) {
            ui_vlist_scroll_to(s_song_v, s_song_scroll[s_selected_dir], false);
        }
    }

    if (s_ring_btn != NULL) {
        if (n == 0) lv_obj_add_flag(s_ring_btn, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(s_ring_btn, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_locate_btn != NULL) {
        if (s_current_display < 0) lv_obj_add_flag(s_locate_btn, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(s_locate_btn, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_song_status != NULL) {
        char scan_buf[48];
        const char *text = NULL;
        if (s_m.state == M_SCANNING) {
            if (s_m.scan_phase == PLAYLIST_BUILD_PHASE_WRITE) {
                snprintf(scan_buf, sizeof(scan_buf), "正在保存曲库…");
            } else {
                snprintf(scan_buf, sizeof(scan_buf), "正在扫描曲库… %u 首",
                         (unsigned)s_m.scan_count);
            }
            text = scan_buf;
        } else if (s_m.state == M_ERROR) text = s_m.err;
        else if (d == NULL) text = "请选择音乐文件夹";
        else if (n == 0) text = "该文件夹暂无歌曲";
        if (text != NULL) {
            lv_label_set_text(s_song_status, text);
            lv_obj_clear_flag(s_song_status, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_song_status, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static lv_obj_t *music_page_create(void)
{
    lv_obj_t *page = lv_obj_create(s_root);
    lv_obj_set_size(page, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_style_bg_color(page, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_radius(page, 0, 0);
    lv_obj_set_style_pad_all(page, 0, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    return page;
}

static lv_obj_t *list_page_create(lv_obj_t *page, const char *title,
                                  lv_obj_t **out_status, ui_vlist_t **out_v,
                                  ui_vlist_bind_cb_t bind,
                                  ui_vlist_click_cb_t click, bool compact)
{
    ui_header_create(page, title);

    lv_obj_t *host = lv_obj_create(page);
    lv_obj_set_size(host, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(host, 0, UI_HEADER_H);
    lv_obj_set_style_bg_opa(host, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(host, 0, 0);
    lv_obj_set_style_radius(host, 0, 0);
    lv_obj_set_style_pad_left(host, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(host, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_all(host, 0, 0);
    lv_obj_set_style_pad_left(host, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(host, UI_PAGE_PAD_X, 0);
    lv_obj_remove_flag(host, LV_OBJ_FLAG_SCROLLABLE);

    *out_status = ui_label(host, "", ui_font_caption(), UI_COLOR_TEXT_2);
    lv_obj_center(*out_status);
    lv_obj_add_flag(*out_status, LV_OBJ_FLAG_HIDDEN);

    int32_t list_w = UI_SCREEN_W - 2 * UI_PAGE_PAD_X - (compact ? 24 : 0);
    /* 歌曲列表用完整高度；“当前播放”胶囊/圆环悬浮在列表之上，不再压缩列表 */
    int32_t list_h = UI_SCREEN_H - UI_HEADER_H;
    *out_v = ui_vlist_create(host, list_w, list_h, ROW_H, 0, bind, click,
                             NULL);
    if (*out_v != NULL) {
        ui_vlist_set_text_font(*out_v, ui_font_content());
    }
    return page;
}

static void index_set_active(int letter)
{
    if (letter < 0 || letter >= 27 || letter == s_index_active) return;
    s_index_active = letter;
    for (int i = 0; i < 27; i++) {
        if (s_index_labels[i] == NULL) continue;
        lv_obj_set_style_text_color(
            s_index_labels[i],
            lv_color_hex(i == letter ? UI_COLOR_ACCENT : UI_COLOR_TEXT_2), 0);
    }
}

static void index_jump(int letter)
{
    if (letter < 0 || letter >= 27) return;
    index_set_active(letter);
    int16_t start = s_group_start[letter];
    if (start >= 0 && s_song_v != NULL) {
        ui_vlist_scroll_to(s_song_v, (uint32_t)start, false);
    }
}

static void index_event_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_index_dragging = false;
        if (s_ring_btn != NULL) lv_obj_clear_flag(s_ring_btn, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING) return;
    s_index_dragging = true;
    if (s_ring_btn != NULL) lv_obj_add_flag(s_ring_btn, LV_OBJ_FLAG_HIDDEN);
    lv_indev_t *indev = lv_indev_active();
    if (indev == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int32_t y = p.y - UI_HEADER_H;
    if (y < 0) y = 0;
    const int32_t h = UI_SCREEN_H - UI_HEADER_H;
    if (y >= h) y = h - 1;
    index_jump((int)(y * 27 / h));
}

static void index_build(lv_obj_t *page)
{
    s_index_bar = lv_obj_create(page);
    lv_obj_set_size(s_index_bar, INDEX_BAR_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(s_index_bar, UI_SCREEN_W - INDEX_BAR_W, UI_HEADER_H);
    lv_obj_set_style_bg_opa(s_index_bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_index_bar, 0, 0);
    lv_obj_set_style_radius(s_index_bar, 0, 0);
    lv_obj_set_style_pad_all(s_index_bar, 0, 0);
    lv_obj_remove_flag(s_index_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(s_index_bar, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_index_bar, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(s_index_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_index_bar, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(s_index_bar, index_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_index_bar, index_event_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_index_bar, index_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_index_bar, index_event_cb, LV_EVENT_PRESS_LOST, NULL);

    for (int i = 0; i < 27; i++) {
        lv_obj_t *l = lv_label_create(s_index_bar);
        char txt[2];
        txt[0] = (i < 26) ? (char)('A' + i) : '#';
        txt[1] = '\0';
        lv_label_set_text(l, txt);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(UI_COLOR_TEXT_2), 0);
        lv_obj_set_width(l, LV_PCT(100));
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        s_index_labels[i] = l;
    }
}

static float ring_angle(const lv_point_t *p)
{
    return (float)(atan2((double)(p->y - UI_SCREEN_H / 2),
                         (double)(p->x - UI_SCREEN_W / 2)) *
                   180.0 / M_PI);
}

static void update_current_display(void)
{
    s_current_display = -1;
    const playlist_dir_entry_t *d = playlist_dir_at(s_selected_dir);
    if (d == NULL || s_song_map == NULL) return;
    player_controller_status_t st;
    player_controller_get_status(&st);
    if (!st.has_current || st.cur_dir != s_selected_dir) return;
    for (uint32_t i = 0; i < s_song_map_count; i++) {
        if (d->song_start + s_song_map[i] == st.cur_global) {
            s_current_display = (int32_t)i;
            return;
        }
    }
}

static void ring_apply_delta(float delta)
{
    if (s_song_v == NULL) return;
    const uint32_t count = ui_vlist_count(s_song_v);
    const float rows_per_turn = (count > 60) ? (float)count / 3.0f : 20.0f;
    s_ring_accum += delta / 360.0f * rows_per_turn;
    if (fabsf(s_ring_accum) < 1.0f) return;
    const int32_t rows = (int32_t)s_ring_accum;
    s_ring_accum -= (float)rows;
    if (rows != 0) s_ring_moved = true;
    int32_t target = (int32_t)ui_vlist_first_index(s_song_v) + rows;
    if (target < 0) target = 0;
    if ((uint32_t)target >= count) target = (int32_t)count - 1;
    ui_vlist_scroll_to(s_song_v, (uint32_t)target, false);
}

static void ring_event_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        s_ring_dragging = true;
        s_ring_moved = false;
        s_ring_accum = 0;
        for (int i = 0; i < 12; i++) {
            if (s_ring_dots[i] != NULL) {
                lv_obj_clear_flag(s_ring_dots[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        lv_indev_t *indev = lv_indev_active();
        if (indev != NULL) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            s_ring_last_angle = ring_angle(&p);
        }
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_ring_dragging && !s_ring_moved) {
            ui_toast_show("按住画圈快速翻页");
        }
        s_ring_dragging = false;
        s_ring_moved = false;
        s_ring_accum = 0;
        for (int i = 0; i < 12; i++) {
            if (s_ring_dots[i] != NULL) {
                lv_obj_add_flag(s_ring_dots[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        return;
    }
    if (code != LV_EVENT_PRESSING || !s_ring_dragging || s_song_v == NULL) {
        return;
    }
    lv_indev_t *indev = lv_indev_active();
    if (indev == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    const float a = ring_angle(&p);
    float delta = a - s_ring_last_angle;
    if (delta > 180.0f) delta -= 360.0f;
    if (delta < -180.0f) delta += 360.0f;
    s_ring_last_angle = a;

    ring_apply_delta(delta);
}

static void locate_current(void)
{
    if (s_current_display < 0 || s_song_v == NULL) {
        ui_toast_show("当前没有正在播放的歌曲");
        return;
    }
    ui_vlist_scroll_to(s_song_v, (uint32_t)s_current_display, false);
    const playlist_dir_entry_t *d = playlist_dir_at(s_selected_dir);
    if (d != NULL && s_song_map != NULL &&
        (uint32_t)s_current_display < s_song_map_count) {
        const playlist_song_entry_t *song =
            playlist_song_at(d->song_start + s_song_map[s_current_display]);
        if (song != NULL) index_set_active(song->index_letter);
    }
}

static void locate_cb(lv_event_t *e)
{
    (void)e;
    locate_current();
}

static void build_song_overlays(lv_obj_t *page)
{
    s_ring_btn = lv_button_create(page);
    lv_obj_set_size(s_ring_btn, RING_SIZE, RING_SIZE);
    lv_obj_set_pos(s_ring_btn, UI_SCREEN_W - INDEX_BAR_W - RING_SIZE - 8,
                   UI_SCREEN_H - RING_SIZE - 16);
    lv_obj_set_style_radius(s_ring_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_ring_btn, lv_color_hex(UI_COLOR_SURFACE_2), 0);
    lv_obj_set_style_bg_opa(s_ring_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_ring_btn, 0, 0);
    lv_obj_set_style_border_width(s_ring_btn, 0, 0);
    lv_obj_add_flag(s_ring_btn, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_remove_flag(s_ring_btn, LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
    lv_obj_remove_flag(s_ring_btn, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_add_event_cb(s_ring_btn, ring_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_ring_btn, ring_event_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_ring_btn, ring_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_ring_btn, ring_event_cb, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_t *ic = lv_label_create(s_ring_btn);
    lv_label_set_text(ic, LV_SYMBOL_REFRESH);
    lv_obj_set_style_text_font(ic, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(ic, lv_color_white(), 0);
    lv_obj_center(ic);

    s_locate_btn = lv_button_create(page);
    lv_obj_set_size(s_locate_btn, LOCATE_W, LOCATE_H);
    lv_obj_set_pos(s_locate_btn, (UI_SCREEN_W - LOCATE_W) / 2,
                   UI_SCREEN_H - LOCATE_H - 16);
    lv_obj_set_style_radius(s_locate_btn, LOCATE_H / 2, 0);
    lv_obj_set_style_bg_color(s_locate_btn, lv_color_hex(UI_COLOR_SURFACE_2), 0);
    lv_obj_set_style_bg_opa(s_locate_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_locate_btn, 0, 0);
    ui_clickable_bind(s_locate_btn, locate_cb);
    lv_obj_t *lt = lv_label_create(s_locate_btn);
    lv_label_set_text(lt, "当前播放");
    lv_obj_set_style_text_font(lt, ui_font_caption(), 0);
    lv_obj_set_style_text_color(lt, lv_color_white(), 0);
    lv_obj_center(lt);

    for (int i = 0; i < 12; i++) {
        lv_obj_t *d = lv_obj_create(page);
        lv_obj_remove_flag(d, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(d, 10, 10);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(0x808080), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(d, 0, 0);
        const float a = (-90.0f + i * 30.0f) * (float)M_PI / 180.0f;
        lv_obj_set_pos(d, (int32_t)(230 + 130 * cosf(a)) - 5,
                       (int32_t)(230 + 130 * sinf(a)) - 5);
        lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN);
        s_ring_dots[i] = d;
    }
}

static void build_folder_page(void)
{
    list_page_create(s_page[MUSIC_PAGE_FOLDERS], "文件夹", &s_dir_status,
                     &s_dir_v, dir_bind, dir_click, false);
}

static void build_song_page(void)
{
    list_page_create(s_page[MUSIC_PAGE_SONGS], "音乐", &s_song_status,
                     &s_song_v, song_bind, song_click, true);
    s_song_header = lv_obj_get_child(s_page[MUSIC_PAGE_SONGS], 0);
    ui_header_set_title_font(s_song_header, ui_font_content_title());
    index_build(s_page[MUSIC_PAGE_SONGS]);
    build_song_overlays(s_page[MUSIC_PAGE_SONGS]);
}

/* ------------------------------------------------------------------ */
/* 播放设置                                                            */
/* ------------------------------------------------------------------ */

static void settings_volume_cb(lv_event_t *e)
{
    const int32_t v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    pod_audio_set_volume((uint8_t)v);
}

static void set_loop_row_cb(lv_event_t *e)
{
    player_loop_mode_t m = player_controller_get_loop_mode();
    m = (player_loop_mode_t)((m + 1) % 3);
    player_controller_set_loop_mode(m);
    ui_config_row_set_value((lv_obj_t *)lv_event_get_target(e), loop_name(m));
}

static void set_shuffle_row_cb(lv_event_t *e)
{
    const bool on = !player_controller_get_shuffle();
    player_controller_set_shuffle(on);
    ui_config_row_set_value((lv_obj_t *)lv_event_get_target(e),
                            on ? "开启" : "关闭");
}

static void music_rescan(void);

static void rescan_row_cb(lv_event_t *e)
{
    (void)e;
    music_rescan();
}

static const uint8_t k_dac_filters[] = { 0x02, 0x42, 0x82, 0xC2, 0x22 };
static const char *dac_filter_name(uint8_t f)
{
    switch (f) {
    case 0x42: return "快速滚降 线性相位";
    case 0x82: return "慢速滚降 最小相位";
    case 0xC2: return "慢速滚降 线性相位";
    case 0x22: return "无过采样 (NOS)";
    default:   return "快速滚降 最小相位";
    }
}

static void eq_row_refresh(void)
{
    if (s_eq_row == NULL) return;
    char name[64] = "";
    if (pod_audio_get_eq_name(name, sizeof(name)) && name[0] != '\0') {
        ui_config_row_set_value(s_eq_row, name);
    } else {
        ui_config_row_set_value(s_eq_row, "关闭");
    }
}

static struct {
    eq_preset_t preset;
    bool saved;
    lv_obj_t *bars[EQ_MAX_BANDS];
    lv_obj_t *band_sliders[EQ_MAX_BANDS];
    lv_obj_t *band_vals[EQ_MAX_BANDS];
    lv_obj_t *preamp_slider;
    lv_obj_t *preamp_val;
} s_eq_edit;

static const char *eq_band_label(int idx)
{
    static const char *const k_labels[EQ_MAX_BANDS] = {
        "31 Hz", "62 Hz", "125 Hz", "250 Hz", "500 Hz",
        "1 kHz", "2 kHz", "4 kHz", "8 kHz", "16 kHz"
    };
    return (idx >= 0 && idx < EQ_MAX_BANDS) ? k_labels[idx] : "";
}

static void eq_editor_sync_bar(int idx)
{
    if (idx < 0 || idx >= EQ_MAX_BANDS || s_eq_edit.bars[idx] == NULL) return;
    float db = s_eq_edit.preset.bands[idx].gain_db;
    int32_t h = (int32_t)lroundf(((db + 15.0f) / 30.0f) * 40.0f) + 4;
    if (h < 4) h = 4;
    if (h > 44) h = 44;
    lv_obj_set_height(s_eq_edit.bars[idx], h);
    lv_obj_set_style_bg_color(s_eq_edit.bars[idx],
                              fabsf(db) > 0.1f ? lv_color_hex(UI_COLOR_ACCENT)
                                               : lv_color_hex(0x444444),
                              0);
}

static void eq_format_db_short(char *buf, size_t len, int tenths)
{
    int whole = tenths / 10;
    int frac = abs(tenths % 10);
    if (tenths > 0) {
        snprintf(buf, len, "+%d.%d", whole, frac);
    } else if (tenths < 0 && whole == 0) {
        snprintf(buf, len, "-0.%d", frac);
    } else {
        snprintf(buf, len, "%d.%d", whole, frac);
    }
}

static void eq_editor_sync_all_ui(void)
{
    if (s_eq_edit.preamp_val != NULL) {
        int pct = (int)lroundf(s_eq_edit.preset.preamp * 100.0f);
        lv_label_set_text_fmt(s_eq_edit.preamp_val, "%d%%", pct);
    }
    if (s_eq_edit.preamp_slider != NULL) {
        int v = (int)lroundf(s_eq_edit.preset.preamp * 20.0f);
        lv_slider_set_value(s_eq_edit.preamp_slider, v, LV_ANIM_OFF);
    }
    for (int i = 0; i < EQ_MAX_BANDS; i++) {
        float db = s_eq_edit.preset.bands[i].gain_db;
        int v = (int)lroundf(db * 2.0f);
        if (s_eq_edit.band_vals[i] != NULL) {
            char txt[16];
            eq_format_db_short(txt, sizeof(txt), (int)lroundf(db * 10.0f));
            lv_label_set_text(s_eq_edit.band_vals[i], txt);
            lv_obj_set_style_text_color(s_eq_edit.band_vals[i],
                                        fabsf(db) > 0.1f ? lv_color_hex(UI_COLOR_ACCENT)
                                                         : lv_color_hex(UI_COLOR_TEXT_2),
                                        0);
        }
        if (s_eq_edit.band_sliders[i] != NULL) {
            lv_slider_set_value(s_eq_edit.band_sliders[i], v, LV_ANIM_OFF);
        }
        eq_editor_sync_bar(i);
    }
}

static void eq_preamp_slider_cb(lv_event_t *e)
{
    int32_t v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    s_eq_edit.preset.preamp = (float)v * 0.05f;
    if (s_eq_edit.preamp_val != NULL) {
        lv_label_set_text_fmt(s_eq_edit.preamp_val, "%d%%", (int)(v * 5));
    }
    pod_audio_preview_eq(&s_eq_edit.preset);
}

static void eq_band_slider_cb(lv_event_t *e)
{
    lv_obj_t *sl = (lv_obj_t *)lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(sl);
    if (idx < 0 || idx >= EQ_MAX_BANDS) return;
    int32_t v = lv_slider_get_value(sl);
    float db = (float)v * 0.5f;
    s_eq_edit.preset.bands[idx].gain_db = db;
    if (s_eq_edit.band_vals[idx] != NULL) {
        char txt[16];
        eq_format_db_short(txt, sizeof(txt), (int)(v * 5));
        lv_label_set_text(s_eq_edit.band_vals[idx], txt);
        lv_obj_set_style_text_color(s_eq_edit.band_vals[idx],
                                    v != 0 ? lv_color_hex(UI_COLOR_ACCENT)
                                           : lv_color_hex(UI_COLOR_TEXT_2),
                                    0);
    }
    eq_editor_sync_bar(idx);
    pod_audio_preview_eq(&s_eq_edit.preset);
}

static lv_obj_t *eq_vslider_create(lv_obj_t *parent, int32_t min, int32_t max,
                                   int32_t value, bool symmetrical,
                                   lv_event_cb_t cb)
{
    lv_obj_t *sl = lv_slider_create(parent);
    lv_obj_set_size(sl, 10, 166);
    lv_obj_set_style_radius(sl, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(sl, 5, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, lv_color_hex(0x282828), LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, lv_color_hex(UI_COLOR_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, lv_color_hex(UI_COLOR_TEXT), LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 6, LV_PART_KNOB);
    lv_obj_set_ext_click_area(sl, 14);
    lv_slider_set_range(sl, min, max);
    if (symmetrical) {
        lv_slider_set_mode(sl, LV_SLIDER_MODE_SYMMETRICAL);
    }
    lv_slider_set_value(sl, value, LV_ANIM_OFF);
    if (cb != NULL) {
        lv_obj_add_event_cb(sl, cb, LV_EVENT_VALUE_CHANGED, NULL);
    }
    return sl;
}

static void eq_save_slot_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    int slot = (int)(intptr_t)lv_obj_get_user_data(row);
    pod_audio_save_custom_eq(slot, &s_eq_edit.preset);
    s_eq_edit.saved = true;
    eq_row_refresh();
    ui_toast_show("EQ 已保存");
    ui_page_close();
    ui_page_close();
    ui_page_close();
}

static void eq_save_page_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);
    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_size(list, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_left(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(list, 4, 0);
    lv_obj_set_style_pad_row(list, UI_ROW_GAP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    ui_section_label(list, "选择保存位置");
    int count = pod_audio_custom_eq_count();
    for (int i = 0; i < count; i++) {
        char title[24];
        snprintf(title, sizeof(title), "自定义 %d", i + 1);
        bool has = pod_audio_get_custom_eq(i, NULL);
        lv_obj_t *r = ui_config_row(list, title, has ? "覆盖" : "空", eq_save_slot_cb);
        lv_obj_set_user_data(r, (void *)(intptr_t)i);
    }
}

static const ui_page_desc_t s_eq_save_page_desc = {
    .id = "eq_save",
    .title = "保存 EQ",
    .build = eq_save_page_build,
};

static void eq_reset_btn_cb(lv_event_t *e)
{
    (void)e;
    eq_init_flat_preset(&s_eq_edit.preset);
    eq_editor_sync_all_ui();
    pod_audio_preview_eq(&s_eq_edit.preset);
    ui_toast_show("已重置为平坦");
}

static void eq_save_btn_cb(lv_event_t *e)
{
    (void)e;
    ui_page_open(&s_eq_save_page_desc, NULL);
}

static void eq_editor_page_build(ui_page_t *page, void *arg)
{
    (void)arg;
    memset(&s_eq_edit, 0, sizeof(s_eq_edit));
    pod_audio_get_eq_preset(&s_eq_edit.preset);
    pod_audio_preview_eq(&s_eq_edit.preset);

    lv_obj_t *parent = ui_page_content(page);
    const int32_t content_w = UI_SCREEN_W - 2 * UI_PAGE_PAD_X;
    const int32_t body_h = UI_SCREEN_H - UI_HEADER_H;

    /* 顶部 10 段频响预览条 */
    lv_obj_t *viz = lv_obj_create(parent);
    lv_obj_set_size(viz, content_w, 60);
    lv_obj_set_pos(viz, UI_PAGE_PAD_X, 4);
    lv_obj_set_style_bg_color(viz, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(viz, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(viz, 0, 0);
    lv_obj_set_style_radius(viz, 20, 0);
    lv_obj_set_style_pad_all(viz, 8, 0);
    lv_obj_remove_flag(viz, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < EQ_MAX_BANDS; i++) {
        lv_obj_t *bar = lv_obj_create(viz);
        lv_obj_set_size(bar, 24, 22);
        lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, 12 + i * 39, 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(bar, 0, 0);
        lv_obj_set_style_radius(bar, 6, 0);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        s_eq_edit.bars[i] = bar;
    }

    /* 中部横向滚动垂直滑杆组 */
    const int32_t list_y = 68;
    const int32_t bar_h = 72;
    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_size(list, UI_SCREEN_W, body_h - list_y - bar_h);
    lv_obj_set_pos(list, 0, list_y);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_left(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(list, 4, 0);
    lv_obj_set_style_pad_bottom(list, 8, 0);
    lv_obj_set_style_pad_column(list, 10, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(list, lv_color_hex(0x333333), LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(list, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_height(list, 4, LV_PART_SCROLLBAR);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_ROW);

    const int32_t col_w = 76;
    const int32_t col_h = body_h - list_y - bar_h - 14;

    /* Preamp 列 */
    {
        lv_obj_t *col = lv_obj_create(list);
        lv_obj_set_size(col, col_w, col_h);
        lv_obj_add_style(col, ui_style_card(), 0);
        lv_obj_set_style_radius(col, 18, 0);
        lv_obj_set_style_pad_top(col, 8, 0);
        lv_obj_set_style_pad_bottom(col, 8, 0);
        lv_obj_set_style_pad_left(col, 0, 0);
        lv_obj_set_style_pad_right(col, 0, 0);
        lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

        s_eq_edit.preamp_val = lv_label_create(col);
        lv_obj_set_style_text_font(s_eq_edit.preamp_val, ui_font_caption(), 0);
        lv_obj_set_style_text_color(s_eq_edit.preamp_val, lv_color_hex(UI_COLOR_ACCENT), 0);
        lv_obj_align(s_eq_edit.preamp_val, LV_ALIGN_TOP_MID, 0, 0);

        s_eq_edit.preamp_slider = eq_vslider_create(col, 0, 20,
                                                    (int32_t)lroundf(s_eq_edit.preset.preamp * 20.0f),
                                                    false, eq_preamp_slider_cb);
        lv_obj_align(s_eq_edit.preamp_slider, LV_ALIGN_CENTER, 0, 0);

        lv_obj_t *lbl = lv_label_create(col);
        lv_label_set_text(lbl, "增益");
        lv_obj_set_style_text_font(lbl, ui_font_caption(), 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT_2), 0);
        lv_obj_align(lbl, LV_ALIGN_BOTTOM_MID, 0, 0);
    }

    /* 10 段垂直滑杆列 */
    for (int i = 0; i < EQ_MAX_BANDS; i++) {
        lv_obj_t *col = lv_obj_create(list);
        lv_obj_set_size(col, col_w, col_h);
        lv_obj_add_style(col, ui_style_card(), 0);
        lv_obj_set_style_radius(col, 18, 0);
        lv_obj_set_style_pad_top(col, 8, 0);
        lv_obj_set_style_pad_bottom(col, 8, 0);
        lv_obj_set_style_pad_left(col, 0, 0);
        lv_obj_set_style_pad_right(col, 0, 0);
        lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

        s_eq_edit.band_vals[i] = lv_label_create(col);
        lv_obj_set_style_text_font(s_eq_edit.band_vals[i], ui_font_caption(), 0);
        lv_obj_set_style_text_color(s_eq_edit.band_vals[i], lv_color_hex(UI_COLOR_TEXT_2), 0);
        lv_obj_align(s_eq_edit.band_vals[i], LV_ALIGN_TOP_MID, 0, 0);

        s_eq_edit.band_sliders[i] = eq_vslider_create(col, -30, 30,
                                                      (int32_t)lroundf(s_eq_edit.preset.bands[i].gain_db * 2.0f),
                                                      true, eq_band_slider_cb);
        lv_obj_set_user_data(s_eq_edit.band_sliders[i], (void *)(intptr_t)i);
        lv_obj_align(s_eq_edit.band_sliders[i], LV_ALIGN_CENTER, 0, 0);

        lv_obj_t *lbl = lv_label_create(col);
        lv_label_set_text(lbl, eq_band_label(i));
        lv_obj_set_style_text_font(lbl, ui_font_caption(), 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT_2), 0);
        lv_obj_align(lbl, LV_ALIGN_BOTTOM_MID, 0, 0);
    }

    eq_editor_sync_all_ui();

    /* 底部操作栏：重置 + 保存 */
    lv_obj_t *bot = lv_obj_create(parent);
    lv_obj_set_size(bot, UI_SCREEN_W, bar_h);
    lv_obj_set_pos(bot, 0, body_h - bar_h);
    lv_obj_set_style_bg_opa(bot, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bot, 0, 0);
    lv_obj_set_style_pad_all(bot, 0, 0);
    lv_obj_remove_flag(bot, LV_OBJ_FLAG_SCROLLABLE);

    const int32_t btn_w = (content_w - 12) / 2;
    lv_obj_t *reset_btn = ui_button(bot, "重置", btn_w, 56, eq_reset_btn_cb);
    lv_obj_set_pos(reset_btn, UI_PAGE_PAD_X, 8);
    lv_obj_set_style_bg_color(reset_btn, lv_color_hex(UI_COLOR_SURFACE_2), 0);

    lv_obj_t *save_btn = ui_button(bot, "保存", btn_w, 56, eq_save_btn_cb);
    lv_obj_set_pos(save_btn, UI_PAGE_PAD_X + btn_w + 12, 8);
}

static void eq_editor_on_destroy(void *arg)
{
    (void)arg;
    if (!s_eq_edit.saved) {
        pod_audio_restore_saved_eq();
    }
    memset(&s_eq_edit, 0, sizeof(s_eq_edit));
}

static const ui_page_desc_t s_eq_editor_page_desc = {
    .id = "eq_editor",
    .title = "自定义调音",
    .build = eq_editor_page_build,
    .on_destroy = eq_editor_on_destroy,
};

static void eq_open_editor_cb(lv_event_t *e)
{
    (void)e;
    ui_page_open(&s_eq_editor_page_desc, NULL);
}

static void eq_custom_item_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    int slot = (int)(intptr_t)lv_obj_get_user_data(row);
    if (pod_audio_get_custom_eq(slot, NULL)) {
        pod_audio_apply_custom_eq(slot);
        eq_row_refresh();
        ui_toast_show("EQ 已应用");
        ui_page_close();
    } else {
        ui_page_open(&s_eq_editor_page_desc, NULL);
    }
}

static void eq_builtin_item_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(row);
    pod_audio_apply_builtin_eq(idx);
    eq_row_refresh();
    ui_toast_show("EQ 已应用");
    ui_page_close();
}

static void eq_item_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const char *name = (const char *)lv_obj_get_user_data(row);
    int rc = pod_audio_apply_eq(name);
    if (rc == 0) {
        eq_row_refresh();
        ui_toast_show((name && name[0]) ? "EQ 已应用" : "已关闭 EQ");
        ui_page_close();
    } else {
        ui_toast_show("EQ 文件无效或超 10 段");
    }
}

static void eq_page_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);
    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_size(list, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_left(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(list, 4, 0);
    lv_obj_set_style_pad_bottom(list, 16, 0);
    lv_obj_set_style_pad_row(list, UI_ROW_GAP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    ui_menu_row(list, LV_SYMBOL_EDIT, 0x3B82F6, 0x06D4E0, "自定义调音",
                eq_open_editor_cb);

    char cur[64] = "";
    bool has_cur = pod_audio_get_eq_name(cur, sizeof(cur));

    lv_obj_t *off_row = ui_config_row(list, "关闭", has_cur ? "" : "当前", eq_item_cb);
    lv_obj_set_user_data(off_row, NULL);

    ui_section_label(list, "我的预设");
    int c_count = pod_audio_custom_eq_count();
    for (int i = 0; i < c_count; i++) {
        char title[24];
        snprintf(title, sizeof(title), "自定义 %d", i + 1);
        bool has = pod_audio_get_custom_eq(i, NULL);
        bool active = has_cur && strcmp(cur, title) == 0;
        const char *val = active ? "当前" : (has ? "已保存" : "空");
        lv_obj_t *r = ui_config_row(list, title, val, eq_custom_item_cb);
        lv_obj_set_user_data(r, (void *)(intptr_t)i);
    }

    ui_section_label(list, "内置预设");
    int b_count = pod_audio_builtin_eq_count();
    for (int i = 0; i < b_count; i++) {
        const char *bname = pod_audio_builtin_eq_name(i);
        bool active = has_cur && strcmp(cur, bname) == 0;
        lv_obj_t *r = ui_config_row(list, bname, active ? "当前" : "", eq_builtin_item_cb);
        lv_obj_set_user_data(r, (void *)(intptr_t)i);
    }

    static char s_eq_names[24][64];
    int count = pod_audio_scan_eq(s_eq_names, 24);
    if (count > 0) {
        ui_section_label(list, "SD 卡预设");
        for (int i = 0; i < count; i++) {
            bool active = has_cur && strcmp(cur, s_eq_names[i]) == 0;
            lv_obj_t *r = ui_config_row(list, s_eq_names[i], active ? "当前" : "", eq_item_cb);
            lv_obj_set_user_data(r, s_eq_names[i]);
        }
    }
}

static const ui_page_desc_t s_eq_page_desc = {
    .id = "eq",
    .title = "均衡器 (EQ)",
    .build = eq_page_build,
};

static void eq_row_cb(lv_event_t *e)
{
    (void)e;
    ui_page_open(&s_eq_page_desc, NULL);
}

static void vol_unlock_cb(lv_event_t *e)
{
    (void)e;
    bool on = !pod_audio_get_volume_unlock();
    pod_audio_set_volume_unlock(on);
    if (s_vol_unlock_sw != NULL) ui_toggle_row_set(s_vol_unlock_sw, on);
    if (s_vol_unlock_row != NULL) {
        ui_config_row_set_value(s_vol_unlock_row, on ? "最大 100%" : "默认 90%");
    }
}

static void gapless_row_cb(lv_event_t *e)
{
    (void)e;
    bool on = !pod_audio_get_skip_silence();
    pod_audio_set_skip_silence(on);
    if (s_gapless_sw != NULL) ui_toggle_row_set(s_gapless_sw, on);
    if (s_gapless_row != NULL) {
        ui_config_row_set_value(s_gapless_row, on ? "跳过首尾静音" : "关闭");
    }
}

static void rg_row_cb(lv_event_t *e)
{
    (void)e;
    bool on = !pod_audio_get_replay_gain_enabled();
    pod_audio_set_replay_gain_enabled(on);
    if (s_rg_sw != NULL) ui_toggle_row_set(s_rg_sw, on);
    if (s_rg_row != NULL) {
        ui_config_row_set_value(s_rg_row, on ? "自动均衡响度" : "关闭");
    }
}

static void dac_flt_row_cb(lv_event_t *e)
{
    (void)e;
    uint8_t cur = pod_audio_get_dac_filter();
    uint8_t next = k_dac_filters[0];
    for (size_t i = 0; i < sizeof(k_dac_filters); i++) {
        if (k_dac_filters[i] == cur) {
            next = k_dac_filters[(i + 1) % sizeof(k_dac_filters)];
            break;
        }
    }
    if (pod_audio_set_dac_filter(next) == ESP_OK) {
        if (s_dac_flt_row != NULL) {
            ui_config_row_set_value(s_dac_flt_row, dac_filter_name(next));
        }
    } else {
        ui_toast_show("滤波器切换忙，请稍后");
    }
}

static void set_tick_cb(lv_timer_t *t)
{
    (void)t;
    if (t != NULL && s_page_idx != MUSIC_PAGE_SETTINGS) return;
    if (s_loop_row != NULL && player_controller_is_ready()) {
        ui_config_row_set_value(s_loop_row,
                                loop_name(player_controller_get_loop_mode()));
    }
    if (s_shuffle_row != NULL && player_controller_is_ready()) {
        ui_config_row_set_value(s_shuffle_row,
                                player_controller_get_shuffle() ? "开启" : "关闭");
    }
    if (s_vol_slider != NULL &&
        !lv_obj_has_state(s_vol_slider, LV_STATE_PRESSED)) {
        int vol = pod_audio_volume();
        if (s_last_vol_slider != vol) {
            s_last_vol_slider = vol;
            lv_slider_set_value(s_vol_slider, vol, LV_ANIM_OFF);
        }
    }
}

static void build_settings_page(void)
{
    lv_obj_t *page = s_page[MUSIC_PAGE_SETTINGS];
    ui_header_create(page, "播放设置");

    lv_obj_t *list = lv_obj_create(page);
    lv_obj_set_size(list, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(list, 0, UI_HEADER_H);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_left(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(list, 4, 0);
    lv_obj_set_style_pad_row(list, UI_ROW_GAP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(list, lv_color_hex(0x333333), LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(list, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(list, 4, LV_PART_SCROLLBAR);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    s_loop_row = ui_config_row(list, "循环模式",
                               player_controller_is_ready()
                                   ? loop_name(player_controller_get_loop_mode())
                                   : "列表循环",
                               set_loop_row_cb);
    s_shuffle_row = ui_config_row(list, "随机播放",
                                  player_controller_is_ready() &&
                                          player_controller_get_shuffle()
                                      ? "开启"
                                      : "关闭",
                                  set_shuffle_row_cb);
    bool gap_on = pod_audio_get_skip_silence();
    s_gapless_row = ui_toggle_row(list, "无缝播放",
                                  gap_on ? "跳过首尾静音" : "关闭",
                                  gap_on, gapless_row_cb, &s_gapless_sw);

    ui_section_label(list, "音量");
    s_vol_slider = ui_slider(list, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                             POD_AUDIO_VOLUME_MIN, POD_AUDIO_VOLUME_MAX,
                             pod_audio_volume(), settings_volume_cb);

    bool vol_unlock = pod_audio_get_volume_unlock();
    s_vol_unlock_row = ui_toggle_row(list, "解除音量限制",
                                     vol_unlock ? "最大 100%" : "默认 90%",
                                     vol_unlock, vol_unlock_cb, &s_vol_unlock_sw);

    ui_section_label(list, "音质与音效");
    bool rg_on = pod_audio_get_replay_gain_enabled();
    s_rg_row = ui_toggle_row(list, "回放增益",
                             rg_on ? "自动均衡响度" : "关闭",
                             rg_on, rg_row_cb, &s_rg_sw);
    s_dac_flt_row = ui_config_row(list, "DAC 滤波器",
                                  dac_filter_name(pod_audio_get_dac_filter()),
                                  dac_flt_row_cb);
    s_eq_row = ui_config_row(list, "均衡器 (EQ)", "关闭", eq_row_cb);
    eq_row_refresh();

    ui_menu_row(list, LV_SYMBOL_REFRESH, 0xF59E0B, 0xEF4444, "重新扫描曲库",
                rescan_row_cb);

    if (s_set_tick != NULL) lv_timer_delete(s_set_tick);
    s_set_tick = lv_timer_create(set_tick_cb, 1000, NULL);
    set_tick_cb(NULL);
}

static void music_rescan(void)
{
    if (s_m.task_running || s_m.state == M_SCANNING) {
        ui_toast_show("正在扫描，请稍候");
        return;
    }
    if (player_controller_is_ready()) player_controller_deinit();
    playlist_deinit();
    playlist_store_invalidate();
    s_m.state = M_IDLE;
    s_m.song_count = 0;
    s_selected_dir = UINT32_MAX;
    s_user_selected_dir = false;
    s_dir_click_pending = false;
    free(s_song_scroll);
    s_song_scroll = NULL;
    s_song_scroll_n = 0;
    s_dir_total = UINT32_MAX;
    music_refresh_dirs();
    music_refresh_songs();
    music_boot_start();
    ui_toast_show("正在重新扫描曲库…");
}

/* ------------------------------------------------------------------ */
/* 页面切换 / 根容器                                                   */
/* ------------------------------------------------------------------ */

static void music_page_ensure(uint32_t page)
{
    if (page >= 4 || s_page_built[page]) return;
    switch (page) {
    case MUSIC_PAGE_FOLDERS:
        build_folder_page();
        break;
    case MUSIC_PAGE_SONGS:
        build_song_page();
        break;
    case MUSIC_PAGE_SETTINGS:
        build_settings_page();
        break;
    default:
        return;
    }
    s_page_built[page] = true;
    /* 页面是懒加载的，创建时 pager 的递归冒泡绑定已经完成，必须给新子树补绑。 */
    ui_gesture_bubble_events(s_page[page]);
    if (page == MUSIC_PAGE_SONGS) {
        if (s_index_bar != NULL) {
            lv_obj_remove_flag(s_index_bar, LV_OBJ_FLAG_EVENT_BUBBLE);
        }
        if (s_ring_btn != NULL) {
            lv_obj_remove_flag(s_ring_btn, LV_OBJ_FLAG_EVENT_BUBBLE);
        }
    } else if (page == MUSIC_PAGE_SETTINGS && s_vol_slider != NULL) {
        lv_obj_remove_flag(s_vol_slider, LV_OBJ_FLAG_EVENT_BUBBLE);
    }
}

static void page_changed(uint32_t page, void *ctx)
{
    (void)ctx;
    music_page_ensure(page);
    const uint32_t prev = s_page_idx;
    if (prev == MUSIC_PAGE_HOME && page != MUSIC_PAGE_HOME) {
        home_set_marquee(false);
    }
    if (prev == MUSIC_PAGE_SONGS && page != MUSIC_PAGE_SONGS) {
        song_scroll_save();
    }
    s_page_idx = page;
    if (page == MUSIC_PAGE_HOME) home_set_marquee(true);
    ui_vlist_set_marquee(s_dir_v, page == MUSIC_PAGE_FOLDERS);
    ui_vlist_set_marquee(s_song_v, page == MUSIC_PAGE_SONGS);
    if (page == MUSIC_PAGE_FOLDERS) {
        music_refresh_dirs();
    } else if (page == MUSIC_PAGE_SONGS) {
        player_controller_status_t st;
        player_controller_get_status(&st);
        /* 只有“从首页右滑”才切到当前播放文件夹；从文件夹页进入时
           保留用户刚选中的文件夹（记住最后一次选择）。 */
        if (prev == MUSIC_PAGE_HOME && !s_dir_click_pending && st.has_current) {
            s_selected_dir = st.cur_dir;
        }
        if (prev == MUSIC_PAGE_HOME && !st.has_current && !s_dir_click_pending) {
            /* 无播放时首页右滑必须先到文件夹页；从文件夹页右滑不受此限，
               否则扫描期（无当前曲目）会被永远弹回文件夹页。 */
            ui_gesture_pager_scroll_to(MUSIC_PAGE_FOLDERS, false);
            return;
        }
        s_dir_click_pending = false;
        music_refresh_songs();
    } else if (page == MUSIC_PAGE_HOME) {
        home_tick();
    } else if (page == MUSIC_PAGE_SETTINGS) {
        set_tick_cb(NULL);
    }
}

static bool edge_back(void *ctx)
{
    (void)ctx;
    if (s_page_idx == MUSIC_PAGE_HOME) return false;
    music_root_go_home();
    return true;
}

static void music_tick_cb(lv_timer_t *t)
{
    (void)t;
    home_tick();
    if (s_page_idx == MUSIC_PAGE_SONGS && !s_index_dragging &&
        s_song_v != NULL) {
        uint32_t first = ui_vlist_first_index(s_song_v);
        int active = -1;
        for (int i = 0; i < 27; i++) {
            if (s_group_start[i] >= 0 && (uint32_t)s_group_start[i] <= first) {
                active = i;
            }
        }
        if (active < 0) {
            for (int i = 0; i < 27; i++) {
                if (s_group_start[i] >= 0) {
                    active = i;
                    break;
                }
            }
        }
        if (active < 0) active = 0;
        index_set_active(active);
    }
    if (s_m.state != s_last_state || s_m.song_count != s_last_song_count ||
        s_m.scan_count != s_last_scan_count ||
        s_m.scan_phase != s_last_scan_phase) {
        s_last_state = s_m.state;
        s_last_song_count = s_m.song_count;
        s_last_scan_count = s_m.scan_count;
        s_last_scan_phase = s_m.scan_phase;
        music_refresh_dirs();
        music_select_default_dir();
        music_refresh_songs();
    }
}

#if MUSIC_COVER_SELFTEST
static bool cover_test_wait(uint32_t song, bool prefetch, const char *stage)
{
    for (unsigned n = 0; n < 1500; n++) {
        bool ready = false;
        bool image = false;
        lvgl_port_lock(0);
        xSemaphoreTake(s_cover_lock, portMAX_DELAY);
        const player_track_ref_t *track = &s_cover_request.window.tracks[0];
        uint32_t expected = song == UINT32_MAX ? track->global : song;
        cover_frame_t *frame = cover_cache_find(track->path, s_cover_request.epoch);
        ready = frame != NULL && track->global == expected && s_m.cover_song == expected &&
                s_cover_active == frame && !s_cover_pending;
        if (ready) {
            image = frame->image.data != NULL;
            ready = s_m.cover_valid == image &&
                    lv_obj_has_flag(s_m.home_cover_img, LV_OBJ_FLAG_HIDDEN) != image;
            if (image) ready = ready && s_m.cover_dsc.data == frame->image.data;
        }
        if (ready && prefetch) {
            for (unsigned i = 1; i < PLAYER_TRACK_WINDOW_SIZE; i++) {
                if (cover_cache_find(s_cover_request.window.tracks[i].path,
                                     s_cover_request.epoch) == NULL) ready = false;
            }
        }
        xSemaphoreGive(s_cover_lock);
        lvgl_port_unlock();
        if (ready) {
            ESP_LOGI("cover_test", "PASS %s song=%u image=%d internal=%u dma=%u psram=%u",
                     stage, (unsigned)expected, image,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGE("cover_test", "FAIL %s song=%u", stage, (unsigned)song);
    return false;
}

static uint32_t cover_test_neighbor(unsigned index)
{
    xSemaphoreTake(s_cover_lock, portMAX_DELAY);
    uint32_t song = s_cover_request.window.tracks[index].global;
    xSemaphoreGive(s_cover_lock);
    return song;
}

static void cover_selftest_task(void *arg)
{
    (void)arg;
    for (unsigned i = 0; i < 600 && s_m.state != M_READY; i++) vTaskDelay(pdMS_TO_TICKS(100));
    if (s_m.state != M_READY) {
        ESP_LOGE("cover_test", "library not ready");
        vTaskDelete(NULL);
        return;
    }
    bool ok = cover_test_wait(UINT32_MAX, true, "boot");
    player_controller_status_t saved;
    player_controller_get_status(&saved);
    bool saved_shuffle = player_controller_get_shuffle();
    uint32_t saved_auto_off = pod_power_get_auto_off_s();
    pod_power_set_auto_off_s(0);
    player_controller_set_loop_mode(PLAYER_LOOP_ALL);
    player_controller_set_shuffle(false);
    ok &= cover_test_wait(saved.cur_global, true, "initial");

    const char *formats[] = { "mp3", "flac", "ogg" };
    for (unsigned f = 0; f < 3; f++) {
        uint32_t song = UINT32_MAX;
        for (uint32_t i = 0; i < playlist_song_count(); i++) {
            const char *name = playlist_get_string(playlist_song_at(i)->name_str);
            const char *ext = strrchr(name, '.');
            if (ext != NULL && strcasecmp(ext + 1, formats[f]) == 0) { song = i; break; }
        }
        if (song == UINT32_MAX) {
            ESP_LOGW("cover_test", "no %s fixture on card", formats[f]);
            continue;
        }
        cover_tracks_changed(NULL);
        player_controller_play_song(song);
        ok &= cover_test_wait(song, true, formats[f]);
        uint32_t next = cover_test_neighbor(1);
        player_controller_next();
        ok &= cover_test_wait(next, true, "warm next");
        uint32_t prev = cover_test_neighbor(2);
        player_controller_prev();
        ok &= cover_test_wait(prev, true, "warm previous");
    }

    lvgl_port_lock(0);
    ui_gesture_pager_scroll_to(MUSIC_PAGE_SONGS, false);
    lvgl_port_unlock();
    uint32_t next = cover_test_neighbor(1);
    player_controller_next();
    ok &= cover_test_wait(next, true, "hidden home");
    lvgl_port_lock(0);
    const uint8_t *prepared = s_m.cover_dsc.data;
    music_root_go_home();
    lv_refr_now(NULL);
    ok &= s_m.cover_dsc.data == prepared;
    ESP_LOGI("cover_test", "%s return home reused prepared image", ok ? "PASS" : "FAIL");
    next = cover_test_neighbor(1);
    lv_obj_send_event(s_home_next_btn, LV_EVENT_CLICKED, NULL);
    lvgl_port_unlock();
    ok &= cover_test_wait(next, true, "home next button");

    uint32_t last = 0;
    for (uint32_t i = 0; i < 4; i++) {
        last = (saved.cur_global + i) % playlist_song_count();
        player_controller_play_song(last);
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    ok &= cover_test_wait(last, true, "rapid changes");

    player_track_window_t missing = {0};
    for (unsigned i = 0; i < PLAYER_TRACK_WINDOW_SIZE; i++) {
        missing.tracks[i].global = last;
        snprintf(missing.tracks[i].path, sizeof(missing.tracks[i].path),
                 "/sdcard/__cover_test_missing__/none.mp3");
    }
    cover_tracks_changed(&missing);
    ok &= cover_test_wait(last, true, "missing cover");
    lvgl_port_lock(0);
    ok &= !s_m.cover_valid;
    lvgl_port_unlock();
    cover_tracks_changed(NULL);
    player_controller_set_track_callback(cover_tracks_changed);
    ok &= cover_test_wait(last, true, "cache invalidation");

    player_controller_set_shuffle(true);
    vTaskDelay(pdMS_TO_TICKS(200));
    ok &= cover_test_wait(last, true, "shuffle prefetch");
    next = cover_test_neighbor(1);
    player_controller_next();
    ok &= cover_test_wait(next, true, "shuffle next");

    player_controller_set_loop_mode(saved.loop_mode);
    player_controller_set_shuffle(saved_shuffle);
    player_controller_play_song(saved.cur_global);
    ok &= cover_test_wait(saved.cur_global, true, "restore");
    player_controller_seek(saved.position_s);
    if (saved.playing != MP3_STATE_PLAYING) player_controller_pause();
    pod_power_set_auto_off_s(saved_auto_off);
    ok &= heap_caps_check_integrity_all(true);
    ESP_LOGI("cover_test", "RESULT %s", ok ? "PASS" : "FAIL");
    vTaskDelete(NULL);
}
#endif

#if MUSIC_UI_SELFTEST
static void music_selftest_task(void *arg)
{
    (void)arg;
    for (int i = 0; i < 120 && s_m.state != M_READY; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (s_m.state != M_READY) {
        ESP_LOGE("music_selftest", "not ready");
        vTaskDelete(NULL);
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(500));
    if (!lvgl_port_lock(0)) {
        ESP_LOGE("music_selftest", "lvgl lock failed");
        vTaskDelete(NULL);
        return;
    }

    s_selected_dir = 0;
    s_user_selected_dir = true;
    s_dir_click_pending = true;
    ui_gesture_pager_scroll_to(MUSIC_PAGE_SONGS, false);
    music_refresh_songs();

    lv_obj_t *hl = lv_obj_get_child(s_song_header, 0);
    ESP_LOGI("music_selftest",
             "header_long=%d scroll_ok=%d header_font_content=%d folder='%s'",
             (int)lv_label_get_long_mode(hl),
             (int)(lv_label_get_long_mode(hl) == LV_LABEL_LONG_SCROLL_CIRCULAR),
             (int)(lv_obj_get_style_text_font(hl, 0) == ui_font_content_title()),
             playlist_get_string(playlist_dir_at(0)->name_str));
    ESP_LOGI("music_selftest", "buttons prev=%dx%d next=%dx%d play=%dx%d "
             "play_disabled=%d ring=%dx%d locate=%dx%d index_labels=%d dots=%d",
             (int)lv_obj_get_width(s_home_prev_btn),
             (int)lv_obj_get_height(s_home_prev_btn),
             (int)lv_obj_get_width(s_home_next_btn),
             (int)lv_obj_get_height(s_home_next_btn),
             (int)lv_obj_get_width(s_m.home_play_btn),
             (int)lv_obj_get_height(s_m.home_play_btn),
             (int)lv_obj_has_state(s_m.home_play_btn, LV_STATE_DISABLED),
             (int)lv_obj_get_width(s_ring_btn),
             (int)lv_obj_get_height(s_ring_btn),
             (int)lv_obj_get_width(s_locate_btn),
             (int)lv_obj_get_height(s_locate_btn),
             (int)27, (int)12);

    int letter = 18;
    int16_t gs = -1;
    const uint32_t song_total = ui_vlist_count(s_song_v);
    for (int i = 0; i < 27; i++) {
        if (s_group_start[i] > 10 &&
            (uint32_t)s_group_start[i] + 10 < song_total) {
            letter = i;
            gs = s_group_start[i];
            break;
        }
    }
    index_jump(letter);
    ESP_LOGI("music_selftest",
             "index letter=%c group=%d first_after=%u total=%u",
             letter < 26 ? (char)('A' + letter) : '#', (int)gs,
             (unsigned)ui_vlist_first_index(s_song_v), (unsigned)song_total);

    ui_vlist_scroll_to(s_song_v, 0, false);
    s_ring_accum = 0;
    const uint32_t before_ring = ui_vlist_first_index(s_song_v);
    ring_apply_delta(120.0f);
    ESP_LOGI("music_selftest", "ring before=%u after=%u count=%u",
             (unsigned)before_ring, (unsigned)ui_vlist_first_index(s_song_v),
             (unsigned)ui_vlist_count(s_song_v));

    const playlist_dir_entry_t *d0 = playlist_dir_at(0);
    if (d0 != NULL && s_song_map != NULL && s_song_map_count > 5) {
        const uint32_t global = d0->song_start + s_song_map[5];
        player_controller_play_song(global);
        lvgl_port_unlock();
        vTaskDelay(pdMS_TO_TICKS(900));
        if (lvgl_port_lock(0)) {
            update_current_display();
            const int32_t cur = s_current_display;
            locate_current();
            ESP_LOGI("music_selftest", "locate cur_display=%d first=%u",
                     (int)cur, (unsigned)ui_vlist_first_index(s_song_v));
        }
    }

    char mcache[16] = "";
    uint32_t sets0 = s_marquee_sets;
    label_set_if_changed(s_m.home_title, "SELFTEST", mcache, sizeof(mcache));
    label_set_if_changed(s_m.home_title, "SELFTEST", mcache, sizeof(mcache));
    ESP_LOGI("music_selftest", "marquee sets_delta=%u",
             (unsigned)(s_marquee_sets - sets0));

    lv_obj_t *row0 = ui_vlist_row(s_song_v, 0);
    if (row0 != NULL) {
        ui_vlist_set_text2(row0, "NoArtist", NULL, NULL);
        lv_obj_t *col = lv_obj_get_child(row0, 0);
        lv_obj_t *sub = (col != NULL) ? lv_obj_get_child(col, 1) : NULL;
        ESP_LOGI("music_selftest", "no_artist_sub_hidden=%d",
                 (int)(sub != NULL && lv_obj_has_flag(sub, LV_OBJ_FLAG_HIDDEN)));
    }
    uint32_t tagless = 0;
    for (uint32_t i = 0; i < playlist_song_count(); i++) {
        const playlist_song_entry_t *ps = playlist_song_at(i);
        if (ps->artist_str == 0 ||
            playlist_get_string(ps->artist_str)[0] == '\0') {
            if (tagless == 0) {
                ESP_LOGI("music_selftest", "tagless sample title='%s'",
                         playlist_get_string(ps->title_str));
            }
            tagless++;
        }
    }
    ESP_LOGI("music_selftest", "tagless_count=%u", (unsigned)tagless);
    ui_status_bar_flash_volume(10);

    if (s_dir_v != NULL && ui_vlist_count(s_dir_v) > 1) {
        ui_gesture_pager_scroll_to(MUSIC_PAGE_FOLDERS, false);
        lv_obj_t *fr0 = ui_vlist_row(s_dir_v, 0);
        lv_obj_t *fr1 = ui_vlist_row(s_dir_v, 1);
        ESP_LOGI("music_selftest", "folder_rows='%s' | '%s' count=%u",
                 lv_label_get_text(lv_obj_get_child(lv_obj_get_child(fr0, 0), 0)),
                 lv_label_get_text(lv_obj_get_child(lv_obj_get_child(fr1, 0), 0)),
                 (unsigned)ui_vlist_count(s_dir_v));
        lv_obj_t *frow = ui_vlist_row(s_dir_v, 1);
        if (frow != NULL) {
            lv_obj_send_event(frow, LV_EVENT_CLICKED, NULL);
            lv_obj_t *sh = lv_obj_get_child(s_song_header, 0);
            ESP_LOGI("music_selftest",
                     "folder_click selected=%u page=%u header='%s'",
                     (unsigned)s_selected_dir, (unsigned)s_page_idx,
                     lv_label_get_text(sh));
        }
    }
    if (s_song_v != NULL && ui_vlist_count(s_song_v) > 1) {
        lv_obj_t *r0 = ui_vlist_row(s_song_v, 0);
        lv_obj_t *r1 = ui_vlist_row(s_song_v, 1);
        if (r0 != NULL) {
            lv_obj_add_state(r0, LV_STATE_PRESSED);
            ui_vlist_scroll_by(s_song_v, 40);
            ESP_LOGI("music_selftest", "hover_cleared=%d col_clickable=%d",
                     (int)!lv_obj_has_state(r0, LV_STATE_PRESSED),
                     (int)lv_obj_has_flag(lv_obj_get_child(r1, 0),
                                          LV_OBJ_FLAG_CLICKABLE));
            const char *t_before = lv_label_get_text(
                lv_obj_get_child(lv_obj_get_child(r1, 0), 0));
            char before[128];
            snprintf(before, sizeof(before), "%s", t_before ? t_before : "");
            ui_vlist_scroll_to(s_song_v, 1, false);
            const char *t_after = lv_label_get_text(
                lv_obj_get_child(lv_obj_get_child(r1, 0), 0));
            ESP_LOGI("music_selftest",
                     "stable_rebind same=%d first=%u long_mode=%d title='%s'",
                     (int)(t_after != NULL && strcmp(before, t_after) == 0),
                     (unsigned)ui_vlist_first_index(s_song_v),
                     (int)lv_label_get_long_mode(
                         lv_obj_get_child(lv_obj_get_child(r1, 0), 0)),
                     t_after ? t_after : "");
            ui_vlist_scroll_to(s_song_v, 0, false);
        }
        ui_vlist_scroll_to(s_song_v, 5, false);
        const uint32_t scroll_before = ui_vlist_first_index(s_song_v);
        ui_gesture_pager_scroll_to(MUSIC_PAGE_HOME, false);
        s_dir_click_pending = true;
        ui_gesture_pager_scroll_to(MUSIC_PAGE_SONGS, false);
        const char *pt = lv_label_get_text(
            lv_obj_get_child(lv_obj_get_child(ui_vlist_row(s_song_v, 0), 0), 0));
        ESP_LOGI("music_selftest",
                 "scroll_persist before=%u after=%u dir=%u row0='%s'",
                 (unsigned)scroll_before, (unsigned)ui_vlist_first_index(s_song_v),
                 (unsigned)s_selected_dir, pt ? pt : "");
        ui_vlist_scroll_to(s_song_v, 0, false);
        r1 = ui_vlist_row_for_index(s_song_v, 1);
        if (r1 != NULL) {
            const playlist_dir_entry_t *d1 = playlist_dir_at(s_selected_dir);
            uint32_t exp = (d1 != NULL && s_song_map != NULL)
                               ? d1->song_start + s_song_map[1]
                               : 0;
            lv_obj_send_event(r1, LV_EVENT_CLICKED, NULL);
            lvgl_port_unlock();
            vTaskDelay(pdMS_TO_TICKS(700));
            if (lvgl_port_lock(0)) {
                player_controller_status_t pst;
                player_controller_get_status(&pst);
                ESP_LOGI("music_selftest",
                         "song_click expected=%u cur=%u playing=%d title='%s'",
                         (unsigned)exp, (unsigned)pst.cur_global,
                         (int)pst.playing, pst.title);
            }
        }
    }

    player_controller_deinit();
    lvgl_port_unlock();
    vTaskDelay(pdMS_TO_TICKS(300));
    if (lvgl_port_lock(0)) {
        home_tick();
        ESP_LOGI("music_selftest", "idle title='%s' play_disabled=%d",
                 lv_label_get_text(s_m.home_title),
                 (int)lv_obj_has_state(s_m.home_play_btn, LV_STATE_DISABLED));
    }

    lvgl_port_unlock();
    vTaskDelete(NULL);
}
#endif

lv_obj_t *music_root_create(lv_obj_t *parent)
{
    if (s_cover_request_storage == NULL) {
        s_cover_request_storage = heap_caps_calloc(1, sizeof(*s_cover_request_storage),
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_cover_cache_storage = heap_caps_calloc(1, sizeof(*s_cover_cache_storage),
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        assert(s_cover_request_storage != NULL && s_cover_cache_storage != NULL);
    }
    lv_obj_t *root = lv_obj_create(parent);
    s_root = root;
    lv_obj_set_size(root, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_style_pad_left(root, 0, 0);
    lv_obj_set_style_pad_right(root, 0, 0);
    lv_obj_set_style_pad_column(root, 0, 0);
    lv_obj_set_scrollbar_mode(root, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    for (int i = 0; i < 4; i++) {
        s_page[i] = music_page_create();
    }
    home_build(s_page[MUSIC_PAGE_HOME]);
    s_page_built[MUSIC_PAGE_HOME] = true;

#if MUSIC_UI_SELFTEST
    music_page_ensure(MUSIC_PAGE_FOLDERS);
    music_page_ensure(MUSIC_PAGE_SONGS);
    music_page_ensure(MUSIC_PAGE_SETTINGS);
#endif

    for (int i = 0; i < 4; i++) {
        if (s_page[i] != NULL) {
            lv_obj_set_style_margin_all(s_page[i], 0, 0);
        }
    }

    s_m.cover_song = UINT32_MAX;
    cover_task_ensure();

    ui_gesture_attach_pager(root, UI_SCREEN_W, 4);
    ui_gesture_pager_set_instant(true);
    ui_gesture_pager_set_drawer_page(MUSIC_PAGE_HOME);
    ui_gesture_pager_set_page_cb(page_changed, NULL);
    ui_gesture_attach_edge_back(root, edge_back, NULL);
    lv_obj_update_layout(root);
    ui_gesture_pager_scroll_to(MUSIC_PAGE_HOME, false);
    ESP_LOGI(TAG, "pager initial: root_x=%d scroll_x=%d p0=%d home=%d w=%d "
                  "pad_l=%d pad_col=%d",
             (int)lv_obj_get_x(root), (int)lv_obj_get_scroll_x(root),
             (int)lv_obj_get_x(s_page[0]),
             (int)lv_obj_get_x(s_page[MUSIC_PAGE_HOME]),
             (int)lv_obj_get_width(s_page[MUSIC_PAGE_HOME]),
             (int)lv_obj_get_style_pad_left(root, 0),
             (int)lv_obj_get_style_pad_column(root, 0));

    s_m.tick = lv_timer_create(music_tick_cb, 500, NULL);
#if MUSIC_COVER_SELFTEST
    xTaskCreatePinnedToCore(cover_selftest_task, "cover_test", 8192, NULL, 2, NULL, 1);
#endif
#if MUSIC_UI_SELFTEST
    xTaskCreatePinnedToCore(music_selftest_task, "music_test", 8192, NULL, 3,
                            NULL, 1);
#endif
    home_tick();
    music_refresh_dirs();
    music_refresh_songs();

    ESP_LOGI(TAG, "music root created (home page index %d)", MUSIC_PAGE_HOME);
    return root;
}

void music_root_go_home(void)
{
    if (s_root == NULL) return;
    ui_gesture_pager_scroll_to(MUSIC_PAGE_HOME, false);
}

void music_library_start(void)
{
    music_boot_start();
}
