/**
 * @file pod_ui.c
 * @brief UI 统一接口实现
 */
#include "core/api/pod_ui.h"

#include "core/api/pod_audio.h"
#include "core/ui/ui_app.h"
#include "core/ui/ui_status_bar.h"
#include "core/ui/ui_toast.h"

void pod_ui_toast(const char *text)
{
    ui_toast_show(text);
}

void pod_ui_toast_ms(const char *text, uint32_t ms)
{
    ui_toast_show_ms(text, ms);
}

bool pod_ui_open_app(const char *app_id)
{
    return ui_app_open(ui_app_find(app_id));
}

void pod_ui_set_volume_overlay(bool show)
{
    if (show) {
        ui_status_bar_flash_volume(pod_audio_volume());
    }
}
