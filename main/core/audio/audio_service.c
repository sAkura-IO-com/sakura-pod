#include "core/audio/audio_service.h"

#include <stdatomic.h>
#include <string.h>

#include "core/audio/audio_mixer.h"
#include "core/hardware/audio/audio.h"
#include "core/storage/config_store.h"
#include "core/utils/power_service.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define RECEIPT_COUNT 32
#define SESSION_COUNT AUDIO_STREAM_LIMIT
#define COMMAND_COUNT 16
#define IDLE_STOP_MS 3000
#define BT_IDLE_STOP_MS 300
#define BT_START_FRAMES 2560u
#define BT_LOW_FRAMES 2048u
#define BT_HIGH_FRAMES 4096u
#define PROGRESS_TIMEOUT_US 1000000LL
#define CONTROL_TIMEOUT_MS 1200
#define RENDER_LOCK_MS 10
#define BT_OUTPUT_GAIN_Q15 16384u

static const char *TAG = "audio_service";

typedef struct {
    bool used;
    bool interrupted;
    bool boot_wait;
    bool pending_output;
    bool staged_output;
    uint32_t generation;
    uint32_t revision;
    uint32_t write_revision;
    uint64_t submitted;
    uint64_t canceled;
    uint64_t last_output;
    audio_stream_config_t config;
    TaskHandle_t owner;
    TaskHandle_t producer;
    SemaphoreHandle_t space;
    SemaphoreHandle_t writer;
} stream_slot_t;

typedef struct {
    bool used;
    bool playing;
    uint32_t generation;
    uint32_t activation;
    unsigned callbacks;
    audio_session_cb_t callback;
    void *context;
} session_slot_t;

typedef struct {
    audio_session_t session;
    audio_command_t command;
    uint32_t epoch;
} command_t;

typedef enum { VOLUME_LOCAL, VOLUME_REMOTE } volume_origin_t;
typedef struct {
    uint8_t value;
    uint32_t revision;
    volume_origin_t origin;
} volume_snapshot_t;

typedef struct {
    uint32_t pcm_epoch;
    uint64_t end;
    uint8_t mask;
    audio_stream_t streams[AUDIO_STREAM_LIMIT];
    uint32_t revisions[AUDIO_STREAM_LIMIT];
    uint64_t totals[AUDIO_STREAM_LIMIT];
} receipt_t;

static StaticSemaphore_t s_init_storage;
static SemaphoreHandle_t s_init_lock;
static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_render_gate;
static portMUX_TYPE s_guard = portMUX_INITIALIZER_UNLOCKED;
static audio_mixer_t *s_mixer;
static stream_slot_t s_streams[AUDIO_STREAM_LIMIT];
static session_slot_t s_sessions[SESSION_COUNT];
static QueueHandle_t s_commands;
static TaskHandle_t s_renderer;
static TaskHandle_t s_control;
static receipt_t s_receipts[RECEIPT_COUNT];
static unsigned s_receipt_head, s_receipt_count;
static uint64_t s_sink_sent;
static uint32_t s_applied_epoch;
static uint32_t s_activation;
static audio_bt_sink_t s_bt_sink;
static audio_bt_status_t s_bt;
static uint32_t s_bt_binding_revision;
static audio_system_status_t s_status;
static atomic_bool s_inited;
static atomic_bool s_blocked;
static atomic_bool s_boot_pending;
static atomic_bool s_shutdown;
static atomic_bool s_sink_fault;
static atomic_bool s_performance;
static atomic_bool s_volume_dirty;
static atomic_uint s_epoch;
static volume_snapshot_t s_volume = { .value = 16, .origin = VOLUME_LOCAL };
static atomic_uint s_active_session;
static atomic_uint s_shutdown_request;
static atomic_uint s_shutdown_ack;
static atomic_uint s_boot_result;
static atomic_bool s_radio_preparing;
static atomic_uint s_radio_request;
static atomic_uint s_radio_ack;
static atomic_uint s_gate_waiters;
static int16_t *s_chunk;

static void wake_renderer(void)
{
    if (s_renderer) xTaskNotifyGive(s_renderer);
}

static void wake_control(void)
{
    if (s_control) xTaskNotifyGive(s_control);
}

static TickType_t remaining_ticks(int64_t deadline)
{
    int64_t remaining = deadline - esp_timer_get_time();
    if (remaining <= 0) return 0;
    uint64_t ticks = (uint64_t)remaining * configTICK_RATE_HZ / 1000000u;
    if (ticks >= portMAX_DELAY) ticks = portMAX_DELAY - 1;
    return ticks ? (TickType_t)ticks : 1;
}

static bool render_lock(void)
{
    return xSemaphoreTake(s_lock, pdMS_TO_TICKS(RENDER_LOCK_MS)) == pdTRUE;
}

static volume_snapshot_t volume_snapshot(void)
{
    portENTER_CRITICAL(&s_guard);
    volume_snapshot_t volume = s_volume;
    portEXIT_CRITICAL(&s_guard);
    return volume;
}

static void update_volume(uint8_t value, volume_origin_t origin)
{
    portENTER_CRITICAL(&s_guard);
    s_volume.value = value > 30 ? 30 : value;
    s_volume.origin = origin;
    ++s_volume.revision;
    portEXIT_CRITICAL(&s_guard);
    atomic_store(&s_volume_dirty, true);
    wake_control();
    wake_renderer();
}

static uint32_t next_generation(uint32_t value)
{
    value = (value + 1) & 0x00ffffffu;
    return value ? value : 1;
}

static uint32_t make_id(unsigned slot, uint32_t generation)
{
    return (generation << 8) | (slot + 1);
}

static int stream_index(audio_stream_t stream)
{
    unsigned slot = (stream & 0xffu) - 1u;
    if (slot >= AUDIO_STREAM_LIMIT || !s_streams[slot].used ||
        make_id(slot, s_streams[slot].generation) != stream) return -1;
    return (int)slot;
}

static int session_index(audio_session_t session)
{
    unsigned slot = (session & 0xffu) - 1u;
    if (slot >= SESSION_COUNT || !s_sessions[slot].used ||
        make_id(slot, s_sessions[slot].generation) != session) return -1;
    return (int)slot;
}

static void bt_snapshot(audio_bt_status_t *status, audio_bt_sink_t *sink, uint32_t *binding_revision)
{
    portENTER_CRITICAL(&s_guard);
    *status = s_bt;
    *sink = s_bt_sink;
    if (binding_revision) *binding_revision = s_bt_binding_revision;
    portEXIT_CRITICAL(&s_guard);
}

