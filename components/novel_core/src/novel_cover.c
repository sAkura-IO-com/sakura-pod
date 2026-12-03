/**
 * @file novel_cover.c
 * @brief 封面缓存/下载：优先走后端 /api/cover 转 JPEG，失败回退直连。
 */
#include "novel_cover.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "novel_cache.h"
#include "novel_config.h"
#include "novel_http.h"
#include "novel_log.h"

static const char *TAG = "novel_cover";

static void build_headers(const char *url, char *out, size_t cap)
{
    char origin[256] = "";
    const char *p = strstr(url, "://");
    if (p != NULL) {
        p = strchr(p + 3, '/');
        size_t n = p != NULL ? (size_t)(p - url) : strlen(url);
        if (n < sizeof(origin)) {
            memcpy(origin, url, n);
            origin[n] = '\0';
        }
    }
    snprintf(out, cap,
             "User-Agent: Mozilla/5.0 (Linux; Android 10) AppleWebKit/537.36\r\n"
             "Referer: %s/\r\n",
             origin[0] ? origin : url);
}

static void url_encode(const char *in, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 4 < cap; p++) {
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
            (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.' || *p == '~') {
            out[o++] = (char)*p;
        } else {
            out[o++] = '%';
            out[o++] = hex[*p >> 4];
            out[o++] = hex[*p & 0x0F];
        }
    }
    out[o] = '\0';
}

static int cover_rel(const char *url, char *rel, size_t cap)
{
    char *id = novel_id_hex("cover", url);
    if (id == NULL) {
        return -1;
    }
    snprintf(rel, cap, "cv_%s.jpg", id);
    free(id);
    return 0;
}

static int download_cover(const char *cover_url, void **out, size_t *len)
{
    char headers[512];
    build_headers(cover_url, headers, sizeof(headers));

    /* 1) 优先走后端转码：/api/cover?url=<encoded> -> JPEG */
    const char *base = novel_config_base_url();
    if (base != NULL && base[0] != '\0') {
        char enc[800];
        char proxy[1200];
        url_encode(cover_url, enc, sizeof(enc));
        snprintf(proxy, sizeof(proxy), "%s/api/cover?url=%s", base, enc);
        char *body = NULL;
        size_t blen = 0;
        int status = 0;
        esp_err_t err = novel_http_get(proxy, novel_config_api_key(), NULL, &body,
                                       &blen, &status, 15000);
        if (err == ESP_OK && blen > 0) {
            NOVEL_LOGI(TAG, "cover via proxy %uB %s", (unsigned)blen, cover_url);
            *out = body;
            *len = blen;
            return 0;
        }
        free(body);
        NOVEL_LOGW(TAG, "cover proxy failed status=%d, fallback direct: %s", status,
                   cover_url);
    }

    /* 2) 直连回退 */
    char *body = NULL;
    size_t blen = 0;
    int status = 0;
    esp_err_t err = novel_http_get(cover_url, NULL, headers, &body, &blen, &status,
                                   15000);
    if (err != ESP_OK || blen == 0) {
        NOVEL_LOGW(TAG, "cover download failed status=%d len=%u %s", status,
                   (unsigned)blen, cover_url);
        free(body);
        return -1;
    }
    NOVEL_LOGI(TAG, "cover direct %uB %s", (unsigned)blen, cover_url);
    *out = body;
    *len = blen;
    return 0;
}

int novel_cover_load(const char *cover_url, void **out, size_t *len)
{
    if (out != NULL) {
        *out = NULL;
    }
    if (len != NULL) {
        *len = 0;
    }
    if (cover_url == NULL || cover_url[0] == '\0') {
        return -1;
    }
    char rel[96];
    if (cover_rel(cover_url, rel, sizeof(rel)) != 0) {
        return -1;
    }
    if (novel_cache_exists(rel)) {
        if (novel_cache_read(rel, out, len) == 0) {
            NOVEL_LOGI(TAG, "cover cache hit %s (%u B)", cover_url,
                       (unsigned)(len != NULL ? *len : 0));
            return 0;
        }
    }

    void *body = NULL;
    size_t blen = 0;
    if (download_cover(cover_url, &body, &blen) != 0) {
        return -1;
    }
    if (novel_cache_root() != NULL) {
        if (novel_cache_write(rel, body, blen) != 0) {
            NOVEL_LOGW(TAG, "cover cache write failed %s", cover_url);
        }
    }
    if (out != NULL) {
        *out = body;
    } else {
        free(body);
        return -1;
    }
    if (len != NULL) {
        *len = blen;
    }
    return 0;
}

char *novel_cover_get(const char *cover_url)
{
    void *buf = NULL;
    size_t len = 0;
    if (novel_cover_load(cover_url, &buf, &len) != 0) {
        return NULL;
    }
    free(buf);
    char rel[96];
    if (cover_rel(cover_url, rel, sizeof(rel)) != 0) {
        return NULL;
    }
    if (!novel_cache_exists(rel)) {
        return NULL;
    }
    return novel_cache_full(rel);
}
