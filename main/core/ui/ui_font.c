/**
 * @file ui_font.c
 * @brief 系统 UI 字体 + 独立动态内容字体
 *
 * 系统 UI 用 lv_font_conv 预烘焙的 2bpp 位图字体（20/24/32/160px），
 * 渲染快、零运行时栅格化，fallback 保持生成时的 Montserrat（负责
 * LV_SYMBOL_* 图标）。
 *
 * 歌曲名/小说等动态文本可能包含预烘焙字符集之外的假名/韩文/生僻字，
 * 使用独立的 TinyTTF 字体（assets 分区的 Noto CJK 子集）：
 *   · 只有显式设置该字体的控件才走运行时栅格化；
 *   · 不要把它接到系统字体的 fallback 上——那样连图标都会缺字回退，
 *     实测会让全屏滚动帧率明显下降。
 */
#include "core/ui/ui_font.h"

#include "core/storage/assets.h"
#include "esp_log.h"

static const char *TAG = "ui_font";

LV_FONT_DECLARE(font_ui_display);
LV_FONT_DECLARE(font_ui_32);
LV_FONT_DECLARE(font_ui_24);
LV_FONT_DECLARE(font_ui_20);
LV_FONT_DECLARE(font_ui_content_24);
LV_FONT_DECLARE(font_ui_content_20);

static lv_font_t *s_bin_14;
static lv_font_t *s_bin_16;
static lv_font_t *s_bin_20;
static lv_font_t *s_bin_24;
static lv_font_t s_content_baked;
static lv_font_t s_content_baked_20;
static bool s_has_baked;
static bool s_fallback_inited;

void ui_font_init(void)
{
    if (s_has_baked) {
        return;
    }
    memcpy(&s_content_baked, &font_ui_content_24, sizeof(lv_font_t));
    s_content_baked.fallback = (lv_font_t *)&lv_font_montserrat_24;
    memcpy(&s_content_baked_20, &font_ui_content_20, sizeof(lv_font_t));
    s_content_baked_20.fallback = (lv_font_t *)&lv_font_montserrat_20;
    s_has_baked = true;
    ESP_LOGI(TAG, "bitmap fonts ready: 160/32/24/20px + content 24/20px");
}

static lv_font_t *load_bin_font(uint32_t size_px, const lv_font_t *fallback)
{
    size_t len = 0;
    const void *data = assets_binfont_get(size_px, &len);
    if (data == NULL || len == 0) {
        return NULL;
    }
    lv_font_t *f = lv_binfont_create_from_buffer((void *)data, (uint32_t)len);
    if (f != NULL && fallback != NULL) {
        f->fallback = (lv_font_t *)fallback;
    }
    return f;
}

void ui_font_init_fallback(void)
{
    if (s_fallback_inited) {
        return;
    }
    s_fallback_inited = true;
    if (assets_init() != ESP_OK) {
        ESP_LOGW(TAG, "assets partition unavailable, baked novel fonts off");
    } else {
        /* 只加载 14/16/20/24px（约 3.4MB），省去 18/32px 释放 ~3.7MB PSRAM */
        s_bin_14 = load_bin_font(14, &lv_font_montserrat_14);
        s_bin_16 = load_bin_font(16, &lv_font_montserrat_16);
        s_bin_20 = load_bin_font(20, &lv_font_montserrat_20);
        s_bin_24 = load_bin_font(24, &lv_font_montserrat_24);
        ESP_LOGI(TAG, "baked binfonts loaded: 14=%d 16=%d 20=%d 24=%d",
                 s_bin_14 != NULL, s_bin_16 != NULL,
                 s_bin_20 != NULL, s_bin_24 != NULL);
    }

    s_content_baked.fallback = (s_bin_24 != NULL)
                                   ? s_bin_24
                                   : (lv_font_t *)&lv_font_montserrat_24;
    s_content_baked_20.fallback = (s_bin_20 != NULL)
                                      ? s_bin_20
                                      : (lv_font_t *)&lv_font_montserrat_20;
}

void ui_font_release_novel(void)
{
    if (s_bin_14 != NULL) {
        lv_binfont_destroy(s_bin_14);
        s_bin_14 = NULL;
    }
    if (s_bin_16 != NULL) {
        lv_binfont_destroy(s_bin_16);
        s_bin_16 = NULL;
    }
    if (s_bin_20 != NULL) {
        lv_binfont_destroy(s_bin_20);
        s_bin_20 = NULL;
    }
    if (s_bin_24 != NULL) {
        lv_binfont_destroy(s_bin_24);
        s_bin_24 = NULL;
    }
    s_content_baked.fallback = (lv_font_t *)&lv_font_montserrat_24;
    s_content_baked_20.fallback = (lv_font_t *)&lv_font_montserrat_20;
    ESP_LOGI(TAG, "content fonts released for TH08");
}

void ui_font_restore_novel(void)
{
    if (!s_fallback_inited) {
        return;
    }
    if (s_bin_14 == NULL) {
        s_bin_14 = load_bin_font(14, &lv_font_montserrat_14);
    }
    if (s_bin_16 == NULL) {
        s_bin_16 = load_bin_font(16, &lv_font_montserrat_16);
    }
    if (s_bin_20 == NULL) {
        s_bin_20 = load_bin_font(20, &lv_font_montserrat_20);
    }
    if (s_bin_24 == NULL) {
        s_bin_24 = load_bin_font(24, &lv_font_montserrat_24);
    }
    s_content_baked.fallback = (s_bin_24 != NULL) ? s_bin_24
                                                   : (lv_font_t *)&lv_font_montserrat_24;
    s_content_baked_20.fallback = (s_bin_20 != NULL) ? s_bin_20
                                                      : (lv_font_t *)&lv_font_montserrat_20;
    ESP_LOGI(TAG, "content fonts restored: 14=%d 16=%d 20=%d 24=%d",
             s_bin_14 != NULL, s_bin_16 != NULL, s_bin_20 != NULL,
             s_bin_24 != NULL);
}

lv_font_t *ui_font_display(void)
{
    return (lv_font_t *)&font_ui_display;
}

lv_font_t *ui_font_title(void)
{
    return (lv_font_t *)&font_ui_32;
}

lv_font_t *ui_font_row_title(void)
{
    return (lv_font_t *)&font_ui_32;
}

lv_font_t *ui_font_body(void)
{
    return (lv_font_t *)&font_ui_24;
}

lv_font_t *ui_font_caption(void)
{
    return (lv_font_t *)&font_ui_20;
}

lv_font_t *ui_font_content(void)
{
    if (s_bin_24 != NULL) {
        return s_bin_24;
    }
    return s_has_baked ? &s_content_baked : ui_font_body();
}

lv_font_t *ui_font_content_small(void)
{
    if (s_bin_20 != NULL) {
        return s_bin_20;
    }
    return s_has_baked ? &s_content_baked_20 : ui_font_caption();
}

lv_font_t *ui_font_content_title(void)
{
    if (s_bin_24 != NULL) {
        return s_bin_24;
    }
    return ui_font_title();
}

lv_font_t *ui_font_novel_tag(void)
{
    return s_bin_14 != NULL ? s_bin_14 : ui_font_content_small();
}

lv_font_t *ui_font_novel_sub(void)
{
    return s_bin_16 != NULL ? s_bin_16 : ui_font_content_small();
}

lv_font_t *ui_font_novel_chapter(void)
{
    return s_bin_16 != NULL ? s_bin_16 : ui_font_content_small();
}

lv_font_t *ui_font_novel_title(void)
{
    return ui_font_content_small();
}

lv_font_t *ui_font_novel_body(void)
{
    return ui_font_content();
}
