/**
 * @file novel_store.c
 */
#include "novel_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#include "novel_cache.h"

#define SHELF_REL "shelf.json"

static void copy_field(char *dst, size_t cap, const char *src)
{
    if (src != NULL) {
        snprintf(dst, cap, "%s", src);
    } else {
        dst[0] = '\0';
    }
}

int novel_store_load(novel_shelf_book_t **arr, int *count)
{
    if (arr == NULL || count == NULL) {
        return -1;
    }
    *arr = NULL;
    *count = 0;
    void *raw = NULL;
    size_t len = 0;
    if (novel_cache_read(SHELF_REL, &raw, &len) != 0) {
        return 0; /* 无文件 = 空书架 */
    }
    cJSON *root = cJSON_Parse((const char *)raw);
    free(raw);
    if (root == NULL) {
        return 0;
    }
    const cJSON *books = cJSON_GetObjectItemCaseSensitive(root, "books");
    int n = cJSON_GetArraySize(books);
    novel_shelf_book_t *list = NULL;
    if (n > 0) {
        list = (novel_shelf_book_t *)calloc((size_t)n, sizeof(*list));
    }
    int i = 0;
    const cJSON *b = NULL;
    if (list != NULL) {
        cJSON_ArrayForEach(b, books)
        {
            if (i >= n) {
                break;
            }
            copy_field(list[i].source_id, sizeof(list[i].source_id),
                       cJSON_GetStringValue(cJSON_GetObjectItem(b, "source_id")));
            copy_field(list[i].url, sizeof(list[i].url),
                       cJSON_GetStringValue(cJSON_GetObjectItem(b, "url")));
            copy_field(list[i].title, sizeof(list[i].title),
                       cJSON_GetStringValue(cJSON_GetObjectItem(b, "title")));
            copy_field(list[i].author, sizeof(list[i].author),
                       cJSON_GetStringValue(cJSON_GetObjectItem(b, "author")));
            copy_field(list[i].cover_url, sizeof(list[i].cover_url),
                       cJSON_GetStringValue(cJSON_GetObjectItem(b, "cover_url")));
            list[i].chapter_index = cJSON_GetObjectItem(b, "chapter_index")
                                        ? cJSON_GetObjectItem(b, "chapter_index")->valueint
                                        : 0;
            list[i].page = cJSON_GetObjectItem(b, "page")
                               ? cJSON_GetObjectItem(b, "page")->valueint
                               : 0;
            i++;
        }
    }
    cJSON_Delete(root);
    *arr = list;
    *count = i;
    return i;
}

int novel_store_save(const novel_shelf_book_t *arr, int count)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return -1;
    }
    cJSON *books = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "books", books);
    for (int i = 0; i < count; i++) {
        cJSON *b = cJSON_CreateObject();
        cJSON_AddStringToObject(b, "source_id", arr[i].source_id);
        cJSON_AddStringToObject(b, "url", arr[i].url);
        cJSON_AddStringToObject(b, "title", arr[i].title);
        cJSON_AddStringToObject(b, "author", arr[i].author);
        cJSON_AddStringToObject(b, "cover_url", arr[i].cover_url);
        cJSON_AddNumberToObject(b, "chapter_index", arr[i].chapter_index);
        cJSON_AddNumberToObject(b, "page", arr[i].page);
        cJSON_AddItemToArray(books, b);
    }
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (txt == NULL) {
        return -1;
    }
    int r = novel_cache_write(SHELF_REL, txt, strlen(txt));
    free(txt);
    return r;
}

bool novel_store_has(const char *url)
{
    if (url == NULL) {
        return false;
    }
    novel_shelf_book_t *arr = NULL;
    int n = 0;
    novel_store_load(&arr, &n);
    bool found = false;
    for (int i = 0; i < n; i++) {
        if (strcmp(arr[i].url, url) == 0) {
            found = true;
            break;
        }
    }
    free(arr);
    return found;
}

int novel_store_add(const novel_shelf_book_t *book)
{
    if (book == NULL) {
        return -1;
    }
    novel_shelf_book_t *arr = NULL;
    int n = 0;
    novel_store_load(&arr, &n);
    for (int i = 0; i < n; i++) {
        if (strcmp(arr[i].url, book->url) == 0) {
            free(arr);
            return 0; /* 已存在 */
        }
    }
    novel_shelf_book_t *na = (novel_shelf_book_t *)realloc(arr, (size_t)(n + 1) * sizeof(*na));
    if (na == NULL) {
        free(arr);
        return -1;
    }
    na[n] = *book;
    int r = novel_store_save(na, n + 1);
    free(na);
    return r;
}

int novel_store_remove(const char *url)
{
    if (url == NULL) {
        return -1;
    }
    novel_shelf_book_t *arr = NULL;
    int n = 0;
    novel_store_load(&arr, &n);
    int w = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(arr[i].url, url) != 0) {
            if (w != i) {
                arr[w] = arr[i];
            }
            w++;
        }
    }
    int r = novel_store_save(arr, w);
    free(arr);
    return r;
}

int novel_store_get_progress(const char *url, int *chapter, int *page)
{
    if (url == NULL) {
        return -1;
    }
    novel_shelf_book_t *arr = NULL;
    int n = 0;
    novel_store_load(&arr, &n);
    int r = -1;
    for (int i = 0; i < n; i++) {
        if (strcmp(arr[i].url, url) == 0) {
            if (chapter != NULL) {
                *chapter = arr[i].chapter_index;
            }
            if (page != NULL) {
                *page = arr[i].page;
            }
            r = 0;
            break;
        }
    }
    free(arr);
    return r;
}

int novel_store_update_progress(const char *url, int chapter, int page)
{
    if (url == NULL) {
        return -1;
    }
    novel_shelf_book_t *arr = NULL;
    int n = 0;
    novel_store_load(&arr, &n);
    int r = -1;
    for (int i = 0; i < n; i++) {
        if (strcmp(arr[i].url, url) == 0) {
            arr[i].chapter_index = chapter;
            arr[i].page = page;
            r = novel_store_save(arr, n);
            break;
        }
    }
    free(arr);
    return r;
}
