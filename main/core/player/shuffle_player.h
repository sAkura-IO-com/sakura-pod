#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 无限确定性随机播放列表（分块 + 确定性洗牌）
 *  否则退回 uint32_t */

/** 初始化随机列表（分配块缓存并记录歌曲总数） */
esp_err_t shuffle_player_init(uint32_t count);

/** @brief 释放块缓存（可重复调用） */
void shuffle_player_deinit(void);

/** 逻辑位置 → 原列表歌曲下标（GetIndexAt） */
int32_t shuffle_player_get_index_at(uint64_t position);

/** 在指定块内查找目标歌曲的偏移（用于"重新随机并定位到指定歌曲"） */
int32_t shuffle_player_find_in_block(uint64_t block_index, uint32_t global);

/** 生成一个随机的起始逻辑位置（建议在"重新开始随机播放"时调用） */
uint64_t shuffle_player_random_start(void);

#ifdef __cplusplus
}
#endif