static void apply_interrupt_locked(void)
{
    uint32_t epoch = atomic_load(&s_epoch);
    if (s_applied_epoch == epoch) return;
    s_applied_epoch = epoch;
    bool sink_fault = atomic_exchange(&s_sink_fault, false);
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        stream_slot_t *slot = &s_streams[i];
        if (!slot->used || (!sink_fault && slot->config.usage != AUDIO_USAGE_MEDIA)) continue;
        slot->interrupted = true;
        slot->boot_wait = false;
        slot->write_revision++;
        audio_mixer_pause(s_mixer, i, true);
        xSemaphoreGive(slot->space);
    }
    audio_mixer_cancel_beep(s_mixer);
}

static void reset_delivery_locked(void)
{
    s_receipt_head = s_receipt_count = 0;
    s_sink_sent = 0;
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        stream_slot_t *slot = &s_streams[i];
        if (!slot->used) continue;
        audio_mixer_stream_state_t state;
        audio_mixer_state(s_mixer, i, &state);
        uint64_t accounted = slot->submitted + slot->canceled;
        if (state.rendered_frames > accounted) slot->canceled += state.rendered_frames - accounted;
        slot->last_output = 0;
        slot->pending_output = false;
        slot->staged_output = false;
        xSemaphoreGive(slot->space);
    }
}

static void complete_delivery_locked(uint64_t completed, uint32_t pcm_epoch)
{
    while (s_receipt_count) {
        receipt_t *receipt = &s_receipts[s_receipt_head];
        if (receipt->pcm_epoch != pcm_epoch || receipt->end > completed) break;
        for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
            stream_slot_t *slot = &s_streams[i];
            if (!(receipt->mask & (1u << i)) || !slot->used ||
                receipt->streams[i] != make_id(i, slot->generation) ||
                receipt->revisions[i] != slot->revision) continue;
            uint64_t total = receipt->totals[i];
            if (total > slot->canceled && total - slot->canceled > slot->submitted) {
                slot->submitted = total - slot->canceled;
            }
            if (!slot->staged_output && receipt->end >= slot->last_output) slot->pending_output = false;
            xSemaphoreGive(slot->space);
        }
        s_receipt_head = (s_receipt_head + 1) % RECEIPT_COUNT;
        --s_receipt_count;
    }
}

static void set_performance(bool active)
{
    if (atomic_exchange(&s_performance, active) != active) {
        power_service_set_audio_active(active);
    }
}

static void interrupt_output(void)
{
    /* A failed sink must not automatically replay an old SYSTEM FIFO either. */
    portENTER_CRITICAL(&s_guard);
    atomic_store(&s_sink_fault, true);
    atomic_store(&s_blocked, true);
    atomic_fetch_add(&s_epoch, 1);
    portEXIT_CRITICAL(&s_guard);
    wake_renderer();
    wake_control();
}

static bool stalled(int64_t *since, bool waiting, bool progress, int64_t now)
{
    if (!waiting) *since = 0;
    else if (!*since || progress) *since = now;
    return *since && now - *since >= PROGRESS_TIMEOUT_US;
}

