/**
 * @file novel_cache.c
 * @brief 小说 SD 卡全量缓存与前后预缓存实现
 */
#include "core/storage/novel_cache.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/net/net_infra.h"
#include "core/utils/task_psram.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "novel_cache";

#define NOVEL_ROOT "/sdcard/novel"
#define SHELF_PATH "/sdcard/novel/bookshelf.json"

static SemaphoreHandle_t s_io_lock;
static portMUX_TYPE s_lock_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_prefetch_gen;
static bool s_shelf_dirty;

typedef struct {
    uint32_t gen;
    char book_id[20];
    char source_id[48];
    char book_url[256];
    int32_t center_idx;
    int32_t total_chapters;
} prefetch_req_t;

static void ensure_lock(void)
{
    if (__atomic_load_n(&s_io_lock, __ATOMIC_ACQUIRE) != NULL) return;
    SemaphoreHandle_t m = xSemaphoreCreateMutex();
    if (m == NULL) return;
    portENTER_CRITICAL(&s_lock_mux);
    if (s_io_lock == NULL) {
        __atomic_store_n(&s_io_lock, m, __ATOMIC_RELEASE);
        m = NULL;
    }
    portEXIT_CRITICAL(&s_lock_mux);
    if (m != NULL) {
        vSemaphoreDelete(m);
    }
}

static void mkdir_p(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        mkdir(path, 0775);
    }
}

static void ensure_book_dirs(const char *book_id)
{
    mkdir_p(NOVEL_ROOT);
    char dir[96];
    snprintf(dir, sizeof(dir), "%s/%s", NOVEL_ROOT, book_id);
    mkdir_p(dir);
    snprintf(dir, sizeof(dir), "%s/%s/chapters", NOVEL_ROOT, book_id);
    mkdir_p(dir);
}

static bool file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && st.st_size > 0;
}

static void rm_rf_dir(const char *path)
{
    DIR *d = opendir(path);
    if (d == NULL) {
        remove(path);
        return;
    }
    struct dirent *ent;
    char sub[300];
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        snprintf(sub, sizeof(sub), "%s/%s", path, ent->d_name);
        if (ent->d_type == DT_DIR) {
            rm_rf_dir(sub);
        } else {
            remove(sub);
        }
    }
    closedir(d);
    rmdir(path);
}

static char *read_file_psram(const char *path, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 4 * 1024 * 1024) {
        fclose(fp);
        return NULL;
    }
    char *buf = (char *)heap_caps_malloc((size_t)sz + 1,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = (char *)malloc((size_t)sz + 1);
    }
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    size_t rd = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[rd] = '\0';
    if (out_len != NULL) {
        *out_len = rd;
    }
    return buf;
}

static esp_err_t write_file_str(const char *path, const char *data, size_t len)
{
    if (path == NULL || (len > 0 && data == NULL)) return ESP_ERR_INVALID_ARG;
    char tmp[264];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) {
        FILE *fp = fopen(path, "wb");
        if (fp == NULL) return ESP_FAIL;
        size_t wr = len > 0 ? fwrite(data, 1, len, fp) : 0;
        fflush(fp);
        fsync(fileno(fp));
        fclose(fp);
        return (wr == len) ? ESP_OK : ESP_FAIL;
    }
    FILE *fp = fopen(tmp, "wb");
    if (fp == NULL) {
        return ESP_FAIL;
    }
    size_t wr = len > 0 ? fwrite(data, 1, len, fp) : 0;
    bool io_ok = (wr == len) && (fflush(fp) == 0);
    if (io_ok) {
        (void)fsync(fileno(fp));
    }
    if (fclose(fp) != 0) io_ok = false;
    if (!io_ok) {
        remove(tmp);
        return ESP_FAIL;
    }
    if (rename(tmp, path) != 0) {
        remove(path);
        if (rename(tmp, path) != 0) {
            remove(tmp);
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

void novel_cache_make_id(const char *name, const char *author,
                         char *out_id, size_t out_sz)
{
    uint64_t h = 14695981039346656037ULL;
    const char *parts[2] = {name ? name : "", author ? author : ""};
    for (int p = 0; p < 2; p++) {
        for (const unsigned char *s = (const unsigned char *)parts[p]; *s; s++) {
            h ^= *s;
            h *= 1099511628211ULL;
        }
        h ^= 0xFF;
        h *= 1099511628211ULL;
    }
    snprintf(out_id, out_sz, "%016llx", (unsigned long long)h);
}

static const char *jstr(const cJSON *obj, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, k);
    return (cJSON_IsString(v) && v->valuestring) ? v->valuestring : "";
}

static int32_t jint(const cJSON *obj, const char *k, int32_t def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, k);
    return cJSON_IsNumber(v) ? (int32_t)v->valueint : def;
}

