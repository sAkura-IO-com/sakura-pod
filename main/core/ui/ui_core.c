/**
 * @file ui_core.c
 * @brief UI 框架装配
 */
#include "core/ui/ui_core.h"

#include "core/ui/ui_app.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_page.h"
#include "core/ui/ui_shell.h"
#include "core/ui/ui_status_bar.h"
#include "core/player/player_controller.h"
#include "core/ui/ui_theme.h"

#include "esp_log.h"

static const char *TAG = "ui_core";

#if CONFIG_UI_AUTO_DEMO
/* 无人工冒烟测试：按秒推进，覆盖三页壳、首页横向 pager、应用 push/pop。
   定时器在 LVGL 任务里跑（已持锁），与触摸事件同线程。 */
static uint32_t s_demo_step = 0;

static void demo_home_page(uint32_t idx)
{
    ui_gesture_pager_scroll_to(idx, true);
}

static void autodemo_tick(lv_timer_t *timer)
{
    s_demo_step++;
    ESP_LOGI(TAG, "[autodemo] step=%u", (unsigned)s_demo_step);
    switch (s_demo_step) {
    case 2:
        ui_shell_goto_control_center();
        break;
    case 4:
        ui_shell_goto_home();
        break;
    case 6:
        ui_shell_goto_app_list();
        break;
    case 8:
        ui_shell_goto_home();
        break;
    case 10:
        demo_home_page(2);
        break;
    case 12:
        demo_home_page(3);
        break;
    case 14:
        demo_home_page(1);
        break;
    case 16: {
        const ui_app_entry_t *app = ui_app_find("music");
        if (app != NULL) {
            ui_app_open(app);
        }
        break;
    }
    case 17:
#if CONFIG_UI_AUTO_DEMO
        /* 测试用：关随机并固定播第 0 首，验证解码稳定性 */
        if (player_controller_is_ready()) {
            player_controller_set_shuffle(false);
            player_controller_play_song(0);
        }
#endif
        break;
    case 18:
        ui_page_close();
        break;
    case 20: {
        const ui_app_entry_t *app = ui_app_find("music");
        if (app != NULL) ui_app_open(app);
        break;
    }
    case 22:
        ui_page_close();
        break;
    case 24:
        ESP_LOGI(TAG, "[autodemo] done");
        lv_timer_delete(timer);
        break;
    default:
        break;
    }
}
#endif

#if CONFIG_UI_SCROLL_BENCH
static void bench_exec(void *var, int32_t value)
{
    lv_obj_scroll_to_x((lv_obj_t *)var, value, LV_ANIM_OFF);
}

static void bench_start_cb(lv_timer_t *timer)
{
    lv_timer_delete(timer);
    lv_obj_t *pager = ui_shell_home_pager();
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, pager);
    lv_anim_set_exec_cb(&a, bench_exec);
    lv_anim_set_values(&a, 0, 3 * UI_SCREEN_W);
    lv_anim_set_time(&a, 4000);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_start(&a);
    ESP_LOGW(TAG, "scroll bench start (4s full-screen)");
}
#endif

void ui_init(void)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_remove_style_all(screen);
    lv_obj_add_style(screen, ui_style_screen(), 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(screen, UI_SCREEN_W, UI_SCREEN_H);

    ui_gesture_init(screen);
    ui_page_init(screen);
    ui_shell_create(screen);
    ui_status_bar_create(screen);

#if CONFIG_UI_AUTO_DEMO
    lv_timer_create(autodemo_tick, 1000, NULL);
    ESP_LOGW(TAG, "UI_AUTO_DEMO enabled");
#endif

#if CONFIG_UI_SCROLL_BENCH
    lv_timer_create(bench_start_cb, 3000, NULL);
#endif

    ESP_LOGI(TAG, "ui framework ready");
}
