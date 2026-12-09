/**
 * @file uext_usb.c
 * @brief 副屏 USB 设备端实现（描述符 / 收帧 / FIDO 栈切换）
 */
#include "core/hardware/uext/uext_usb.h"

#include <string.h>

#include "core/api/pod_fido.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "tinyusb.h"
#include "tusb.h"

static const char *TAG = "uext_usb";

/* ------------------------------------------------------------------ */
/* 描述符                                                              */
/* ------------------------------------------------------------------ */
#define UEXT_VID 0x303A
#define UEXT_PID 0x2987

/* Product 字符串同时是给 Windows IDD 驱动的"设备能力"描述：
 *   R<宽>x<高> / Ejpg<质量 1~10> / Fps<上限> / Bl<单帧上限 KB>
 * ⚠ esp_tinyusb 的字符串缓冲只有 32 字符（含结尾），超过会被截断，
 *   所以不要加多余前缀。480x480 在驱动固定模式表里，460x460 不在。 */
#define UEXT_PRODUCT_STR "R480x480_Ejpg6_Fps60_Bl128"

static const tusb_desc_device_t s_desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_UNSPECIFIED,
    .bDeviceSubClass = TUSB_CLASS_UNSPECIFIED,
    .bDeviceProtocol = TUSB_CLASS_UNSPECIFIED,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = UEXT_VID,
    .idProduct = UEXT_PID,
    .bcdDevice = 0x0101,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

#define UEXT_ITF_NUM 0
#define UEXT_EP_OUT  0x01
#define UEXT_EP_IN   0x82

/* ESP32-S31 的 TinyUSB 编译出来 TUD_OPT_HIGH_SPEED=1（TUP_RHPORT_HIGHSPEED=1），
   所以即使工程里 Kconfig 选的是 FS，设备实际也跑高速，并且栈要求同时提供
   FS / HS 配置描述符 + device qualifier。FS 端点按规范 64B，HS 用 512B。 */
#define UEXT_EP_SIZE_FS 64
#define UEXT_EP_SIZE_HS 512

#define UEXT_CONFIG_DESC(ep_size)                                        \
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_VENDOR_DESC_LEN, \
                          0, 250),                                       \
    TUD_VENDOR_DESCRIPTOR(UEXT_ITF_NUM, 4, UEXT_EP_OUT, UEXT_EP_IN, ep_size)

static const uint8_t s_desc_config_fs[] = { UEXT_CONFIG_DESC(UEXT_EP_SIZE_FS) };
static const uint8_t s_desc_config_hs[] = { UEXT_CONFIG_DESC(UEXT_EP_SIZE_HS) };

#if (TUD_OPT_HIGH_SPEED)
static const tusb_desc_device_qualifier_t s_desc_qualifier = {
    .bLength = sizeof(tusb_desc_device_qualifier_t),
    .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_UNSPECIFIED,
    .bDeviceSubClass = TUSB_CLASS_UNSPECIFIED,
    .bDeviceProtocol = TUSB_CLASS_UNSPECIFIED,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .bNumConfigurations = 1,
    .bReserved = 0,
};
#endif

static const char *s_string_desc[] = {
    (const char[]){0x09, 0x04},  /* 0: LANGID en-US */
    "SakuraPod",                 /* 1: Manufacturer */
    UEXT_PRODUCT_STR,            /* 2: Product（驱动读这个） */
    "SAKURA-UEXT",               /* 3: Serial */
    "display",                   /* 4: Vendor interface */
};

/* ------------------------------------------------------------------ */
/* FIDO USB 栈切换                                                     */
/* ------------------------------------------------------------------ */
/* pico-keys-sdk 在 usb_descriptors.c 里导出该全局配置（picokeys 已启动时有效） */
extern tinyusb_config_t tusb_cfg;

static bool s_usb_active;          /* 我们的设备已安装（vendor 回调分流用） */
static bool s_have_fido_cfg;
static bool s_mounted;
static tinyusb_config_t s_fido_cfg;