static void renderer_task(void *arg)
{
    (void)arg;
    audio_route_t route = AUDIO_ROUTE_NONE;
    audio_bt_sink_t bt_sink = {0};
    uint32_t output_epoch = atomic_load(&s_epoch), stopped_request = 0;
    uint32_t radio_request = 0;
    uint32_t bt_generation = 0, pcm_epoch = 0, rate = 48000;
    uint32_t volume_generation = 0, volume_revision = 0;
    bool volume_bound = false, volume_capable = false;
    bool bt_streaming = false, bt_refill = true;
    uint8_t applied_volume = 255;
    bool clock_locked = false, gate_held = false, reset_needed = false;
    bool underrunning = false;
    size_t pending = 0, offset = 0;
    bool pending_silence = false, bt_silence_sent = false;
    receipt_t receipt = {0};
    uint64_t last_completed = 0;
    int64_t last_work = -(IDLE_STOP_MS * 1000LL);
    int64_t send_wait = 0, receipt_wait = 0, stream_wait = 0, lock_wait = 0;
    int64_t starve_log_at = 0;

    for (;;) {
        audio_bt_status_t bt;
        uint32_t binding_revision;
        bt_snapshot(&bt, &bt_sink, &binding_revision);
        uint32_t epoch = atomic_load(&s_epoch);
        uint32_t request = atomic_load(&s_shutdown_request);
        if (epoch != output_epoch || request != stopped_request) {
            audio_wired_stop();
            if (bt_sink.flush) pcm_epoch = bt_sink.flush();
            if (bt_sink.request_stream) bt_sink.request_stream(false);
            pending = offset = 0;
            pending_silence = bt_silence_sent = false;
            if (gate_held) { xSemaphoreGive(s_render_gate); gate_held = false; }
            output_epoch = epoch;
            stopped_request = request;
            clock_locked = false;
            route = AUDIO_ROUTE_NONE;
            applied_volume = 255;
            reset_needed = true;
            send_wait = receipt_wait = stream_wait = lock_wait = 0;
            last_work = -(IDLE_STOP_MS * 1000LL);
            bt_streaming = false;
            bt_refill = true;
        }
        uint32_t radio = atomic_load(&s_radio_request);
        if (radio != radio_request) {
            audio_wired_stop();
            pending = offset = 0;
            pending_silence = bt_silence_sent = false;
            if (gate_held) { xSemaphoreGive(s_render_gate); gate_held = false; }
            radio_request = radio;
            clock_locked = false;
            route = AUDIO_ROUTE_NONE;
            applied_volume = 255;
            reset_needed = true;
            send_wait = receipt_wait = stream_wait = lock_wait = 0;
            bt_streaming = false;
            bt_refill = true;
        }

        bool bt_metered = bt_sink.buffered_frames != NULL;
        uint32_t bt_buffered = bt_metered ? bt_sink.buffered_frames() : 0;
        if (bt.streaming != bt_streaming) {
            bt_streaming = bt.streaming;
            bt_refill = !bt_metered || bt_buffered <= BT_LOW_FRAMES;
            if (bt.streaming) {
                bt_silence_sent = false;
                ESP_LOGI(TAG, "BT stream start: rate=%u prime=%u frames low=%u high=%u",
                         bt.sample_rate, bt_buffered, BT_LOW_FRAMES, BT_HIGH_FRAMES);
            }
        }

        audio_bt_progress_t progress = {0};
        if (route == AUDIO_ROUTE_BLUETOOTH) {
            if (!bt_sink.progress || !bt_sink.write || !bt_sink.flush) {
                interrupt_output();
                continue;
            }
            bt_sink.progress(&progress);
            if (progress.epoch != pcm_epoch) {
                /* SDK reset cancels only in-flight mixing, never the original-rate FIFO. */
                pcm_epoch = progress.epoch;
                pending = offset = 0;
                pending_silence = bt_silence_sent = false;
                if (gate_held) { xSemaphoreGive(s_render_gate); gate_held = false; }
                reset_needed = true;
            }
        } else if (route == AUDIO_ROUTE_WIRED) {
            progress.consumed_frames = audio_wired_completed_frames();
        }
        if (!render_lock()) {
            if (stalled(&lock_wait, true, false, esp_timer_get_time())) {
                interrupt_output();
            }
            continue;
        }
        lock_wait = 0;
        apply_interrupt_locked();
        if (reset_needed) {
            reset_delivery_locked();
            s_sink_sent = progress.consumed_frames;
            last_completed = progress.consumed_frames;
            receipt_wait = 0;
            reset_needed = false;
        }
        if (atomic_load(&s_shutdown)) {
            s_status.route = AUDIO_ROUTE_NONE;
            xSemaphoreGive(s_lock);
            if (stopped_request == atomic_load(&s_shutdown_request) &&
                output_epoch == atomic_load(&s_epoch)) {
                atomic_store(&s_shutdown_ack, stopped_request);
            }
            set_performance(false);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
            continue;
        }
        if (atomic_load(&s_radio_preparing)) {
            s_status.route = AUDIO_ROUTE_NONE;
            atomic_store(&s_radio_ack, radio);
            xSemaphoreGive(s_lock);
            set_performance(false);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
            continue;
        }
        complete_delivery_locked(progress.consumed_frames, pcm_epoch);
        bool work = audio_mixer_has_work(s_mixer);
        bool queued = s_receipt_count != 0;
        bool has_live_media = false, has_idle_media = false;
        size_t mixer_frames = 0;
        unsigned pending_streams = 0;
        for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
            audio_mixer_stream_state_t state;
            audio_mixer_state(s_mixer, i, &state);
            mixer_frames += state.buffered_frames;
            if (state.active && !state.paused && !state.drained) has_live_media = true;
            if (s_streams[i].config.usage == AUDIO_USAGE_MEDIA && state.active &&
                (state.paused || state.drained)) has_idle_media = true;
            if (s_streams[i].pending_output) ++pending_streams;
        }
        bool starving = has_live_media && !work && !gate_held && !queued;
        if (starving && !underrunning) ++s_status.underruns;
        underrunning = starving;
        uint32_t preferred = audio_mixer_preferred_rate(s_mixer);
        s_status.route = route;
        s_status.sample_rate = rate;
        xSemaphoreGive(s_lock);

        if (bt_silence_sent && has_live_media && route == AUDIO_ROUTE_BLUETOOTH &&
            bt.streaming && !gate_held && !pending) {
            pcm_epoch = bt_sink.flush();
            bt_sink.progress(&progress);
            pending_silence = bt_silence_sent = false;
            bt_refill = true;
            reset_needed = true;
        }

        int64_t now = esp_timer_get_time();
        if (starving && route == AUDIO_ROUTE_BLUETOOTH && bt.streaming && now >= starve_log_at) {
            starve_log_at = now + 500000;
            ESP_LOGW(TAG, "PCM starve: mixer=%u receipts=%u pending=%u bt=%u underruns=%u",
                     (unsigned)mixer_frames, s_receipt_count, pending_streams,
                     bt_buffered, s_status.underruns);
        }
        bool bt_ready = bt.connected && bt.configured && bt_sink.write &&
                        bt_sink.progress && bt_sink.flush;
        bool waiting_bt_stream = route == AUDIO_ROUTE_BLUETOOTH && bt_ready && !bt.streaming;
        bool send_stalled = stalled(&send_wait, work || gate_held, false, now);
        bool receipt_stalled = stalled(&receipt_wait, queued && !waiting_bt_stream,
                                        progress.consumed_frames > last_completed, now);
        bool stream_stalled = stalled(&stream_wait, waiting_bt_stream &&
            (work || gate_held || queued), false, now);
        last_completed = progress.consumed_frames;
        if (send_stalled || receipt_stalled || stream_stalled) {
            ESP_LOGW(TAG, "output made no progress; pausing media");
            interrupt_output();
            continue;
        }
        const int64_t idle_ms = route == AUDIO_ROUTE_BLUETOOTH ? BT_IDLE_STOP_MS : IDLE_STOP_MS;
        bool warm = now - last_work < idle_ms * 1000LL;
        bool request_stream = bt_ready && (has_live_media || work || gate_held || queued || warm);
        if (route == AUDIO_ROUTE_BLUETOOTH && !bt.streaming && has_live_media &&
            request_stream && (!bt_metered || bt_buffered < BT_START_FRAMES)) {
            request_stream = false;
        }
        if (bt_sink.request_stream) {
            bt_sink.request_stream(request_stream);
        }
        set_performance(has_live_media || work || gate_held || queued || (bt.streaming && warm));
        if (!has_live_media && !gate_held && !queued) clock_locked = false;

        volume_snapshot_t volume = volume_snapshot();
        if (!bt.connected) volume_bound = false;
        if (bt_ready && bt.absolute_volume && bt_sink.set_volume) {
            bool binding = !volume_bound || volume_generation != bt.generation || !volume_capable;
            /* Initial binding may sync saved volume, but never echo this peer's notification. */
            bool initial_sync = binding && volume.revision == binding_revision;
            if ((binding || volume_revision != volume.revision) &&
                (volume.origin == VOLUME_LOCAL || initial_sync)) {
                bt_sink.set_volume(volume.value);
            }
            volume_bound = true;
            volume_generation = bt.generation;
            volume_revision = volume.revision;
        }
        volume_capable = bt.absolute_volume;

        audio_route_t desired = AUDIO_ROUTE_WIRED;
        if (bt_ready && (bt.streaming || route != AUDIO_ROUTE_WIRED || (!work && !gate_held && !queued))) {
            desired = AUDIO_ROUTE_BLUETOOTH;
        }
        uint32_t desired_rate = desired == AUDIO_ROUTE_BLUETOOTH ? bt.sample_rate :
                                (clock_locked ? rate : preferred);
        bool changing = desired != route || desired_rate != rate ||
                        (desired == AUDIO_ROUTE_BLUETOOTH && bt_generation != bt.generation);
        if (changing && !gate_held) {
            if (queued) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5));
                continue;
            }
            if (!render_lock()) continue;
            esp_err_t err = audio_mixer_set_rate(s_mixer, desired_rate);
            xSemaphoreGive(s_lock);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "mixer rate %u: %s", (unsigned)desired_rate, esp_err_to_name(err));
                interrupt_output();
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
                continue;
            }
            if (route == AUDIO_ROUTE_WIRED) audio_wired_stop();
            if (route == AUDIO_ROUTE_BLUETOOTH || desired == AUDIO_ROUTE_BLUETOOTH) {
                pcm_epoch = bt_sink.flush();
            } else pcm_epoch = 0;
            rate = desired_rate;
            route = desired;
            bt_generation = bt.generation;
            applied_volume = 255;
            pending_silence = bt_silence_sent = false;
            reset_needed = true;
            if (render_lock()) {
                s_status.sample_rate = rate;
                xSemaphoreGive(s_lock);
            }
            continue;
        }

        bool bt_idle = route == AUDIO_ROUTE_BLUETOOTH && bt.streaming && has_idle_media && (warm || queued);
        if (!work && !gate_held && !queued && !has_live_media && !warm) {
            if (route == AUDIO_ROUTE_WIRED && audio_wired_ready()) {
                audio_wired_stop();
                s_sink_sent = last_completed = 0;
            }
            if (bt_sink.request_stream) bt_sink.request_stream(false);
            set_performance(false);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }
        if (route == AUDIO_ROUTE_BLUETOOTH && !bt.streaming) {
            if (!has_live_media || (bt_metered && bt_buffered >= BT_START_FRAMES)) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
                continue;
            }
        }
        /* Keep an already-started BT stream fed until its short idle timeout. */
        if (!work && !gate_held && !bt_idle) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5));
            continue;
        }
        if (route == AUDIO_ROUTE_BLUETOOTH && bt.streaming && bt_metered) {
            if (bt_buffered >= BT_HIGH_FRAMES) bt_refill = false;
            else if (bt_buffered <= BT_LOW_FRAMES) bt_refill = true;
            if (!bt_refill) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5));
                continue;
            }
        }
        if (route == AUDIO_ROUTE_WIRED) {
            bool starting = !audio_wired_ready();
            esp_err_t err = starting ? audio_wired_start(rate, volume.value) : ESP_OK;
            if (err != ESP_OK) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
                continue;
            }
            if (starting) {
                s_sink_sent = last_completed = 0;
                applied_volume = volume.value;
            } else if (applied_volume != volume.value) {
                if (audio_wired_volume(volume.value) != ESP_OK) {
                    interrupt_output();
                    continue;
                }
                applied_volume = volume.value;
            }
        }

        if (!gate_held) {
            if (atomic_load(&s_gate_waiters)) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1));
                continue;
            }
            if (xSemaphoreTake(s_render_gate, pdMS_TO_TICKS(RENDER_LOCK_MS)) != pdTRUE) continue;
            if (atomic_load(&s_gate_waiters)) {
                xSemaphoreGive(s_render_gate);
                continue;
            }
            gate_held = true;
            if (!render_lock()) {
                xSemaphoreGive(s_render_gate); gate_held = false;
                continue;
            }
            apply_interrupt_locked();
            if (s_receipt_count == RECEIPT_COUNT || output_epoch != atomic_load(&s_epoch) ||
                atomic_load(&s_shutdown)) {
                xSemaphoreGive(s_lock);
                xSemaphoreGive(s_render_gate); gate_held = false;
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2));
                continue;
            }
            memset(&receipt, 0, sizeof(receipt));
            receipt.pcm_epoch = pcm_epoch;
            for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
                audio_mixer_stream_state_t state;
                audio_mixer_state(s_mixer, i, &state);
                if (!state.active || state.paused || state.drained) continue;
                receipt.mask |= (uint8_t)(1u << i);
                receipt.streams[i] = make_id(i, s_streams[i].generation);
                receipt.revisions[i] = s_streams[i].revision;
            }
            bool produced = audio_mixer_render(s_mixer, s_chunk, AUDIO_RENDER_FRAMES, receipt.totals);
            bool render_silence = !produced && receipt.mask == 0 && bt_idle;
            if (render_silence) {
                memset(s_chunk, 0, AUDIO_RENDER_FRAMES * 2 * sizeof(*s_chunk));
                produced = true;
            }
            for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
                if (produced && (receipt.mask & (1u << i))) {
                    s_streams[i].pending_output = true;
                    s_streams[i].staged_output = true;
                }
                xSemaphoreGive(s_streams[i].space);
            }
            xSemaphoreGive(s_lock);
            if (!produced) {
                xSemaphoreGive(s_render_gate); gate_held = false;
                continue;
            }
            if (!render_silence) {
                clock_locked = true;
                last_work = esp_timer_get_time();
            }
            pending_silence = render_silence;
            uint32_t gain = route == AUDIO_ROUTE_BLUETOOTH ? BT_OUTPUT_GAIN_Q15 : 32768u;
            if (volume.value == 0) gain = 0;
            else if (route == AUDIO_ROUTE_BLUETOOTH && !bt.absolute_volume) {
                gain = volume.value * BT_OUTPUT_GAIN_Q15 / 30u;
            }
            if (gain != 32768) {
                for (unsigned i = 0; i < AUDIO_RENDER_FRAMES * 2; ++i) {
                    s_chunk[i] = (int16_t)((int32_t)s_chunk[i] * (int32_t)gain / 32768);
                }
            }
            pending = AUDIO_RENDER_FRAMES;
            offset = 0;
        }
        if (output_epoch != atomic_load(&s_epoch) || atomic_load(&s_shutdown)) continue;
        if (pending) {
            size_t written = 0;
            esp_err_t err;
            if (volume.value == 0) memset(s_chunk + offset * 2, 0, pending * 2 * sizeof(int16_t));
            if (route == AUDIO_ROUTE_WIRED) {
                err = audio_wired_write(s_chunk + offset * 2, pending, 20, &written);
            } else {
                err = bt_sink.write(s_chunk + offset * 2, pending, receipt.pcm_epoch, &written);
            }
            if (written > pending) {
                interrupt_output();
                continue;
            }
            pending -= written;
            offset += written;
            s_sink_sent += written;
            if (written) {
                send_wait = esp_timer_get_time();
                if (pending_silence) bt_silence_sent = true;
                else last_work = send_wait;
            }
            if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
                audio_bt_progress_t current = {0};
                if (route == AUDIO_ROUTE_BLUETOOTH) bt_sink.progress(&current);
                if (err == ESP_ERR_INVALID_STATE && !written && route == AUDIO_ROUTE_BLUETOOTH &&
                    current.epoch != pcm_epoch) continue;
                ESP_LOGW(TAG, "sink write: %s", esp_err_to_name(err));
                interrupt_output();
                continue;
            }
            if (pending) {
                if (!written) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2));
                continue;
            }
        }
        if (!render_lock()) continue;
        /* The gate covers receipt publication too, so drain cannot miss staged audio. */
        receipt.end = s_sink_sent;
        s_receipts[(s_receipt_head + s_receipt_count) % RECEIPT_COUNT] = receipt;
        ++s_receipt_count;
        for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
            if ((receipt.mask & (1u << i)) && stream_index(receipt.streams[i]) == (int)i &&
                receipt.revisions[i] == s_streams[i].revision) {
                s_streams[i].last_output = receipt.end;
                s_streams[i].staged_output = false;
            }
        }
        xSemaphoreGive(s_lock);
        xSemaphoreGive(s_render_gate); gate_held = false;
    }
}

