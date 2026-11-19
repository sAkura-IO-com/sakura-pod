/**
 * @file app_music.c
 * @brief 音乐 App：曲库 / 正在播放 / 设置
 *
 * 数据链：pldata 播放列表（mmap）→ player_controller（Core0 命令队列）
 *        → mp3_player（Core1 解码）→ audio（I2S1 + CS43131）。
 *
 * 首次进入时后台任务校验曲库指纹（卡 ID + 文件指纹）；失效则重新扫描。
 * UI 只读状态快照，不在 LVGL 任务里做文件/解码工作。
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
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_status_bar.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_vlist.h"
#include "core/ui/ui_widget.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app_music";

#define ROW_H        76
#define HEADER_H     44
#define STATUS_H     36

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
    uint32_t list_count;
    char err[64];
    bool task_running;

    lv_obj_t *tv;
    lv_obj_t *status;
    ui_vlist_t *list;

    lv_obj_t *np_title;
    lv_obj_t *np_sub;
    lv_obj_t *np_time;
    lv_obj_t *np_bar;
    lv_obj_t *np_play;
    lv_obj_t *np_cover;

    lv_obj_t *vol_slider;
    lv_obj_t *loop_val;
    lv_obj_t *shuffle_val;
    lv_obj_t *count_val;

    lv_timer_t *tick;
    uint32_t last_song;
} s_m;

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

    /* 播放链路直接走 mp3_player，必须先初始化 I2S/DAC（懒加载入口） */
    if (pod_audio_init() != ESP_OK) {
        ESP_LOGW(TAG, "audio unavailable, browsing only");
    }

    bool valid = playlist_store_is_valid();
    if (valid) {
        playlist_store_meta_t meta;
        valid = playlist_store_get_meta(&meta) &&
                meta.card_id == sd_card_get_id();
        if (valid) {
            uint64_t sig = 0;
            uint32_t files = 0;
            valid = playlist_builder_probe_signature(&sig, &files) == ESP_OK &&
                    sig == meta.signature && files == meta.file_count;
        }
    }

    if (valid && playlist_init() == ESP_OK &&
        player_controller_init() == ESP_OK) {
        goto ready;
    }
    /* 缓存失效：重建播放列表 */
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
    /* 播放链路直接走 mp3_player，必须先初始化 I2S/DAC（懒加载入口） */
    if (pod_audio_init() != ESP_OK) {
        ESP_LOGW(TAG, "audio unavailable, browsing only");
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
    /* ⚠ 探索/写 pldata 会关 cache，栈必须在内部 RAM：
       用 task_create_psram_stack 会触发
       esp_cache_freeze_caches_disable_interrupts 断言。 */
    if (xTaskCreatePinnedToCore(music_boot_task, "music_boot", 16384, NULL, 5,
                                NULL, 1) != pdPASS) {
        s_m.task_running = false;
        music_fail("无法创建扫描任务");
    }
}

/* ------------------------------------------------------------------ */
/* 列表绑定                                                            */
/* ------------------------------------------------------------------ */

static void song_bind(lv_obj_t *row, uint32_t idx, void *ctx)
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
    ui_vlist_set_text(row, title, (parent != NULL && parent[0] != '\0')
                                      ? parent
                                      : "根目录");
}

static void song_click(uint32_t idx, void *ctx)
{
    (void)ctx;
    if (!player_controller_is_ready()) {
        return;
    }
    player_controller_play_song(idx);
    if (s_m.tv != NULL) {
        lv_tabview_set_active(s_m.tv, 1, LV_ANIM_ON);
    }
}

/* ------------------------------------------------------------------ */
/* 正在播放                                                            */
/* ------------------------------------------------------------------ */

static void play_pause_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    (void)e;
    player_controller_toggle();
}

static void prev_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    (void)e;
    player_controller_prev();
}

static void next_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    (void)e;
    player_controller_next();
}

