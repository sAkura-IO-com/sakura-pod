/**
 * @file app_music.h
 * @brief 音乐根页面：首页 / 文件夹 / 歌曲 / 播放设置
 */
#pragma once

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 在 parent 上创建音乐 4 页横向容器（首页为系统首页） */
lv_obj_t *music_root_create(lv_obj_t *parent);

/* 回到音乐首页（index 2） */
void music_root_go_home(void);

/* SD 挂载后启动曲库加载。 */
void music_library_start(void);

/* 关机屏障：永久阻止新的后台 SD 读取并等待在途读取结束（扫描/封面）。
 * 超时返回 ESP_ERR_TIMEOUT，调用方必须保留 SD 挂载；屏障不随失败解除。 */
esp_err_t music_background_quiesce(uint32_t timeout_ms);

/* 取消关机时解除后台读取屏障 */
void music_background_resume(void);

/* 释放封面缓存（保留当前显示帧）；TH08 启动前调用。 */
void music_release_covers(void);

#ifdef __cplusplus
}
#endif