static esp_err_t shelf_save_locked(const novel_shelf_entry_t *entries, size_t count)
{
    mkdir_p(NOVEL_ROOT);
    cJSON *arr = cJSON_CreateArray();
    if (arr == NULL) {
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < count; i++) {
        const novel_shelf_entry_t *e = &entries[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "book_id", e->book_id);
        cJSON_AddStringToObject(o, "name", e->book.name);
        cJSON_AddStringToObject(o, "author", e->book.author);
        cJSON_AddStringToObject(o, "intro", e->book.intro);
        cJSON_AddStringToObject(o, "kind", e->book.kind);
        cJSON_AddStringToObject(o, "word_count", e->book.word_count);
        cJSON_AddStringToObject(o, "cover_url", e->book.cover_url);
        cJSON_AddNumberToObject(o, "cur_source", (double)e->cur_source);
        cJSON_AddNumberToObject(o, "cur_chapter", (double)e->cur_chapter);
        cJSON_AddNumberToObject(o, "total_chapters", (double)e->total_chapters);
        cJSON_AddNumberToObject(o, "scroll_y", (double)e->scroll_y);

        cJSON *srcs = cJSON_CreateArray();
        for (size_t s = 0; s < e->book.source_count; s++) {
            cJSON *so = cJSON_CreateObject();
            cJSON_AddStringToObject(so, "source_id", e->book.sources[s].source_id);
            cJSON_AddStringToObject(so, "source_name", e->book.sources[s].source_name);
            cJSON_AddStringToObject(so, "book_url", e->book.sources[s].book_url);
            cJSON_AddStringToObject(so, "last_chapter", e->book.sources[s].last_chapter);
            cJSON_AddStringToObject(so, "cover_url", e->book.sources[s].cover_url);
            cJSON_AddItemToArray(srcs, so);
        }
        cJSON_AddItemToObject(o, "sources", srcs);
        cJSON_AddItemToArray(arr, o);
    }

    char *json_str = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (json_str == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = write_file_str(SHELF_PATH, json_str, strlen(json_str));
    cJSON_free(json_str);
    return err;
}

static esp_err_t shelf_load_locked(novel_shelf_entry_t **out_entries, size_t *out_count)
{
    *out_entries = NULL;
    *out_count = 0;
    size_t len = 0;
    char *raw = read_file_psram(SHELF_PATH, &len);
    if (raw == NULL) {
        return ESP_OK; /* 空书架 */
    }
    cJSON *arr = cJSON_Parse(raw);
    heap_caps_free(raw);
    if (!cJSON_IsArray(arr)) {
        cJSON_Delete(arr);
        return ESP_OK;
    }

    size_t cnt = (size_t)cJSON_GetArraySize(arr);
    if (cnt == 0) {
        cJSON_Delete(arr);
        return ESP_OK;
    }
    novel_shelf_entry_t *list = (novel_shelf_entry_t *)heap_caps_calloc(
        cnt, sizeof(novel_shelf_entry_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (list == NULL) {
        cJSON_Delete(arr);
        return ESP_ERR_NO_MEM;
    }

    size_t idx = 0;
    const cJSON *o = NULL;
    cJSON_ArrayForEach(o, arr) {
        novel_shelf_entry_t *e = &list[idx];
        snprintf(e->book_id, sizeof(e->book_id), "%s", jstr(o, "book_id"));
        snprintf(e->book.name, sizeof(e->book.name), "%s", jstr(o, "name"));
        snprintf(e->book.author, sizeof(e->book.author), "%s", jstr(o, "author"));
        snprintf(e->book.intro, sizeof(e->book.intro), "%s", jstr(o, "intro"));
        snprintf(e->book.kind, sizeof(e->book.kind), "%s", jstr(o, "kind"));
        snprintf(e->book.word_count, sizeof(e->book.word_count), "%s", jstr(o, "word_count"));
        snprintf(e->book.cover_url, sizeof(e->book.cover_url), "%s", jstr(o, "cover_url"));
        e->cur_source = (size_t)jint(o, "cur_source", 0);
        e->cur_chapter = jint(o, "cur_chapter", 0);
        e->total_chapters = jint(o, "total_chapters", 0);
        e->scroll_y = jint(o, "scroll_y", 0);

        const cJSON *srcs = cJSON_GetObjectItemCaseSensitive(o, "sources");
        const cJSON *so = NULL;
        cJSON_ArrayForEach(so, srcs) {
            if (e->book.source_count >= LEGADO_MAX_SOURCES_PER_BOOK) break;
            legado_book_source_ref_t *ref = &e->book.sources[e->book.source_count++];
            snprintf(ref->source_id, sizeof(ref->source_id), "%s", jstr(so, "source_id"));
            snprintf(ref->source_name, sizeof(ref->source_name), "%s", jstr(so, "source_name"));
            snprintf(ref->book_url, sizeof(ref->book_url), "%s", jstr(so, "book_url"));
            snprintf(ref->last_chapter, sizeof(ref->last_chapter), "%s", jstr(so, "last_chapter"));
            snprintf(ref->cover_url, sizeof(ref->cover_url), "%s", jstr(so, "cover_url"));
        }
        if (e->cur_source >= e->book.source_count) {
            e->cur_source = 0;
        }
        idx++;
    }
    cJSON_Delete(arr);
    *out_entries = list;
    *out_count = idx;
    return ESP_OK;
}

esp_err_t novel_cache_shelf_load(novel_shelf_entry_t **out_entries, size_t *out_count)
{
    ensure_lock();
    xSemaphoreTake(s_io_lock, portMAX_DELAY);
    esp_err_t err = shelf_load_locked(out_entries, out_count);
    xSemaphoreGive(s_io_lock);
    return err;
}

bool novel_cache_shelf_find(const char *book_id, novel_shelf_entry_t *out_entry)
{
    if (book_id == NULL) return false;
    novel_shelf_entry_t *entries = NULL;
    size_t cnt = 0;
    if (novel_cache_shelf_load(&entries, &cnt) != ESP_OK) {
        return false;
    }
    bool found = false;
    for (size_t i = 0; i < cnt; i++) {
        if (strcmp(entries[i].book_id, book_id) == 0) {
            if (out_entry != NULL) {
                *out_entry = entries[i];
            }
            found = true;
            break;
        }
    }
    heap_caps_free(entries);
    return found;
}

esp_err_t novel_cache_shelf_upsert(const novel_shelf_entry_t *entry)
{
    if (entry == NULL || entry->book_id[0] == '\0') return ESP_ERR_INVALID_ARG;
    ensure_lock();
    xSemaphoreTake(s_io_lock, portMAX_DELAY);

    ensure_book_dirs(entry->book_id);
    novel_shelf_entry_t *entries = NULL;
    size_t cnt = 0;
    shelf_load_locked(&entries, &cnt);

    bool updated = false;
    for (size_t i = 0; i < cnt; i++) {
        if (strcmp(entries[i].book_id, entry->book_id) == 0) {
            entries[i] = *entry;
            updated = true;
            break;
        }
    }
    if (!updated) {
        novel_shelf_entry_t *nb = (novel_shelf_entry_t *)heap_caps_realloc(
            entries, (cnt + 1) * sizeof(novel_shelf_entry_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (nb == NULL) {
            heap_caps_free(entries);
            xSemaphoreGive(s_io_lock);
            return ESP_ERR_NO_MEM;
        }
        entries = nb;
        entries[cnt++] = *entry;
    }

    esp_err_t err = shelf_save_locked(entries, cnt);
    if (err == ESP_OK) {
        __atomic_store_n(&s_shelf_dirty, true, __ATOMIC_RELAXED);
    }
    heap_caps_free(entries);
    xSemaphoreGive(s_io_lock);
    return err;
}

esp_err_t novel_cache_shelf_remove(const char *book_id)
{
    if (book_id == NULL) return ESP_ERR_INVALID_ARG;
    novel_cache_stop_prefetch();
    ensure_lock();
    xSemaphoreTake(s_io_lock, portMAX_DELAY);

    novel_shelf_entry_t *entries = NULL;
    size_t cnt = 0;
    shelf_load_locked(&entries, &cnt);

    for (size_t i = 0; i < cnt; i++) {
        if (strcmp(entries[i].book_id, book_id) == 0) {
            memmove(&entries[i], &entries[i + 1],
                    (cnt - i - 1) * sizeof(novel_shelf_entry_t));
            cnt--;
            break;
        }
    }
    esp_err_t err = shelf_save_locked(entries, cnt);
    if (err == ESP_OK) {
        __atomic_store_n(&s_shelf_dirty, true, __ATOMIC_RELAXED);
    }
    heap_caps_free(entries);

    char dir[96];
    snprintf(dir, sizeof(dir), "%s/%s", NOVEL_ROOT, book_id);
    rm_rf_dir(dir);

    xSemaphoreGive(s_io_lock);
    return err;
}

esp_err_t novel_cache_update_progress(const char *book_id, int32_t cur_chapter,
                                      int32_t total_chapters, int32_t scroll_y)
{
    if (book_id == NULL) return ESP_ERR_INVALID_ARG;
    ensure_lock();
    xSemaphoreTake(s_io_lock, portMAX_DELAY);

    novel_shelf_entry_t *entries = NULL;
    size_t cnt = 0;
    shelf_load_locked(&entries, &cnt);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    for (size_t i = 0; i < cnt; i++) {
        if (strcmp(entries[i].book_id, book_id) == 0) {
            entries[i].cur_chapter = cur_chapter;
            if (total_chapters > 0) {
                entries[i].total_chapters = total_chapters;
            }
            entries[i].scroll_y = scroll_y;
            err = shelf_save_locked(entries, cnt);
            if (err == ESP_OK) {
                __atomic_store_n(&s_shelf_dirty, true, __ATOMIC_RELAXED);
            }
            break;
        }
    }
    heap_caps_free(entries);
    xSemaphoreGive(s_io_lock);
    return err;
}

esp_err_t novel_cache_switch_source(const char *book_id, size_t new_source_idx)
{
    if (book_id == NULL) return ESP_ERR_INVALID_ARG;
    novel_cache_stop_prefetch();
    ensure_lock();
    xSemaphoreTake(s_io_lock, portMAX_DELAY);

    char p[128];
    snprintf(p, sizeof(p), "%s/%s/toc.json", NOVEL_ROOT, book_id);
    remove(p);
    snprintf(p, sizeof(p), "%s/%s/chapters", NOVEL_ROOT, book_id);
    rm_rf_dir(p);
    ensure_book_dirs(book_id);

    novel_shelf_entry_t *entries = NULL;
    size_t cnt = 0;
    shelf_load_locked(&entries, &cnt);
    for (size_t i = 0; i < cnt; i++) {
        if (strcmp(entries[i].book_id, book_id) == 0) {
            if (new_source_idx < entries[i].book.source_count) {
                entries[i].cur_source = new_source_idx;
            }
            if (shelf_save_locked(entries, cnt) == ESP_OK) {
                __atomic_store_n(&s_shelf_dirty, true, __ATOMIC_RELAXED);
            }
            break;
        }
    }
    heap_caps_free(entries);
    xSemaphoreGive(s_io_lock);
    return ESP_OK;
}

bool novel_cache_shelf_consume_dirty(void)
{
    return __atomic_exchange_n(&s_shelf_dirty, false, __ATOMIC_ACQ_REL);
}

bool novel_cache_get_cover(const char *book_id, const char *cover_url,
                           bool allow_net, char *out_path, size_t path_sz)
{
    if (book_id == NULL || out_path == NULL) return false;
    snprintf(out_path, path_sz, "%s/%s/cover.jpg", NOVEL_ROOT, book_id);
    if (file_exists(out_path)) {
        return true;
    }
    if (!allow_net || cover_url == NULL || cover_url[0] == '\0') {
        return false;
    }
    ensure_book_dirs(book_id);
    return legado_client_download_cover(cover_url, out_path) == ESP_OK;
}

esp_err_t novel_cache_load_toc(const char *book_id, const char *source_id,
                               const char *book_url, bool force_net,
                               legado_toc_item_t **out_items,
                               size_t *out_count)
{
    if (book_id == NULL || book_id[0] == '\0' || out_items == NULL || out_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    char toc_path[128];
    snprintf(toc_path, sizeof(toc_path), "%s/%s/toc.json", NOVEL_ROOT, book_id);

    if (!force_net && file_exists(toc_path)) {
        size_t len = 0;
        char *raw = read_file_psram(toc_path, &len);
        if (raw != NULL) {
            cJSON *arr = cJSON_Parse(raw);
            heap_caps_free(raw);
            if (cJSON_IsArray(arr)) {
                size_t cnt = (size_t)cJSON_GetArraySize(arr);
                legado_toc_item_t *items = (legado_toc_item_t *)heap_caps_calloc(
                    cnt > 0 ? cnt : 1, sizeof(legado_toc_item_t),
                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (items != NULL) {
                    size_t idx = 0;
                    bool any_title = false;
                    const cJSON *o = NULL;
                    cJSON_ArrayForEach(o, arr) {
                        const char *ct = jstr(o, "t");
                        if (ct[0] == '\0') ct = jstr(o, "title");
                        if (ct[0] == '\0') ct = jstr(o, "name");
                        snprintf(items[idx].title, sizeof(items[idx].title), "%s", ct);
                        if (items[idx].title[0] != '\0') {
                            any_title = true;
                        }
                        items[idx].index = jint(o, "i", (int32_t)idx);
                        idx++;
                    }
                    cJSON_Delete(arr);
                    /* 兼容升级：旧缓存若因字段名差异导致全部标题为空，有网时自动重拉更新 */
                    if (idx > 0 && !any_title &&
                        source_id != NULL && source_id[0] != '\0' &&
                        book_url != NULL && book_url[0] != '\0') {
                        net_status_t ns;
                        net_infra_get_status(&ns);
                        if (ns.wifi_connected) {
                            legado_toc_item_t *fresh = NULL;
                            size_t fresh_cnt = 0;
                            if (legado_client_fetch_toc(source_id, book_url,
                                                        &fresh, &fresh_cnt) == ESP_OK &&
                                fresh_cnt > 0) {
                                heap_caps_free(items);
                                items = fresh;
                                idx = fresh_cnt;
                                ensure_book_dirs(book_id);
                                cJSON *narr = cJSON_CreateArray();
                                if (narr != NULL) {
                                    for (size_t i = 0; i < fresh_cnt; i++) {
                                        cJSON *no = cJSON_CreateObject();
                                        cJSON_AddStringToObject(no, "t", fresh[i].title);
                                        cJSON_AddNumberToObject(no, "i", fresh[i].index);
                                        cJSON_AddItemToArray(narr, no);
                                    }
                                    char *ns_str = cJSON_PrintUnformatted(narr);
                                    cJSON_Delete(narr);
                                    if (ns_str != NULL) {
                                        write_file_str(toc_path, ns_str, strlen(ns_str));
                                        cJSON_free(ns_str);
                                    }
                                }
                            }
                        }
                    }
                    *out_items = items;
                    *out_count = idx;
                    return ESP_OK;
                }
            }
            cJSON_Delete(arr);
        }
    }

    if (source_id == NULL || source_id[0] == '\0' ||
        book_url == NULL || book_url[0] == '\0') {
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t err = legado_client_fetch_toc(source_id, book_url, out_items, out_count);
    if (err == ESP_OK && *out_count > 0) {
        ensure_book_dirs(book_id);
        cJSON *arr = cJSON_CreateArray();
        if (arr != NULL) {
            for (size_t i = 0; i < *out_count; i++) {
                cJSON *o = cJSON_CreateObject();
                cJSON_AddStringToObject(o, "t", (*out_items)[i].title);
                cJSON_AddNumberToObject(o, "i", (*out_items)[i].index);
                cJSON_AddItemToArray(arr, o);
            }
            char *s = cJSON_PrintUnformatted(arr);
            cJSON_Delete(arr);
            if (s != NULL) {
                write_file_str(toc_path, s, strlen(s));
                cJSON_free(s);
            }
        }
    }
    return err;
}

bool novel_cache_is_chapter_cached(const char *book_id, int32_t index)
{
    if (book_id == NULL || book_id[0] == '\0' || index < 0) {
        return false;
    }
    char ch_path[128];
    snprintf(ch_path, sizeof(ch_path), "%s/%s/chapters/%ld.txt",
             NOVEL_ROOT, book_id, (long)index);
    return file_exists(ch_path);
}

void novel_cache_scan_cached_chapters(const char *book_id, uint8_t *out_bits,
                                      size_t total_chapters)
{
    if (book_id == NULL || book_id[0] == '\0' || out_bits == NULL ||
        total_chapters == 0) {
        return;
    }
    char dir_path[96];
    snprintf(dir_path, sizeof(dir_path), "%s/%s/chapters", NOVEL_ROOT, book_id);
    DIR *d = opendir(dir_path);
    if (d == NULL) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        char *endp = NULL;
        long idx = strtol(ent->d_name, &endp, 10);
        if (endp != ent->d_name && strcmp(endp, ".txt") == 0 &&
            idx >= 0 && (size_t)idx < total_chapters) {
            out_bits[(size_t)idx >> 3] |= (uint8_t)(1u << ((size_t)idx & 7u));
        }
    }
    closedir(d);
}

esp_err_t novel_cache_load_chapter_cached(const char *book_id, int32_t index,
                                          char **out_text, size_t *out_len)
{
    if (book_id == NULL || book_id[0] == '\0' || index < 0 || out_text == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    char ch_path[128];
    snprintf(ch_path, sizeof(ch_path), "%s/%s/chapters/%ld.txt",
             NOVEL_ROOT, book_id, (long)index);

    if (file_exists(ch_path)) {
        size_t len = 0;
        char *txt = read_file_psram(ch_path, &len);
        if (txt != NULL) {
            *out_text = txt;
            if (out_len) *out_len = len;
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t novel_cache_load_chapter(const char *book_id, const char *source_id,
                                   const char *book_url, int32_t index,
                                   char **out_text, size_t *out_len)
{
    if (novel_cache_load_chapter_cached(book_id, index, out_text, out_len) == ESP_OK) {
        return ESP_OK;
    }
    if (book_id == NULL || book_id[0] == '\0' || index < 0 || out_text == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (source_id == NULL || source_id[0] == '\0' ||
        book_url == NULL || book_url[0] == '\0') {
        return ESP_ERR_NOT_FOUND;
    }

    char ch_path[128];
    snprintf(ch_path, sizeof(ch_path), "%s/%s/chapters/%ld.txt",
             NOVEL_ROOT, book_id, (long)index);

    char *txt = NULL;
    size_t len = 0;
    esp_err_t err = legado_client_fetch_chapter(source_id, book_url, index, &txt, &len);
    if (err == ESP_OK && txt != NULL) {
        if (len > 0) {
            ensure_book_dirs(book_id);
            write_file_str(ch_path, txt, len);
        }
        *out_text = txt;
        if (out_len) *out_len = len;
    }
    return err;
}

static bool prefetch_one(const prefetch_req_t *req, uint32_t my_gen, int32_t idx)
{
    if (__atomic_load_n(&s_prefetch_gen, __ATOMIC_ACQUIRE) != my_gen) return false;
    if (idx < 0 || idx >= req->total_chapters) return true;
    net_status_t ns;
    net_infra_get_status(&ns);
    if (!ns.wifi_connected) return false;

    char ch_path[128];
    snprintf(ch_path, sizeof(ch_path), "%s/%s/chapters/%ld.txt",
             NOVEL_ROOT, req->book_id, (long)idx);
    if (file_exists(ch_path)) return true;

    char *txt = NULL;
    size_t len = 0;
    if (legado_client_fetch_chapter(req->source_id, req->book_url,
                                    idx, &txt, &len) == ESP_OK &&
        txt != NULL) {
        if (__atomic_load_n(&s_prefetch_gen, __ATOMIC_ACQUIRE) == my_gen && len > 0) {
            ensure_book_dirs(req->book_id);
            write_file_str(ch_path, txt, len);
            ESP_LOGI(TAG, "prefetched %s ch %ld", req->book_id, (long)idx);
        }
        heap_caps_free(txt);
    }
    vTaskDelay(pdMS_TO_TICKS(120));
    return __atomic_load_n(&s_prefetch_gen, __ATOMIC_ACQUIRE) == my_gen;
}

static void prefetch_task_fn(void *arg)
{
    prefetch_req_t *req = (prefetch_req_t *)arg;
    const uint32_t my_gen = req->gen;

    ensure_book_dirs(req->book_id);
    int32_t total = req->total_chapters;
    int32_t center = req->center_idx;
    if (total <= 0) {
        goto done;
    }
    if (center < 0) center = 0;
    if (center >= total) center = total - 1;

    /* 优先向后预缓存 8 章，再向前预缓存 2 章，之后继续向后/向前补全其余章节 */
    int32_t fwd_prio = center + 8;
    if (fwd_prio >= total) fwd_prio = total - 1;
    for (int32_t idx = center; idx <= fwd_prio; idx++) {
        if (!prefetch_one(req, my_gen, idx)) goto done;
    }
    int32_t back_prio = center - 2;
    if (back_prio < 0) back_prio = 0;
    for (int32_t idx = center - 1; idx >= back_prio; idx--) {
        if (!prefetch_one(req, my_gen, idx)) goto done;
    }
    for (int32_t idx = fwd_prio + 1; idx < total; idx++) {
        if (!prefetch_one(req, my_gen, idx)) goto done;
    }
    for (int32_t idx = back_prio - 1; idx >= 0; idx--) {
        if (!prefetch_one(req, my_gen, idx)) goto done;
    }

done:
    heap_caps_free(req);
    task_psram_exit();
}

void novel_cache_start_prefetch(const char *book_id, const char *source_id,
                                const char *book_url, int32_t center_idx,
                                int32_t total_chapters)
{
    if (book_id == NULL || source_id == NULL || source_id[0] == '\0' ||
        book_url == NULL || book_url[0] == '\0' || total_chapters <= 0) {
        return;
    }
    net_status_t ns;
    net_infra_get_status(&ns);
    if (!ns.wifi_connected) {
        return;
    }
    uint32_t gen = __atomic_add_fetch(&s_prefetch_gen, 1, __ATOMIC_ACQ_REL);
    prefetch_req_t *req = (prefetch_req_t *)heap_caps_calloc(
        1, sizeof(prefetch_req_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (req == NULL) return;
    req->gen = gen;
    snprintf(req->book_id, sizeof(req->book_id), "%s", book_id);
    snprintf(req->source_id, sizeof(req->source_id), "%s", source_id);
    snprintf(req->book_url, sizeof(req->book_url), "%s", book_url);
    req->center_idx = center_idx;
    req->total_chapters = total_chapters;

    if (task_create_psram_stack(prefetch_task_fn, "novel_pre", 8192, req, 2,
                                NULL, 0) != pdPASS) {
        heap_caps_free(req);
    }
}

void novel_cache_stop_prefetch(void)
{
    __atomic_add_fetch(&s_prefetch_gen, 1, __ATOMIC_ACQ_REL);
}
