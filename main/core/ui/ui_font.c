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
#include "core/storage/novel_font.h"
#include "esp_log.h"

static const char *TAG = "ui_font";

LV_FONT_DECLARE(font_ui_display);
LV_FONT_DECLARE(font_ui_32);
LV_FONT_DECLARE(font_ui_24);
LV_FONT_DECLARE(font_ui_20);
LV_FONT_DECLARE(font_ui_content_24);
LV_FONT_DECLARE(font_ui_content_20);

static lv_font_t *s_content_ttf;
static lv_font_t *s_content_ttf_32;
static lv_font_t *s_content_ttf_20;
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

void ui_font_init_fallback(void)
{
    if (s_fallback_inited) {
        return;
    }
    s_fallback_inited = true;
    if (assets_init() != ESP_OK) {
        ESP_LOGW(TAG, "assets partition unavailable, rare-glyph fallback off");
    } else {
        size_t len = 0;
        const void *data = assets_font_get(&len);
        if (data != NULL && len > 0) {
            /* 只作为烘焙内容字体的缺字回退：常见歌名字符走位图，生僻字才走
               TinyTTF，避免整页运行时栅格化拖慢滚动。 */
            s_content_ttf = lv_tiny_ttf_create_data_ex(
                data, len, 24, LV_FONT_KERNING_NONE, 256);
            if (s_content_ttf != NULL) {
                s_content_ttf->fallback = (lv_font_t *)&lv_font_montserrat_24;
                s_content_ttf_32 = lv_tiny_ttf_create_data_ex(
                    data, len, 32, LV_FONT_KERNING_NONE, 256);
                if (s_content_ttf_32 != NULL) {
                    s_content_ttf_32->fallback =
                        (lv_font_t *)&lv_font_montserrat_32;
                }
                s_content_ttf_20 = lv_tiny_ttf_create_data_ex(
                    data, len, 20, LV_FONT_KERNING_NONE, 256);
                if (s_content_ttf_20 != NULL) {
                    s_content_ttf_20->fallback =
                        (lv_font_t *)&lv_font_montserrat_20;
                }
                ESP_LOGI(TAG, "rare-glyph fallback ready (TinyTTF %u B)",
                         (unsigned)len);
            } else {
                ESP_LOGW(TAG, "TinyTTF create failed (assets %u B)",
                         (unsigned)len);
            }
        }
    }

    s_content_baked.fallback = (s_content_ttf != NULL)
                                   ? s_content_ttf
                                   : (lv_font_t *)&lv_font_montserrat_24;
    s_content_baked_20.fallback = (s_content_ttf_20 != NULL)
                                      ? s_content_ttf_20
                                      : (lv_font_t *)&lv_font_montserrat_20;
    ESP_LOGI(TAG, "rare-glyph fallback ready=%s",
             s_content_ttf != NULL ? "yes" : "no");

    /* 预加载小说专用 binfont（dict 分区），log 成功/失败便于真机排查 */
    (void)novel_font_get();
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
    if (s_has_baked) {
        return &s_content_baked;
    }
    return s_content_ttf;
}

lv_font_t *ui_font_content_small(void)
{
    if (s_has_baked) {
        return &s_content_baked_20;
    }
    if (s_content_ttf_20 != NULL) {
        return s_content_ttf_20;
    }
    return ui_font_caption();
}

lv_font_t *ui_font_novel(void)
{
    lv_font_t *f = novel_font_get();
    if (f != NULL) {
        static lv_font_t s_novel_fb;
        static bool fb_done;
        if (!fb_done) {
            /* 回退只到「曲库烘焙字体」，不要再落到 TinyTTF：
             * TinyTTF 运行时栅格化会卡顿，且内存紧张时会报 cache not allocated。 */
            memcpy(&s_novel_fb, &s_content_baked, sizeof(lv_font_t));
            s_novel_fb.fallback = NULL;
            f->fallback = &s_novel_fb;
            fb_done = true;
        }
        return f;
    }
    return ui_font_content();
}

lv_font_t *ui_font_content_title(void)
{
    if (s_content_ttf_32 != NULL) {
        return s_content_ttf_32;
    }
    if (s_has_baked) {
        return &s_content_baked;
    }
    return ui_font_title();
}
