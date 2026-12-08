#include "core/net/net_log.h"
#include "core/net/net_infra.h"
#include "core/storage/config_store.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/portmacro.h"

#include "lwip/sockets.h"
#include "lwip/inet.h"

#if CONFIG_POD_NETLOG_ENABLE

#define NET_LOG_SLOT_SIZE  256
#define NET_LOG_SLOT_COUNT 32

typedef struct {
    uint16_t len;
    uint8_t data[NET_LOG_SLOT_SIZE];
} net_log_slot_t;

static const char *TAG = "net_log";

static net_log_slot_t s_slots[NET_LOG_SLOT_COUNT];
static uint32_t s_head = 0;
static uint32_t s_tail = 0;
static uint32_t s_count = 0;
static uint32_t s_dropped = 0;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static volatile bool s_enabled = false;
static vprintf_like_t s_orig_vprintf = NULL;

static void net_log_ring_push(const char *data, int len)
{
    if (len < 0) len = 0;
    if (len > NET_LOG_SLOT_SIZE - 1) len = NET_LOG_SLOT_SIZE - 1;

    portENTER_CRITICAL_SAFE(&s_lock);
    net_log_slot_t *slot = &s_slots[s_head];
    memcpy(slot->data, data, len);
    slot->data[len] = '\0';
    slot->len = (uint16_t)len;
    s_head = (s_head + 1) % NET_LOG_SLOT_COUNT;
    if (s_count == NET_LOG_SLOT_COUNT) {
        s_tail = (s_tail + 1) % NET_LOG_SLOT_COUNT;
        s_dropped++;
    } else {
        s_count++;
    }
    portEXIT_CRITICAL_SAFE(&s_lock);
}

static int net_log_vprintf(const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);

    if (!s_enabled) {
        int ret = s_orig_vprintf ? s_orig_vprintf(fmt, ap) : vprintf(fmt, ap);
        va_end(ap2);
        return ret;
    }

    char buf[NET_LOG_SLOT_SIZE];
    int len = vsnprintf(buf, sizeof(buf), fmt, ap2);
    va_end(ap2);
    if (len < 0) len = 0;
    if (len >= (int)sizeof(buf)) len = (int)sizeof(buf) - 1;
    net_log_ring_push(buf, len);

    return s_orig_vprintf ? s_orig_vprintf(fmt, ap) : vprintf(fmt, ap);
}

static bool net_log_wifi_ready(void)
{
    net_status_t st = {0};
    net_infra_get_status(&st);
    return st.wifi_connected && st.ip[0] != '\0';
}

static void net_log_task(void *arg)
{
    (void)arg;
    int sock = -1;
    struct sockaddr_in dest = {0};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(net_log_target_port());
    dest.sin_addr.s_addr = inet_addr(net_log_target_host());
    bool dest_ok = dest.sin_addr.s_addr != INADDR_NONE;

    if (!dest_ok) {
        ESP_LOGE(TAG, "invalid host: %s", net_log_target_host());
    }

    char batch[1200];

    while (1) {
        if (!s_enabled) {
            if (sock >= 0) { close(sock); sock = -1; }
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (!dest_ok || !net_log_wifi_ready()) {
            if (sock >= 0) { close(sock); sock = -1; }
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (sock < 0) {
            sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (sock < 0) {
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
        }

        int batch_len = 0;
        bool got = false;
        while (batch_len + NET_LOG_SLOT_SIZE < (int)sizeof(batch)) {
            net_log_slot_t slot;
            portENTER_CRITICAL_SAFE(&s_lock);
            if (s_count == 0) {
                portEXIT_CRITICAL_SAFE(&s_lock);
                break;
            }
            slot = s_slots[s_tail];
            s_tail = (s_tail + 1) % NET_LOG_SLOT_COUNT;
            s_count--;
            portEXIT_CRITICAL_SAFE(&s_lock);

            got = true;
            if (batch_len + slot.len >= (int)sizeof(batch)) break;
            memcpy(batch + batch_len, slot.data, slot.len);
            batch_len += slot.len;
        }

        if (got && batch_len > 0) {
            bool sent_ok = false;
            for (int retry = 0; retry < 4; retry++) {
                int sent = sendto(sock, batch, batch_len, 0,
                                  (struct sockaddr *)&dest, sizeof(dest));
                if (sent >= 0) {
                    sent_ok = true;
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            if (!sent_ok) {
                portENTER_CRITICAL_SAFE(&s_lock);
                s_dropped++;
                portEXIT_CRITICAL_SAFE(&s_lock);
            }
            /* 给 LwIP 留出发送缓冲回收时间，避免启动期日志突发把 socket 打满。 */
            vTaskDelay(pdMS_TO_TICKS(2));
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

void net_log_init(void)
{
    s_enabled = config_store_get_bool("netlog_on", false);
    ESP_LOGI(TAG, "net_log init: enabled=%d host=%s port=%d", (int)s_enabled,
             net_log_target_host(), net_log_target_port());
    s_orig_vprintf = esp_log_set_vprintf(net_log_vprintf);
    xTaskCreate(net_log_task, "net_log", 4096, NULL, 3, NULL);
}

bool net_log_get_enabled(void)
{
    return s_enabled;
}

void net_log_set_enabled(bool on)
{
    if (s_enabled == on) return;
    s_enabled = on;
    config_store_set_bool("netlog_on", on);

    portENTER_CRITICAL_SAFE(&s_lock);
    s_head = s_tail = s_count = 0;
    s_dropped = 0;
    portEXIT_CRITICAL_SAFE(&s_lock);
}

const char *net_log_target_host(void)
{
    return CONFIG_POD_NETLOG_HOST;
}

int net_log_target_port(void)
{
    return CONFIG_POD_NETLOG_PORT;
}

#else

void net_log_init(void) {}

bool net_log_get_enabled(void)
{
    return false;
}

void net_log_set_enabled(bool on)
{
    (void)on;
}

const char *net_log_target_host(void)
{
    return "";
}

int net_log_target_port(void)
{
    return 0;
}

#endif