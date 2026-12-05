/**
 * @file assets.h
 * @brief 只读 UI 资源（目前是中日韩字体）从 assets 分区零拷贝映射
 *
 * 分区布局：partitions.csv 的 assets（data, subtype 0x40, 8MB @0x410000）。
 * 偏移 0 放一个完整 TTF/OTF（Noto Sans CJK 子集，约 5.9MB）。
 * tools/flash_assets.sh 负责写入；idf.py flash 不会覆盖它。
 */
#pragma once

#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 查找并映射 assets 分区（幂等）。成功后可反复调用 assets_font_get()。
 * 分区不存在/内容不是有效字体时返回错误，调用方应回退内置字体。 */
esp_err_t assets_init(void);

/* 返回字体数据指针与有效字节数（按 sfnt 表目录计算，不含分区尾部空区）。
 * 未初始化或失败时返回 NULL / 0。指针在进程生命周期内有效，勿 free。 */
const void *assets_font_get(size_t *out_size);

/* 从 FPK1 烘焙字体包中按字号（14/16/18/20/24/32）查找对应的 LVGL bin 字体切片。
 * 未找到或分区不是 FPK1 格式时返回 NULL / 0。 */
const void *assets_binfont_get(uint32_t size_px, size_t *out_size);

#ifdef __cplusplus
}
#endif