static void dispatch(audio_session_t session, audio_command_t command, uint32_t epoch)
{
    audio_session_cb_t callback = NULL;
    void *context = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int index = session_index(session);
    if (index >= 0) {
        session_slot_t *slot = &s_sessions[index];
        ++slot->callbacks;
        callback = slot->callback;
        context = slot->context;
    }
    xSemaphoreGive(s_lock);
    audio_session_event_t event = { .command = command, .epoch = epoch };
    if (callback) callback(&event, context);
    if (index >= 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        --s_sessions[index].callbacks;
        xSemaphoreGive(s_lock);
    }
}

static void dispatch_all(audio_command_t command, uint32_t epoch)
{
    audio_session_t sessions[SESSION_COUNT] = {0};
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (unsigned i = 0; i < SESSION_COUNT; ++i) {
        if (s_sessions[i].used) sessions[i] = make_id(i, s_sessions[i].generation);
    }
    xSemaphoreGive(s_lock);
    for (unsigned i = 0; i < SESSION_COUNT; ++i) if (sessions[i]) dispatch(sessions[i], command, epoch);
}

static void apply_boot_result(void)
{
    unsigned result = atomic_load(&s_boot_result);
    if (!result || !atomic_load(&s_boot_pending)) return;
    if (result == 2) audio_service_interrupt();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    apply_interrupt_locked();
    atomic_store(&s_boot_pending, false);
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        stream_slot_t *slot = &s_streams[i];
        if (!slot->used || !slot->boot_wait) continue;
        slot->boot_wait = false;
        if (result == 1 && !slot->interrupted && !atomic_load(&s_shutdown)) {
            audio_mixer_pause(s_mixer, i, false);
        }
        xSemaphoreGive(slot->space);
    }
    xSemaphoreGive(s_lock);
    wake_renderer();
}