/* 收帧解析状态（帧池建立/销毁时重置） */
static uext_frame_t *s_cur_frame;
static bool s_skip_frame;
static uext_frame_info_t s_skip_info;
static int s_fps_count;
static int64_t s_fps_t0;


static esp_err_t fido_usb_restore(void)
{
    if (!s_have_fido_cfg) {
        return ESP_OK;
    }
    s_have_fido_cfg = false;
    esp_err_t err = tinyusb_driver_install(&s_fido_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "restore FIDO usb failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "FIDO usb restored");
    }
    return err;
}

static esp_err_t our_usb_install(void)
{
    const tinyusb_config_t cfg = {
        .device_descriptor = &s_desc_device,
        .string_descriptor = s_string_desc,
        .string_descriptor_count = sizeof(s_string_desc) / sizeof(s_string_desc[0]),
        .external_phy = false,
#if (TUD_OPT_HIGH_SPEED)
        .fs_configuration_descriptor = s_desc_config_fs,
        .hs_configuration_descriptor = s_desc_config_hs,
        .qualifier_descriptor = &s_desc_qualifier,
#else
        .configuration_descriptor = s_desc_config_fs,
#endif
    };
    return tinyusb_driver_install(&cfg);
}

esp_err_t uext_usb_start(void)
{
    if (s_usb_active) {
        return ESP_OK;
    }
    s_mounted = false;
    /* 先置位：卸载 FIDO 到装上我们之间若还有残留回调，也不要把数据丢给 FIDO */
    s_usb_active = true;

    if (pod_fido_is_started()) {
        s_fido_cfg = tusb_cfg;
        s_have_fido_cfg = true;
        esp_err_t err = tinyusb_driver_uninstall();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "uninstall FIDO usb failed: %s", esp_err_to_name(err));
            s_usb_active = false;
            s_have_fido_cfg = false;
            return err;
        }
        ESP_LOGI(TAG, "FIDO usb released for secondary screen");
    }

    esp_err_t err = uext_frames_init(UEXT_FRAME_COUNT, UEXT_FRAME_LIMIT_B);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "frame pool init failed");
        goto fail;
    }
    /* 上一轮可能在半帧处退出，静态解析状态必须清零（s_cur_frame 指向的
       旧缓冲已经随帧池释放） */
    s_cur_frame = NULL;
    s_skip_frame = false;
    memset(&s_skip_info, 0, sizeof(s_skip_info));
    s_fps_count = 0;
    s_fps_t0 = 0;
    err = our_usb_install();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "install uext usb failed: %s", esp_err_to_name(err));
        uext_frames_deinit();
        goto fail;
    }
    ESP_LOGI(TAG, "uext usb up (VID %04X PID %04X, %s)", UEXT_VID, UEXT_PID,
             UEXT_PRODUCT_STR);
    return ESP_OK;

fail:
    s_usb_active = false;
    fido_usb_restore();
    return err;
}

void uext_usb_stop(void)
{
    if (!s_usb_active) {
        return;
    }
    /* 先停栈，保证 vendor 回调不会再进来，再释放帧池 */
    tinyusb_driver_uninstall();
    s_cur_frame = NULL;
    s_skip_frame = false;
    uext_frames_deinit();
    s_usb_active = false;
    s_mounted = false;
    ESP_LOGI(TAG, "uext usb down");
    fido_usb_restore();
}

uext_frame_t *uext_usb_take_frame(uint32_t timeout_ms)
{
    return uext_frame_get_filled(timeout_ms);
}

void uext_usb_release_frame(uext_frame_t *frame)
{
    uext_frame_return_empty(frame);
}

bool uext_usb_mounted(void)
{
    return s_mounted;
}

/* ------------------------------------------------------------------ */
/* Vendor 收帧（协议与 Espressif usb_extend_screen 一致）               */
/* ------------------------------------------------------------------ */
#define UEXT_TYPE_JPG  3
#define UEXT_TYPE_END  0xff

