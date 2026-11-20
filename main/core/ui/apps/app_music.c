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
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_status_bar.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_vlist.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"

#include "esp_heap_caps.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "music";

/* 临时运行时自测开关：验证索引/圆环/定位/对象属性；证据采集后置 0 */
#define MUSIC_UI_SELFTEST 0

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

static SemaphoreHandle_t s_cover_sem;
static SemaphoreHandle_t s_cover_lock;
static char s_cover_req[512];
static uint32_t s_cover_req_song;
static bool s_cover_pending;
static lv_image_dsc_t s_cover_pending_dsc;
static uint32_t s_cover_pending_song;
static bool s_cover_task_started;

static lv_obj_t *s_root;
static lv_obj_t *s_page[4];
static lv_obj_t *s_home_bg;
static lv_image_dsc_t s_home_bg_dsc;
static uint16_t *s_home_bg_px;
static lv_obj_t *s_home_page;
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
static lv_timer_t *s_set_tick;

static music_state_t s_last_state = M_IDLE;
static uint32_t s_last_song_count = UINT32_MAX;
static uint32_t s_last_cur_global = UINT32_MAX;
static char s_last_home_title[256];
static char s_last_home_artist[256];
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
    (void)phase;
    (void)ctx;
    s_m.scan_count = song_count;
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
        if (playlist_init() == ESP_OK && player_controller_init() == ESP_OK) {
            ESP_LOGI(TAG, "playlist cache reused (no SD rescan)");
            goto ready;
        }
        ESP_LOGW(TAG, "cache valid but open failed, rebuilding");
    }

    ESP_LOGI(TAG, "playlist cache invalid, scanning SD...");
    playlist_store_invalidate();
    playlist_build_stats_t stats;
    if (playlist_build_from_sd(&stats, scan_progress, NULL) != ESP_OK) {
        music_fail("扫描音乐失败");
        goto done;
    }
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
    s_m.task_running = false;
    vTaskDelete(NULL);
}

static void music_boot_start(void)
{
    if (s_m.task_running || s_m.state == M_SCANNING) {
        return;
    }
    s_m.task_running = true;
    if (xTaskCreatePinnedToCore(music_boot_task, "music_boot", 16384, NULL, 5,
                                NULL, 1) != pdPASS) {
        s_m.task_running = false;
        music_fail("无法创建扫描任务");
    }
}

/* ------------------------------------------------------------------ */
/* 封面                                                                */
/* ------------------------------------------------------------------ */

static void cover_resize_square(lv_image_dsc_t *img, int target)
{
    if (img == NULL || img->data == NULL || target <= 0) return;
    const int w = img->header.w;
    const int h = img->header.h;
    if (w == target && h == target) return;

    uint16_t *dst = heap_caps_malloc((size_t)target * target * 2,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (dst == NULL) return;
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
}

static void cover_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_cover_sem, portMAX_DELAY);
        char path[512];
        uint32_t song = 0;
        xSemaphoreTake(s_cover_lock, portMAX_DELAY);
        snprintf(path, sizeof(path), "%s", s_cover_req);
        song = s_cover_req_song;
        xSemaphoreGive(s_cover_lock);

        uint8_t *jpeg = NULL;
        uint32_t len = 0;
        lv_image_dsc_t img;
        memset(&img, 0, sizeof(img));
        if (cover_art_find(path, &jpeg, &len) == ESP_OK) {
            if (cover_jpeg_decode(jpeg, len, &img) != ESP_OK) {
                memset(&img, 0, sizeof(img));
            } else {
                cover_resize_square(&img, 240);
            }
            cover_art_free(jpeg);
        }

        xSemaphoreTake(s_cover_lock, portMAX_DELAY);
        if (s_cover_pending) {
            cover_jpeg_free(&s_cover_pending_dsc);
        }
        s_cover_pending_dsc = img;
        s_cover_pending_song = song;
        s_cover_pending = true;
        xSemaphoreGive(s_cover_lock);
    }
}

