/**
 * @file legado_client.c
 * @brief legado-js-web HTTP 客户端实现
 */
#include "core/net/legado_client.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "core/api/pod_config.h"
#include "core/net/net_infra.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "legado";

#ifndef LEGADO_DEFAULT_BASE
#define LEGADO_DEFAULT_BASE "https://small-speak.s2kura.tech"
#endif
#ifndef LEGADO_DEFAULT_TOKEN
#define LEGADO_DEFAULT_TOKEN ""
#endif

#define CFG_KEY_BASE  "legado_base"
#define CFG_KEY_TOKEN "legado_tok"

#define SHARD_SIZE 12
#define LEGADO_MAX_SEARCH_BOOKS 96
#define HTTP_TIMEOUT_MS 15000
#define MAX_HTTP_BODY (1024 * 1024)

static legado_source_t *s_sources;
static size_t s_source_cnt;
static legado_book_t *s_live_books;
static size_t s_live_cnt;
static uint32_t s_search_gen;
static uint32_t s_live_gen;
static SemaphoreHandle_t s_live_lock;
static portMUX_TYPE s_live_lock_mux = portMUX_INITIALIZER_UNLOCKED;

static void live_lock(void)
{
    if (s_live_lock == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_live_lock_mux);
        if (s_live_lock == NULL) {
            s_live_lock = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_live_lock_mux);
        if (m != NULL) vSemaphoreDelete(m);
    }
    if (s_live_lock != NULL) {
        xSemaphoreTake(s_live_lock, portMAX_DELAY);
    }
}

static void live_unlock(void)
{
    if (s_live_lock != NULL) {
        xSemaphoreGive(s_live_lock);
    }
}

static void *psram_calloc(size_t n, size_t sz)
{
    void *p = heap_caps_calloc(n, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = calloc(n, sz);
    }
    return p;
}

static void *psram_realloc(void *ptr, size_t sz)
{
    void *p = heap_caps_realloc(ptr, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = realloc(ptr, sz);
    }
    return p;
}

void legado_client_get_config(char *base_out, size_t base_sz,
                              char *token_out, size_t token_sz)
{
    if (base_out != NULL && base_sz > 0) {
        pod_config_get_str(CFG_KEY_BASE, base_out, base_sz, LEGADO_DEFAULT_BASE);
        if (base_out[0] == '\0') {
            snprintf(base_out, base_sz, "%s", LEGADO_DEFAULT_BASE);
        }
        size_t len = strlen(base_out);
        while (len > 0 && base_out[len - 1] == '/') {
            base_out[--len] = '\0';
        }
    }
    if (token_out != NULL && token_sz > 0) {
        pod_config_get_str(CFG_KEY_TOKEN, token_out, token_sz, LEGADO_DEFAULT_TOKEN);
        if (token_out[0] == '\0') {
            snprintf(token_out, token_sz, "%s", LEGADO_DEFAULT_TOKEN);
        }
    }
}

void legado_client_set_config(const char *base, const char *token)
{
    if (base != NULL) {
        pod_config_set_str(CFG_KEY_BASE, base);
    }
    if (token != NULL) {
        pod_config_set_str(CFG_KEY_TOKEN, token);
    }
}

static void url_encode(const char *src, char *dst, size_t dst_sz)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 4 < dst_sz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[j++] = (char)c;
        } else {
            dst[j++] = '%';
            dst[j++] = hex[(c >> 4) & 0xF];
            dst[j++] = hex[c & 0xF];
        }
    }
    dst[j] = '\0';
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    FILE *fp;
    bool oom;
} http_rx_t;

