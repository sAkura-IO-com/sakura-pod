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

/* TH08 等独占内存的应用启动前释放小说专用 14/16px 字体；退出后恢复。 */
void ui_font_release_novel(void);
void ui_font_restore_novel(void);

lv_font_t *ui_font_display(void);   /* 112px：表盘时间 */
lv_font_t *ui_font_title(void);     /* 32px：页面标题/瓷砖主文字 */

/* 32px：菜单/列表主标题（设置页「关于本机」、应用列表应用名等）。
 * 全局统一使用这个语义字体，不要用 ui_font_body() 代替。 */
lv_font_t *ui_font_row_title(void);

lv_font_t *ui_font_body(void);      /* 24px：正文/列表/设置项 */
lv_font_t *ui_font_caption(void);   /* 20px：次要信息（最小字号） */

/* 动态内容字体（歌曲名/小说等）：assets 分区预烘焙位图字体，无 TinyTTF。
 * 缺字回退同字号 Montserrat（保留 LV_SYMBOL_* 图标）。 */
lv_font_t *ui_font_content(void);

/* 32px 动态内容标题：音乐首页歌名 */
lv_font_t *ui_font_content_title(void);

/* 20px 动态内容小字（作者/次要信息） */
lv_font_t *ui_font_content_small(void);

/* 小说专用语义字号（均使用 assets 分区大范围 2bpp 烘焙位图字体）：
 * 14px 标签/进度、16px 简介、18px 章节标题、20px 列表书名/详情正文、24px 阅读正文 */
lv_font_t *ui_font_novel_tag(void);
lv_font_t *ui_font_novel_sub(void);
lv_font_t *ui_font_novel_chapter(void);
lv_font_t *ui_font_novel_title(void);
lv_font_t *ui_font_novel_body(void);

#ifdef __cplusplus
}
#endif
