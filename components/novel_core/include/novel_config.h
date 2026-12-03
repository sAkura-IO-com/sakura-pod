/**
 * @file novel_config.h
 * @brief 运行时配置：API 基地址与密钥（当前按需求硬编码，来源是本地 secrets 头）
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 服务基地址，例如 https://small-speak.s2kura.tech（不带结尾斜杠） */
const char *novel_config_base_url(void);

/** x-api-key 鉴权 Token */
const char *novel_config_api_key(void);

#ifdef __cplusplus
}
#endif
