/**
 * @file app_music.c
 * @brief 音乐：单页主界面（封面/控制 + 下滑菜单）+ 音乐列表 + 播放设置
 */
#include "core/ui/apps/app_music.h"

#include <stdio.h>
#include <string.h>

#include "core/api/pod.h"
#include "core/hardware/sd_card.h"
#include "core/player/player_controller.h"
#include "core/storage/playlist.h"
#include "core/storage/playlist_builder.h"
#include "core/storage/playlist_store.h"
#include "core/image/cover_jpeg.h"
#include "core/music/cover_art.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_status_bar.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_vlist.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "app_music";

#define ROW_H UI_LIST_PITCH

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

    lv_obj_t *status;
    lv_obj_t *np_title;
    lv_obj_t *np_sub;
    lv_obj_t *np_time;
    lv_obj_t *np_bar;
    lv_obj_t *np_play;
    lv_obj_t *cover_img;
    lv_obj_t *cover_icon;
    lv_image_dsc_t cover_dsc;
    bool cover_valid;
    uint32_t cover_song;

    lv_timer_t *tick;
} s_m;

/* 封面后台任务 */
static SemaphoreHandle_t s_cover_sem;
static SemaphoreHandle_t s_cover_lock;
static char s_cover_req[512];
static uint32_t s_cover_req_song;
static bool s_cover_pending;
static lv_image_dsc_t s_cover_pending_dsc;
static uint32_t s_cover_pending_song;
static bool s_cover_task_started;
static bool s_cover_active;

/* 列表页 */
static ui_vlist_t *s_list;
static lv_obj_t *s_list_status;
static lv_timer_t *s_list_tick;
static uint32_t s_list_count;