static esp_err_t http_ev_cb(esp_http_client_event_t *evt)
{
    http_rx_t *rx = (http_rx_t *)evt->user_data;
    if (rx == NULL || evt->event_id != HTTP_EVENT_ON_DATA || evt->data_len <= 0) {
        return ESP_OK;
    }
    if (rx->fp != NULL) {
        if (fwrite(evt->data, 1, evt->data_len, rx->fp) != (size_t)evt->data_len) {
            rx->oom = true;
            return ESP_FAIL;
        }
        rx->len += evt->data_len;
        return ESP_OK;
    }
    if (rx->len + evt->data_len + 1 > MAX_HTTP_BODY) {
        rx->oom = true;
        return ESP_FAIL;
    }
    if (rx->len + evt->data_len + 1 > rx->cap) {
        size_t ncap = rx->cap == 0 ? 4096 : rx->cap * 2;
        while (ncap < rx->len + evt->data_len + 1) {
            ncap *= 2;
        }
        char *nb = (char *)psram_realloc(rx->buf, ncap);
        if (nb == NULL) {
            rx->oom = true;
            return ESP_ERR_NO_MEM;
        }
        rx->buf = nb;
        rx->cap = ncap;
    }
    memcpy(rx->buf + rx->len, evt->data, evt->data_len);
    rx->len += evt->data_len;
    rx->buf[rx->len] = '\0';
    return ESP_OK;
}

static bool is_wifi_connected(void)
{
    net_status_t st;
    net_infra_get_status(&st);
    return st.wifi_connected;
}

static esp_err_t http_get_json(const char *path_and_query, cJSON **out_json)
{
    if (!is_wifi_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    char base[128], token[160];
    legado_client_get_config(base, sizeof(base), token, sizeof(token));

    size_t url_sz = strlen(base) + strlen(path_and_query) + 4;
    char *url = (char *)psram_calloc(1, url_sz);
    if (url == NULL) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(url, url_sz, "%s%s", base, path_and_query);

    http_rx_t rx = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .event_handler = http_ev_cb,
        .user_data = &rx,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 4096,
        .buffer_size_tx = 2048,
        .keep_alive_enable = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        heap_caps_free(url);
        return ESP_FAIL;
    }
    if (token[0] != '\0') {
        esp_http_client_set_header(client, "x-api-key", token);
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    heap_caps_free(url);

    if (err != ESP_OK || rx.oom || status < 200 || status >= 300 || rx.buf == NULL) {
        ESP_LOGW(TAG, "GET %s failed: err=%s status=%d", path_and_query,
                 esp_err_to_name(err), status);
        heap_caps_free(rx.buf);
        return err != ESP_OK ? err : ESP_FAIL;
    }

    cJSON *root = cJSON_Parse(rx.buf);
    heap_caps_free(rx.buf);
    if (root == NULL) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out_json = root;
    return ESP_OK;
}

static void str_trim_copy(char *dst, size_t dst_sz, const char *src)
{
    if (dst == NULL || dst_sz == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') {
        src++;
    }
    snprintf(dst, dst_sz, "%s", src);
    size_t len = strlen(dst);
    while (len > 0 && (dst[len - 1] == ' ' || dst[len - 1] == '\t' ||
                       dst[len - 1] == '\r' || dst[len - 1] == '\n')) {
        dst[--len] = '\0';
    }
}

static const char *jstr(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (cJSON_IsString(v) && v->valuestring != NULL) ? v->valuestring : "";
}

#define SOURCES_CACHE_PATH "/sdcard/novel/sources.json"

static esp_err_t parse_sources_json(cJSON *root, const legado_source_t **out_sources,
                                    size_t *out_count)
{
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "sources");
    if (!cJSON_IsArray(arr)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    size_t total = (size_t)cJSON_GetArraySize(arr);
    legado_source_t *list = (legado_source_t *)psram_calloc(
        total > 0 ? total : 1, sizeof(legado_source_t));
    if (list == NULL) {
        return ESP_ERR_NO_MEM;
    }
    size_t cnt = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        const cJSON *en = cJSON_GetObjectItemCaseSensitive(item, "enabled");
        const char *tp = jstr(item, "type");
        if (!cJSON_IsTrue(en) || strcmp(tp, "text") != 0) {
            continue;
        }
        str_trim_copy(list[cnt].id, sizeof(list[cnt].id), jstr(item, "id"));
        str_trim_copy(list[cnt].name, sizeof(list[cnt].name), jstr(item, "name"));
        list[cnt].enabled = true;
        if (list[cnt].id[0] != '\0') {
            cnt++;
        }
    }
    heap_caps_free(s_sources);
    s_sources = list;
    s_source_cnt = cnt;
    if (out_sources) *out_sources = s_sources;
    if (out_count) *out_count = s_source_cnt;
    return ESP_OK;
}

