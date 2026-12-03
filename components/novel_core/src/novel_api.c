/**
 * @file novel_api.c
 * @brief legado API 客户端实现：URL 拼装 + cJSON 解析。
 *
 * 设计约定：
 *  - 所有堆分配优先走 PSRAM（heap_caps_* + MALLOC_CAP_SPIRAM），保护内部 RAM；
 *  - 解析出的字符串全部 dup 出来（独立于 cJSON 树），返回后调用方负责 free；
 *  - 阻塞式网络请求，禁止在 LVGL 线程调用。
 */
#include "novel_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "novel_config.h"
#include "novel_http.h"
#include "novel_log.h"

static const char *TAG = "novel_api";

/* ---------------- 小工具：PSRAM 字符串 / 简单字符串构建器 ---------------- */

static char *dupstr(const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    const size_t n = strlen(s) + 1;
    char *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (p == NULL) {
        p = malloc(n);
    }
    if (p != NULL) {
        memcpy(p, s, n);
    }
    return p;
}

static char *json_dup(const cJSON *obj, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(it) && it->valuestring != NULL) {
        return dupstr(it->valuestring);
    }
    return NULL;
}

typedef struct {
    char *d;
    size_t len;
    size_t cap;
} sb_t;

static void sb_init(sb_t *b)
{
    b->cap = 256;
    b->len = 0;
    b->d = heap_caps_malloc(b->cap, MALLOC_CAP_SPIRAM);
    if (b->d == NULL) {
        b->d = malloc(b->cap);
    }
    if (b->d != NULL) {
        b->d[0] = '\0';
    }
}

static void sb_ensure(sb_t *b, size_t add)
{
    if (b->d == NULL) {
        return;
    }
    if (b->len + add + 1 <= b->cap) {
        return;
    }
    size_t nc = b->cap ? b->cap : 256;
    while (nc < b->len + add + 1) {
        nc <<= 1;
    }
    char *n = heap_caps_realloc(b->d, nc, MALLOC_CAP_SPIRAM);
    if (n == NULL) {
        n = realloc(b->d, nc);
    }
    if (n != NULL) {
        b->d = n;
        b->cap = nc;
    }
}

static void sb_puts(sb_t *b, const char *s)
{
    const size_t n = strlen(s);
    sb_ensure(b, n);
    memcpy(b->d + b->len, s, n);
    b->len += n;
    b->d[b->len] = '\0';
}

static void sb_putc(sb_t *b, char c)
{
    sb_ensure(b, 1);
    b->d[b->len++] = c;
    b->d[b->len] = '\0';
}

static void sb_putenc(sb_t *b, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    for (; *s != '\0'; s++) {
        const unsigned char c = (unsigned char)*s;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            sb_putc(b, (char)c);
        } else {
            sb_putc(b, '%');
            sb_putc(b, hex[c >> 4]);
            sb_putc(b, hex[c & 0x0F]);
        }
    }
}

static void sb_add_param(sb_t *b, int *started, const char *key, const char *val)
{
    sb_putc(b, *started ? '&' : '?');
    *started = 1;
    sb_puts(b, key);
    sb_putc(b, '=');
    sb_putenc(b, val);
}

/* 追加 n 个元素到动态数组（PSRAM 优先），返回新指针；失败返回原指针。 */
static void *vec_grow(void *arr, int *cap, int need, size_t elsz)
{
    if (need <= *cap) {
        return arr;
    }
    int nc = *cap ? *cap : 16;
    while (nc < need) {
        nc <<= 1;
    }
    void *n = heap_caps_realloc(arr, (size_t)nc * elsz, MALLOC_CAP_SPIRAM);
    if (n == NULL) {
        n = realloc(arr, (size_t)nc * elsz);
    }
    if (n != NULL) {
        *cap = nc;
    }
    return n;
}