static void control_task(void *arg)
{
    (void)arg;
    uint32_t seen_epoch = 0, seen_stop = 0;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        apply_boot_result();
        uint32_t epoch = atomic_load(&s_epoch);
        if (seen_epoch != epoch) {
            seen_epoch = epoch;
            dispatch_all(AUDIO_COMMAND_INTERRUPTED, epoch);
        }
        uint32_t stop = atomic_load(&s_shutdown_request);
        if (seen_stop != stop) {
            seen_stop = stop;
            dispatch_all(AUDIO_COMMAND_STOP, stop);
        }
        command_t command;
        while (xQueueReceive(s_commands, &command, 0) == pdTRUE) {
            if (command.epoch != atomic_load(&s_epoch) || atomic_load(&s_shutdown)) continue;
            dispatch(command.session, command.command, command.epoch);
        }
        if (atomic_exchange(&s_volume_dirty, false)) {
            config_store_set_volume_deferred(volume_snapshot().value);
        }
        config_store_flush_pending(false);
    }
}

esp_err_t audio_service_init(uint8_t volume, bool boot_pending)
{
    portENTER_CRITICAL(&s_guard);
    if (!s_init_lock) s_init_lock = xSemaphoreCreateMutexStatic(&s_init_storage);
    portEXIT_CRITICAL(&s_guard);
    xSemaphoreTake(s_init_lock, portMAX_DELAY);
    if (atomic_load(&s_inited)) {
        xSemaphoreGive(s_init_lock);
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    s_render_gate = xSemaphoreCreateMutex();
    s_commands = xQueueCreate(COMMAND_COUNT, sizeof(command_t));
    s_mixer = audio_mixer_create();
    s_chunk = heap_caps_malloc(AUDIO_RENDER_FRAMES * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool allocated = s_lock && s_render_gate && s_commands && s_mixer && s_chunk;
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        s_streams[i].space = xSemaphoreCreateBinary();
        s_streams[i].writer = xSemaphoreCreateMutex();
        allocated = allocated && s_streams[i].space && s_streams[i].writer;
    }
    if (!allocated) goto fail;
    portENTER_CRITICAL(&s_guard);
    s_volume = (volume_snapshot_t) { .value = volume > 30 ? 30 : volume, .origin = VOLUME_LOCAL };
    portEXIT_CRITICAL(&s_guard);
    atomic_store(&s_boot_pending, boot_pending);
    s_status.sample_rate = 48000;
    if (xTaskCreatePinnedToCore(control_task, "audio_ctrl", 7168, NULL, 5, &s_control, 0) != pdPASS) goto fail;
    if (xTaskCreatePinnedToCore(renderer_task, "audio_out", 7168, NULL, 10, &s_renderer, 0) != pdPASS) goto fail;
    atomic_store(&s_inited, true);
    xSemaphoreGive(s_init_lock);
    wake_renderer();
    return ESP_OK;
fail:
    if (s_control) { vTaskDelete(s_control); s_control = NULL; }
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        if (s_streams[i].space) vSemaphoreDelete(s_streams[i].space);
        if (s_streams[i].writer) vSemaphoreDelete(s_streams[i].writer);
        memset(&s_streams[i], 0, sizeof(s_streams[i]));
    }
    if (s_commands) vQueueDelete(s_commands);
    if (s_lock) vSemaphoreDelete(s_lock);
    if (s_render_gate) vSemaphoreDelete(s_render_gate);
    if (s_mixer) audio_mixer_destroy(s_mixer);
    heap_caps_free(s_chunk);
    s_commands = NULL; s_lock = NULL; s_render_gate = NULL; s_mixer = NULL; s_chunk = NULL;
    xSemaphoreGive(s_init_lock);
    return ESP_ERR_NO_MEM;
}

void audio_service_register_bt(const audio_bt_sink_t *sink)
{
    portENTER_CRITICAL(&s_guard);
    if (sink) s_bt_sink = *sink;
    else memset(&s_bt_sink, 0, sizeof(s_bt_sink));
    portEXIT_CRITICAL(&s_guard);
    wake_renderer();
}

