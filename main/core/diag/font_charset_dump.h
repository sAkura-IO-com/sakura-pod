/**
 * @file font_charset_dump.h
 * @brief 调试：导出当前播放列表实际使用的字符集（用于生成烘焙字体）
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 读取已保存的播放列表，按 UTF-8 字符去重后分块打印 CHARSET 日志。 */
void font_charset_dump(void);

#ifdef __cplusplus
}
#endif