static esp_err_t fetch_json_to(const char *url, cJSON **out_root, int timeout_ms)
{
    char *body = NULL;
    size_t len = 0;
    int status = 0;
    esp_err_t err = novel_http_get(url, novel_config_api_key(), NULL, &body, &len,
                                   &status, timeout_ms);
    if (err != ESP_OK) {
        free(body);
        return err;
    }
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    if (root == NULL) {
        NOVEL_LOGW(TAG, "JSON parse failed status=%d", status);
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out_root = root;
    return ESP_OK;
}

static esp_err_t fetch_json(const char *url, cJSON **out_root)
{
    return fetch_json_to(url, out_root, 20000);
}

/* ---------------- sources ---------------- */

esp_err_t novel_api_sources(novel_source_t **out, int *count)
{
    if (out == NULL || count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;

    sb_t sb;
    sb_init(&sb);
    sb_puts(&sb, novel_config_base_url());
    sb_puts(&sb, "/api/sources");

    cJSON *root = NULL;
    esp_err_t err = fetch_json(sb.d, &root);
    free(sb.d);
    if (err != ESP_OK) {
        return err;
    }

    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "sources");
    const int n = cJSON_GetArraySize(arr);
    novel_source_t *res = NULL;
    if (n > 0) {
        res = heap_caps_calloc((size_t)n, sizeof(*res), MALLOC_CAP_SPIRAM);
        if (res == NULL) {
            res = calloc((size_t)n, sizeof(*res));
        }
    }
    int i = 0;
    const cJSON *it = NULL;
    if (res != NULL) {
        cJSON_ArrayForEach(it, arr)
        {
            if (i >= n) {
                break;
            }
            res[i].id = json_dup(it, "id");
            res[i].name = json_dup(it, "name");
            res[i].base_url = json_dup(it, "baseUrl");
            res[i].type = json_dup(it, "type");
            res[i].status = json_dup(it, "status");
            const cJSON *en = cJSON_GetObjectItemCaseSensitive(it, "enabled");
            res[i].enabled = (en == NULL) ? true : cJSON_IsTrue(en);
            i++;
        }
    }
    cJSON_Delete(root);
    *out = res;
    *count = i;
    return ESP_OK;
}

/* ---------------- search ---------------- */

esp_err_t novel_api_search(const char *keyword,
                           const char *const *source_ids, int source_count,
                           novel_search_hit_t **out, int *count)
{
    if (keyword == NULL || out == NULL || count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;

    sb_t sb;
    sb_init(&sb);
    sb_puts(&sb, novel_config_base_url());
    sb_puts(&sb, "/api/search");
    int started = 0;
    sb_add_param(&sb, &started, "keyword", keyword);
    if (source_count > 0) {
        sb_putc(&sb, '&');
        sb_puts(&sb, "sourceIds=");
        for (int i = 0; i < source_count; i++) {
            if (i > 0) {
                sb_putc(&sb, ',');
            }
            if (source_ids[i] != NULL) {
                sb_putenc(&sb, source_ids[i]);
            }
        }
    }

    cJSON *root = NULL;
    esp_err_t err = fetch_json_to(sb.d, &root, 5000);
    free(sb.d);
    if (err != ESP_OK) {
        return err;
    }

    const cJSON *groups = cJSON_GetObjectItemCaseSensitive(root, "groups");
    novel_search_hit_t *arr = NULL;
    int cap = 0;
    int cnt = 0;
    const cJSON *g = NULL;
    cJSON_ArrayForEach(g, groups)
    {
        char *sid = json_dup(g, "sourceId");
        char *sname = json_dup(g, "sourceName");
        const cJSON *hits = cJSON_GetObjectItemCaseSensitive(g, "hits");
        const cJSON *h = NULL;
        cJSON_ArrayForEach(h, hits)
        {
            void *grown = vec_grow(arr, &cap, cnt + 1, sizeof(*arr));
            if (grown == NULL) {
                break;
            }
            arr = grown;
            novel_search_hit_t *x = &arr[cnt];
            memset(x, 0, sizeof(*x));
            x->source_id = dupstr(sid);
            x->source_name = dupstr(sname);
            x->title = json_dup(h, "title");
            x->author = json_dup(h, "author");
            x->url = json_dup(h, "url");
            x->cover_url = json_dup(h, "coverUrl");
            x->intro = json_dup(h, "intro");
            x->last_chapter = json_dup(h, "lastChapterName");
            x->kind = json_dup(h, "kind");
            x->word_count = json_dup(h, "wordCount");
            cnt++;
        }
        free(sid);
        free(sname);
    }
    cJSON_Delete(root);
    *out = arr;
    *count = cnt;
    return ESP_OK;
}

/* ---------------- detail ---------------- */

esp_err_t novel_api_detail(const char *source_id, const char *book_url,
                           novel_book_detail_t *out)
{
    if (source_id == NULL || book_url == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    sb_t sb;
    sb_init(&sb);
    sb_puts(&sb, novel_config_base_url());
    sb_puts(&sb, "/api/detail");
    int started = 0;
    sb_add_param(&sb, &started, "sourceId", source_id);
    sb_add_param(&sb, &started, "url", book_url);

    cJSON *root = NULL;
    esp_err_t err = fetch_json(sb.d, &root);
    free(sb.d);
    if (err != ESP_OK) {
        return err;
    }

    out->title = json_dup(root, "title");
    out->author = json_dup(root, "author");
    out->cover_url = json_dup(root, "coverUrl");
    out->intro = json_dup(root, "intro");
    out->last_chapter = json_dup(root, "lastChapterName");
    out->toc_url = json_dup(root, "tocUrl");
    out->kind = json_dup(root, "kind");
    out->word_count = json_dup(root, "wordCount");
    cJSON_Delete(root);
    return ESP_OK;
}

/* ---------------- toc ---------------- */

esp_err_t novel_api_toc(const char *source_id, const char *book_url,
                        novel_chapter_t **out, int *count)
{
    if (source_id == NULL || book_url == NULL || out == NULL || count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;

    sb_t sb;
    sb_init(&sb);
    sb_puts(&sb, novel_config_base_url());
    sb_puts(&sb, "/api/toc");
    int started = 0;
    sb_add_param(&sb, &started, "sourceId", source_id);
    sb_add_param(&sb, &started, "url", book_url);

    cJSON *root = NULL;
    esp_err_t err = fetch_json(sb.d, &root);
    free(sb.d);
    if (err != ESP_OK) {
        return err;
    }

    const cJSON *chapters = cJSON_GetObjectItemCaseSensitive(root, "chapters");
    const int n = cJSON_GetArraySize(chapters);
    novel_chapter_t *arr = NULL;
    if (n > 0) {
        arr = heap_caps_calloc((size_t)n, sizeof(*arr), MALLOC_CAP_SPIRAM);
        if (arr == NULL) {
            arr = calloc((size_t)n, sizeof(*arr));
        }
    }
    int i = 0;
    const cJSON *c = NULL;
    if (arr != NULL) {
        cJSON_ArrayForEach(c, chapters)
        {
            if (i >= n) {
                break;
            }
            arr[i].name = json_dup(c, "name");
            arr[i].url = json_dup(c, "url");
            arr[i].is_volume = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(c, "isVolume"));
            arr[i].is_vip = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(c, "isVip"));
            arr[i].is_pay = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(c, "isPay"));
            i++;
        }
    }
    cJSON_Delete(root);
    *out = arr;
    *count = i;
    return ESP_OK;
}

/* ---------------- chapter ---------------- */

esp_err_t novel_api_chapter(const char *source_id, const char *book_url,
                            int index, char **out_text)
{
    if (source_id == NULL || book_url == NULL || out_text == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_text = NULL;

    char idx[16];
    snprintf(idx, sizeof(idx), "%d", index);

    sb_t sb;
    sb_init(&sb);
    sb_puts(&sb, novel_config_base_url());
    sb_puts(&sb, "/api/chapter");
    int started = 0;
    sb_add_param(&sb, &started, "sourceId", source_id);
    sb_add_param(&sb, &started, "url", book_url);
    sb_add_param(&sb, &started, "index", idx);

    cJSON *root = NULL;
    esp_err_t err = fetch_json(sb.d, &root);
    free(sb.d);
    if (err != ESP_OK) {
        return err;
    }
    char *text = json_dup(root, "text");
    cJSON_Delete(root);
    if (text == NULL) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out_text = text;
    return ESP_OK;
}

/* ---------------- 释放 ---------------- */

void novel_sources_free(novel_source_t *arr, int count)
{
    if (arr == NULL) {
        return;
    }
    for (int i = 0; i < count; i++) {
        free(arr[i].id);
        free(arr[i].name);
        free(arr[i].base_url);
        free(arr[i].type);
        free(arr[i].status);
    }
    free(arr);
}

void novel_hits_free(novel_search_hit_t *arr, int count)
{
    if (arr == NULL) {
        return;
    }
    for (int i = 0; i < count; i++) {
        free(arr[i].title);
        free(arr[i].author);
        free(arr[i].url);
        free(arr[i].cover_url);
        free(arr[i].intro);
        free(arr[i].last_chapter);
        free(arr[i].kind);
        free(arr[i].word_count);
        free(arr[i].source_id);
        free(arr[i].source_name);
    }
    free(arr);
}

void novel_detail_free(novel_book_detail_t *d)
{
    if (d == NULL) {
        return;
    }
    free(d->title);
    free(d->author);
    free(d->cover_url);
    free(d->intro);
    free(d->last_chapter);
    free(d->toc_url);
    free(d->kind);
    free(d->word_count);
    memset(d, 0, sizeof(*d));
}

void novel_chapters_free(novel_chapter_t *arr, int count)
{
    if (arr == NULL) {
        return;
    }
    for (int i = 0; i < count; i++) {
        free(arr[i].name);
        free(arr[i].url);
    }
    free(arr);
}