esp_err_t legado_client_fetch_sources(const legado_source_t **out_sources,
                                      size_t *out_count)
{
    live_lock();
    if (s_sources != NULL && s_source_cnt > 0) {
        if (out_sources) *out_sources = s_sources;
        if (out_count) *out_count = s_source_cnt;
        live_unlock();
        return ESP_OK;
    }
    live_unlock();

    /* 优先读取 SD 卡缓存的书源列表，避免重复拉取与超时 */
    FILE *fp = fopen(SOURCES_CACHE_PATH, "rb");
    if (fp != NULL) {
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (sz > 0 && sz < MAX_HTTP_BODY) {
            char *raw = (char *)psram_calloc(1, (size_t)sz + 1);
            if (raw != NULL) {
                size_t rd = fread(raw, 1, (size_t)sz, fp);
                raw[rd] = '\0';
                cJSON *cached = cJSON_Parse(raw);
                heap_caps_free(raw);
                if (cached != NULL) {
                    live_lock();
                    esp_err_t perr = parse_sources_json(cached, out_sources, out_count);
                    size_t cnt = s_source_cnt;
                    live_unlock();
                    cJSON_Delete(cached);
                    if (perr == ESP_OK && cnt > 0) {
                        fclose(fp);
                        ESP_LOGI(TAG, "loaded %u sources from SD cache", (unsigned)cnt);
                        return ESP_OK;
                    }
                }
            }
        }
        fclose(fp);
    }

    cJSON *root = NULL;
    esp_err_t err = http_get_json("/api/sources", &root);
    if (err != ESP_OK) {
        return err;
    }

    live_lock();
    if (s_sources != NULL && s_source_cnt > 0) {
        if (out_sources) *out_sources = s_sources;
        if (out_count) *out_count = s_source_cnt;
        live_unlock();
        cJSON_Delete(root);
        return ESP_OK;
    }
    err = parse_sources_json(root, out_sources, out_count);
    size_t cnt = s_source_cnt;
    live_unlock();
    if (err == ESP_OK && cnt > 0) {
        mkdir("/sdcard/novel", 0775);
        char *dump = cJSON_PrintUnformatted(root);
        if (dump != NULL) {
            FILE *wfp = fopen(SOURCES_CACHE_PATH, "wb");
            if (wfp != NULL) {
                fwrite(dump, 1, strlen(dump), wfp);
                fclose(wfp);
            }
            cJSON_free(dump);
        }
        ESP_LOGI(TAG, "fetched & cached %u enabled text sources", (unsigned)cnt);
    }
    cJSON_Delete(root);
    return err;
}

const char *legado_client_source_name(const char *source_id)
{
    if (source_id == NULL) return "";
    const char *ret = source_id;
    live_lock();
    for (size_t i = 0; i < s_source_cnt; i++) {
        if (strcmp(s_sources[i].id, source_id) == 0) {
            ret = s_sources[i].name;
            break;
        }
    }
    live_unlock();
    return ret;
}