/* 设置页 */
static lv_obj_t *s_loop_row;
static lv_obj_t *s_shuffle_row;
static lv_obj_t *s_vol_slider;
static lv_timer_t *s_set_tick;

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
    if (!valid) {
        ESP_LOGW(TAG, "playlist cache: header invalid/missing");
    } else {
        playlist_store_meta_t meta;
        if (!playlist_store_get_meta(&meta)) {
            valid = false;
            ESP_LOGW(TAG, "playlist cache: meta read failed");
        } else {
            const uint64_t card_now = sd_card_get_id();
            const bool card_ok = (card_now == meta.card_id);
            uint64_t sig = 0;
            uint32_t files = 0;
            const esp_err_t probe =
                playlist_builder_probe_signature(&sig, &files);
            const bool sig_ok = (probe == ESP_OK && sig == meta.signature &&
                                 files == meta.file_count);
            valid = card_ok && sig_ok;
            ESP_LOGI(TAG,
                     "playlist cache check: card=%s sig=%s "
                     "(card %llx/%llx, sig %llx/%llx, files %u/%u)",
                     card_ok ? "ok" : "changed", sig_ok ? "ok" : "changed",
                     (unsigned long long)card_now,
                     (unsigned long long)meta.card_id,
                     (unsigned long long)sig,
                     (unsigned long long)meta.signature, (unsigned)files,
                     (unsigned)meta.file_count);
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
    /* 写 pldata 会关 cache：栈必须在内部 RAM */
    if (xTaskCreatePinnedToCore(music_boot_task, "music_boot", 16384, NULL, 5,
                                NULL, 1) != pdPASS) {
        s_m.task_running = false;
        music_fail("无法创建扫描任务");
    }
}

/* ------------------------------------------------------------------ */
/* 封面                                                                */
/* ------------------------------------------------------------------ */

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
            }
            cover_art_free(jpeg);
        }

        xSemaphoreTake(s_cover_lock, portMAX_DELAY);
        if (!s_cover_active) {
            xSemaphoreGive(s_cover_lock);
            cover_jpeg_free(&img);
            continue;
        }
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
    if (!s_cover_task_started || !s_cover_active || path == NULL ||
        path[0] == '\0') return;
    xSemaphoreTake(s_cover_lock, portMAX_DELAY);
    snprintf(s_cover_req, sizeof(s_cover_req), "%s", path);
    s_cover_req_song = song;
    xSemaphoreGive(s_cover_lock);
    xSemaphoreGive(s_cover_sem);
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

    if (psong != song || s_m.cover_img == NULL) {
        cover_jpeg_free(&img);
        return;
    }
    if (s_m.cover_valid) {
        cover_jpeg_free(&s_m.cover_dsc);
    }
    s_m.cover_dsc = img;
    s_m.cover_valid = (img.data != NULL);
    if (s_m.cover_valid) {
        lv_image_set_src(s_m.cover_img, &s_m.cover_dsc);
        lv_obj_clear_flag(s_m.cover_img, LV_OBJ_FLAG_HIDDEN);
        if (s_m.cover_icon != NULL) {
            lv_obj_add_flag(s_m.cover_icon, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        lv_obj_add_flag(s_m.cover_img, LV_OBJ_FLAG_HIDDEN);
        if (s_m.cover_icon != NULL) {
            lv_obj_clear_flag(s_m.cover_icon, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* ------------------------------------------------------------------ */
/* 主页面                                                              */
/* ------------------------------------------------------------------ */

static void play_pause_cb(lv_event_t *e)
{
    (void)e;
    player_controller_toggle();
}

static void prev_cb(lv_event_t *e)
{
    (void)e;
    player_controller_prev();
}

static void next_cb(lv_event_t *e)
{
    (void)e;
    player_controller_next();
}

static lv_obj_t *hero_button(lv_obj_t *parent, const char *symbol,
                             lv_event_cb_t cb, int32_t dia)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, dia, dia);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_SURFACE_2), 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, symbol);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(lbl);
    if (strcmp(symbol, LV_SYMBOL_PLAY) == 0) {
        s_m.np_play = lbl;
    }
    return btn;
}

static void build_hero(lv_obj_t *parent)
{
    lv_obj_t *card = ui_card(parent, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 360);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(card, 12, 0);
    lv_obj_set_style_pad_row(card, 4, 0);

    lv_obj_t *cover = lv_obj_create(card);
    lv_obj_remove_flag(cover, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(cover, 140, 140);
    lv_obj_set_style_radius(cover, 24, 0);
    lv_obj_set_style_bg_color(cover, lv_color_hex(0x1A1A1A), 0);
    lv_obj_set_style_bg_opa(cover, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cover, 0, 0);
    s_m.cover_icon = lv_label_create(cover);
    lv_label_set_text(s_m.cover_icon, LV_SYMBOL_AUDIO);
    lv_obj_set_style_text_font(s_m.cover_icon, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_m.cover_icon,
                                lv_color_hex(UI_COLOR_TEXT_2), 0);
    lv_obj_center(s_m.cover_icon);

    s_m.cover_img = lv_image_create(cover);
    lv_obj_set_size(s_m.cover_img, 140, 140);
    lv_image_set_inner_align(s_m.cover_img, LV_IMAGE_ALIGN_COVER);
    lv_obj_remove_flag(s_m.cover_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(s_m.cover_img);
    lv_obj_add_flag(s_m.cover_img, LV_OBJ_FLAG_HIDDEN);
    s_m.cover_valid = false;
    memset(&s_m.cover_dsc, 0, sizeof(s_m.cover_dsc));
    s_m.cover_song = UINT32_MAX;

    /* 歌曲名/歌手是动态文本：必须用带 TinyTTF 缺字回退的内容字体，
       系统 24px 烘焙字体只覆盖固定 UI 字符集，生僻字/假名会直接不显示。 */
    s_m.np_title = ui_label(card, "未在播放", ui_font_content(), UI_COLOR_TEXT);
    lv_obj_set_width(s_m.np_title, 380);
    lv_obj_set_style_text_align(s_m.np_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_m.np_title, LV_LABEL_LONG_SCROLL_CIRCULAR);

    s_m.np_sub = ui_label(card, "进入音乐 → 下滑选择音乐列表",
                          ui_font_content(), UI_COLOR_TEXT_2);
    lv_obj_set_width(s_m.np_sub, 380);
    lv_obj_set_style_text_align(s_m.np_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_m.np_sub, LV_LABEL_LONG_CLIP);

    s_m.np_bar = lv_bar_create(card);
    lv_obj_set_size(s_m.np_bar, 360, 8);
    lv_bar_set_range(s_m.np_bar, 0, 1);
    lv_bar_set_value(s_m.np_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_m.np_bar, lv_color_hex(UI_COLOR_SURFACE_2),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_m.np_bar, lv_color_hex(UI_COLOR_ACCENT),
                              LV_PART_INDICATOR);

    s_m.np_time = ui_label(card, "00:00 / 00:00", ui_font_caption(),
                           UI_COLOR_TEXT_2);

    lv_obj_t *ctrl = lv_obj_create(card);
    lv_obj_remove_flag(ctrl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(ctrl, 340, 56);
    lv_obj_set_style_bg_opa(ctrl, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ctrl, 0, 0);
    lv_obj_set_style_pad_all(ctrl, 0, 0);
    lv_obj_set_flex_flow(ctrl, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ctrl, LV_FLEX_ALIGN_SPACE_EVENLY,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    hero_button(ctrl, LV_SYMBOL_PREV, prev_cb, 52);
    hero_button(ctrl, LV_SYMBOL_PLAY, play_pause_cb, 60);
    hero_button(ctrl, LV_SYMBOL_NEXT, next_cb, 52);

    s_m.status = ui_label(card, "正在准备…", ui_font_caption(),
                          UI_COLOR_TEXT_2);
}

static void open_list_cb(lv_event_t *e)
{
    (void)e;
    extern const ui_page_desc_t music_list_page_desc;
    ui_page_open(&music_list_page_desc, NULL);
}

static void open_settings_cb(lv_event_t *e)
{
    (void)e;
    extern const ui_page_desc_t music_settings_page_desc;
    ui_page_open(&music_settings_page_desc, NULL);
}

static void music_rescan(void);

static void rescan_row_cb(lv_event_t *e)
{
    (void)e;
    music_rescan();
}

static void main_tick_cb(lv_timer_t *t)
{
    (void)t;
    if (s_m.status != NULL) {
        char buf[96];
        switch (s_m.state) {
        case M_SCANNING:
            snprintf(buf, sizeof(buf), "正在扫描曲库：%u 首…",
                     (unsigned)s_m.scan_count);
            break;
        case M_ERROR:
            snprintf(buf, sizeof(buf), "%s", s_m.err);
            break;
        default:
            snprintf(buf, sizeof(buf), "曲库 %u 首",
                     (unsigned)s_m.song_count);
            break;
        }
        lv_label_set_text(s_m.status, buf);
    }
    if (s_m.state == M_IDLE && !s_m.task_running) {
        music_boot_start();
    }
    if (!player_controller_is_ready()) {
        return;
    }

    player_event_t ev;
    if (player_controller_take_event(&ev)) {
        switch (ev.type) {
        case PLAYER_EVENT_FILE_MISSING: ui_toast_show("歌曲文件不存在"); break;
        case PLAYER_EVENT_DATA_CORRUPT: ui_toast_show("歌曲数据损坏，已跳过"); break;
        case PLAYER_EVENT_FORMAT_UNSUPPORTED: ui_toast_show("不支持的音频格式"); break;
        case PLAYER_EVENT_TOO_MANY_BAD: ui_toast_show("多首无法播放，请检查 TF 卡"); break;
        default: break;
        }
    }

    player_controller_status_t st;
    player_controller_get_status(&st);
    if (!st.has_song) {
        return;
    }
    if (s_m.np_title != NULL) {
        lv_label_set_text(s_m.np_title,
                          st.title[0] ? st.title : st.song_name);
    }
    if (s_m.np_sub != NULL) {
        lv_label_set_text(s_m.np_sub,
                          st.subtitle[0] ? st.subtitle : st.dir_name);
    }
    if (s_m.np_time != NULL) {
        char a[16], b[16], buf[40];
        fmt_time(st.position_s, a, sizeof(a));
        fmt_time(st.duration_s, b, sizeof(b));
        snprintf(buf, sizeof(buf), "%s / %s", a, b);
        lv_label_set_text(s_m.np_time, buf);
    }
    if (s_m.np_bar != NULL) {
        const int32_t dur = st.duration_s > 0 ? (int32_t)st.duration_s : 1;
        lv_bar_set_range(s_m.np_bar, 0, dur);
        lv_bar_set_value(s_m.np_bar, (int32_t)st.position_s, LV_ANIM_OFF);
    }
    if (s_m.np_play != NULL) {
        lv_label_set_text(s_m.np_play,
                          st.playing == MP3_STATE_PLAYING ? LV_SYMBOL_PAUSE
                                                          : LV_SYMBOL_PLAY);
    }
    if (st.cur_global != s_m.cover_song) {
        s_m.cover_song = st.cur_global;
        cover_request(player_controller_get_current_path(), st.cur_global);
    }
    cover_apply_pending(st.cur_global);
}

static void music_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);

    if (s_m.state == M_IDLE) {
        music_boot_start();
    }
    s_cover_active = true;
    cover_task_ensure();

    lv_obj_t *scroll = lv_obj_create(parent);
    lv_obj_set_size(scroll, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(scroll, 0, 0);
    lv_obj_set_style_bg_opa(scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(scroll, 0, 0);
    lv_obj_set_style_radius(scroll, 0, 0);
    lv_obj_set_style_pad_left(scroll, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(scroll, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(scroll, 2, 0);
    lv_obj_set_style_pad_bottom(scroll, 16, 0);
    lv_obj_set_style_pad_row(scroll, 12, 0);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(scroll, lv_color_hex(0x333333), LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(scroll, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(scroll, 4, LV_PART_SCROLLBAR);
    lv_obj_set_flex_flow(scroll, LV_FLEX_FLOW_COLUMN);

    s_m.status = NULL;
    s_m.np_title = NULL;
    s_m.np_sub = NULL;
    s_m.np_time = NULL;
    s_m.np_bar = NULL;
    s_m.np_play = NULL;
    s_m.cover_img = NULL;
    s_m.cover_icon = NULL;
    s_m.cover_valid = false;
    s_m.cover_song = UINT32_MAX;

    build_hero(scroll);
    ui_menu_row(scroll, LV_SYMBOL_AUDIO, 0xEC4899, 0x8B5CF6, "音乐列表",
                open_list_cb);
    ui_menu_row(scroll, LV_SYMBOL_SETTINGS, 0x0EA5E9, 0x06B6D4, "播放设置",
                open_settings_cb);
    ui_menu_row(scroll, LV_SYMBOL_REFRESH, 0xF59E0B, 0xEF4444, "重新扫描曲库",
                rescan_row_cb);

    if (s_m.tick != NULL) lv_timer_delete(s_m.tick);
    s_m.tick = lv_timer_create(main_tick_cb, 500, NULL);
    main_tick_cb(NULL);
    ESP_LOGI(TAG, "music page built (state=%d)", (int)s_m.state);
}

static void music_exit(ui_page_t *page)
{
    (void)page;
    s_cover_active = false;
    if (s_m.tick != NULL) {
        lv_timer_delete(s_m.tick);
        s_m.tick = NULL;
    }
    if (s_m.cover_valid) {
        cover_jpeg_free(&s_m.cover_dsc);
        s_m.cover_valid = false;
    }
    if (s_cover_lock != NULL) {
        xSemaphoreTake(s_cover_lock, portMAX_DELAY);
        if (s_cover_pending) {
            cover_jpeg_free(&s_cover_pending_dsc);
            s_cover_pending = false;
        }
        xSemaphoreGive(s_cover_lock);
    }
    s_m.status = NULL;
    s_m.np_title = NULL;
    s_m.np_sub = NULL;
    s_m.np_time = NULL;
    s_m.np_bar = NULL;
    s_m.np_play = NULL;
    s_m.cover_img = NULL;
    s_m.cover_icon = NULL;
}

const ui_page_desc_t app_music_page_desc = {
    .id = "music",
    .title = "音乐",
    .build = music_build,
    .on_exit = music_exit,
};

/* ------------------------------------------------------------------ */
/* 音乐列表页                                                          */
/* ------------------------------------------------------------------ */

static void list_bind(lv_obj_t *row, uint32_t idx, void *ctx)
{
    (void)ctx;
    const playlist_song_entry_t *s = playlist_song_at(idx);
    if (s == NULL) {
        ui_vlist_set_text(row, "--", NULL);
        return;
    }
    char title[192];
    strip_ext(playlist_get_string(s->name_str), title, sizeof(title));
    const char *parent = playlist_get_string(s->path_str);
    ui_vlist_set_text(row, title,
                      (parent != NULL && parent[0] != '\0') ? parent
                                                           : "根目录");
}

static void list_click(uint32_t idx, void *ctx)
{
    (void)ctx;
    if (!player_controller_is_ready()) return;
    player_controller_play_song(idx);
}

static void list_tick_cb(lv_timer_t *t)
{
    (void)t;
    if (s_list_status != NULL) {
        char buf[64];
        if (s_m.state == M_SCANNING) {
            snprintf(buf, sizeof(buf), "正在扫描曲库：%u 首…",
                     (unsigned)s_m.scan_count);
        } else if (s_m.state == M_ERROR) {
            snprintf(buf, sizeof(buf), "%s", s_m.err);
        } else {
            snprintf(buf, sizeof(buf), "曲库：%u 首",
                     (unsigned)s_m.song_count);
        }
        lv_label_set_text(s_list_status, buf);
    }
    if (s_list != NULL && s_m.state == M_READY &&
        s_list_count != s_m.song_count) {
        s_list_count = s_m.song_count;
        ui_vlist_set_count(s_list, s_list_count);
    }
}

static void music_list_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);

    s_list_status = ui_label(parent, "曲库：--", ui_font_caption(),
                             UI_COLOR_TEXT_2);
    lv_obj_set_width(s_list_status, UI_SCREEN_W - 2 * UI_PAGE_PAD_X);
    lv_obj_set_style_text_align(s_list_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_list_status, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t *host = lv_obj_create(parent);
    lv_obj_remove_flag(host, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(host, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                    UI_SCREEN_H - UI_HEADER_H - 24);
    lv_obj_set_pos(host, UI_PAGE_PAD_X, 24);
    lv_obj_set_style_bg_opa(host, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(host, 0, 0);
    lv_obj_set_style_radius(host, 0, 0);
    lv_obj_set_style_pad_all(host, 0, 0);

    s_list_count = (s_m.state == M_READY) ? s_m.song_count : 0;
    s_list = ui_vlist_create(host, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                             UI_SCREEN_H - UI_HEADER_H - 24, ROW_H,
                             s_list_count, list_bind, list_click, NULL);
    if (s_list != NULL) {
        ui_vlist_set_text_font(s_list, ui_font_content());
    }
    if (s_list_tick != NULL) lv_timer_delete(s_list_tick);
    s_list_tick = lv_timer_create(list_tick_cb, 500, NULL);
    list_tick_cb(NULL);
}

static void music_list_exit(ui_page_t *page)
{
    (void)page;
    if (s_list_tick != NULL) {
        lv_timer_delete(s_list_tick);
        s_list_tick = NULL;
    }
    s_list = NULL;
    s_list_status = NULL;
    s_list_count = 0;
}

const ui_page_desc_t music_list_page_desc = {
    .id = "music_list",
    .title = "音乐列表",
    .build = music_list_build,
    .on_exit = music_list_exit,
};

/* ------------------------------------------------------------------ */
/* 播放设置页                                                          */
/* ------------------------------------------------------------------ */

static void settings_volume_cb(lv_event_t *e)
{
    const int32_t v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    pod_audio_set_volume((uint8_t)v);
    ui_status_bar_flash_volume((uint8_t)v);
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

static void set_tick_cb(lv_timer_t *t)
{
    (void)t;
    if (s_loop_row != NULL && player_controller_is_ready()) {
        ui_config_row_set_value(s_loop_row,
                                loop_name(player_controller_get_loop_mode()));
    }
    if (s_shuffle_row != NULL && player_controller_is_ready()) {
        ui_config_row_set_value(s_shuffle_row,
                                player_controller_get_shuffle() ? "开启"
                                                                : "关闭");
    }
    if (s_vol_slider != NULL &&
        !lv_obj_has_state(s_vol_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_vol_slider, pod_audio_volume(), LV_ANIM_OFF);
    }
}

static void music_settings_build(ui_page_t *page, void *arg)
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
                             POD_AUDIO_VOLUME_MIN,
                             POD_AUDIO_VOLUME_MAX, pod_audio_volume(),
                             settings_volume_cb);

    ui_menu_row(list, LV_SYMBOL_REFRESH, 0xF59E0B, 0xEF4444, "重新扫描曲库",
                rescan_row_cb);

    if (s_set_tick != NULL) lv_timer_delete(s_set_tick);
    s_set_tick = lv_timer_create(set_tick_cb, 1000, NULL);
    set_tick_cb(NULL);
}

static void music_settings_exit(ui_page_t *page)
{
    (void)page;
    if (s_set_tick != NULL) {
        lv_timer_delete(s_set_tick);
        s_set_tick = NULL;
    }
    s_loop_row = NULL;
    s_shuffle_row = NULL;
    s_vol_slider = NULL;
}

const ui_page_desc_t music_settings_page_desc = {
    .id = "music_settings",
    .title = "播放设置",
    .build = music_settings_build,
    .on_exit = music_settings_exit,
};

/* ------------------------------------------------------------------ */
/* 重新扫描                                                            */
/* ------------------------------------------------------------------ */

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
    music_boot_start();
    ui_toast_show("正在重新扫描曲库…");
}
