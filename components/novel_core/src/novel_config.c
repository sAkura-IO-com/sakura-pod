/**
 * @file novel_config.c
 * @brief 读取编译期默认配置。
 *
 * 真实的 BASE/TOKEN 放在 novel_secrets.h（已加入 .gitignore，不入库）。
 * 若该文件不存在（例如他人 clone 后未配置），退化为占位值，功能可用但鉴权会失败。
 */
#include "novel_config.h"

#if __has_include("novel_secrets.h")
#include "novel_secrets.h"
#endif

#ifndef NOVEL_API_BASE_URL
#define NOVEL_API_BASE_URL "https://small-speak.s2kura.tech"
#endif

#ifndef NOVEL_API_TOKEN
#define NOVEL_API_TOKEN ""
#endif

const char *novel_config_base_url(void)
{
    return NOVEL_API_BASE_URL;
}

const char *novel_config_api_key(void)
{
    return NOVEL_API_TOKEN;
}