typedef struct {
    uint16_t crc16;
    uint8_t type;
    uint8_t cmd;
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;
    uint32_t frame_id : 10;
    uint32_t payload_total : 22;
} __attribute__((packed)) uext_frame_header_t;

#define UEXT_RX_CHUNK 512

static void vendor_frame_complete(uext_frame_t *f)
{
    /* 帧收满：投给解码任务；任务忙（队列满）时直接丢掉，不阻塞 USB */
    if (uext_frame_send_filled(f) != ESP_OK) {
        uext_frame_return_empty(f);
    }
}

static void vendor_new_header(uint8_t *buf, int len)
{
    const uext_frame_header_t *h = (const uext_frame_header_t *)buf;
    const uint32_t first_payload = (uint32_t)len - sizeof(*h);

    if (h->type != UEXT_TYPE_JPG) {
        /* 非 JPEG / ZLP 结束帧：跳过剩余数据 */
        if (h->type != UEXT_TYPE_END) {
            ESP_LOGW(TAG, "drop frame type %u", h->type);
        }
        s_skip_frame = true;
        s_skip_info.total = h->payload_total;
        s_skip_info.received = first_payload;
        if (s_skip_info.received >= s_skip_info.total) {
            s_skip_frame = false;
        }
        return;
    }

    /* 只接受驱动模式表里的 480x480。若日志一直报 800x480 等尺寸，说明
       Windows 端读到了服务级注册表覆盖值：
       HKLM\SYSTEM\CurrentControlSet\Services\xfz1986_usb_graphic\Parameters
       的 udisp，删掉该值后主机才会用本机 Product 字符串里的 480x480。 */
    if (h->width != UEXT_STREAM_W || h->height != UEXT_STREAM_H) {
        static uint32_t s_last_bad = 0;
        const uint32_t sig = ((uint32_t)h->width << 16) | h->height;
        if (sig != s_last_bad) {
            s_last_bad = sig;
            ESP_LOGW(TAG, "drop jpeg %ux%u (only %dx%d supported; "
                          "check the driver registry udisp override)",
                     h->width, h->height, UEXT_STREAM_W, UEXT_STREAM_H);
        }
        s_skip_frame = true;
        s_skip_info.total = h->payload_total;
        s_skip_info.received = first_payload;
        if (s_skip_info.received >= s_skip_info.total) {
            s_skip_frame = false;
        }
        return;
    }
    if (h->payload_total == 0 || h->payload_total > UEXT_FRAME_LIMIT_B) {
        ESP_LOGW(TAG, "drop jpeg: %u B over limit", (unsigned)h->payload_total);
        s_skip_frame = true;
        s_skip_info.total = h->payload_total;
        s_skip_info.received = first_payload;
        if (s_skip_info.received >= s_skip_info.total) {
            s_skip_frame = false;
        }
        return;
    }

    uext_frame_t *f = uext_frame_get_empty();
    if (f == NULL) {
        s_skip_frame = true;
        s_skip_info.total = h->payload_total;
        s_skip_info.received = first_payload;
        if (s_skip_info.received >= s_skip_info.total) {
            s_skip_frame = false;
        }
        return;
    }

    s_cur_frame = f;
    f->info.width = h->width;
    f->info.height = h->height;
    f->info.total = h->payload_total;
    f->info.received = 0;

    uint32_t copy = first_payload;
    if (copy > f->info.total) {
        copy = f->info.total;
    }
    if (copy > 0) {
        memcpy(f->data, buf + sizeof(*h), copy);
        f->info.received = copy;
    }
    if (f->info.received >= f->info.total) {
        vendor_frame_complete(f);
        s_cur_frame = NULL;
        s_fps_count++;
        if (s_fps_count == 50) {
            const int64_t now = esp_timer_get_time();
            if (s_fps_t0 > 0) {
                ESP_LOGI(TAG, "usb fps: %.1f",
                         50.0f * 1000000.0f / (float)(now - s_fps_t0));
            }
            s_fps_t0 = now;
            s_fps_count = 0;
        }
    }
}

