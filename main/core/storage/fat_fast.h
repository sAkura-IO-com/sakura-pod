#pragma once

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 扫描期目录索引：FATFS 的 fopen 每次从目录头线性查找，千首目录里
   逐文件 fopen 是 O(n²) 的目录扇区读（实测 ~120ms/文件）。这里对当前
   目录做一次 f_readdir 全量遍历，把 文件名→起始簇/大小 建表（PSRAM），
   之后 fat_fast_open 直接构造 FIL 读取，跳过目录查找。
   仅在扫描任务内串行使用；非扫描路径一律回退普通 fopen。 */
void fat_fast_dir_begin(const char *vfs_dir_path);
void fat_fast_dir_end(void);

/* 命中当前索引时返回 funopen 包装的 FILE*（fclose 释放）；
   未命中/无索引返回 NULL，调用方回退 fopen。 */
FILE *fat_fast_open(const char *full_path);

#ifdef __cplusplus
}
#endif