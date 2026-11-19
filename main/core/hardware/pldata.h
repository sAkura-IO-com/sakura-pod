#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 播放列表数据结构分区（pldata）驱动 */

/** pldata 分区大小（4MB） */
#define PLDATA_PART_SIZE (4U * 1024U * 1024U)

/** Flash 扇区大小（擦除最小单位） */
#define PLDATA_SECTOR_SIZE 0x1000

/** 查找 pldata 分区并缓存句柄（可重复调用） */
esp_err_t pldata_init(void);

/** 获取 pldata 分区大小（字节） */
size_t pldata_get_size(void);

/** 擦除整个 pldata 分区（写新数据前先整体擦除，比较耗时，一次性） */
esp_err_t pldata_erase_all(void);

/** 擦除分区的指定扇区范围 */
esp_err_t pldata_erase_range(uint32_t offset, size_t size);

/** 向分区写入数据（⚠ 目标区域必须是已擦除状态，通常先 erase_all 再整体写） */
esp_err_t pldata_write(uint32_t offset, const void *data, size_t len);

/** @brief 从分区读数据：已映射则 memcpy，否则普通读 */
esp_err_t pldata_read(uint32_t offset, void *dst, size_t len);

/** 把整个分区内存映射到地址空间，只读访问（省 RAM） */
esp_err_t pldata_mmap(const void **out_ptr, size_t *out_size);

/** 解除 pldata 内存映射（写入前会自动调用本函数） */
void pldata_munmap(void);

#ifdef __cplusplus
}
#endif
