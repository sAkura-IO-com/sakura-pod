/**
 * @file translit.h
 * @brief 曲库首字母：英文/日文假名/韩文/汉字读音 → A-Z（26 = #）
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TRANSLIT_OTHER 26

/* 返回 0..25 (A..Z) 或 26 (#) */
uint8_t translit_first_letter(const char *utf8);

#ifdef __cplusplus
}
#endif
