/**
 * @file novel_book_cache.c
 */
#include "novel_book_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"

#include "novel_cache.h"

static char *dupstr(const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    size_t n = strlen(s) + 1;
    char *p = (char *)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (p == NULL) {
        p = malloc(n);
    }
    if (p != NULL) {
        memcpy(p, s, n);
    }
    return p;
}

static char *get_str(const cJSON *o, const char *k)
{
    return (char *)cJSON_GetStringValue(cJSON_GetObjectItem(o, k));
}

/* ---- 路径 ---- */

static int make_rel(const char *src, const char *url, const char *prefix, char *out,
                    size_t cap)
{
    char *id = novel_id_hex(src, url);
    if (id == NULL) {
        return -1;
    }
    /* 扁平文件名，避免 FAT 子目录创建失败导致缓存永远不命中 */
    snprintf(out, cap, "%s_%s", prefix, id);
    free(id);
    return 0;
}

/* ---- detail ---- */

int novel_book_detail_save(const char *src, const char *url,
                           const novel_book_detail_t *d)
{
    char rel[120];
    if (make_rel(src, url, "dt", rel, sizeof(rel)) != 0) {
        return -1;
    }
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) {
        return -1;
    }
    cJSON_AddStringToObject(o, "title", d->title ? d->title : "");
    cJSON_AddStringToObject(o, "author", d->author ? d->author : "");
    cJSON_AddStringToObject(o, "coverUrl", d->cover_url ? d->cover_url : "");
    cJSON_AddStringToObject(o, "intro", d->intro ? d->intro : "");
    cJSON_AddStringToObject(o, "lastChapterName", d->last_chapter ? d->last_chapter : "");
    cJSON_AddStringToObject(o, "tocUrl", d->toc_url ? d->toc_url : "");
    cJSON_AddStringToObject(o, "kind", d->kind ? d->kind : "");
    cJSON_AddStringToObject(o, "wordCount", d->word_count ? d->word_count : "");
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (txt == NULL) {
        return -1;
    }
    int r = novel_cache_write(rel, txt, strlen(txt));
    free(txt);
    return r;
}

int novel_book_detail_load(const char *src, const char *url,
                           novel_book_detail_t *out)
{
    char rel[120];
    if (make_rel(src, url, "dt", rel, sizeof(rel)) != 0) {
        return -1;
    }
    void *raw = NULL;
    size_t len = 0;
    if (novel_cache_read(rel, &raw, &len) != 0) {
        return -1;
    }
    cJSON *o = cJSON_Parse((const char *)raw);
    free(raw);
    if (o == NULL) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->title = dupstr(get_str(o, "title"));
    out->author = dupstr(get_str(o, "author"));
    out->cover_url = dupstr(get_str(o, "coverUrl"));
    out->intro = dupstr(get_str(o, "intro"));
    out->last_chapter = dupstr(get_str(o, "lastChapterName"));
    out->toc_url = dupstr(get_str(o, "tocUrl"));
    out->kind = dupstr(get_str(o, "kind"));
    out->word_count = dupstr(get_str(o, "wordCount"));
    cJSON_Delete(o);
    return 0;
}

/* ---- toc ---- */

int novel_book_toc_save(const char *src, const char *url,
                        const novel_chapter_t *ch, int n)
{
    char rel[120];
    if (make_rel(src, url, "tc", rel, sizeof(rel)) != 0) {
        return -1;
    }
    cJSON *arr = cJSON_CreateArray();
    if (arr == NULL) {
        return -1;
    }
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", ch[i].name ? ch[i].name : "");
        cJSON_AddStringToObject(o, "url", ch[i].url ? ch[i].url : "");
        cJSON_AddBoolToObject(o, "isVolume", ch[i].is_volume);
        cJSON_AddBoolToObject(o, "isVip", ch[i].is_vip);
        cJSON_AddBoolToObject(o, "isPay", ch[i].is_pay);
        cJSON_AddItemToArray(arr, o);
    }
    char *txt = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (txt == NULL) {
        return -1;
    }
    int r = novel_cache_write(rel, txt, strlen(txt));
    free(txt);
    return r;
}

int novel_book_toc_load(const char *src, const char *url,
                        novel_chapter_t **out, int *count)
{
    *out = NULL;
    *count = 0;
    char rel[120];
    if (make_rel(src, url, "tc", rel, sizeof(rel)) != 0) {
        return -1;
    }
    void *raw = NULL;
    size_t len = 0;
    if (novel_cache_read(rel, &raw, &len) != 0) {
        return -1;
    }
    cJSON *arr = cJSON_Parse((const char *)raw);
    free(raw);
    if (arr == NULL) {
        return -1;
    }
    int n = cJSON_GetArraySize(arr);
    novel_chapter_t *list = NULL;
    if (n > 0) {
        list = (novel_chapter_t *)calloc((size_t)n, sizeof(*list));
    }
    int i = 0;
    const cJSON *it = NULL;
    if (list != NULL) {
        cJSON_ArrayForEach(it, arr)
        {
            if (i >= n) {
                break;
            }
            list[i].name = dupstr(get_str(it, "name"));
            list[i].url = dupstr(get_str(it, "url"));
            list[i].is_volume = cJSON_IsTrue(cJSON_GetObjectItem(it, "isVolume"));
            list[i].is_vip = cJSON_IsTrue(cJSON_GetObjectItem(it, "isVip"));
            list[i].is_pay = cJSON_IsTrue(cJSON_GetObjectItem(it, "isPay"));
            i++;
        }
    }
    cJSON_Delete(arr);
    *out = list;
    *count = i;
    return 0;
}

/* ---- chapter ---- */

static int chapter_rel(const char *src, const char *url, int index, char *out,
                       size_t cap)
{
    char tail[48];
    snprintf(tail, sizeof(tail), "ch%d", index);
    return make_rel(src, url, tail, out, cap);
}

int novel_book_chapter_save(const char *src, const char *url, int index,
                            const char *text)
{
    char rel[140];
    if (chapter_rel(src, url, index, rel, sizeof(rel)) != 0 || text == NULL) {
        return -1;
    }
    return novel_cache_write(rel, text, strlen(text));
}

int novel_book_chapter_load(const char *src, const char *url, int index,
                            char **out_text)
{
    *out_text = NULL;
    char rel[140];
    if (chapter_rel(src, url, index, rel, sizeof(rel)) != 0) {
        return -1;
    }
    void *raw = NULL;
    size_t len = 0;
    if (novel_cache_read(rel, &raw, &len) != 0) {
        return -1;
    }
    *out_text = (char *)raw;
    return 0;
}
