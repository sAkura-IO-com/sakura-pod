/**
 * @file ui_gesture.h
 * @brief 唯一的触摸手势仲裁器：横向翻页 / 纵向抽屉 / 左边缘返回 / 点击抑制
 *
 * 设计原则：
 *  - 同一时刻只有一个手势模式消费触摸，绝不出现两套监听互相堵死；
 *  - 挂载对象只声明“我能做什么”，具体方向在第一次 PRESSING 时统一仲裁；
 *  - 松手判定一律用按压原点位移 + 速度，不用重锚点；
 *  - 横向翻页跟手位置夹在 ±1 页内，绝不因为甩得快而跳过中间页；
 *  - 任何模式一旦确立就置 did_drag，控件的 CLICKED 回调据此抑制误触。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_drawer ui_drawer_t;

/** 初始化（LVGL 锁内，root = 根 screen）。清空所有注册与状态。 */
void ui_gesture_init(lv_obj_t *root);

/* ----------------------------- 横向分页 ----------------------------- */

/**
 * 把 pager 交给手势仲裁器接管横向翻页。
 * pager 会被设置成 scroll_dir=NONE（禁止 LVGL 原生滚动），拖拽由本模块
 * 通过 lv_obj_scroll_to_x 驱动。
 */
void ui_gesture_attach_pager(lv_obj_t *pager, int32_t page_w, uint32_t page_count);

/** 程序化翻页（0 基），供自动演示/应用调用。 */
void ui_gesture_pager_scroll_to(uint32_t page, bool anim);

/* 音乐首页容器：无动画整页切换 / 只允许指定页上下拉抽屉 / 页变化回调 */
void ui_gesture_pager_set_instant(bool instant);
void ui_gesture_pager_set_drawer_page(int32_t page);
void ui_gesture_pager_set_page_cb(void (*cb)(uint32_t page, void *ctx),
                                  void *ctx);

/* ------------------------------ 抽屉 ------------------------------- */

/**
 * 注册一个纵向抽屉。
 * @param screen   收起时面板所在的 screen
 * @param panel    screen 内的全屏面板（拖拽期会临时 reparent 到主屏）
 * @param closed_y 收起时相对主屏的 y：顶部下拉页为 -H，底部上滑页为 +H
 */
ui_drawer_t *ui_gesture_drawer_create(lv_obj_t *screen, lv_obj_t *panel,
                                      int32_t closed_y);

/** 首次展开前构建抽屉内容（LVGL 锁内）。 */
void ui_gesture_drawer_set_ensure(ui_drawer_t *d, void (*ensure)(void *ctx),
                                  void *ctx);

/** 绑定“打开”触发区（主屏上的对象，例如首页 pager / 状态栏） */
void ui_gesture_drawer_bind_open(ui_drawer_t *d, lv_obj_t *obj);

/** 绑定“关闭”触发区（抽屉面板自身） */
void ui_gesture_drawer_bind_close(ui_drawer_t *d, lv_obj_t *obj);

/** 程序化打开/关闭（带动画）。打开后 active screen 切到抽屉 screen。 */
void ui_gesture_drawer_show(ui_drawer_t *d);
void ui_gesture_drawer_hide(ui_drawer_t *d);

/** 当前是否停在该抽屉（screen 已加载） */
bool ui_gesture_drawer_is_open(const ui_drawer_t *d);

/** 当前正在展开的抽屉（没有则 NULL） */
ui_drawer_t *ui_gesture_open_drawer(void);

/** 收起当前打开的抽屉（无则无操作） */
void ui_gesture_close_open_drawer(void);

/* ---------------------------- 边缘返回 ---------------------------- */

/**
 * 给页面 screen 挂“从屏幕左边缘向右滑 = 返回”。
 * 回调返回 true 表示已处理（通常内部执行 ui_page_close）。
 */
void ui_gesture_attach_edge_back(lv_obj_t *screen, bool (*cb)(void *ctx), void *ctx);
void ui_gesture_detach_edge_back(lv_obj_t *screen);

/* ------------------------------ 状态 ------------------------------ */

/** 是否有手势正在进行（拖拽或吸附动画） */
bool ui_gesture_is_active(void);

/** 当前手势是否已确立为纵向抽屉拖动。 */
bool ui_gesture_is_vertical_drag(void);

/** 本次按压是否以纵向位移为主；供滑块等连续控件判断回滚。 */
bool ui_gesture_is_vertical_motion(void);

/** 本次按压是否已确立为拖拽（供 CLICKED 抑制误触；下一次 PRESSED 清零） */
bool ui_gesture_did_drag(void);

/** 立即收尾当前手势（息屏/亮屏/页面切换前调用，防半开卡住） */
void ui_gesture_force_finish(void);

/** 递归给 obj 及其后代加 EVENT_BUBBLE，让页面内的按压冒泡到 screen。 */
void ui_gesture_bubble_events(lv_obj_t *obj);

/** 给页面/容器挂点击位移探针，必须在其内容构建完成后调用。 */
void ui_gesture_attach_click_guard(lv_obj_t *obj);

/** 当前 CLICKED 是否允许执行；非指针输入与正常点击均放行。 */
bool ui_gesture_click_allowed(lv_event_t *e);

/** 不依赖事件对象的手势判定，供 VALUE_CHANGED 等无 indev 的事件使用。 */
bool ui_gesture_click_allowed_now(void);

#ifdef __cplusplus
}
#endif
