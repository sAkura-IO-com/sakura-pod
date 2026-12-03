/**
 * @file novel_http_esp.c
 * @brief novel_http 的 ESP-IDF 实现：esp_http_client + 系统根证书 + 持久连接池。
 *
 * 关键优化：使用 3 个长期存活的 esp_http_client（keep-alive），后续请求复用同一
 * TLS 连接，避免每个分片/章节都重新 DNS+TLS 握手（这是设备端慢于手机的主因）。
 */
#include "novel_http.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "novel_log.h"

static const char *TAG = "novel_http";

#define HTTP_POOL 3

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} resp_t;

typedef struct {
    esp_http_client_handle_t cli;
    resp_t resp;
    bool used;
} http_slot_t;

static http_slot_t s_slots[HTTP_POOL];
static SemaphoreHandle_t s_slot_mutex;
static SemaphoreHandle_t s_slot_avail;
static bool s_pool_inited;

static void pool_init(void)
{
    if (s_pool_inited) {
        return;
    }
    s_slot_mutex = xSemaphoreCreateMutex();
    s_slot_avail = xSemaphoreCreateCounting(HTTP_POOL, HTTP_POOL);
    s_pool_inited = true;
}

static int pool_acquire(void)
{
    pool_init();
    if (s_slot_avail == NULL || s_slot_mutex == NULL) {
        return -1;
    }
    xSemaphoreTake(s_slot_avail, portMAX_DELAY);
    xSemaphoreTake(s_slot_mutex, portMAX_DELAY);
    int idx = -1;
    for (int i = 0; i < HTTP_POOL; i++) {
        if (!s_slots[i].used) {
            s_slots[i].used = true;
            idx = i;
            break;
        }
    }
    xSemaphoreGive(s_slot_mutex);
    if (idx < 0) {
        xSemaphoreGive(s_slot_avail);
    }
    return idx;
}

static void pool_release(int idx)
{
    if (idx < 0) {
        return;
    }
    xSemaphoreTake(s_slot_mutex, portMAX_DELAY);
    s_slots[idx].used = false;
    xSemaphoreGive(s_slot_mutex);
    xSemaphoreGive(s_slot_avail);
}

static esp_err_t on_http_event(esp_http_client_event_t *ev)
{
    resp_t *r = (resp_t *)ev->user_data;
    if (ev->event_id == HTTP_EVENT_ON_DATA && ev->data_len > 0 && r->buf != NULL) {
        const size_t need = r->len + (size_t)ev->data_len + 1;
        if (need > r->cap) {
            size_t ncap = r->cap ? r->cap : 4096;
            while (ncap < need) {
                ncap <<= 1;
            }
            char *nb = heap_caps_realloc(r->buf, ncap, MALLOC_CAP_SPIRAM);
            if (nb == NULL) {
                nb = realloc(r->buf, ncap);
            }
            if (nb == NULL) {
                return ESP_FAIL;
            }
            r->buf = nb;
            r->cap = ncap;
        }
        memcpy(r->buf + r->len, ev->data, (size_t)ev->data_len);
        r->len += (size_t)ev->data_len;
        r->buf[r->len] = '\0';
    }
    return ESP_OK;
}

static void apply_headers(esp_http_client_handle_t cli, const char *headers)
{
    if (headers == NULL) {
        return;
    }
    const char *p = headers;
    while (*p != '\0') {
        const char *nl = strstr(p, "\r\n");
        const size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && len < 512) {
            char line[512];
            memcpy(line, p, len);
            line[len] = '\0';
            char *colon = strchr(line, ':');
            if (colon != NULL) {
                *colon = '\0';
                char *val = colon + 1;
                while (*val == ' ') {
                    val++;
                }
                esp_http_client_set_header(cli, line, val);
            }
        }
        if (nl == NULL) {
            break;
        }
        p = nl + 2;
    }
}

static esp_err_t slot_init_client(int idx, const char *url, int timeout_ms)
{
    http_slot_t *s = &s_slots[idx];
    if (s->cli != NULL) {
        esp_http_client_set_url(s->cli, url);
        esp_http_client_set_timeout_ms(s->cli, timeout_ms > 0 ? timeout_ms : 20000);
        return ESP_OK;
    }
    esp_http_client_config_t cfg = {0};
    cfg.url = url;
    cfg.method = HTTP_METHOD_GET;
    cfg.event_handler = on_http_event;
    cfg.user_data = &s->resp;
    cfg.timeout_ms = timeout_ms > 0 ? timeout_ms : 20000;
    cfg.buffer_size = 4096;
    cfg.buffer_size_tx = 1024;
    cfg.keep_alive_enable = true;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    s->cli = esp_http_client_init(&cfg);
    return s->cli != NULL ? ESP_OK : ESP_FAIL;
}

esp_err_t novel_http_get(const char *url, const char *api_key,
                         const char *extra_headers,
                         char **out_body, size_t *out_len,
                         int *out_status, int timeout_ms)
{
    if (url == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    int idx = pool_acquire();
    if (idx < 0) {
        return ESP_ERR_NO_MEM;
    }
    http_slot_t *s = &s_slots[idx];

    if (s->resp.buf == NULL) {
        s->resp.buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
        if (s->resp.buf == NULL) {
            pool_release(idx);
            return ESP_ERR_NO_MEM;
        }
        s->resp.cap = 4096;
    }
    s->resp.len = 0;
    s->resp.buf[0] = '\0';

    esp_err_t err = slot_init_client(idx, url, timeout_ms);
    if (err != ESP_OK) {
        pool_release(idx);
        return err;
    }

    esp_http_client_set_header(s->cli, "Accept", "application/json");
    if (api_key != NULL && api_key[0] != '\0') {
        esp_http_client_set_header(s->cli, "x-api-key", api_key);
    } else {
        esp_http_client_delete_header(s->cli, "x-api-key");
    }
    apply_headers(s->cli, extra_headers);

    const int64_t t0 = esp_timer_get_time();
    err = esp_http_client_perform(s->cli);
    const int status = esp_http_client_get_status_code(s->cli);
    NOVEL_LOGI(TAG, "GET status=%d %lldms %uB %s", status,
               (long long)((esp_timer_get_time() - t0) / 1000),
               (unsigned)s->resp.len, url);
    if (out_status != NULL) {
        *out_status = status;
    }

    /* 把响应缓冲所有权交给调用方；连接本身保留复用 */
    char *body = s->resp.buf;
    size_t blen = s->resp.len;
    s->resp.buf = NULL;
    s->resp.cap = 0;
    s->resp.len = 0;

    if (out_body != NULL) {
        *out_body = body;
    } else {
        free(body);
    }
    if (out_len != NULL) {
        *out_len = blen;
    }

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GET failed err=%d url=%s（下次重建连接）", (int)err, url);
        esp_http_client_cleanup(s->cli);
        s->cli = NULL;
    }
    pool_release(idx);

    if (err != ESP_OK) {
        return err;
    }
    if (status < 200 || status >= 300) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}
