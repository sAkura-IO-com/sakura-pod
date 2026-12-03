/**
 * @file ui_page.h
 * @brief 页面栈：应用页 = screen + 内容容器 + 生命周期回调
 *
 * 页面栈替代旧的单层 ui_nav：
 *  - push 从右侧滑入，pop 向右滑出；
 *  - 每层独立 lv_screen，退出时自动删除；
 *  - 自动挂“左边缘右滑返回”，页面内不需要返回按钮；
 *  - 页面只依赖 ui_page/ui_widget/ui_theme，不碰硬件驱动。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_page ui_page_t;

typedef void (*ui_page_build_cb_t)(ui_page_t *page, void *arg);

typedef struct {
    const char *id;                 /* 唯一 id（应用入口用） */
    const char *title;              /* 状态栏标题 */
    ui_page_build_cb_t build;       /* 构建内容（必须非 NULL） */
    void (*on_enter)(ui_page_t *page);
    void (*on_resume)(ui_page_t *page); /* 从子页面返回本页时调用 */
    void (*on_pause)(ui_page_t *page);  /* 打开子页面、本页被覆盖前调用 */
    void (*on_exit)(ui_page_t *page);
    void (*on_destroy)(void *arg);  /* pop 后释放 arg（可为 NULL） */
} ui_page_desc_t;

/* LVGL 锁内、根屏创建后调用一次。 */
void ui_page_init(lv_obj_t *root);

/* 打开一页（push）。失败返回 NULL。 */
ui_page_t *ui_page_open(const ui_page_desc_t *desc, void *arg);

/* 关闭栈顶页（pop）。返回是否真的关闭了。 */
bool ui_page_close(void);

/* 关闭全部应用页，回到根屏。 */
void ui_page_close_all(void);

size_t ui_page_depth(void);
bool ui_page_is_open(void);

/* 页面内容容器（页面代码往这里加控件） */
lv_obj_t *ui_page_content(ui_page_t *page);

/* 页面 screen（极少需要） */
lv_obj_t *ui_page_screen(ui_page_t *page);

/* 栈顶页面标题；根屏返回 NULL。 */
const char *ui_page_current_title(void);

#ifdef __cplusplus
}
#endif