static void merge_hit(legado_book_t **io_books, size_t *io_cnt, size_t *io_cap,
                      const char *source_id, const cJSON *hit)
{
    char name[128], author[64];
    const char *raw_title = jstr(hit, "title");
    if (raw_title[0] == '\0') raw_title = jstr(hit, "name");
    str_trim_copy(name, sizeof(name), raw_title);
    str_trim_copy(author, sizeof(author), jstr(hit, "author"));
    if (name[0] == '\0') {
        return;
    }

    const char *book_url = jstr(hit, "url");
    if (book_url[0] == '\0') book_url = jstr(hit, "bookUrl");
    if (book_url[0] == '\0') {
        return;
    }
    const char *cover = jstr(hit, "coverUrl");
    const char *intro = jstr(hit, "intro");
    const char *kind = jstr(hit, "kind");
    const char *wc = jstr(hit, "wordCount");
    const char *last_ch = jstr(hit, "lastChapterName");

    /* 查找是否已有同名同作者的书 */
    legado_book_t *target = NULL;
    for (size_t i = 0; i < *io_cnt; i++) {
        if (strcmp((*io_books)[i].name, name) == 0 &&
            strcmp((*io_books)[i].author, author) == 0) {
            target = &(*io_books)[i];
            break;
        }
    }

    if (target == NULL) {
        if (*io_cnt >= LEGADO_MAX_SEARCH_BOOKS) {
            return;
        }
        if (*io_cnt >= *io_cap) {
            size_t ncap = *io_cap + 24;
            if (ncap > LEGADO_MAX_SEARCH_BOOKS) {
                ncap = LEGADO_MAX_SEARCH_BOOKS;
            }
            legado_book_t *nb = (legado_book_t *)psram_realloc(
                *io_books, ncap * sizeof(legado_book_t));
            if (nb == NULL) {
                return;
            }
            *io_books = nb;
            *io_cap = ncap;
        }
        target = &(*io_books)[(*io_cnt)++];
        memset(target, 0, sizeof(*target));
        snprintf(target->name, sizeof(target->name), "%s", name);
        snprintf(target->author, sizeof(target->author), "%s", author);
    }

    if (target->intro[0] == '\0' && intro[0] != '\0') {
        str_trim_copy(target->intro, sizeof(target->intro), intro);
    }
    if (target->kind[0] == '\0' && kind[0] != '\0') {
        str_trim_copy(target->kind, sizeof(target->kind), kind);
    }
    if (target->word_count[0] == '\0' && wc[0] != '\0') {
        str_trim_copy(target->word_count, sizeof(target->word_count), wc);
    }
    if (target->cover_url[0] == '\0' && cover[0] != '\0') {
        snprintf(target->cover_url, sizeof(target->cover_url), "%s", cover);
    }

    /* 查重该 source_id 是否已录入 */
    for (size_t s = 0; s < target->source_count; s++) {
        if (strcmp(target->sources[s].source_id, source_id) == 0) {
            return;
        }
    }
    if (target->source_count < LEGADO_MAX_SOURCES_PER_BOOK) {
        legado_book_source_ref_t *ref = &target->sources[target->source_count++];
        snprintf(ref->source_id, sizeof(ref->source_id), "%s", source_id);
        snprintf(ref->source_name, sizeof(ref->source_name), "%s",
                 legado_client_source_name(source_id));
        snprintf(ref->book_url, sizeof(ref->book_url), "%s", book_url);
        snprintf(ref->last_chapter, sizeof(ref->last_chapter), "%s", last_ch);
        snprintf(ref->cover_url, sizeof(ref->cover_url), "%s", cover);
    }
}

