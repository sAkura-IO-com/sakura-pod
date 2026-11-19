#include "core/hardware/audio/audio.h"
#include "core/hardware/board_pins.h"
#include "core/hardware/audio/cs43131.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "audio";

/* 引脚与 I2S 配置 */

/* ESP32-S31：DAC 走 I2S1（I2S0 留给 PDM 麦克风，见 hardware_v1.md §6/§7） */
#define AUDIO_I2S_NUM      I2S_NUM_1
#define AUDIO_BCK_PIN      BOARD_I2S_BCLK   /* I2S1 位时钟（主机输出） */
#define AUDIO_WS_PIN       BOARD_I2S_WS   /* I2S1 帧时钟 LRCK/WS（主机输出） */
#define AUDIO_DOUT_PIN     BOARD_I2S_DOUT   /* I2S1 数据输出 DIN */

/* 输出 chunk：帧数（每帧 = 左右各 32bit slot），48kHz 下约 10.7ms/chunk */
#define AUDIO_BUF_FRAMES 512

/* I2S DMA 链参数：dma_desc_num=8, dma_frame_num=511（约 93ms @44.1k） */
#define I2S_DMA_DESC_NUM      8
#define I2S_DMA_FRAME_NUM     511
#define I2S_DMA_FLUSH_SAMPLES (I2S_DMA_DESC_NUM * I2S_DMA_FRAME_NUM * 2)

/* 音乐环形缓冲（PSRAM）：解耦解码任务与 I2S 写者，~93ms 背压窗口 */
#define OUT_RING_FRAMES       4096
/* 空闲多久后 writer 静音（避免 DAC 输出噪声） */
#define OUT_IDLE_SLEEP_MS     200
/* 静音后再保持多久关掉 I2S 时钟：静止待机时 MCU 80MHz 已很省电，但 I2S
   时钟/CS43131 仍会持续发热；旧项目在暂停时直接关时钟，这里留 3s 缓冲，
   既避免频繁重配，又能让息屏待机真正冷下来。 */
#define OUT_IDLE_OFF_MS       3000
#define OUT_TASK_STACK        4096
#define OUT_TASK_PRIO         10
#define OUT_TASK_CORE         1

/* ------------------------------------------------------------------ */
/* 内部状态                                                            */
/* ------------------------------------------------------------------ */

static i2s_chan_handle_t tx_chan = NULL;
static bool i2s_enabled = false;   /* 仅 writer 任务触碰 I2S enable/disable */

static audio_fs_t cur_fs = AUDIO_FS_48000;
static uint8_t volume_level = AUDIO_VOL_LEVEL_DEFAULT;

/* 静音冲刷缓冲：覆盖整条 I2S DMA 链（8×511×2 个 32bit 样本 = 32704 字节） */
static int32_t silence_flush[I2S_DMA_FLUSH_SAMPLES];

/* PCM 转换缓冲：int16 → int32 左对齐（writer 独占） */
static int32_t pcm_buf[AUDIO_BUF_FRAMES * 2];
/* writer 混音 chunk（int16 交织，writer 独占） */
static int16_t out_chunk[AUDIO_BUF_FRAMES * 2];

static int16_t *s_ring;            /* OUT_RING_FRAMES × 2ch 交织 */
static size_t s_head, s_tail, s_count;   /* 帧索引/计数，s_ring_lock 保护 */
static SemaphoreHandle_t s_ring_lock;
static SemaphoreHandle_t s_wake;
static TaskHandle_t s_out_task;
static volatile audio_fs_t s_fs_req;     /* 0 = 无请求 */
static volatile bool s_sleep_req;

/* ------------------------------------------------------------------ */
/* 合成提示音：256 点正弦表 + 相位累加（writer 独占消费，整数混音）       */
/* ------------------------------------------------------------------ */

#define BEEP_AMP_Q15     26214   /* 0.8 满幅（用户要求在上版基础上降约 20%） */
#define BEEP_DUCK_Q15    16384   /* beep 期间音乐 duck 到 0.5（−6dB 叠加，音乐持续可闻） */
#define BEEP_EDGE_MS     5       /* attack/release 斜坡防爆音 */
#define BEEP_DECAY_STEPS 32

static volatile bool s_beep_req;
static volatile uint16_t s_beep_freq;
static volatile uint16_t s_beep_ms;
static volatile bool s_beep_decay;

static int16_t s_sine[256];
static bool s_sine_ready;

