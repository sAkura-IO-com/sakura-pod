#include "core/utils/blind_op.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "core/api/pod_audio.h"
#include "core/hardware/display.h"
#include "core/hardware/touch.h"
#include "core/storage/config_store.h"
#include "core/utils/power_service.h"
#include "core/utils/sleep_timer.h"

static const char *TAG = "blind_op";

#define POLL_MS         20     /* 轮询周期：兼作触摸控制器保活（防出厂自动休眠） */
#define TAP_MAX_MS      250    /* 单 tap 最长_hold 时间 */
#define TAP_MIN_MS      30     /* 单 tap 最短_hold（滤抖动脉冲误判双击） */
#define TAP_GAP_MS      300    /* 双击两 tap 最大间隔 */
#define TAP_MOVE_PX     12     /* tap 允许位移 */
#define DRAG_PX         60     /* 拖动手势触发位移（防误触：需明确拖出一段） */
#define DRAG_RATIO_NUM  13     /* 主轴 > 1.3x 副轴才判定方向（防斜拖） */
#define DRAG_RATIO_DEN  10
#define VOL_REPEAT_MS   1000   /* 纵向按住连续步进间隔 */
#define VOL_STEP        2      /* 每次步进格数 */
#define STOP_WAIT_MS    400    /* 退出前等手指释放上限 */
#define TASK_STACK      4096   /* 内部 RAM（本任务不写 flash，但 I2C+队列路径留足余量） */
#define TASK_PRIO       5
#define TASK_CORE       0

/* 提示音：按下"叮"（G6 指数衰减）/ 拖动与步进"叮2"（C7 更亮更长，区别于第一阶段） */
#define DING_FREQ_HZ    1568
#define DING_MS         90
#define DING2_FREQ_HZ   2093
#define DING2_MS        140

/* 触摸防抖：释放需连续 2 次采样一致（40ms）滤 CST820 抖动间隙；
   按下沿用原始沿（保证快速双击不被吞），叮声另加 150ms 重触发_guard 防连响 */
#define DEBOUNCE_RELEASE_POLLS 2
#define DING_GUARD_MS          150

/* 防误触：按压起点须落在屏幕中心圆内（只门起点，拖拽/按住跟踪不受限） */
#define PRESS_RADIUS_PX        150

typedef enum {
    ST_IDLE = 0,   /* 未按下 */
    ST_PRESS,      /* 第一次按下：tap / drag 候选 */
    ST_TAP_WAIT,   /* 第一次 tap 完成，等第二次按下 */
    ST_SECOND,     /* 第二次按下：tap 则双击，超 drag 阈值则转拖拽 */
    ST_DRAG,       /* 拖拽已触发：纵向按住可连续步进，松手复位 */
} gesture_state_t;

typedef enum {
    DIR_NONE = 0,
    DIR_RIGHT,
    DIR_LEFT,
    DIR_UP,
    DIR_DOWN,
} drag_dir_t;

static TaskHandle_t s_task;
static SemaphoreHandle_t s_stopped;
static volatile bool s_run;

static void beep(uint16_t freq, uint16_t ms, bool decay)
{
    /* System tones are independent of any media producer. */
    pod_audio_beep_ex(freq, ms, decay);
}

static void vol_step(int8_t delta)
{
    /* 顺序照 key_adjust_volume：先硬件后 config；deferred 不写 flash（息屏 PSRAM 栈安全） */
    sleep_timer_fade_cancel();
    int32_t vol = (int32_t)pod_audio_volume() + delta;
    if (vol < 0) vol = 0;
    if (vol > POD_AUDIO_VOLUME_MAX) vol = POD_AUDIO_VOLUME_MAX;
    pod_audio_set_volume((uint8_t)vol);
    beep(DING2_FREQ_HZ, DING2_MS, true);
    sleep_timer_note_activity();
}

