/**
 * @file novel_cover_ui.c
 * @brief 封面异步加载：单后台任务 + 队列；缓存/下载字节 → JPEG 解码 → 回 UI。
 */
#include "core/ui/novel_cover_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "core/image/cover_jpeg.h"
#include "core/utils/task_psram.h"

#include "novel_cover.h"
#include "novel_log.h"

static const char *TAG = "novel_cover_ui";

typedef struct {
    lv_obj_t *img;
    char url[300];
} cover_req_t;

typedef struct {
    lv_obj_t *img;
    lv_image_dsc_t *dsc;
} cover_apply_t;

static QueueHandle_t s_q;
static bool s_inited;

static void apply_cb(void *p)
{
    cover_apply_t *a = (cover_apply_t *)p;
    if (a->img != NULL && lv_obj_is_valid(a->img)) {
        lv_image_dsc_t *old = (lv_image_dsc_t *)lv_obj_get_user_data(a->img);
        lv_obj_t *box = lv_obj_get_parent(a->img);
        int32_t bw = box != NULL ? lv_obj_get_width(box) : lv_obj_get_width(a->img);
        int32_t bh = box != NULL ? lv_obj_get_height(box) : lv_obj_get_height(a->img);
        int32_t sw = (int32_t)a->dsc->header.w;
        int32_t sh = (int32_t)a->dsc->header.h;
        lv_image_set_src(a->img, a->dsc);
        if (sw > 0 && sh > 0 && bw > 0 && bh > 0) {
            int32_t sx = (bw << 8) / sw;
            int32_t sy = (bh << 8) / sh;
            int32_t sc = sx < sy ? sx : sy;
            lv_image_set_pivot(a->img, sw / 2, sh / 2);
            lv_image_set_scale(a->img, (uint32_t)sc);
        }
        lv_obj_set_user_data(a->img, a->dsc);
        if (old != NULL) {
            cover_jpeg_free(old);
            free(old);
        }
    } else if (a->dsc != NULL) {
        cover_jpeg_free(a->dsc);
        free(a->dsc);
    }
    free(a);
}

static void cover_worker(void *arg)
{
    (void)arg;
    for (;;) {
        cover_req_t *req = NULL;
        if (xQueueReceive(s_q, &req, portMAX_DELAY) != pdTRUE || req == NULL) {
            continue;
        }
        void *buf = NULL;
        size_t len = 0;
        if (novel_cover_load(req->url, &buf, &len) == 0) {
            lv_image_dsc_t *dsc = (lv_image_dsc_t *)calloc(1, sizeof(*dsc));
            if (dsc != NULL) {
                esp_err_t r = cover_jpeg_decode((const uint8_t *)buf, (uint32_t)len, dsc);
                NOVEL_LOGI(TAG, "cover %s: %uB decode=%d %ux%u", req->url,
                           (unsigned)len, (int)r, (unsigned)dsc->header.w,
                           (unsigned)dsc->header.h);
                if (r == ESP_OK) {
                    cover_apply_t *a = (cover_apply_t *)malloc(sizeof(*a));
                    if (a != NULL) {
                        a->img = req->img;
                        a->dsc = dsc;
                        lv_async_call(apply_cb, a);
                        dsc = NULL;
                    }
                }
                if (dsc != NULL) {
                    cover_jpeg_free(dsc);
                    free(dsc);
                }
            }
            free(buf);
        }
        free(req);
    }
}

void novel_cover_ui_init(void)
{
    if (s_inited) {
        return;
    }
    s_inited = true;
    s_q = xQueueCreate(32, sizeof(cover_req_t *));
    task_create_psram_stack(cover_worker, "novel_cover", 12288, NULL, 4, NULL, 1);
}

void novel_cover_ui_request(lv_obj_t *img, const char *cover_url)
{
    if (img == NULL || cover_url == NULL || cover_url[0] == '\0') {
        return;
    }
    novel_cover_ui_init();
    cover_req_t *req = (cover_req_t *)malloc(sizeof(*req));
    if (req == NULL) {
        return;
    }
    req->img = img;
    snprintf(req->url, sizeof(req->url), "%s", cover_url);
    NOVEL_LOGI(TAG, "cover request %s", req->url);
    if (xQueueSend(s_q, &req, 0) != pdTRUE) {
        free(req);
    }
}