esp_err_t legado_client_search_sharded(const char *keyword,
                                       const volatile bool *cancel_flag,
                                       legado_search_cb_t cb, void *ctx,
                                       legado_book_t **out_books,
                                       size_t *out_count)
{
    if (keyword == NULL || keyword[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    const legado_source_t *srcs = NULL;
    size_t src_cnt = 0;
    esp_err_t err = legado_client_fetch_sources(&srcs, &src_cnt);
    if (err != ESP_OK || src_cnt == 0) {
        return err != ESP_OK ? err : ESP_ERR_NOT_FOUND;
    }

    char kw_enc[256];
    url_encode(keyword, kw_enc, sizeof(kw_enc));

    legado_book_t *books = NULL;
    size_t book_cnt = 0;
    size_t book_cap = 0;
    const uint32_t my_gen = __atomic_add_fetch(&s_search_gen, 1, __ATOMIC_ACQ_REL);
    live_lock();
    s_live_gen = my_gen;
    s_live_books = NULL;
    s_live_cnt = 0;
    live_unlock();

    const size_t total_shards = (src_cnt + SHARD_SIZE - 1) / SHARD_SIZE;
    size_t ok_shards = 0;
    esp_err_t last_err = ESP_OK;
    bool cancelled = false;
    for (size_t shard = 0; shard < total_shards; shard++) {
        if (cancel_flag && *cancel_flag) {
            cancelled = true;
            break;
        }
        size_t start = shard * SHARD_SIZE;
        size_t end = start + SHARD_SIZE;
        if (end > src_cnt) end = src_cnt;

        char ids[800];
        ids[0] = '\0';
        size_t pos = 0;
        for (size_t i = start; i < end; i++) {
            char sid_e[144];
            url_encode(srcs[i].id, sid_e, sizeof(sid_e));
            size_t slen = strlen(sid_e);
            size_t sep = (pos > 0) ? 1 : 0;
            if (pos + sep + slen >= sizeof(ids)) break;
            if (sep) ids[pos++] = ',';
            memcpy(ids + pos, sid_e, slen + 1);
            pos += slen;
        }

        char query[1152];
        snprintf(query, sizeof(query), "/api/search?keyword=%s&sourceIds=%s",
                 kw_enc, ids);

        cJSON *root = NULL;
        esp_err_t qerr = http_get_json(query, &root);
        if (qerr == ESP_OK) {
            ok_shards++;
            const cJSON *groups = cJSON_GetObjectItemCaseSensitive(root, "groups");
            const cJSON *grp = NULL;
            live_lock();
            cJSON_ArrayForEach(grp, groups) {
                const char *sid = jstr(grp, "sourceId");
                const cJSON *hits = cJSON_GetObjectItemCaseSensitive(grp, "hits");
                const cJSON *hit = NULL;
                cJSON_ArrayForEach(hit, hits) {
                    merge_hit(&books, &book_cnt, &book_cap, sid, hit);
                }
            }
            if (s_live_gen == my_gen) {
                s_live_books = books;
                s_live_cnt = book_cnt;
            }
            live_unlock();
            cJSON_Delete(root);
        } else {
            last_err = qerr;
        }

        if (cancel_flag && *cancel_flag) {
            cancelled = true;
            break;
        }
        if (cb != NULL) {
            cb(books, book_cnt, shard + 1, total_shards, ctx);
        }
    }

    live_lock();
    if (s_live_gen == my_gen) {
        s_live_books = NULL;
        s_live_cnt = 0;
    }
    live_unlock();

    if (out_books != NULL) {
        *out_books = books;
    } else {
        heap_caps_free(books);
    }
    if (out_count != NULL) {
        *out_count = book_cnt;
    }
    if (!cancelled && ok_shards == 0 && total_shards > 0) {
        return last_err != ESP_OK ? last_err : ESP_FAIL;
    }
    return ESP_OK;
}

bool legado_client_search_get_live_book(size_t idx, const char *name,
                                        const char *author,
                                        legado_book_t *out_book)
{
    if (out_book == NULL) return false;
    bool found = false;
    live_lock();
    if (s_live_books != NULL && s_live_cnt > 0) {
        if (idx < s_live_cnt &&
            (name == NULL || strcmp(s_live_books[idx].name, name) == 0)) {
            *out_book = s_live_books[idx];
            found = true;
        } else if (name != NULL) {
            for (size_t i = 0; i < s_live_cnt; i++) {
                if (strcmp(s_live_books[i].name, name) == 0 &&
                    (author == NULL || strcmp(s_live_books[i].author, author) == 0)) {
                    *out_book = s_live_books[i];
                    found = true;
                    break;
                }
            }
        }
    }
    live_unlock();
    return found;
}

esp_err_t legado_client_fetch_detail(const char *source_id,
                                     const char *book_url,
                                     legado_book_t *io_book)
{
    if (source_id == NULL || book_url == NULL || io_book == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    char sid_e[144], url_e[780], query[1024];
    url_encode(source_id, sid_e, sizeof(sid_e));
    url_encode(book_url, url_e, sizeof(url_e));
    snprintf(query, sizeof(query), "/api/detail?sourceId=%s&url=%s", sid_e, url_e);

    cJSON *root = NULL;
    esp_err_t err = http_get_json(query, &root);
    if (err != ESP_OK) {
        return err;
    }

    const char *intro = jstr(root, "intro");
    const char *kind = jstr(root, "kind");
    const char *wc = jstr(root, "wordCount");
    const char *cover = jstr(root, "coverUrl");
    if (intro[0] != '\0') str_trim_copy(io_book->intro, sizeof(io_book->intro), intro);
    if (kind[0] != '\0') str_trim_copy(io_book->kind, sizeof(io_book->kind), kind);
    if (wc[0] != '\0') str_trim_copy(io_book->word_count, sizeof(io_book->word_count), wc);
    if (cover[0] != '\0') snprintf(io_book->cover_url, sizeof(io_book->cover_url), "%s", cover);

    cJSON_Delete(root);
    return ESP_OK;
}

esp_err_t legado_client_fetch_toc(const char *source_id, const char *book_url,
                                  legado_toc_item_t **out_items,
                                  size_t *out_count)
{
    if (source_id == NULL || book_url == NULL || out_items == NULL || out_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    char sid_e[144], url_e[780], query[1024];
    url_encode(source_id, sid_e, sizeof(sid_e));
    url_encode(book_url, url_e, sizeof(url_e));
    snprintf(query, sizeof(query), "/api/toc?sourceId=%s&url=%s", sid_e, url_e);

    cJSON *root = NULL;
    esp_err_t err = http_get_json(query, &root);
    if (err != ESP_OK) {
        return err;
    }

    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "chapters");
    if (!cJSON_IsArray(arr)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }

    size_t cnt = (size_t)cJSON_GetArraySize(arr);
    legado_toc_item_t *items = (legado_toc_item_t *)psram_calloc(
        cnt > 0 ? cnt : 1, sizeof(legado_toc_item_t));
    if (items == NULL) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }

    size_t idx = 0;
    const cJSON *ch = NULL;
    cJSON_ArrayForEach(ch, arr) {
        const char *ct = jstr(ch, "title");
        if (ct[0] == '\0') ct = jstr(ch, "name");
        if (ct[0] == '\0') ct = jstr(ch, "chapterName");
        str_trim_copy(items[idx].title, sizeof(items[idx].title), ct);
        const cJSON *ji = cJSON_GetObjectItemCaseSensitive(ch, "index");
        items[idx].index = cJSON_IsNumber(ji) ? (int32_t)ji->valueint : (int32_t)idx;
        idx++;
    }
    cJSON_Delete(root);

    *out_items = items;
    *out_count = idx;
    return ESP_OK;
}

esp_err_t legado_client_fetch_chapter(const char *source_id,
                                      const char *book_url, int32_t index,
                                      char **out_text, size_t *out_len)
{
    if (source_id == NULL || book_url == NULL || out_text == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    char sid_e[144], url_e[780], query[1056];
    url_encode(source_id, sid_e, sizeof(sid_e));
    url_encode(book_url, url_e, sizeof(url_e));
    snprintf(query, sizeof(query), "/api/chapter?sourceId=%s&url=%s&index=%ld",
             sid_e, url_e, (long)index);

    cJSON *root = NULL;
    esp_err_t err = http_get_json(query, &root);
    if (err != ESP_OK) {
        return err;
    }

    const char *txt = jstr(root, "text");
    size_t len = strlen(txt);
    if (len == 0) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    char *copy = (char *)psram_calloc(1, len + 1);
    if (copy == NULL) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    memcpy(copy, txt, len + 1);
    cJSON_Delete(root);

    *out_text = copy;
    if (out_len != NULL) {
        *out_len = len;
    }
    return ESP_OK;
}

esp_err_t legado_client_download_cover(const char *cover_url,
                                       const char *dest_path)
{
    if (cover_url == NULL || cover_url[0] == '\0' || dest_path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!is_wifi_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    char base[128], token[160], url_e[780];
    legado_client_get_config(base, sizeof(base), token, sizeof(token));
    url_encode(cover_url, url_e, sizeof(url_e));

    char full_url[1024];
    snprintf(full_url, sizeof(full_url), "%s/api/cover?url=%s", base, url_e);

    char tmp_path[160];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dest_path);
    FILE *fp = fopen(tmp_path, "wb");
    if (fp == NULL) {
        return ESP_FAIL;
    }

    http_rx_t rx = {.fp = fp};
    esp_http_client_config_t cfg = {
        .url = full_url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .event_handler = http_ev_cb,
        .user_data = &rx,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 4096,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        fclose(fp);
        remove(tmp_path);
        return ESP_FAIL;
    }
    if (token[0] != '\0') {
        esp_http_client_set_header(client, "x-api-key", token);
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    fclose(fp);

    if (err != ESP_OK || rx.oom || status < 200 || status >= 300 || rx.len == 0) {
        remove(tmp_path);
        return ESP_FAIL;
    }
    if (rename(tmp_path, dest_path) != 0) {
        remove(dest_path);
        if (rename(tmp_path, dest_path) != 0) {
            remove(tmp_path);
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}