static void cover_task_ensure(void)
{
    if (s_cover_task_started) return;
    if (s_cover_sem == NULL) {
        s_cover_sem = xSemaphoreCreateBinary();
        s_cover_lock = xSemaphoreCreateMutex();
    }
    if (s_cover_sem == NULL || s_cover_lock == NULL) return;
    if (task_create_psram_stack(cover_task, "cover_load", 12 * 1024, NULL, 1,
                                NULL, 1) != pdPASS) {
        ESP_LOGW(TAG, "cover task create failed");
        return;
    }
    s_cover_task_started = true;
}

static void cover_request(const char *path, uint32_t song)
{
    if (!s_cover_task_started || path == NULL || path[0] == '\0') return;
    xSemaphoreTake(s_cover_lock, portMAX_DELAY);
    snprintf(s_cover_req, sizeof(s_cover_req), "%s", path);
    s_cover_req_song = song;
    xSemaphoreGive(s_cover_lock);
    xSemaphoreGive(s_cover_sem);
}

static void home_set_gradient(uint32_t top, uint32_t bottom)
{
    if (s_home_page == NULL) return;
    if (s_home_bg_px == NULL) {
        lv_obj_set_style_bg_color(s_home_page, lv_color_hex(top), 0);
        lv_obj_set_style_bg_grad_color(s_home_page, lv_color_hex(bottom), 0);
        lv_obj_set_style_bg_grad_dir(s_home_page, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_opa(s_home_page, LV_OPA_COVER, 0);
        return;
    }
    const int tr = (top >> 16) & 0xFF, tg = (top >> 8) & 0xFF, tb = top & 0xFF;
    const int br = (bottom >> 16) & 0xFF, bg = (bottom >> 8) & 0xFF, bb = bottom & 0xFF;
    static const int8_t bayer[4][4] = {
        { 0, 8, 2, 10 }, { 12, 4, 14, 6 },
        { 3, 11, 1, 9 }, { 15, 7, 13, 5 },
    };
    for (int y = 0; y < UI_SCREEN_H; y++) {
        const int r = tr + (br - tr) * y / (UI_SCREEN_H - 1);
        const int g = tg + (bg - tg) * y / (UI_SCREEN_H - 1);
        const int b = tb + (bb - tb) * y / (UI_SCREEN_H - 1);
        for (int x = 0; x < UI_SCREEN_W; x++) {
            const int d = bayer[y & 3][x & 3] - 8;
            int rr = r + d, gg = g + d, bb2 = b + d;
            if (rr < 0) rr = 0;
            if (rr > 255) rr = 255;
            if (gg < 0) gg = 0;
            if (gg > 255) gg = 255;
            if (bb2 < 0) bb2 = 0;
            if (bb2 > 255) bb2 = 255;
            s_home_bg_px[y * UI_SCREEN_W + x] =
                (uint16_t)(((rr >> 3) << 11) | ((gg >> 2) << 5) | (bb2 >> 3));
        }
    }
    if (s_home_bg != NULL) lv_obj_invalidate(s_home_bg);
}

static void home_default_gradient(void)
{
    home_set_gradient(0x1A1626, 0x030305);
}

static void home_apply_cover_gradient(const lv_image_dsc_t *img)
{
    if (img == NULL || img->data == NULL ||
        img->header.cf != LV_COLOR_FORMAT_RGB565) {
        home_default_gradient();
        return;
    }
    const uint16_t *p = (const uint16_t *)img->data;
    const int w = img->header.w;
    const int h = img->header.h;
    if (w <= 0 || h <= 0) {
        home_default_gradient();
        return;
    }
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
    if (n == 0) {
        home_default_gradient();
        return;
    }
    r = (r / n) * 255 / 31;
    g = (g / n) * 255 / 63;
    b = (b / n) * 255 / 31;
    const uint32_t top = ((uint32_t)(r * 55 / 100 + 14) << 16) |
                         ((uint32_t)(g * 55 / 100 + 14) << 8) |
                         (uint32_t)(b * 55 / 100 + 22);
    home_set_gradient(top, 0x05060A);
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

static void cover_apply_pending(uint32_t song)
{
    if (s_cover_lock == NULL) return;
    lv_image_dsc_t img;
    uint32_t psong = 0;
    xSemaphoreTake(s_cover_lock, portMAX_DELAY);
    if (!s_cover_pending) {
        xSemaphoreGive(s_cover_lock);
        return;
    }
    img = s_cover_pending_dsc;
    psong = s_cover_pending_song;
    memset(&s_cover_pending_dsc, 0, sizeof(s_cover_pending_dsc));
    s_cover_pending = false;
    xSemaphoreGive(s_cover_lock);

    if (psong != song || s_m.home_cover_img == NULL) {
        cover_jpeg_free(&img);
        return;
    }
    if (s_m.cover_valid) {
        cover_jpeg_free(&s_m.cover_dsc);
    }
    s_m.cover_dsc = img;
    s_m.cover_valid = (img.data != NULL);
    if (s_m.cover_valid) {
        home_apply_cover_gradient(&s_m.cover_dsc);
        lv_image_set_src(s_m.home_cover_img, &s_m.cover_dsc);
        lv_obj_clear_flag(s_m.home_cover_img, LV_OBJ_FLAG_HIDDEN);
        if (s_m.home_cover_icon != NULL) {
            lv_obj_add_flag(s_m.home_cover_icon, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        home_clear_cover();
    }
}

/* ------------------------------------------------------------------ */
/* 首页                                                                */
/* ------------------------------------------------------------------ */

static void home_prev_cb(lv_event_t *e)
{
    (void)e;
    player_controller_prev();
}

static void home_play_cb(lv_event_t *e)
{
    (void)e;
    player_controller_toggle();
}

static void home_next_cb(lv_event_t *e)
{
    (void)e;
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
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, symbol);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_obj_center(lbl);
    return lbl;
}

static void home_build(lv_obj_t *page)
{
    s_home_page = page;
    lv_obj_set_style_bg_color(page, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);

    s_home_bg_px = heap_caps_malloc((size_t)UI_SCREEN_W * UI_SCREEN_H * 2,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_home_bg_px != NULL) {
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
    if (s_m.home_title) {
        label_set_if_changed(s_m.home_title, "未在播放",
                             s_last_home_title, sizeof(s_last_home_title));
    }
    if (s_m.home_artist) {
        label_set_if_changed(s_m.home_artist, "",
                             s_last_home_artist, sizeof(s_last_home_artist));
    }
    if (s_m.home_time_cur) lv_label_set_text(s_m.home_time_cur, "00:00");
    if (s_m.home_time_total) lv_label_set_text(s_m.home_time_total, "00:00");
    if (s_m.home_bar) {
        lv_bar_set_range(s_m.home_bar, 0, 1);
        lv_bar_set_value(s_m.home_bar, 0, LV_ANIM_OFF);
    }
    if (s_m.home_play_icon) lv_label_set_text(s_m.home_play_icon, LV_SYMBOL_PLAY);
    if (s_m.home_play_btn) {
        lv_obj_set_style_opa(s_m.home_play_btn, LV_OPA_40, 0);
        lv_obj_add_state(s_m.home_play_btn, LV_STATE_DISABLED);
    }
    if (s_m.cover_song != UINT32_MAX) {
        s_m.cover_song = UINT32_MAX;
        if (s_m.cover_valid) {
            cover_jpeg_free(&s_m.cover_dsc);
            s_m.cover_valid = false;
        }
        home_clear_cover();
    }
}

static void home_tick(void)
{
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

    if (s_m.home_play_btn) {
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
    if (s_m.home_time_cur) lv_label_set_text(s_m.home_time_cur, a);
    if (s_m.home_time_total) lv_label_set_text(s_m.home_time_total, b);
    if (s_m.home_bar) {
        lv_bar_set_range(s_m.home_bar, 0,
                         st.duration_s > 0 ? (int32_t)st.duration_s : 1);
        lv_bar_set_value(s_m.home_bar, (int32_t)st.position_s, LV_ANIM_OFF);
    }
    if (s_m.home_play_icon) {
        lv_label_set_text(s_m.home_play_icon,
                          st.playing == MP3_STATE_PLAYING ? LV_SYMBOL_PAUSE
                                                          : LV_SYMBOL_PLAY);
    }
    if (st.cur_global != s_m.cover_song) {
        s_m.cover_song = st.cur_global;
        cover_request(player_controller_get_current_path(), st.cur_global);
    }
    cover_apply_pending(st.cur_global);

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
    song_sort_t *tmp = calloc(count, sizeof(*tmp));
    s_song_map = calloc(count, sizeof(*s_song_map));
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
            lv_label_set_text(s_dir_status, "正在扫描曲库…");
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
        s_song_scroll = (dcount > 0) ? calloc(dcount, sizeof(uint32_t)) : NULL;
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
        const char *text = NULL;
        if (s_m.state == M_SCANNING) text = "正在扫描曲库…";
        else if (s_m.state == M_ERROR) text = s_m.err;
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

static lv_obj_t *list_page_create(lv_obj_t *parent, const char *title,
                                  lv_obj_t **out_status, ui_vlist_t **out_v,
                                  ui_vlist_bind_cb_t bind,
                                  ui_vlist_click_cb_t click, bool compact)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_set_size(page, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_style_bg_color(page, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_radius(page, 0, 0);
    lv_obj_set_style_pad_all(page, 0, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);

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
        if (s_ring_dragging && fabsf(s_ring_accum) < 0.5f) {
            ui_toast_show("按住画圈快速翻页");
        }
        s_ring_dragging = false;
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
    lv_obj_add_event_cb(s_locate_btn, locate_cb, LV_EVENT_CLICKED, NULL);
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
    s_page[MUSIC_PAGE_FOLDERS] =
        list_page_create(s_root, "文件夹", &s_dir_status, &s_dir_v,
                         dir_bind, dir_click, false);
}

static void build_song_page(void)
{
    s_page[MUSIC_PAGE_SONGS] =
        list_page_create(s_root, "音乐", &s_song_status, &s_song_v,
                         song_bind, song_click, true);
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

static void set_tick_cb(lv_timer_t *t)
{
    (void)t;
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
        lv_slider_set_value(s_vol_slider, pod_audio_volume(), LV_ANIM_OFF);
    }
}

static void build_settings_page(void)
{
    lv_obj_t *page = lv_obj_create(s_root);
    s_page[MUSIC_PAGE_SETTINGS] = page;
    lv_obj_set_size(page, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_style_bg_color(page, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_radius(page, 0, 0);
    lv_obj_set_style_pad_all(page, 0, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);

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

    ui_section_label(list, "音量");
    s_vol_slider = ui_slider(list, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                             POD_AUDIO_VOLUME_MIN, POD_AUDIO_VOLUME_MAX,
                             pod_audio_volume(), settings_volume_cb);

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

static void page_changed(uint32_t page, void *ctx)
{
    (void)ctx;
    const uint32_t prev = s_page_idx;
    if (prev == MUSIC_PAGE_HOME && page != MUSIC_PAGE_HOME) {
        home_set_marquee(false);
    }
    if (prev == MUSIC_PAGE_SONGS && page != MUSIC_PAGE_SONGS) {
        song_scroll_save();
    }
    s_page_idx = page;
    if (page == MUSIC_PAGE_HOME) home_set_marquee(true);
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
        if (!st.has_current && !s_dir_click_pending) {
            /* 无播放时首页右滑必须先到文件夹页；只有刚点击文件夹
               进入歌曲页时才允许无播放展示该文件夹。 */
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
        int active = 0;
        for (int i = 0; i < 27; i++) {
            if (s_group_start[i] >= 0 && (uint32_t)s_group_start[i] <= first) {
                active = i;
            }
        }
        index_set_active(active);
    }
    if (s_m.state != s_last_state || s_m.song_count != s_last_song_count) {
        s_last_state = s_m.state;
        s_last_song_count = s_m.song_count;
        music_refresh_dirs();
        music_select_default_dir();
        music_refresh_songs();
    }
}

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

    build_folder_page();
    build_song_page();

    lv_obj_t *home = lv_obj_create(root);
    s_page[MUSIC_PAGE_HOME] = home;
    lv_obj_set_size(home, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_style_border_width(home, 0, 0);
    lv_obj_set_style_radius(home, 0, 0);
    lv_obj_set_style_pad_all(home, 0, 0);
    lv_obj_remove_flag(home, LV_OBJ_FLAG_SCROLLABLE);
    home_build(home);

    build_settings_page();

    for (int i = 0; i < 4; i++) {
        if (s_page[i] != NULL) {
            lv_obj_set_style_margin_all(s_page[i], 0, 0);
        }
    }

    music_boot_start();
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
