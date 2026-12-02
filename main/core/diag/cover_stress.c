#include "core/diag/cover_stress.h"
#include "sdkconfig.h"

#if CONFIG_POD_COVER_STRESS

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"

#include "core/image/cover_jpeg.h"
#include "core/music/cover_art.h"
#include "core/storage/playlist.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_theme.h"
#include "core/utils/power_service.h"
#include "core/utils/task_psram.h"

static const char *TAG = "cover_stress";

#define STRESS_PATH_MAX     512
#define STRESS_WAIT_SONGS   120     /* 等曲库扫描完成，最多 60s */

static lv_obj_t *s_screen;
static lv_obj_t *s_image;
static lv_image_dsc_t s_dsc;        /* 必须常驻：LVGL 保存的是描述符指针 */
static lv_image_dsc_t s_shown;      /* 当前屏幕上那张图的像素，换图后释放 */

/* 以下函数必须在 LVGL 锁内调用 */
static void stress_screen_ensure(void)
{
    if (s_screen != NULL) {
        return;
    }
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);

    s_image = lv_image_create(s_screen);
    lv_obj_set_pos(s_image, 0, 0);
    lv_obj_set_size(s_image, UI_SCREEN_W, UI_SCREEN_H);
    lv_image_set_inner_align(s_image, LV_IMAGE_ALIGN_CONTAIN);
    lv_screen_load(s_screen);
}

static void stress_show(lv_image_dsc_t *img)
{
    if (!lvgl_port_lock(0)) {
        cover_jpeg_free(img);
        return;
    }
    stress_screen_ensure();

    s_dsc = *img;
    lv_image_set_src(s_image, &s_dsc);
    lv_obj_invalidate(s_image);
    lv_refr_now(NULL);

    /* 换图并同步重绘已完成，旧像素不再被引用 */
    if (s_shown.data != NULL) {
        cover_jpeg_free(&s_shown);
    }
    s_shown = s_dsc;
    lvgl_port_unlock();
}

static void cover_stress_task(void *arg)
{
    (void)arg;
    char path[STRESS_PATH_MAX];
    uint32_t total = 0;

    for (int i = 0; i < STRESS_WAIT_SONGS * 2; i++) {
        total = playlist_song_count();
        if (total > 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (total == 0) {
        ESP_LOGE(TAG, "no songs after wait, stress test aborted");
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGW(TAG, "start: %u songs, endless loop", (unsigned)total);

    uint32_t pass = 1, ok = 0, noimg = 0, failed = 0;
    int64_t pass_t0 = esp_timer_get_time();
    uint32_t i = 0;

    for (;;) {
        if (i >= total) {
            int32_t ms = (int32_t)((esp_timer_get_time() - pass_t0) / 1000);
            ESP_LOGW(TAG, "pass %u done: %u songs, ok=%u noimg=%u fail=%u, %d ms",
                     (unsigned)pass, (unsigned)total, (unsigned)ok,
                     (unsigned)noimg, (unsigned)failed, (int)ms);
            pass++;
            i = 0;
            ok = 0;
            noimg = 0;
            failed = 0;
            pass_t0 = esp_timer_get_time();
        }

        playlist_build_path(i, path, sizeof(path));
        ESP_LOGI(TAG, "[%u/%u] %s", (unsigned)(i + 1), (unsigned)total, path);

        uint8_t *jpeg = NULL;
        uint32_t len = 0;
        lv_image_dsc_t img;
        if (cover_art_find(path, &jpeg, &len) == ESP_OK && jpeg != NULL) {
            if (cover_jpeg_decode(jpeg, len, &img) == ESP_OK) {
                stress_show(&img);
                ok++;
            } else {
                failed++;
            }
            cover_art_free(jpeg);
        } else {
            noimg++;
        }
        i++;
    }
}

void cover_stress_start(void)
{
    /* 压力测试要无人值守跑完，禁止无操作自动息屏（息屏后 CPU 降到 80MHz，
       解码从 14ms 变 100ms+，且 LVGL 已挂起，无法渲染）。 */
    power_service_set_hold_awake(true);
    if (power_service_is_screen_off()) {
        power_service_screen_on();
    }

    if (task_create_psram_stack(cover_stress_task, "cover_stress",
                                12 * 1024, NULL, 1, NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        power_service_set_hold_awake(false);
    }
}

#endif /* CONFIG_POD_COVER_STRESS */
