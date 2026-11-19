/**
 * @file ui_widget.h
 * @brief 大尺寸组件工厂（所有可点击目标 ≥ 64px，样式来自 ui_theme）
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 单行文本：不换行，超宽由调用方选 marquee */
lv_obj_t *ui_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                   uint32_t color);

/* 段落文本：固定宽度自动换行，高度自适应 */
lv_obj_t *ui_label_wrap(lv_obj_t *parent, const char *text, const lv_font_t *font,
                        uint32_t color, int32_t width);

/* 单行超宽自动循环滚动（要求固定宽度） */
lv_obj_t *ui_label_marquee(lv_obj_t *parent, const char *text,
                           const lv_font_t *font, uint32_t color, int32_t width);

/* 深灰圆角卡片（不可点击） */
lv_obj_t *ui_card(lv_obj_t *parent, int32_t w, int32_t h);

/* 渐变圆形图标：纯控件 + LV_SYMBOL_*，不引入位图资源。
   color_a → color_b 竖向渐变，符号居中。 */
lv_obj_t *ui_icon_circle(lv_obj_t *parent, const char *symbol, int32_t dia,
                         uint32_t color_a, uint32_t color_b,
                         const lv_font_t *font);

/* 可点击瓷砖（按下变亮） */
lv_obj_t *ui_tile(lv_obj_t *parent, int32_t w, int32_t h, lv_event_cb_t cb);

/* 设置列表行：88 高、整行可点、flex 左右分布 */
lv_obj_t *ui_row(lv_obj_t *parent, lv_event_cb_t cb);

/* 胶囊按钮（min 96×64） */
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, int32_t w, int32_t h,
                    lv_event_cb_t cb);

/* 大号滑杆（高度默认 UI_SLIDER_H） */
lv_obj_t *ui_slider(lv_obj_t *parent, int32_t w, int32_t min, int32_t max,
                    int32_t value, lv_event_cb_t cb);

/* 大号开关 */
lv_obj_t *ui_switch(lv_obj_t *parent, bool checked, lv_event_cb_t cb);

/* 分页圆点：返回容器；ui_dots_set 更新高亮 */
lv_obj_t *ui_dots(lv_obj_t *parent, uint32_t count);
void ui_dots_set(lv_obj_t *dots, uint32_t active);

#ifdef __cplusplus
}
#endif
