/**
 * @file pod_config.c
 * @brief 应用配置持久化接口实现（包装 config_store）
 */
#include "core/api/pod_config.h"

#include "core/storage/config_store.h"

bool pod_config_has(const char *key)
{
    return config_store_has(key);
}

int32_t pod_config_get_int(const char *key, int32_t def)
{
    int32_t v = def;
    config_store_get_int(key, &v, def);
    return v;
}

void pod_config_set_int(const char *key, int32_t value)
{
    config_store_set_int(key, value);
}

bool pod_config_get_bool(const char *key, bool def)
{
    return config_store_get_bool(key, def);
}

void pod_config_set_bool(const char *key, bool value)
{
    config_store_set_bool(key, value);
}

bool pod_config_get_str(const char *key, char *out, size_t len,
                        const char *def)
{
    return config_store_get_str(key, out, len, def);
}

void pod_config_set_str(const char *key, const char *value)
{
    config_store_set_str(key, value);
}

esp_err_t pod_config_get_blob(const char *key, void *out, size_t *len)
{
    return config_store_get_blob(key, out, len) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

void pod_config_set_blob(const char *key, const void *data, size_t len)
{
    config_store_set_blob(key, data, len);
}

void pod_config_erase(const char *key)
{
    config_store_erase(key);
}
