/**
 * @file app_music.h
 * @brief 音乐根页面：首页 / 文件夹 / 歌曲 / 播放设置
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 在 parent 上创建音乐 4 页横向容器（首页为系统首页） */
lv_obj_t *music_root_create(lv_obj_t *parent);

/* 回到音乐首页（index 2） */
void music_root_go_home(void);

#ifdef __cplusplus
}
#endif
