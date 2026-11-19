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

static lv_font_t *s_content;

void ui_font_init(void)
{
    if (s_content != NULL) {
        return;
    }
    if (assets_init() != ESP_OK) {
        ESP_LOGW(TAG, "assets partition unavailable, dynamic content font off");
        return;
    }
    size_t len = 0;
    const void *data = assets_font_get(&len);
    if (data == NULL || len == 0) {
        return;
    }
    /* 256 个字形缓存：一屏歌词/歌名约 150 字，减少滚动时的重复栅格化 */
    s_content = lv_tiny_ttf_create_data_ex(data, len, 24,
                                           LV_FONT_KERNING_NONE, 256);
    if (s_content == NULL) {
        ESP_LOGW(TAG, "TinyTTF create failed (assets %u B)", (unsigned)len);
        return;
    }
    s_content->fallback = (lv_font_t *)&lv_font_montserrat_24;
    ESP_LOGI(TAG, "content font ready (TinyTTF %u B, cache 256)",
             (unsigned)len);
}

lv_font_t *ui_font_display(void)
{
    return (lv_font_t *)&font_ui_display;
}

lv_font_t *ui_font_title(void)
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
    return s_content;
}