static void volume_cb(lv_event_t *e)
{
    const int32_t v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    pod_audio_set_volume((uint8_t)v);
    ui_status_bar_flash_volume((uint8_t)v);
}

static lv_obj_t *npc_button(lv_obj_t *parent, const char *symbol,
                            lv_event_cb_t cb, int32_t dia)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, dia, dia);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_SURFACE_2),
                              LV_STATE_PRESSED);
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

static void build_now_playing(lv_obj_t *tab)
{
    lv_obj_t *cover = lv_obj_create(tab);
    lv_obj_remove_flag(cover, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(cover, 220, 220);
    lv_obj_align(cover, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_set_style_radius(cover, 32, 0);
    lv_obj_set_style_bg_color(cover, lv_color_hex(0x1C1C1E), 0);
    lv_obj_set_style_bg_grad_color(cover, lv_color_hex(0x3A1C4A), 0);
    lv_obj_set_style_bg_grad_dir(cover, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(cover, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cover, 0, 0);
    lv_obj_t *ic = lv_label_create(cover);
    lv_label_set_text(ic, LV_SYMBOL_AUDIO);
    lv_obj_set_style_text_font(ic, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(ic, lv_color_hex(UI_COLOR_TEXT_2), 0);
    lv_obj_center(ic);
    s_m.np_cover = cover;

    s_m.np_title = ui_label(tab, "未在播放", ui_font_body(), UI_COLOR_TEXT);
    lv_obj_set_width(s_m.np_title, 400);
    lv_obj_set_style_text_align(s_m.np_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_m.np_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_align(s_m.np_title, LV_ALIGN_TOP_MID, 0, 238);

    s_m.np_sub = ui_label(tab, "插入 TF 卡后打开音乐", ui_font_caption(),
                          UI_COLOR_TEXT_2);
    lv_obj_set_width(s_m.np_sub, 400);
    lv_obj_set_style_text_align(s_m.np_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_m.np_sub, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_m.np_sub, LV_ALIGN_TOP_MID, 0, 272);

    lv_font_t *content = ui_font_content();
    if (content != NULL) {
        lv_obj_set_style_text_font(s_m.np_title, content, 0);
        lv_obj_set_style_text_font(s_m.np_sub, content, 0);
    }

    s_m.np_bar = lv_bar_create(tab);
    lv_obj_set_size(s_m.np_bar, 380, 8);
    lv_obj_align(s_m.np_bar, LV_ALIGN_TOP_MID, 0, 306);
    lv_bar_set_range(s_m.np_bar, 0, 1);
    lv_bar_set_value(s_m.np_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_m.np_bar, lv_color_hex(UI_COLOR_SURFACE_2),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_m.np_bar, lv_color_hex(UI_COLOR_ACCENT),
                              LV_PART_INDICATOR);

    s_m.np_time = ui_label(tab, "00:00 / 00:00", ui_font_caption(),
                           UI_COLOR_TEXT_2);
    lv_obj_align(s_m.np_time, LV_ALIGN_TOP_MID, 0, 320);

    lv_obj_t *ctrl = lv_obj_create(tab);
    lv_obj_remove_flag(ctrl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(ctrl, 380, 84);
    lv_obj_align(ctrl, LV_ALIGN_TOP_MID, 0, 352);
    lv_obj_set_style_bg_opa(ctrl, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ctrl, 0, 0);
    lv_obj_set_style_pad_all(ctrl, 0, 0);
    lv_obj_set_flex_flow(ctrl, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ctrl, LV_FLEX_ALIGN_SPACE_EVENLY,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    npc_button(ctrl, LV_SYMBOL_PREV, prev_cb, 64);
    npc_button(ctrl, LV_SYMBOL_PLAY, play_pause_cb, 76);
    npc_button(ctrl, LV_SYMBOL_NEXT, next_cb, 64);

    s_m.vol_slider = ui_slider(tab, 380, POD_AUDIO_VOLUME_MIN,
                               POD_AUDIO_VOLUME_MAX, pod_audio_volume(),
                               volume_cb);
    lv_obj_align(s_m.vol_slider, LV_ALIGN_TOP_MID, 0, 440);
}

/* ------------------------------------------------------------------ */
/* 设置                                                                */
/* ------------------------------------------------------------------ */

static void loop_row_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    player_loop_mode_t m = player_controller_get_loop_mode();
    m = (player_loop_mode_t)((m + 1) % 3);
    player_controller_set_loop_mode(m);
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    lv_obj_t *val = lv_obj_get_child(row, 1);
    if (val != NULL) lv_label_set_text(val, loop_name(m));
}

static void shuffle_row_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    const bool on = !player_controller_get_shuffle();
    player_controller_set_shuffle(on);
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    lv_obj_t *val = lv_obj_get_child(row, 1);
    if (val != NULL) lv_label_set_text(val, on ? "开" : "关");
}

static void rescan_row_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    (void)e;
    if (s_m.task_running) {
        ui_toast_show("正在扫描，请稍候");
        return;
    }
    if (player_controller_is_ready()) {
        player_controller_deinit();
    }
    playlist_deinit();
    playlist_store_invalidate();
    s_m.state = M_IDLE;
    s_m.song_count = 0;
    s_m.list_count = 0;
    music_boot_start();
    ui_toast_show("正在重新扫描曲库…");
}

static lv_obj_t *settings_row(lv_obj_t *list, const char *title,
                              const char *value, lv_event_cb_t cb,
                              lv_obj_t **val_out)
{
    lv_obj_t *row = ui_row(list, cb);
    ui_label(row, title, ui_font_body(), UI_COLOR_TEXT);
    lv_obj_t *val = ui_label(row, value, ui_font_caption(), UI_COLOR_TEXT_2);
    if (val_out != NULL) {
        *val_out = val;
    }
    return row;
}

static void build_settings(lv_obj_t *tab)
{
    lv_obj_t *list = lv_obj_create(tab);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(list, 428, 460);
    lv_obj_set_pos(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_all(list, 8, 0);
    lv_obj_set_style_pad_row(list, 10, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    settings_row(list, "循环模式",
                 player_controller_is_ready()
                     ? loop_name(player_controller_get_loop_mode())
                     : "全部循环",
                 loop_row_cb, &s_m.loop_val);
    settings_row(list, "随机播放",
                 player_controller_is_ready() &&
                         player_controller_get_shuffle()
                     ? "开"
                     : "关",
                 shuffle_row_cb, &s_m.shuffle_val);
    settings_row(list, "曲库", "-- 首", NULL, &s_m.count_val);

    lv_obj_t *vol_row = ui_row(list, NULL);
    ui_label(vol_row, "音量", ui_font_body(), UI_COLOR_TEXT);
    s_m.vol_slider = ui_slider(vol_row, 240, POD_AUDIO_VOLUME_MIN,
                               POD_AUDIO_VOLUME_MAX, pod_audio_volume(),
                               volume_cb);
    lv_obj_set_size(vol_row, LV_PCT(100), 64);

    settings_row(list, "重新扫描曲库", "点击执行", rescan_row_cb, NULL);
}

/* ------------------------------------------------------------------ */
/* 曲库页                                                              */
/* ------------------------------------------------------------------ */

static void build_library(lv_obj_t *tab)
{
    s_m.status = ui_label(tab, "正在准备…", ui_font_caption(), UI_COLOR_TEXT_2);
    lv_obj_set_width(s_m.status, 440);
    lv_obj_set_style_text_align(s_m.status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_m.status, LV_ALIGN_TOP_MID, 0, 8);

    uint32_t initial = (s_m.state == M_READY) ? s_m.song_count : 0;

    lv_obj_t *host = lv_obj_create(tab);
    lv_obj_remove_flag(host, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(host, 460, 460 - STATUS_H);
    lv_obj_set_pos(host, 0, STATUS_H);
    lv_obj_set_style_bg_opa(host, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(host, 0, 0);
    lv_obj_set_style_radius(host, 0, 0);
    lv_obj_set_style_pad_all(host, 0, 0);

    s_m.list = ui_vlist_create(host, 460, 460 - STATUS_H, ROW_H, initial,
                               song_bind, song_click, NULL);
    /* 歌曲名/目录名可能含预烘焙字符集之外的假名/韩文：只用动态内容字体 */
    lv_font_t *content = ui_font_content();
    if (s_m.list != NULL && content != NULL) {
        ui_vlist_set_text_font(s_m.list, content);
    }
}

/* ------------------------------------------------------------------ */
/* 定时刷新                                                            */
/* ------------------------------------------------------------------ */

static void tick_cb(lv_timer_t *t)
{
    (void)t;

    if (s_m.status != NULL) {
        char buf[96];
        switch (s_m.state) {
        case M_SCANNING:
            snprintf(buf, sizeof(buf), "正在扫描曲库：%u 首…",
                     (unsigned)s_m.scan_count);
            lv_label_set_text(s_m.status, buf);
            break;
        case M_ERROR:
            lv_label_set_text(s_m.status, s_m.err);
            lv_obj_set_style_text_color(s_m.status,
                                        lv_color_hex(UI_COLOR_DANGER), 0);
            break;
        case M_READY:
            if (s_m.list_count != s_m.song_count) {
                s_m.list_count = s_m.song_count;
                if (s_m.list != NULL) {
                    ui_vlist_set_count(s_m.list, s_m.song_count);
                }
                if (s_m.count_val != NULL) {
                    snprintf(buf, sizeof(buf), "%u 首",
                             (unsigned)s_m.song_count);
                    lv_label_set_text(s_m.count_val, buf);
                }
            }
            if (s_m.song_count == 0) {
                lv_label_set_text(s_m.status, "TF 卡里没有找到音乐");
            } else {
                snprintf(buf, sizeof(buf), "曲库：%u 首", (unsigned)s_m.song_count);
                lv_label_set_text(s_m.status, buf);
                lv_obj_set_style_text_color(s_m.status,
                                            lv_color_hex(UI_COLOR_TEXT_2), 0);
            }
            break;
        default:
            lv_label_set_text(s_m.status, "正在准备…");
            break;
        }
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
        case PLAYER_EVENT_FILE_MISSING:
            ui_toast_show("歌曲文件不存在");
            break;
        case PLAYER_EVENT_DATA_CORRUPT:
            ui_toast_show("歌曲数据损坏，已跳过");
            break;
        case PLAYER_EVENT_FORMAT_UNSUPPORTED:
            ui_toast_show("不支持的音频格式");
            break;
        case PLAYER_EVENT_TOO_MANY_BAD:
            ui_toast_show("连续多首无法播放，请检查 TF 卡");
            break;
        default:
            break;
        }
    }

    player_controller_status_t st;
    player_controller_get_status(&st);

    if (!st.has_song) {
        return;
    }

    if (s_m.np_title != NULL) {
        const char *title = (st.title[0] != '\0') ? st.title : st.song_name;
        lv_label_set_text(s_m.np_title, title);
    }
    if (s_m.np_sub != NULL) {
        lv_label_set_text(s_m.np_sub,
                          (st.subtitle[0] != '\0') ? st.subtitle : st.dir_name);
    }
    if (s_m.np_time != NULL) {
        char a[16], b[16], buf[40];
        fmt_time(st.position_s, a, sizeof(a));
        fmt_time(st.duration_s, b, sizeof(b));
        snprintf(buf, sizeof(buf), "%s / %s", a, b);
        lv_label_set_text(s_m.np_time, buf);
    }
    if (s_m.np_bar != NULL) {
        const int32_t dur = (st.duration_s > 0) ? (int32_t)st.duration_s : 1;
        lv_bar_set_range(s_m.np_bar, 0, dur);
        lv_bar_set_value(s_m.np_bar, (int32_t)st.position_s, LV_ANIM_OFF);
    }
    if (s_m.np_play != NULL) {
        lv_label_set_text(s_m.np_play,
                          st.playing == MP3_STATE_PLAYING ? LV_SYMBOL_PAUSE
                                                          : LV_SYMBOL_PLAY);
    }
    if (st.cur_global != s_m.last_song) {
        s_m.last_song = st.cur_global;
    }
    if (s_m.vol_slider != NULL) {
        lv_slider_set_value(s_m.vol_slider, pod_audio_volume(), LV_ANIM_OFF);
    }
}

/* ------------------------------------------------------------------ */
/* 页面装配                                                            */
/* ------------------------------------------------------------------ */

static void music_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *root = ui_page_content(page);

    /* 先起扫描任务再建控件：此时内部 RAM 最大连续块最充裕 */
    if (s_m.state == M_IDLE) {
        music_boot_start();
    }

    lv_obj_t *tv = lv_tabview_create(root);
    lv_obj_set_size(tv, UI_SCREEN_W, UI_SCREEN_H);
    lv_tabview_set_tab_bar_position(tv, LV_DIR_TOP);
    lv_tabview_set_tab_bar_size(tv, HEADER_H);

    lv_obj_t *btns = lv_tabview_get_tab_btns(tv);
    lv_obj_set_style_bg_color(btns, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(btns, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btns, 0, 0);
    lv_obj_set_style_text_font(btns, ui_font_caption(), LV_PART_ITEMS);
    lv_obj_set_style_text_color(btns, lv_color_hex(UI_COLOR_TEXT_2),
                                LV_PART_ITEMS);
    lv_obj_set_style_text_color(btns, lv_color_hex(UI_COLOR_TEXT),
                                LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(btns, lv_color_hex(UI_COLOR_SURFACE),
                              LV_PART_ITEMS | LV_STATE_CHECKED);

    lv_obj_t *tab_lib = lv_tabview_add_tab(tv, "曲库");
    lv_obj_t *tab_np = lv_tabview_add_tab(tv, "正在播放");
    lv_obj_t *tab_set = lv_tabview_add_tab(tv, "设置");
    lv_obj_t *tabs[3] = { tab_lib, tab_np, tab_set };
    for (int i = 0; i < 3; i++) {
        lv_obj_set_style_pad_all(tabs[i], 0, 0);
        lv_obj_set_style_bg_opa(tabs[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(tabs[i], 0, 0);
    }

    s_m.tv = tv;
    s_m.status = NULL;
    s_m.list = NULL;
    s_m.np_title = NULL;
    s_m.np_sub = NULL;
    s_m.np_time = NULL;
    s_m.np_bar = NULL;
    s_m.np_play = NULL;
    s_m.vol_slider = NULL;
    s_m.loop_val = NULL;
    s_m.shuffle_val = NULL;
    s_m.count_val = NULL;

    build_library(tab_lib);
    build_now_playing(tab_np);
    build_settings(tab_set);
    lv_tabview_set_active(tv, 0, LV_ANIM_OFF);

    if (s_m.tick != NULL) {
        lv_timer_delete(s_m.tick);
    }
    s_m.tick = lv_timer_create(tick_cb, 500, NULL);

    ESP_LOGI(TAG, "music page built (state=%d)", (int)s_m.state);
}

static void music_exit(ui_page_t *page)
{
    (void)page;
    if (s_m.tick != NULL) {
        lv_timer_delete(s_m.tick);
        s_m.tick = NULL;
    }
}

const ui_page_desc_t app_music_page_desc = {
    .id = "music",
    .title = "音乐",
    .build = music_build,
    .on_exit = music_exit,
};