void audio_service_bt_update(const audio_bt_status_t *status)
{
    if (!status) return;
    portENTER_CRITICAL(&s_guard);
    bool lost = s_bt.connected && !status->connected;
    if (status->connected && (!s_bt.connected || s_bt.generation != status->generation)) {
        s_bt_binding_revision = s_volume.revision;
    }
    s_bt = *status;
    portEXIT_CRITICAL(&s_guard);
    if (status->configured) audio_service_radio_ready();
    if (lost) audio_service_interrupt();
    wake_renderer();
}

void audio_service_remote_volume(uint8_t volume)
{
    update_volume(volume, VOLUME_REMOTE);
}

esp_err_t audio_service_prepare_radio(uint32_t timeout_ms)
{
    if (!atomic_load(&s_inited)) return ESP_ERR_INVALID_STATE;
    atomic_store(&s_radio_preparing, true);
    uint32_t request = atomic_fetch_add(&s_radio_request, 1) + 1;
    wake_renderer();
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (atomic_load(&s_radio_ack) != request) {
        if (esp_timer_get_time() >= deadline) {
            atomic_store(&s_radio_preparing, false);
            wake_renderer();
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    ESP_LOGI(TAG, "radio prepare %u: wired DMA released (largest=%u)", (unsigned)request,
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    return ESP_OK;
}

void audio_service_radio_ready(void)
{
    atomic_store(&s_radio_preparing, false);
    wake_renderer();
}

void audio_service_interrupt(void)
{
    portENTER_CRITICAL(&s_guard);
    atomic_store(&s_blocked, true);
    atomic_fetch_add(&s_epoch, 1);
    portEXIT_CRITICAL(&s_guard);
    wake_renderer();
    wake_control();
}

uint32_t audio_service_intent_epoch(void) { return atomic_load(&s_epoch); }

bool audio_service_media_blocked(void)
{
    return atomic_load(&s_blocked) || atomic_load(&s_boot_pending) || atomic_load(&s_shutdown);
}

bool audio_service_needs_performance(void)
{
    return atomic_load(&s_performance);
}

void audio_service_boot_resolved(bool bluetooth_available)
{
    if (!atomic_load(&s_boot_pending)) return;
    unsigned expected = 0;
    atomic_compare_exchange_strong(&s_boot_result, &expected, bluetooth_available ? 1u : 2u);
    wake_control();
}

esp_err_t audio_service_open(const audio_stream_config_t *config, audio_stream_t *stream)
{
    if (!config || !stream || config->usage > AUDIO_USAGE_SYSTEM) return ESP_ERR_INVALID_ARG;
    *stream = AUDIO_STREAM_INVALID;
    if (!atomic_load(&s_inited) || atomic_load(&s_shutdown)) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    apply_interrupt_locked();
    if (atomic_load(&s_shutdown)) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (config->session && session_index(config->session) < 0) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        stream_slot_t *slot = &s_streams[i];
        if (slot->used) continue;
        audio_stream_config_t actual = *config;
        bool media = config->usage == AUDIO_USAGE_MEDIA;
        actual.paused |= media && audio_service_media_blocked();
        err = audio_mixer_open(s_mixer, i, &actual);
        if (err == ESP_OK) {
            slot->used = true;
            slot->generation = next_generation(slot->generation);
            slot->revision++;
            slot->write_revision++;
            slot->config = *config;
            slot->owner = xTaskGetCurrentTaskHandle();
            slot->producer = NULL;
            slot->interrupted = media && atomic_load(&s_blocked);
            slot->boot_wait = media && atomic_load(&s_boot_pending) && !config->paused;
            slot->submitted = slot->canceled = slot->last_output = 0;
            slot->pending_output = false;
            slot->staged_output = false;
            *stream = make_id(i, slot->generation);
        }
        break;
    }
    xSemaphoreGive(s_lock);
    wake_renderer();
    return err;
}

esp_err_t audio_service_write(audio_stream_t stream, const int16_t *pcm,
                              size_t frames, uint32_t timeout_ms, size_t *written)
{
    if (!written) return ESP_ERR_INVALID_ARG;
    *written = 0;
    if ((!pcm && frames) || frames > SIZE_MAX / (2 * sizeof(int16_t)) ||
        timeout_ms == UINT32_MAX) return ESP_ERR_INVALID_ARG;
    if (!atomic_load(&s_inited)) return ESP_ERR_INVALID_STATE;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    if (xSemaphoreTake(s_lock, remaining_ticks(deadline)) != pdTRUE) return ESP_ERR_TIMEOUT;
    apply_interrupt_locked();
    int index = stream_index(stream);
    if (index < 0) { xSemaphoreGive(s_lock); return ESP_ERR_INVALID_STATE; }
    stream_slot_t *slot = &s_streams[index];
    /* Capture before waiting for another writer, not after a concurrent flush. */
    uint32_t revision = slot->write_revision;
    xSemaphoreGive(s_lock);
    if (xSemaphoreTake(slot->writer, remaining_ticks(deadline)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = ESP_OK;
    for (;;) {
        if (xSemaphoreTake(s_lock, remaining_ticks(deadline)) != pdTRUE) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        apply_interrupt_locked();
        audio_mixer_stream_state_t state = {0};
        if (stream_index(stream) == index) audio_mixer_state(s_mixer, index, &state);
        if (!state.active || state.eof || slot->interrupted || atomic_load(&s_shutdown) ||
            revision != slot->write_revision || (state.paused && !slot->boot_wait)) {
            xSemaphoreGive(s_lock);
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        if (timeout_ms && esp_timer_get_time() >= deadline) {
            xSemaphoreGive(s_lock);
            err = ESP_ERR_TIMEOUT;
            break;
        }
        slot->producer = xTaskGetCurrentTaskHandle();
        size_t n = frames ? audio_mixer_write(s_mixer, index,
            pcm + *written * slot->config.channels, frames - *written) : 0;
        *written += n;
        xSemaphoreGive(s_lock);
        wake_renderer();
        if (*written == frames) break;
        TickType_t left = remaining_ticks(deadline);
        if (!left || xSemaphoreTake(slot->space, left) != pdTRUE) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
    }
    xSemaphoreGive(slot->writer);
    return err;
}

static esp_err_t change_stream(audio_stream_t stream, unsigned operation, uint16_t gain, uint32_t epoch)
{
    if (!atomic_load(&s_inited)) return ESP_ERR_INVALID_STATE;
    int64_t deadline = esp_timer_get_time() + CONTROL_TIMEOUT_MS * 1000LL;
    bool gate = operation == 0 || operation == 2 || operation == 3;
    if (gate) {
        atomic_fetch_add(&s_gate_waiters, 1);
        if (xSemaphoreTake(s_render_gate, remaining_ticks(deadline)) != pdTRUE) {
            atomic_fetch_sub(&s_gate_waiters, 1);
            return ESP_ERR_TIMEOUT;
        }
    }
    if (xSemaphoreTake(s_lock, remaining_ticks(deadline)) != pdTRUE) {
        if (gate) {
            xSemaphoreGive(s_render_gate);
            atomic_fetch_sub(&s_gate_waiters, 1);
        }
        return ESP_ERR_TIMEOUT;
    }
    apply_interrupt_locked();
    int index = stream_index(stream);
    esp_err_t err = ESP_OK;
    if (index < 0 || (atomic_load(&s_shutdown) && operation != 3)) {
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }
    stream_slot_t *slot = &s_streams[index];
    if (operation == 1) {
        portENTER_CRITICAL(&s_guard);
        bool current = epoch == atomic_load(&s_epoch) && !atomic_load(&s_shutdown);
        if (current && slot->config.usage == AUDIO_USAGE_MEDIA) atomic_store(&s_blocked, false);
        portEXIT_CRITICAL(&s_guard);
        if (!current) { err = ESP_ERR_INVALID_STATE; goto done; }
    }
    switch (operation) {
    case 0:
        slot->write_revision++;
        slot->boot_wait = false;
        audio_mixer_pause(s_mixer, index, true);
        break;
    case 1:
        slot->interrupted = false;
        slot->boot_wait = slot->config.usage == AUDIO_USAGE_MEDIA && atomic_load(&s_boot_pending);
        audio_mixer_pause(s_mixer, index, slot->boot_wait);
        break;
    case 2:
        slot->write_revision++;
        slot->revision++;
        audio_mixer_flush(s_mixer, index);
        slot->submitted = slot->canceled = slot->last_output = 0;
        slot->pending_output = false;
        slot->staged_output = false;
        break;
    case 3:
        slot->used = false;
        slot->write_revision++;
        slot->revision++;
        audio_mixer_close(s_mixer, index);
        break;
    case 4:
        audio_mixer_gain(s_mixer, index, gain);
        break;
    }
    xSemaphoreGive(slot->space);
done:
    xSemaphoreGive(s_lock);
    if (gate) {
        xSemaphoreGive(s_render_gate);
        atomic_fetch_sub(&s_gate_waiters, 1);
    }
    wake_renderer();
    return err;
}

esp_err_t audio_service_pause(audio_stream_t stream) { return change_stream(stream, 0, 0, 0); }
esp_err_t audio_service_resume_at(audio_stream_t stream, uint32_t epoch)
{
    return change_stream(stream, 1, 0, epoch);
}
esp_err_t audio_service_resume(audio_stream_t stream)
{
    return audio_service_resume_at(stream, audio_service_intent_epoch());
}
esp_err_t audio_service_flush(audio_stream_t stream) { return change_stream(stream, 2, 0, 0); }
esp_err_t audio_service_close(audio_stream_t stream) { return change_stream(stream, 3, 0, 0); }
esp_err_t audio_service_gain(audio_stream_t stream, uint16_t gain_q15)
{
    if (gain_q15 > 32768) return ESP_ERR_INVALID_ARG;
    return change_stream(stream, 4, gain_q15, 0);
}

esp_err_t audio_service_drain(audio_stream_t stream, uint32_t timeout_ms)
{
    if (timeout_ms == UINT32_MAX) return ESP_ERR_INVALID_ARG;
    if (!atomic_load(&s_inited)) return ESP_ERR_INVALID_STATE;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    bool first = true;
    uint32_t revision = 0;
    for (;;) {
        if (xSemaphoreTake(s_lock, remaining_ticks(deadline)) != pdTRUE) return ESP_ERR_TIMEOUT;
        apply_interrupt_locked();
        int index = stream_index(stream);
        if (index < 0 || s_streams[index].interrupted || atomic_load(&s_shutdown) ||
            (!first && revision != s_streams[index].write_revision)) {
            xSemaphoreGive(s_lock);
            return ESP_ERR_INVALID_STATE;
        }
        audio_mixer_stream_state_t state;
        audio_mixer_state(s_mixer, index, &state);
        if (state.paused) {
            xSemaphoreGive(s_lock);
            return ESP_ERR_INVALID_STATE;
        }
        if (timeout_ms && esp_timer_get_time() >= deadline) {
            xSemaphoreGive(s_lock);
            return ESP_ERR_TIMEOUT;
        }
        if (first) {
            revision = s_streams[index].write_revision;
            first = false;
            audio_mixer_eof(s_mixer, index);
            audio_mixer_state(s_mixer, index, &state);
        }
        bool done = state.drained && !s_streams[index].pending_output;
        SemaphoreHandle_t space = s_streams[index].space;
        xSemaphoreGive(s_lock);
        wake_renderer();
        if (done) return ESP_OK;
        TickType_t left = remaining_ticks(deadline);
        if (!left || xSemaphoreTake(space, left) != pdTRUE) return ESP_ERR_TIMEOUT;
    }
}

esp_err_t audio_service_stream_status(audio_stream_t stream, audio_stream_status_t *status)
{
    if (!status) return ESP_ERR_INVALID_ARG;
    memset(status, 0, sizeof(*status));
    if (!atomic_load(&s_inited)) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    apply_interrupt_locked();
    int index = stream_index(stream);
    if (index < 0) { xSemaphoreGive(s_lock); return ESP_ERR_INVALID_STATE; }
    audio_mixer_stream_state_t state;
    audio_mixer_state(s_mixer, index, &state);
    *status = (audio_stream_status_t) {
        .paused = state.paused,
        .interrupted = s_streams[index].interrupted,
        .draining = state.eof,
        .buffered_frames = state.buffered_frames,
        .accepted_frames = state.accepted_frames,
        .rendered_frames = state.rendered_frames,
        .submitted_frames = s_streams[index].submitted,
        .canceled_frames = s_streams[index].canceled,
    };
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

esp_err_t audio_service_beep(uint16_t hz, uint16_t ms, bool decay)
{
    if (!hz || hz > 16000 || !ms || ms > 10000) return ESP_ERR_INVALID_ARG;
    if (!atomic_load(&s_inited) || atomic_load(&s_shutdown)) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    apply_interrupt_locked();
    if (atomic_load(&s_shutdown)) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    audio_mixer_beep(s_mixer, hz, ms, decay);
    xSemaphoreGive(s_lock);
    wake_renderer();
    return ESP_OK;
}

esp_err_t audio_service_set_volume(uint8_t volume)
{
    update_volume(volume, VOLUME_LOCAL);
    return ESP_OK;
}

uint8_t audio_service_volume(void) { return volume_snapshot().value; }

void audio_service_set_fade(uint16_t gain_q15)
{
    if (!atomic_load(&s_inited)) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    audio_mixer_set_fade(s_mixer, gain_q15 > 32768 ? 32768 : gain_q15);
    xSemaphoreGive(s_lock);
    wake_renderer();
}

void audio_service_status(audio_system_status_t *status)
{
    if (!status) return;
    memset(status, 0, sizeof(*status));
    if (!atomic_load(&s_inited)) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *status = s_status;
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) if (s_streams[i].used) ++status->streams;
    xSemaphoreGive(s_lock);
    audio_bt_status_t bt;
    audio_bt_sink_t sink;
    bt_snapshot(&bt, &sink, NULL);
    status->bluetooth_ready = bt.connected && bt.configured;
    status->volume = volume_snapshot().value;
    status->media_blocked = atomic_load(&s_blocked);
    status->boot_pending = atomic_load(&s_boot_pending);
    status->shutting_down = atomic_load(&s_shutdown);
}

audio_session_t audio_service_session_register(audio_session_cb_t callback, void *context)
{
    if (!callback || !atomic_load(&s_inited) || atomic_load(&s_shutdown)) return 0;
    audio_session_t result = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (atomic_load(&s_shutdown)) { xSemaphoreGive(s_lock); return 0; }
    for (unsigned i = 0; i < SESSION_COUNT; ++i) {
        session_slot_t *slot = &s_sessions[i];
        if (slot->used || slot->callbacks) continue;
        slot->generation = next_generation(slot->generation);
        slot->used = true;
        slot->playing = false;
        slot->activation = 0;
        slot->callback = callback;
        slot->context = context;
        result = make_id(i, slot->generation);
        if (!atomic_load(&s_active_session)) atomic_store(&s_active_session, result);
        break;
    }
    xSemaphoreGive(s_lock);
    return result;
}

static void select_session_locked(void)
{
    uint32_t newest = 0;
    audio_session_t selected = 0;
    for (unsigned i = 0; i < SESSION_COUNT; ++i) {
        session_slot_t *slot = &s_sessions[i];
        if (slot->used && slot->playing && slot->activation >= newest) {
            newest = slot->activation;
            selected = make_id(i, slot->generation);
        }
    }
    if (!selected) {
        for (unsigned i = 0; i < SESSION_COUNT; ++i) {
            session_slot_t *slot = &s_sessions[i];
            if (slot->used && (!selected || slot->activation > newest)) {
                selected = make_id(i, slot->generation);
                newest = slot->activation;
            }
        }
    }
    atomic_store(&s_active_session, selected);
}

void audio_service_session_unregister(audio_session_t session)
{
    if (!atomic_load(&s_inited)) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int index = session_index(session);
    if (index < 0) { xSemaphoreGive(s_lock); return; }
    s_sessions[index].used = false;
    if (atomic_load(&s_active_session) == session) select_session_locked();
    while (s_sessions[index].callbacks && xTaskGetCurrentTaskHandle() != s_control) {
        xSemaphoreGive(s_lock);
        vTaskDelay(1);
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    xSemaphoreGive(s_lock);
}

esp_err_t audio_service_session_activate_at(audio_session_t session, uint32_t epoch)
{
    if (!atomic_load(&s_inited)) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(CONTROL_TIMEOUT_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    apply_interrupt_locked();
    int index = session_index(session);
    portENTER_CRITICAL(&s_guard);
    bool current = index >= 0 && epoch == atomic_load(&s_epoch) && !atomic_load(&s_shutdown);
    if (current) atomic_store(&s_blocked, false);
    portEXIT_CRITICAL(&s_guard);
    if (current) {
        s_sessions[index].activation = ++s_activation;
        atomic_store(&s_active_session, session);
    }
    xSemaphoreGive(s_lock);
    return current ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t audio_service_session_activate(audio_session_t session)
{
    return audio_service_session_activate_at(session, audio_service_intent_epoch());
}

void audio_service_session_set_state(audio_session_t session, bool playing)
{
    if (!atomic_load(&s_inited)) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int index = session_index(session);
    if (index >= 0) {
        s_sessions[index].playing = playing;
        if (!playing && atomic_load(&s_active_session) == session) select_session_locked();
    }
    xSemaphoreGive(s_lock);
}

void audio_service_session_command(audio_command_t command)
{
    if (!atomic_load(&s_inited) || atomic_load(&s_shutdown)) return;
    command_t message = {
        .session = atomic_load(&s_active_session),
        .command = command,
        .epoch = atomic_load(&s_epoch),
    };
    if (message.session && xQueueSend(s_commands, &message, 0) == pdTRUE) wake_control();
}

esp_err_t audio_service_shutdown(uint32_t timeout_ms)
{
    if (timeout_ms == UINT32_MAX) return ESP_ERR_INVALID_ARG;
    if (!atomic_load(&s_inited)) return ESP_OK;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    TaskHandle_t caller = xTaskGetCurrentTaskHandle();
    if (caller == s_control || caller == s_renderer) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_lock, remaining_ticks(deadline)) != pdTRUE) return ESP_ERR_TIMEOUT;
    for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
        stream_slot_t *slot = &s_streams[i];
        if (slot->used && (slot->owner == caller || slot->producer == caller)) {
            xSemaphoreGive(s_lock);
            return ESP_ERR_INVALID_STATE;
        }
    }
    portENTER_CRITICAL(&s_guard);
    if (!atomic_load(&s_shutdown)) {
        atomic_store(&s_blocked, true);
        uint32_t epoch = atomic_fetch_add(&s_epoch, 1) + 1;
        if (!epoch) epoch = atomic_fetch_add(&s_epoch, 1) + 1;
        atomic_store(&s_shutdown_request, epoch);
        atomic_store(&s_shutdown, true);
    }
    uint32_t request = atomic_load(&s_shutdown_request);
    portEXIT_CRITICAL(&s_guard);
    xSemaphoreGive(s_lock);
    wake_renderer();
    wake_control();
    for (;;) {
        if (xSemaphoreTake(s_lock, remaining_ticks(deadline)) != pdTRUE) return ESP_ERR_TIMEOUT;
        bool closed = true;
        for (unsigned i = 0; i < AUDIO_STREAM_LIMIT; ++i) {
            if (s_streams[i].used) closed = false;
            xSemaphoreGive(s_streams[i].space);
        }
        xSemaphoreGive(s_lock);
        if (closed && atomic_load(&s_shutdown_ack) == request) return ESP_OK;
        TickType_t left = remaining_ticks(deadline);
        if (!left) return ESP_ERR_TIMEOUT;
        TickType_t poll = pdMS_TO_TICKS(10);
        vTaskDelay(left < poll ? left : poll);
    }
}