/* 返回 true 表示这一块数据已经消费完了本帧（无需再追加） */
static bool vendor_append(uext_frame_t *f, const uint8_t *data, uint32_t len)
{
    if (f == NULL || len == 0) {
        return false;
    }
    uint32_t room = f->info.total - f->info.received;
    if (len > room) {
        len = room;
    }
    memcpy(f->data + f->info.received, data, len);
    f->info.received += len;
    if (f->info.received >= f->info.total) {
        vendor_frame_complete(f);
        s_cur_frame = NULL;
        return true;
    }
    return false;
}

static void vendor_rx(uint8_t itf, const uint8_t *buffer, uint16_t bufsize)
{
    static uint8_t rx[UEXT_RX_CHUNK];
    const bool is_vendor0 = (itf == UEXT_ITF_NUM);

    while (tud_vendor_n_available(itf)) {
        int len = (int)tud_vendor_n_read(itf, rx, sizeof(rx));
        if (len <= 0) {
            break;
        }
        if (!is_vendor0) {
            continue;
        }
        if (s_cur_frame == NULL && !s_skip_frame) {
            if (len < (int)sizeof(uext_frame_header_t)) {
                ESP_LOGW(TAG, "short header %d", len);
                continue;
            }
            vendor_new_header(rx, len);
        } else if (s_skip_frame) {
            s_skip_info.received += (uint32_t)len;
            if (s_skip_info.received >= s_skip_info.total) {
                s_skip_frame = false;
            }
        } else {
            vendor_append(s_cur_frame, rx, (uint32_t)len);
        }
    }
    (void)buffer;
    (void)bufsize;
}

/* ------------------------------------------------------------------ */
/* TinyUSB 回调分流                                                    */
/*                                                                     */
/* pico-keys-sdk 的 ccid.c / usb_descriptors.c 已经定义了同名强符号，   */
/* main/CMakeLists.txt 给 pico 组件加了编译宏，把它自己的实现改名为     */
/* picokeys_*；TinyUSB 内部对这些回调的调用就落到下面这几个强符号上。  */
/* 副屏模式接管收帧，其余状态原样转发回 pico（FIDO/CCID 正常工作）。   */
/* ------------------------------------------------------------------ */
void picokeys_vendor_rx_cb(uint8_t itf, const uint8_t *buffer, uint16_t bufsize);
void tud_vendor_rx_cb(uint8_t itf, const uint8_t *buffer, uint16_t bufsize)
{
    if (s_usb_active) {
        vendor_rx(itf, buffer, bufsize);
        return;
    }
    picokeys_vendor_rx_cb(itf, buffer, bufsize);
}

void picokeys_vendor_tx_cb(uint8_t itf, uint32_t sent_bytes);
void tud_vendor_tx_cb(uint8_t itf, uint32_t sent_bytes)
{
    if (s_usb_active) {
        return;
    }
    picokeys_vendor_tx_cb(itf, sent_bytes);
}

bool picokeys_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage,
                                     const tusb_control_request_t *request);
bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage,
                                const tusb_control_request_t *request)
{
    if (s_usb_active) {
        return false;
    }
    return picokeys_vendor_control_xfer_cb(rhport, stage, request);
}

/* ------------------------------------------------------------------ */
/* 挂载状态（日志用）                                                   */
/* ------------------------------------------------------------------ */
void tud_mount_cb(void)
{
    s_mounted = true;
    ESP_LOGI(TAG, "USB Mount");
}

void tud_umount_cb(void)
{
    s_mounted = false;
    ESP_LOGI(TAG, "USB Un-Mount");
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
    s_mounted = false;
    ESP_LOGI(TAG, "USB Suspend");
}

void tud_resume_cb(void)
{
    ESP_LOGI(TAG, "USB Resume");
}