typedef struct {
    bool     active;
    uint32_t phase;
    uint32_t inc;
    uint32_t remain;
    uint32_t total;
    uint32_t edge;                 /* attack/release 帧数 */
    uint16_t decay[BEEP_DECAY_STEPS];
    bool     decay_on;
} beep_state_t;

static void beep_table_init(void)
{
    if (s_sine_ready) return;
    for (int i = 0; i < 256; i++) {
        s_sine[i] = (int16_t)(sinf(2.0f * (float)M_PI * i / 256.0f) * 32767.0f);
    }
    s_sine_ready = true;
}

static void beep_start(beep_state_t *b, uint32_t sr)
{
    beep_table_init();
    uint32_t freq = s_beep_freq;
    uint32_t ms = s_beep_ms;
    b->decay_on = s_beep_decay;
    s_beep_req = false;
    if (freq == 0 || ms == 0 || sr == 0) {
        b->active = false;
        return;
    }
    b->inc = (uint32_t)(((uint64_t)freq << 32) / sr);
    b->total = (ms * sr) / 1000;
    b->remain = b->total;
    b->edge = (BEEP_EDGE_MS * sr) / 1000;
    if (b->edge == 0) b->edge = 1;
    b->phase = 0;
    if (b->decay_on) {
        for (int i = 0; i < BEEP_DECAY_STEPS; i++) {
            b->decay[i] = (uint16_t)(expf(-4.0f * i / (BEEP_DECAY_STEPS - 1))
                                     * 32767.0f);
        }
    }
    b->active = true;
}

static int16_t beep_sample(beep_state_t *b)
{
    if (!b->active || b->remain == 0) {
        b->active = false;
        return 0;
    }
    uint32_t pos = b->total - b->remain;
    int16_t s = s_sine[b->phase >> 24];
    b->phase += b->inc;

    uint32_t a = (pos < b->edge) ? (pos * 32767) / b->edge : 32767;
    uint32_t r = (b->remain < b->edge) ? (b->remain * 32767) / b->edge : 32767;
    uint32_t env = (a * r) >> 15;
    if (b->decay_on) {
        uint32_t di = (pos * BEEP_DECAY_STEPS) / b->total;
        if (di >= BEEP_DECAY_STEPS) di = BEEP_DECAY_STEPS - 1;
        env = (env * b->decay[di]) >> 15;
    }
    b->remain--;
    if (b->remain == 0) b->active = false;
    return (int16_t)(((int32_t)s * BEEP_AMP_Q15 >> 15) * (int32_t)env >> 15);
}

/* 有音乐时：beep 混入 chunk，音乐随包络 duck */
static void beep_mix(int16_t *pcm, int frames, beep_state_t *b)
{
    for (int i = 0; i < frames; i++) {
        int16_t s = beep_sample(b);
        uint32_t pos = b->total - b->remain;
        uint32_t a = (pos < b->edge) ? (pos * 32767) / b->edge : 32767;
        uint32_t r = (b->remain < b->edge) ? (b->remain * 32767) / b->edge : 32767;
        uint32_t env = (a * r) >> 15;
        int32_t duck = 32767 - (((32767 - BEEP_DUCK_Q15) * (int32_t)env) >> 15);
        for (int ch = 0; ch < 2; ch++) {
            int32_t m = ((int32_t)pcm[i * 2 + ch] * duck) >> 15;
            int32_t out = m + s;
            if (out > 32767) out = 32767;
            if (out < -32768) out = -32768;
            pcm[i * 2 + ch] = (int16_t)out;
        }
        if (!b->active) break;
    }
}

/* ------------------------------------------------------------------ */
/* 音量档位映射                                                        */
/* ------------------------------------------------------------------ */

/* 档位 → 百分比：1~30 线性映射端点到点（见 audio.h） */
static uint8_t vol_level_to_percent(uint8_t level)
{
    if (level <= AUDIO_VOL_LEVEL_MUTE) {
        return 0;
    }
    if (level >= AUDIO_VOL_LEVEL_MAX) {
        return AUDIO_VOL_PERCENT_MAX;
    }
    return (uint8_t)(AUDIO_VOL_PERCENT_MIN +
                     ((uint32_t)(level - AUDIO_VOL_LEVEL_MIN)
                      * (AUDIO_VOL_PERCENT_MAX - AUDIO_VOL_PERCENT_MIN)
                      / (AUDIO_VOL_LEVEL_MAX - AUDIO_VOL_LEVEL_MIN)));
}

