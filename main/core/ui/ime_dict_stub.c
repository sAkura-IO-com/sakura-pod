/**
 * @file ime_dict_stub.c
 * @brief 为 lvgl_pinyin_ime 提供「内嵌字典回退」的空符号。
 *
 * 组件在分区模式下仍会把内嵌字典作为 fallback 引用（_binary_dict_pinyin_dat_*），
 * 但我们把系统词典放在独立 dict 分区、不内嵌进 app（省 1MB flash）。这里提供
 * 一对空的起止符号以满足链接；分区有效时该 fallback 不会被使用（partition 正常
 * 加载即返回）。若分区损坏，回退会因字典头部非法而安全失败并打印告警。
 */
#include <stdint.h>

const uint8_t _binary_dict_pinyin_dat_start[16] = {0};
const uint8_t _binary_dict_pinyin_dat_end[16] = {0};
