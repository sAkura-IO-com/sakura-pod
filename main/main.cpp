#include <cstdio>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "core/hardware/display.h"
#include "core/hardware/touch.h"
#include "core/net/net_infra.h"
#include "core/ui/lvgl_port.h"
#include "lv_demos.h" // 1. 引入 LVGL 官方 Demo 头文件

static const char *TAG = "main";

/* 触摸异步初始化完成：把句柄交给 LVGL 输入设备 */
static void on_touch_ready(esp_lcd_touch_handle_t tp, void *ctx)
{
    (void)ctx;
    lvgl_port_set_touch_handle(tp);
    ESP_LOGI(TAG, "Touch input attached to LVGL");
}

/* 2. 按钮点击事件回调：清空首屏内容并加载 Widgets Demo */
static void on_enter_widgets_btn_clicked(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        ESP_LOGI(TAG, "Entering LVGL Widgets Demo...");
        lv_obj_clean(lv_screen_active());
        lv_demo_widgets();
    }
}

/* WiFi / BT 开关：异步下发到 net_infra 控制任务，不阻塞渲染 */
static void on_wifi_switch_changed(lv_event_t *e)
{
    const bool on = lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED);
    ESP_LOGI(TAG, "WiFi switch -> %s", on ? "on" : "off");
    net_infra_wifi_set(on);
}

static void on_bt_switch_changed(lv_event_t *e)
{
    const bool on = lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED);
    ESP_LOGI(TAG, "BT switch -> %s", on ? "on" : "off");
    net_infra_bt_set(on);
}

/* 首页开关组：标签 + switch，默认关闭（unchecked 即 LVGL 默认态） */
static lv_obj_t *create_labeled_switch(lv_obj_t *parent, const char *text,
                                       int32_t x_ofs, lv_event_cb_t cb)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_align(label, LV_ALIGN_CENTER, x_ofs, 112);

    lv_obj_t *sw = lv_switch_create(parent);
    lv_obj_set_size(sw, 70, 36);
    lv_obj_align(sw, LV_ALIGN_CENTER, x_ofs, 145);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return sw;
}

static void create_demo_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B132B), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    /* 在 460x460 屏幕中央画一个圆环边框以验证四边与对齐 */
    lv_obj_t *ring = lv_obj_create(scr);
    lv_obj_set_size(ring, 420, 420);
    lv_obj_center(ring);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_color(ring, lv_color_hex(0x3A86FF), LV_PART_MAIN);
    lv_obj_set_style_border_width(ring, 4, LV_PART_MAIN);
    /* 取消圆环默认的可滚动属性，避免干扰触摸体验 */
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE);

    /* 提示文字（稍微往上偏移一点，给下方按钮留出空间） */
    lv_obj_t *label = lv_label_create(scr);
    lv_label_set_text(label, "ESP32-S31\nCO5300 460x460\nLVGL v9 Ready!");
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_align(label, LV_ALIGN_CENTER, 0, -45);

    /* 3. 创建进入 Widgets Demo 的按钮 */
    lv_obj_t *btn = lv_button_create(scr);
    lv_obj_set_size(btn, 210, 56);
    lv_obj_align(btn, LV_ALIGN_CENTER, 0, 55);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, LV_PART_MAIN); // 胶囊圆角，契合圆形表盘
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x3A86FF), LV_PART_MAIN);
    lv_obj_add_event_cb(btn, on_enter_widgets_btn_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *btn_label = lv_label_create(btn);
    lv_label_set_text(btn_label, "Widgets Demo");
    lv_obj_set_style_text_color(btn_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_center(btn_label);

    /* 4. WiFi / BT 开关（默认关闭；开启后 net_infra 日志可见状态） */
    create_labeled_switch(scr, "WiFi", -80, on_wifi_switch_changed);
    create_labeled_switch(scr, "Bluetooth", 80, on_bt_switch_changed);
}

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "Free Internal SRAM: %d bytes, Free PSRAM: %d bytes",
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    /* 0. 无线基础设施先于 LVGL 建好（NVS/netif/控制任务）；WiFi/BT 默认
          关闭，首页开关按需初始化，关闭时回收内部 RAM（见 net_infra.c） */
    net_infra_init();

    /* 1. 先初始化 LVGL 端口（创建 s_disp 实例，供 display_init 注册 DMA 回调上下文） */
    lvgl_port_init();

    /* 2. 初始化 QSPI AMOLED 面板（此时亮度为 0，全黑防闪屏） */
    esp_lcd_panel_handle_t panel = display_init();

    /* 3. 绑定面板句柄并启动 LVGL 守护任务 */
    lvgl_port_start(panel);

    /* 4. 触摸：异步初始化（含 400ms 复位），就绪后由回调接入 LVGL */
    touch_init();
    touch_register_ready_cb(on_touch_ready, NULL);

    /* 5. 在持有 LVGL 锁的情况下构建首帧 UI、立即刷新并点亮屏幕 */
    if (lvgl_port_lock(0)) {
        create_demo_ui();

        /* 强制同步刷出首帧，确保面板 GRAM 已有画面数据 */
        lv_refr_now(NULL);

        /* 恢复默认最大亮度（0xFF），防止白屏闪烁且保证 SPI 总线互斥 */
        ESP_ERROR_CHECK(display_set_brightness(DISPLAY_BRIGHTNESS_DEFAULT));

        lvgl_port_unlock();
    }

    ESP_LOGI(TAG, "UI initialized and backlight turned on.");
}