/* CS43131 音量寄存器：0x00 = 0dB（最大），0xFF = 最小 */
static uint8_t vol_level_to_reg(uint8_t level)
{
    if (level <= AUDIO_VOL_LEVEL_MUTE) {
        return 0xFF;
    }
    uint8_t percent = vol_level_to_percent(level);
    return (uint8_t)(255u - ((uint32_t)percent * 255u / 100u));
}

/* ------------------------------------------------------------------ */
/* I2S 初始化与配置（configure 仅 writer 调用）                         */
/* ------------------------------------------------------------------ */

static esp_err_t i2s_audio_init(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(AUDIO_I2S_NUM, I2S_ROLE_MASTER);
    /* 必须在 i2s_new_channel 之前覆盖默认 6×240，否则改宏不生效 */
    chan_cfg.dma_desc_num = I2S_DMA_DESC_NUM;
    chan_cfg.dma_frame_num = I2S_DMA_FRAME_NUM;
    esp_err_t ret = i2s_new_channel(&chan_cfg, &tx_chan, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "create i2s channel failed: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,      /* MCLK 由 CS43131 板载晶振提供 */
            .bclk = AUDIO_BCK_PIN,
            .ws = AUDIO_WS_PIN,
            .dout = AUDIO_DOUT_PIN,
            .din = I2S_GPIO_UNUSED,
            /* CS43131 ASP 从机模式下 SCPOL_IN=1（SCLK 下降沿采样） */
            .invert_flags = {
                .bclk_inv = false,
                .mclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    /* 显式 32bit slot（CS43131 0x05000A/B=0x07/0x0F 配 32bit/sample） */
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;

    ret = i2s_channel_init_std_mode(tx_chan, &std_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "init i2s std mode failed: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_chan_info_t chan_info = {0};
    if (i2s_channel_get_info(tx_chan, &chan_info) == ESP_OK) {
        ESP_LOGI(TAG, "I2S DMA: %d x %d frames, total %u bytes",
                 I2S_DMA_DESC_NUM, I2S_DMA_FRAME_NUM,
                 (unsigned)chan_info.total_dma_buf_size);
    }
    ESP_LOGI(TAG, "I2S channel ready (I2S1 BCK=GPIO52, WS=GPIO51, DOUT=GPIO50)");
    return ESP_OK;
}

/* 配置 CS43131 + I2S 到指定采样率（静音 → 切采样率 → 重配 I2S → 冲刷 DMA → 取消静音） */
static esp_err_t audio_configure_fs(audio_fs_t fs)
{
    /* 先静音防止切换采样率/断时钟爆音 */
    cs43131_set_mute(true);

    /* 切换 CS43131 ASP 采样率（仅写 0x01000B，不切换 MCLK，避免切换卡死） */
    esp_err_t ret = cs43131_set_sample_rate((uint32_t)fs);
    if (ret != ESP_OK) {
        cs43131_set_mute(false);
        return ret;
    }

    /* 重配 I2S 时钟（需在 disable 状态下）；32bit slot 用默认 256×fs MCLK */
    if (i2s_enabled) {
        i2s_channel_disable(tx_chan);
        i2s_enabled = false;
    }
    i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG((uint32_t)fs);
    ret = i2s_channel_reconfig_std_clock(tx_chan, &clk_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "reconfig i2s clock failed: %s", esp_err_to_name(ret));
        cs43131_set_mute(false);
        return ret;
    }
    /* enable 前用静音覆盖 DMA 残留：preload 会从 desc[0] 起重新填充整条 DMA 链 */
    memset(silence_flush, 0, sizeof(silence_flush));
    size_t flushed = 0;
    i2s_channel_preload_data(tx_chan, silence_flush, sizeof(silence_flush), &flushed);
    if (flushed != sizeof(silence_flush)) {
        ESP_LOGW(TAG, "silence preload %u/%u bytes",
                 (unsigned)flushed, (unsigned)sizeof(silence_flush));
    }
    i2s_channel_enable(tx_chan);
    i2s_enabled = true;

    cs43131_set_mute(false);

    cur_fs = fs;
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* 常驻输出任务：I2S 唯一写者 + 提示音合成（独立于播放任务生命周期）      */
/* ------------------------------------------------------------------ */

static void audio_out_task(void *arg)
{
    (void)arg;
    beep_state_t beep = {0};
    bool running = false;      /* I2S 已配置并 enable；长空闲/暂停后会自动关时钟 */
    bool idle_muted = false;
    audio_fs_t run_fs = AUDIO_FS_48000;
    uint32_t idle_ms = 0;

    for (;;) {
        if (!running) {
            /* 超时轮询：configure 失败后无新事件也能重试在手请求 */
            xSemaphoreTake(s_wake, pdMS_TO_TICKS(100));
            while (xSemaphoreTake(s_wake, 0) == pdTRUE) {}
            xSemaphoreTake(s_ring_lock, portMAX_DELAY);
            size_t pending = s_count;
            xSemaphoreGive(s_ring_lock);
            if (!s_beep_req && !s_fs_req && pending == 0) {
                s_sleep_req = false;
                continue;   /* 无工作：继续待命 */
            }
            audio_fs_t fs = s_fs_req ? s_fs_req : run_fs;
            if (audio_configure_fs(fs) != ESP_OK) {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            run_fs = fs;
            s_fs_req = 0;
            running = true;
            idle_muted = false;
            idle_ms = 0;
        }

        /* 运行中切采样率（同采样率不重配：beep/音乐无缝续播） */
        if (s_fs_req && s_fs_req != run_fs) {
            audio_fs_t fs = s_fs_req;
            if (audio_configure_fs(fs) == ESP_OK) {
                run_fs = fs;
                idle_muted = false;
            }
            s_fs_req = 0;
        }

        size_t n;
        xSemaphoreTake(s_ring_lock, portMAX_DELAY);
        n = s_count;
        if (n > AUDIO_BUF_FRAMES) n = AUDIO_BUF_FRAMES;
        if (n > 0) {
            size_t first = OUT_RING_FRAMES - s_head;
            size_t n1 = (n > first) ? first : n;
            memcpy(out_chunk, &s_ring[s_head * 2], n1 * 2 * sizeof(int16_t));
            if (n > n1) {
                memcpy(out_chunk + n1 * 2, s_ring, (n - n1) * 2 * sizeof(int16_t));
            }
            s_head = (s_head + n) % OUT_RING_FRAMES;
            s_count -= n;
        }
        xSemaphoreGive(s_ring_lock);

        if (s_beep_req) {
            beep_start(&beep, (uint32_t)run_fs);
        }
        if (beep.active) {
            if (idle_muted) {
                cs43131_set_mute(false);
                idle_muted = false;
            }
            if (n == 0) {
                /* 无音乐（暂停/切歌间隙/IDLE）：beep 独播，完整合成不截断 */
                n = AUDIO_BUF_FRAMES;
                for (size_t i = 0; i < n; i++) {
                    int16_t s = beep_sample(&beep);
                    out_chunk[i * 2] = s;
                    out_chunk[i * 2 + 1] = s;
                    if (!beep.active) {
                        memset(out_chunk + (i + 1) * 2, 0,
                               (n - i - 1) * 2 * sizeof(int16_t));
                        break;
                    }
                }
            } else {
                beep_mix(out_chunk, (int)n, &beep);
            }
            idle_ms = 0;
        } else {
            if (n == 0) {
                idle_ms += (AUDIO_BUF_FRAMES * 1000) / (uint32_t)run_fs;
                if (!idle_muted && (idle_ms >= OUT_IDLE_SLEEP_MS || s_sleep_req)) {
                    /* 先软斜坡静音；保持时钟到 3s 再关，避免刚静音就抽时钟爆音 */
                    cs43131_set_mute(true);
                    idle_muted = true;
                    s_sleep_req = false;
                }
                if (idle_ms >= OUT_IDLE_OFF_MS && !s_beep_req) {
                    /* 静音已保持足够久：关 I2S 时钟，进入真正的待机功耗 */
                    if (i2s_enabled) {
                        i2s_channel_disable(tx_chan);
                        i2s_enabled = false;
                    }
                    running = false;
                    idle_muted = false;
                    idle_ms = 0;
                    ESP_LOGI(TAG, "audio idle: I2S off (standby)");
                    continue;
                }
                memset(out_chunk, 0, sizeof(out_chunk));
                n = AUDIO_BUF_FRAMES;
            } else {
                idle_ms = 0;
                if (idle_muted) {
                    cs43131_set_mute(false);
                    idle_muted = false;
                }
            }
        }

        for (size_t i = 0; i < n * 2; i++) {
            pcm_buf[i] = (int32_t)out_chunk[i] * 65536;
        }
        size_t written = 0;
        esp_err_t ret = i2s_channel_write(tx_chan, pcm_buf,
                                          n * 2 * sizeof(int32_t), &written,
                                          portMAX_DELAY);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "pcm write failed: %s", esp_err_to_name(ret));
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

/* ------------------------------------------------------------------ */
/* 对外接口                                                            */
/* ------------------------------------------------------------------ */

esp_err_t audio_init(void)
{
    esp_err_t ret = i2s_audio_init();
    if (ret != ESP_OK) {
        return ret;
    }

    ret = cs43131_init();
    if (ret != ESP_OK) {
        /* RCO 上电默认态不支持 DAC 播放（数据手册 4.6.1），I2C 不通即无声，直接报错 */
        ESP_LOGE(TAG, "cs43131 init failed (%s), audio unavailable", esp_err_to_name(ret));
        return ret;
    }

    ret = audio_set_volume_level(volume_level);
    if (ret != ESP_OK) {
        return ret;
    }

    s_ring = heap_caps_malloc(OUT_RING_FRAMES * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!s_ring) {
        s_ring = malloc(OUT_RING_FRAMES * 2 * sizeof(int16_t));
    }
    s_ring_lock = xSemaphoreCreateMutex();
    s_wake = xSemaphoreCreateBinary();
    if (!s_ring || !s_ring_lock || !s_wake) {
        ESP_LOGE(TAG, "audio out alloc failed, audio unavailable");
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(audio_out_task, "audio_out", OUT_TASK_STACK, NULL,
                                OUT_TASK_PRIO, &s_out_task, OUT_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "create audio out task failed");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "audio init done (volume level %u/30)", (unsigned)volume_level);
    return ESP_OK;
}

esp_err_t audio_pcm_start(audio_fs_t fs)
{
    if (fs != AUDIO_FS_32000 && fs != AUDIO_FS_44100 && fs != AUDIO_FS_48000) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ring) {
        return ESP_ERR_INVALID_STATE;
    }
    /* 冲掉旧曲残留，请求 writer 切采样率并唤醒 */
    xSemaphoreTake(s_ring_lock, portMAX_DELAY);
    s_head = s_tail = s_count = 0;
    xSemaphoreGive(s_ring_lock);
    s_fs_req = fs;
    s_sleep_req = false;
    xSemaphoreGive(s_wake);
    return ESP_OK;
}

esp_err_t audio_pcm_write(const int16_t *samples, size_t frames)
{
    if (samples == NULL || frames == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ring) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t done = 0;
    while (done < frames) {
        xSemaphoreTake(s_ring_lock, portMAX_DELAY);
        size_t space = OUT_RING_FRAMES - s_count;
        size_t n = frames - done;
        if (n > space) n = space;
        size_t first = OUT_RING_FRAMES - s_tail;
        if (n > first) n = first;
        if (n > 0) {
            memcpy(&s_ring[s_tail * 2], samples + done * 2,
                   n * 2 * sizeof(int16_t));
            s_tail = (s_tail + n) % OUT_RING_FRAMES;
            s_count += n;
            done += n;
        }
        xSemaphoreGive(s_ring_lock);
        if (n > 0) {
            xSemaphoreGive(s_wake);
        } else {
            vTaskDelay(pdMS_TO_TICKS(2));   /* 环满背压：writer 消费后继续 */
        }
    }
    return ESP_OK;
}

esp_err_t audio_pcm_stop(void)
{
    if (!s_ring) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_ring_lock, portMAX_DELAY);
    s_head = s_tail = s_count = 0;
    xSemaphoreGive(s_ring_lock);
    s_sleep_req = true;   /* writer 播完在手 beep 后静音；3s 无新数据则关 I2S 待命 */
    xSemaphoreGive(s_wake);
    return ESP_OK;
}

esp_err_t audio_beep(uint16_t freq_hz, uint16_t ms, bool decay)
{
    s_beep_freq = freq_hz;
    s_beep_ms = ms;
    s_beep_decay = decay;
    s_beep_req = true;
    if (s_wake) {
        xSemaphoreGive(s_wake);
    }
    return ESP_OK;
}

esp_err_t audio_set_volume_level(uint8_t level)
{
    if (level > AUDIO_VOL_LEVEL_MAX) {
        level = AUDIO_VOL_LEVEL_MAX;
    }
    volume_level = level;
    return cs43131_set_volume(vol_level_to_reg(level));
}

audio_fs_t audio_get_fs(void)
{
    return cur_fs;
}

uint8_t audio_get_volume_level(void)
{
    return volume_level;
}