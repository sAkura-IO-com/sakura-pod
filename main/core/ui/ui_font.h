/**
 * @file ui_font.h
 * @brief UI 语义字号（2bpp 预烘焙位图字体，数据在 flash，渲染走 LVGL fmt_txt 快路径）
 *
 * 字号：display 160 / title 32 / body 24 / caption 20。
 * 生成脚本见 tools/gen_ui_fonts.sh；字符集覆盖当前 UI 的全部文案。
 * 动态正文（将来的小说）再单独用 TinyTTF，不占用系统 UI 的渲染路径。
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_font_init(void);
void ui_font_init_fallback(void);

lv_font_t *ui_font_display(void);   /* 112px：表盘时间 */
lv_font_t *ui_font_title(void);     /* 32px：页面标题/瓷砖主文字 */

/* 32px：菜单/列表主标题（设置页「关于本机」、应用列表应用名等）。
 * 全局统一使用这个语义字体，不要用 ui_font_body() 代替。 */
lv_font_t *ui_font_row_title(void);

lv_font_t *ui_font_body(void);      /* 24px：正文/列表/设置项 */
lv_font_t *ui_font_caption(void);   /* 20px：次要信息（最小字号） */

/* 动态内容字体（歌曲名/小说等）：assets 分区 Noto CJK 的 TinyTTF。
 * ⚠ 只给确实可能缺字的动态文本用；不要设置成系统字体的全局 fallback，
 *   否则 LV_SYMBOL 图标也会走运行时栅格化，帧率会明显下降。
 * assets 不可用时返回 NULL。 */
lv_font_t *ui_font_content(void);

/* 32px 动态内容标题（TinyTTF，缺字回退 Montserrat 32）：音乐首页歌名 */
lv_font_t *ui_font_content_title(void);

/* 20px 动态内容小字（作者/次要信息，TinyTTF 缺字回退） */
lv_font_t *ui_font_content_small(void);

/* 小说专用预烘焙中文字体（dict 分区 binfont，24px；失败回退 content）。
 * 长篇正文用它避免 TinyTTF 运行时栅格化卡顿。 */
lv_font_t *ui_font_novel(void);

#ifdef __cplusplus
}
#endif