static void double_tap_action(void)
{
    pod_audio_media_command(AUDIO_COMMAND_TOGGLE);
    /* 提示音已由两次按下沿的"叮"覆盖，这里不再叠加 */
    sleep_timer_note_activity();
    ESP_LOGI(TAG, "gesture: double tap -> toggle");
}

static void drag_fire(drag_dir_t dir)
{
    switch (dir) {
    case DIR_RIGHT:
        pod_audio_media_command(AUDIO_COMMAND_NEXT);
        beep(DING2_FREQ_HZ, DING2_MS, true);
        break;
    case DIR_LEFT:
        pod_audio_media_command(AUDIO_COMMAND_PREVIOUS);
        beep(DING2_FREQ_HZ, DING2_MS, true);
        break;
    case DIR_UP:
        vol_step(VOL_STEP);
        break;
    case DIR_DOWN:
        vol_step(-VOL_STEP);
        break;
    default:
        return;
    }
    sleep_timer_note_activity();
    ESP_LOGI(TAG, "gesture: drag dir=%d", (int)dir);
}

static void blind_op_task(void *arg)
{
    (void)arg;
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    esp_lcd_touch_handle_t tp = touch_get_handle();

    gesture_state_t st = ST_IDLE;
    drag_dir_t dir = DIR_NONE;
    int32_t px = 0, py = 0;      /* 本次按下起点 */
    int32_t lx = 0, ly = 0;      /* 按下期间最后坐标（释放读无坐标） */
    int64_t press_us = 0;
    int64_t tap_release_us = 0;
    int64_t last_step_us = 0;
    int64_t stop_deadline_us = 0;
    int64_t last_ding_us = 0;
    bool pressed_prev = false;
    bool touch_accepted = false;
    bool raw_prev = false;
    int raw_run = 0;

    while (true) {
        bool raw = false;
        int32_t x = 0, y = 0;
        if (tp == NULL) {
            tp = touch_get_handle();   /* 开机早期息屏：触摸异步就绪后补取 */
        }
        if (tp != NULL) {
            esp_lcd_touch_read_data(tp);
            esp_lcd_touch_point_data_t pt[1];
            uint8_t cnt = 0;
            if (esp_lcd_touch_get_data(tp, pt, &cnt, 1) == ESP_OK && cnt > 0) {
                raw = true;
                x = pt[0].x;
                y = pt[0].y;
            }
        }
        int64_t now = esp_timer_get_time();

        /* 防抖：按下原始沿即时生效；释放需连续 2 拍一致（滤抖动间隙，保快速双击） */
        if (raw == raw_prev) {
            raw_run++;
        } else {
            raw_run = 1;
            raw_prev = raw;
        }
        bool pressed = raw;
        if (!raw && raw_run < DEBOUNCE_RELEASE_POLLS) {
            pressed = pressed_prev;
        }

        if (pressed && !pressed_prev) {
            int32_t ox = x - EXAMPLE_LCD_H_RES / 2;
            int32_t oy = y - EXAMPLE_LCD_V_RES / 2;
            if (ox * ox + oy * oy <= PRESS_RADIUS_PX * PRESS_RADIUS_PX) {
                touch_accepted = true;
                /* 叮声重触发_guard：抖动重按不响；双击两下（≥150ms）都响 */
                if (now - last_ding_us >= DING_GUARD_MS * 1000) {
                    last_ding_us = now;
                    beep(DING_FREQ_HZ, DING_MS, true);
                }
                px = x; py = y;
                lx = x; ly = y;
                press_us = now;
                dir = DIR_NONE;
                if (st == ST_TAP_WAIT &&
                    (now - tap_release_us) <= TAP_GAP_MS * 1000) {
                    st = ST_SECOND;
                } else {
                    st = ST_PRESS;
                }
            }
            /* 圈外按压：不响、不进手势（st 保持原态，touch_accepted 为 false） */
        } else if (!pressed && pressed_prev) {
            if (touch_accepted) {
                touch_accepted = false;
                int32_t dx = lx - px, dy = ly - py;
                int64_t hold_us = now - press_us;
                bool tap = hold_us >= TAP_MIN_MS * 1000 &&
                           hold_us <= TAP_MAX_MS * 1000 &&
                           abs(dx) < TAP_MOVE_PX && abs(dy) < TAP_MOVE_PX;
                if (st == ST_SECOND && tap) {
                    double_tap_action();
                } else if (st == ST_PRESS && tap) {
                    st = ST_TAP_WAIT;
                    tap_release_us = now;
                } else {
                    st = ST_IDLE;
                }
                if (st != ST_TAP_WAIT) {
                    dir = DIR_NONE;
                }
            }
        } else if (raw && touch_accepted) {
            /* 仅真实且已受理的触摸拍更新坐标/判拖拽 */
            lx = x; ly = y;
            int32_t dx = x - px, dy = y - py;
            int32_t ax = abs(dx), ay = abs(dy);
            if (st == ST_PRESS || st == ST_SECOND) {
                if (ax > DRAG_PX && ax * DRAG_RATIO_DEN > ay * DRAG_RATIO_NUM) {
                    dir = (dx > 0) ? DIR_RIGHT : DIR_LEFT;
                } else if (ay > DRAG_PX &&
                           ay * DRAG_RATIO_DEN > ax * DRAG_RATIO_NUM) {
                    dir = (dy > 0) ? DIR_DOWN : DIR_UP;
                }
                if (dir != DIR_NONE) {
                    st = ST_DRAG;
                    last_step_us = now;
                    drag_fire(dir);
                }
            } else if (st == ST_DRAG && (dir == DIR_UP || dir == DIR_DOWN)) {
                if ((now - last_step_us) >= VOL_REPEAT_MS * 1000) {
                    last_step_us = now;
                    vol_step(dir == DIR_UP ? VOL_STEP : -VOL_STEP);
                }
            }
        }

        if (st == ST_TAP_WAIT && !pressed &&
            (now - tap_release_us) > TAP_GAP_MS * 1000) {
            st = ST_IDLE;
        }
        pressed_prev = pressed;

        /* 退出路径：stop 请求或意外亮屏；等手指释放（上限）防 LVGL 首读残留按压 */
        if (!s_run || !power_service_is_screen_off()) {
            if (stop_deadline_us == 0) {
                stop_deadline_us = now + STOP_WAIT_MS * 1000;
            }
            if (!pressed || now >= stop_deadline_us) {
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }

    if (s_task == self) {
        s_task = NULL;
    }
    if (s_stopped) {
        xSemaphoreGive(s_stopped);
    }
    ESP_LOGI(TAG, "blind op task exit");
    vTaskDelete(NULL);
}

void blind_op_start(void)
{
    if (s_task != NULL) {
        return;
    }
    if (s_stopped == NULL) {
        s_stopped = xSemaphoreCreateBinary();
        if (s_stopped == NULL) {
            ESP_LOGE(TAG, "create stop semaphore failed");
            return;
        }
    }
    xSemaphoreTake(s_stopped, 0);
    s_run = true;
    if (xTaskCreatePinnedToCore(blind_op_task, "blind_op", TASK_STACK, NULL,
                                TASK_PRIO, &s_task, TASK_CORE) != pdPASS) {
        s_task = NULL;
        s_run = false;
        ESP_LOGE(TAG, "create blind op task failed");
        return;
    }
    ESP_LOGI(TAG, "blind op armed (screen off gestures)");
}

void blind_op_stop(void)
{
    if (s_task == NULL) {
        return;
    }
    s_run = false;
    if (s_stopped == NULL ||
        xSemaphoreTake(s_stopped, pdMS_TO_TICKS(800)) != pdTRUE) {
        ESP_LOGW(TAG, "blind op stop handshake timeout");
    }
    s_task = NULL;
}