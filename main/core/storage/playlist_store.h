#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 播放列表存储（包装 pldata 分区，提供"整体重写 + 头部 commit"语义）
 *  注意：save_playlist 是一次性整写 */

/** 分区中可容纳的最大数据长度（4MB - 1 个头部扇区） */
#define PLAYLIST_STORE_MAX_DATA (PLDATA_PART_SIZE - 0x1000U)

/** 数据区起始偏移（紧跟头部扇区，扇区对齐） */
#define PLAYLIST_STORE_DATA_OFFSET 0x1000U

/** 数据区最大长度按扇区向上取整后的擦除大小（可配合 save 使用） */
#define PLAYLIST_STORE_DATA_ERASE_SZ(len) \
    (((len) + 0x0FFFU) & ~0x0FFFU)

/** 播放列表缓存元信息（与数据同一次 commit 写入头部） */
typedef struct {
    uint64_t card_id;     /* SD 卡 CID 派生 ID（见 sd_card_get_id） */
    uint64_t signature;   /* 曲库指纹（音频文件与 .pl 的路径/大小/mtime 之和） */
    uint32_t file_count;  /* 物理音频文件数（不含 .pl 内引用） */
    uint32_t reserved;    /* 对齐/将来扩展，写 0 */
} playlist_store_meta_t;

/** 判断分区是否有效（读取头部，检查 magic 与长度合法性；快速，不读数据） */
bool playlist_store_is_valid(void);

/** 使分区暂时无效（只擦头部扇区，数据区保留） */
esp_err_t playlist_store_invalidate(void);

/** 一次性整体保存播放列表数据 */
esp_err_t playlist_store_save_playlist(const void *data, size_t len,
                                       const playlist_store_meta_t *meta);

/** 读取播放列表缓存元信息 */
bool playlist_store_get_meta(playlist_store_meta_t *out);

/** 把整个分区内存映射到地址空间，返回只读基址（省 RAM） */
esp_err_t playlist_store_map_to_memory(const void **out_ptr);

/** 读取有效数据的长度（来自头部） */
size_t playlist_store_get_data_len(void);

#ifdef __cplusplus
}
#endif
