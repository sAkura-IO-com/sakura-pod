/**
 * @file ui_app.c
 * @brief 应用入口注册表实现
 */
#include "core/ui/ui_app.h"

#include "core/ui/apps/app_about.h"
#include "core/ui/apps/app_screen.h"
#include "core/ui/apps/app_wifi.h"
#include "core/ui/apps/app_settings.h"
#include "core/ui/apps/app_novel.h"
#include "core/ui/apps/app_keys.h"
#include "core/ui/apps/app_th08.h"
#include "core/storage/config_store.h"

#include <string.h>

static const ui_app_entry_t k_apps[] = {
    { "settings", "设置", LV_SYMBOL_SETTINGS, 0x3B82F6, 0x06B6D4,
      &app_settings_page_desc },
    { "about", "关于", LV_SYMBOL_LIST, 0x8B5CF6, 0xD946EF,
      &app_about_page_desc },
    { "novel", "小说", LV_SYMBOL_FILE, 0xF59E0B, 0xEF4444, &app_novel_page_desc },
    { "wifi", "WiFi", LV_SYMBOL_WIFI, 0x0EA5E9, 0x06B6D4,
      &app_wifi_page_desc },
    { "screen", "副屏", LV_SYMBOL_VIDEO, 0x0EA5E9, 0x06B6D4,
      &app_screen_page_desc },
    { "keys", "密钥", LV_SYMBOL_DRIVE, 0x10B981, 0x06B6D4,
      &app_keys_page_desc },
    { "files", "文件", LV_SYMBOL_DIRECTORY, 0x6366F1, 0x3B82F6, NULL },
    { "th08", "TH08", LV_SYMBOL_PLAY, 0xEF4444, 0xF59E0B,
      &app_th08_page_desc },
};

static ui_app_layout_t s_layout = UI_APP_LAYOUT_GRID;
static bool s_layout_loaded;

const ui_app_entry_t *ui_apps_all(size_t *count)
{
    if (count != NULL) {
        *count = sizeof(k_apps) / sizeof(k_apps[0]);
    }
    return k_apps;
}

const ui_app_entry_t *ui_app_find(const char *id)
{
    if (id == NULL) {
        return NULL;
    }
    const size_t count = sizeof(k_apps) / sizeof(k_apps[0]);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(k_apps[i].id, id) == 0) {
            return &k_apps[i];
        }
    }
    return NULL;
}

bool ui_app_open(const ui_app_entry_t *app)
{
    if (app == NULL || app->page == NULL) {
        return false;
    }
    return ui_page_open(app->page, NULL) != NULL;
}

ui_app_layout_t ui_app_layout(void)
{
    if (!s_layout_loaded) {
        s_layout_loaded = true;
        s_layout = (config_store_get_app_layout() == CONFIG_STORE_APP_LAYOUT_LIST)
                       ? UI_APP_LAYOUT_LIST
                       : UI_APP_LAYOUT_GRID;
    }
    return s_layout;
}

void ui_app_set_layout(ui_app_layout_t layout)
{
    s_layout = (layout == UI_APP_LAYOUT_LIST) ? UI_APP_LAYOUT_LIST
                                              : UI_APP_LAYOUT_GRID;
    s_layout_loaded = true;
    config_store_set_app_layout(s_layout == UI_APP_LAYOUT_LIST
                                    ? CONFIG_STORE_APP_LAYOUT_LIST
                                    : CONFIG_STORE_APP_LAYOUT_GRID);
}
