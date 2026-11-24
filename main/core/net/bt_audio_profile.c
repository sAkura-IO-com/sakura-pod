#include "core/net/bt_audio_profile.h"

#include <string.h>
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_bt_main.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define PCM_BYTES (32 * 1024)
#define COPY_FRAMES 128
#define EVENT_COUNT 64
#define ACK_MS 1500
#define START_ATTEMPTS 3
#define VOLUME_START_WAIT_MS 800

/* The version-checked build-directory SBC capability patch adds 48kHz. */
#define BT_AUDIO_LOCAL_SBC_RATES (ESP_A2D_SBC_CIE_SF_44K | ESP_A2D_SBC_CIE_SF_48K)

static const char *TAG = "bt_audio";

typedef enum { EV_A2D, EV_CT, EV_TG } event_kind_t;
typedef struct {
    event_kind_t kind;
    int id;
    uint32_t generation;
    uint32_t sequence;
    union {
        esp_a2d_cb_param_t a2d;
        esp_avrc_ct_cb_param_t ct;
        esp_avrc_tg_cb_param_t tg;
    } p;
} profile_event_t;

/* Control state belongs exclusively to net_ctrl. Callback-visible data below
 * is protected by mux. No semaphore, allocation or wait in the PCM callback. */
static bt_audio_profile_status_t s;
static QueueHandle_t events;
static StaticQueue_t event_tcb;
static uint8_t event_storage[EVENT_COUNT * sizeof(profile_event_t)];
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static int16_t *pcm;
static size_t rd, wr, used;
static uint64_t consumed;
static uint32_t pcm_epoch = 1;
static uint8_t pcm_channels = 2;
static bool writable, readable, want_stream, volume_dirty;
static uint8_t volume;
static uint8_t sent_volume;
static bool sent_volume_valid, volume_acked, stream_volume_refreshed;
static int64_t volume_start_deadline;
static uint32_t callback_generation;
static uint8_t callback_peer[6];
static uint16_t callback_hdl;
static bool callback_link, overflow, callback_claimed, callback_ended, incoming_allowed, link_activity;
static uint8_t incoming_peer[6];
/* Connection snapshots bypass the lossy queue, including rejected physical links. */
static profile_event_t links[2][3]; /* admitted / rejected, A2DP / CT / TG */
static uint32_t applied[2][3], revision;
static bool rejected_link[3], rejected_disconnect;
static bool epoch_used, opened, init_fenced, host_reset_required;
static int life[3] = {-1, -1, -1}; /* CT, TG, A2DP */
static bool issued[3], closing[3];
static bool shutting, inquiry_busy;
static uint16_t hdl;
static bool hdl_valid, have_caps, have_cfg, pref_pending, pref_done;
static esp_a2d_mcc_t caps, actual;
static esp_a2d_media_ctrl_t pending;
static bool start_ack, started;
static unsigned attempts;
static int64_t link_deadline, ack_deadline, retry_at, pref_deadline;
static bool ct_link, tg_link, caps_pending, vol_pending, vol_blocked, notify_registered;
static bool volume_cap;
static int64_t vol_deadline, caps_deadline;
static uint8_t keys[16];
static uint8_t tl;
static int64_t pcm_started_at, pcm_first_at, pcm_last_callback_at;
static uint32_t pcm_callbacks, pcm_short_reads, pcm_missing_frames, pcm_peak_frames;
static uint32_t pcm_gap_max_ms;
static bool pcm_start_reported;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static bool same(const uint8_t *a, const uint8_t *b) { return memcmp(a, b, 6) == 0; }
static uint8_t next_tl(void) { tl = (tl + 1) & 15; return tl; }

static void reset_pcm_locked(void)
{
    rd = wr = used = 0;
    consumed = 0;
    if (++pcm_epoch == 0) ++pcm_epoch;
}

static void reset_pcm_stats_locked(void)
{
    pcm_started_at = pcm_first_at = pcm_last_callback_at = 0;
    pcm_callbacks = pcm_short_reads = pcm_missing_frames = pcm_peak_frames = 0;
    pcm_gap_max_ms = 0;
    pcm_start_reported = false;
}

static uint32_t bridge_flush(void)
{
    portENTER_CRITICAL(&mux);
    reset_pcm_locked();
    uint32_t epoch = pcm_epoch;
    portEXIT_CRITICAL(&mux);
    return epoch;
}

static void bridge_progress(audio_bt_progress_t *progress)
{
    portENTER_CRITICAL(&mux);
    progress->epoch = pcm_epoch;
    progress->consumed_frames = consumed;
    portEXIT_CRITICAL(&mux);
}

static void request_stream(bool active)
{
    portENTER_CRITICAL(&mux);
    want_stream = active;
    portEXIT_CRITICAL(&mux);
}

static uint32_t bridge_buffered(void)
{
    portENTER_CRITICAL(&mux);
    uint32_t frames = (uint32_t)used;
    portEXIT_CRITICAL(&mux);
    return frames;
}

static void set_volume(uint8_t v)
{
    v = v > 30 ? 30 : v;
    portENTER_CRITICAL(&mux);
    if (volume_acked && !volume_dirty && v == volume) {
        portEXIT_CRITICAL(&mux);
        return;
    }
    volume = v;
    volume_dirty = true;
    portEXIT_CRITICAL(&mux);
}

/* Partial writes are intentional backpressure: caller retains the remainder.
 * Frame accounting is stereo INPUT frames, also when storage is mono. */
static esp_err_t bridge_write(const int16_t *src, size_t frames, uint32_t expected_epoch, size_t *written)
{
    if (!written || (!src && frames)) return ESP_ERR_INVALID_ARG;
    *written = 0;
    portENTER_CRITICAL(&mux);
    if (!pcm || !writable || pcm_epoch != expected_epoch) {
        portEXIT_CRITICAL(&mux);
        return ESP_ERR_INVALID_STATE;
    }
    size_t capacity = PCM_BYTES / (sizeof(int16_t) * pcm_channels);
    size_t n = frames;
    if (n > COPY_FRAMES) n = COPY_FRAMES;
    if (n > capacity - used) n = capacity - used;
    if (n > capacity - wr) n = capacity - wr;
    if (pcm_channels == 2) {
        if (n) memcpy(pcm + wr * 2, src, n * 4);
    } else {
        for (size_t i = 0; i < n; ++i)
            pcm[wr + i] = (int16_t)(((int32_t)src[2*i] + src[2*i+1]) / 2);
    }
    wr = (wr + n) % capacity;
    used += n;
    portEXIT_CRITICAL(&mux);
    *written = n;
    return ESP_OK;
}

static int32_t pcm_callback(uint8_t *dst, int32_t len)
{
    if (len == -1) {
        portENTER_CRITICAL(&mux);
        /* START flushes the SDK's encoded queue after the app has primed PCM. */
        if (readable || !want_stream || !used) reset_pcm_locked();
        portEXIT_CRITICAL(&mux);
        return 0;
    }
    if (!dst || len <= 0) return 0;
    int64_t callback_at = esp_timer_get_time();
    memset(dst, 0, (size_t)len);
    portENTER_CRITICAL(&mux);
    uint32_t epoch = pcm_epoch;
    uint8_t width = pcm_channels * sizeof(int16_t);
    ++pcm_callbacks;
    if (pcm_last_callback_at) {
        uint32_t gap = (uint32_t)((callback_at - pcm_last_callback_at) / 1000);
        if (gap > pcm_gap_max_ms) pcm_gap_max_ms = gap;
    }
    pcm_last_callback_at = callback_at;
    portEXIT_CRITICAL(&mux);
    size_t offset = 0;
    while (offset < (size_t)len) {
        portENTER_CRITICAL(&mux);
        if (pcm_epoch != epoch) {
            portEXIT_CRITICAL(&mux);
            memset(dst, 0, (size_t)len);
            return len;
        }
        width = pcm_channels * sizeof(int16_t);
        size_t n = ((size_t)len - offset) / width;
        size_t capacity = PCM_BYTES / width;
        if (!pcm || !readable || !used || !n) {
            portEXIT_CRITICAL(&mux);
            break;
        }
        if (n > COPY_FRAMES) n = COPY_FRAMES;
        if (n > used) n = used;
        if (n > capacity - rd) n = capacity - rd;
        memcpy(dst + offset, pcm + rd * pcm_channels, n * width);
        rd = (rd + n) % capacity;
        used -= n;
        consumed += n; /* silence is deliberately NOT counted */
        offset += n * width;
        portEXIT_CRITICAL(&mux);
    }
    portENTER_CRITICAL(&mux);
    size_t copied_frames = offset / width;
    size_t requested_frames = ((size_t)len + width - 1) / width;
    if (copied_frames < requested_frames) {
        ++pcm_short_reads;
        pcm_missing_frames += (uint32_t)(requested_frames - copied_frames);
    }
    if (copied_frames && !pcm_first_at) pcm_first_at = callback_at / 1000;
    if (used > pcm_peak_frames) pcm_peak_frames = (uint32_t)used;
    portEXIT_CRITICAL(&mux);
    /* Bluedroid retains aa_feed_residue and retries only the missing bytes. */
    return (int32_t)offset;
}

void bt_audio_profile_register_sink(void)
{
    static const audio_bt_sink_t sink = {
        .request_stream = request_stream, .write = bridge_write,
        .flush = bridge_flush, .progress = bridge_progress,
        .set_volume = set_volume, .buffered_frames = bridge_buffered,
    };
    audio_service_register_bt(&sink);
}

static void publish(void)
{
    audio_bt_status_t a = {
        .connected = s.connected && !shutting && !s.disconnecting && !s.fault,
        .configured = s.configured,
        .streaming = s.streaming,
        .absolute_volume = s.absolute_volume,
        .sample_rate = s.sample_rate, .channels = s.channels,
        .generation = s.generation,
    };
    portENTER_CRITICAL(&mux);
    /* A disconnect callback closes this gate immediately, before net_ctrl
     * receives the queued event. Do not reopen it with an older publication. */
    a.connected = a.connected && callback_link && !overflow;
    a.configured = a.configured && a.connected;
    a.streaming = a.streaming && a.configured;
    writable = a.configured;
    readable = a.streaming;
    portEXIT_CRITICAL(&mux);
    audio_service_bt_update(&a);
}

void bt_audio_profile_interrupt(void)
{
    portENTER_CRITICAL(&mux);
    bool linked = callback_link;
    writable = readable = want_stream = false;
    reset_pcm_locked();
    portEXIT_CRITICAL(&mux);
    if (linked || s.connected) audio_service_interrupt();
    audio_bt_status_t a = {.generation = s.generation};
    audio_service_bt_update(&a);
}

static void completion(int index, int state)
{
    portENTER_CRITICAL(&mux);
    life[index] = state;
    ++revision;
    portEXIT_CRITICAL(&mux);
}

static void completion_set(int index, int state)
{
    portENTER_CRITICAL(&mux);
    life[index] = state;
    portEXIT_CRITICAL(&mux);
}

static int completion_get(int index)
{
    portENTER_CRITICAL(&mux);
    int state = life[index];
    portEXIT_CRITICAL(&mux);
    return state;
}

static void post(profile_event_t *e)
{
    portENTER_CRITICAL(&mux);
    e->generation = callback_generation;
    portEXIT_CRITICAL(&mux);
    if (events && xQueueSend(events, e, 0) == pdTRUE) return;
    portENTER_CRITICAL(&mux);
    overflow = true;
    writable = readable = false;
    portEXIT_CRITICAL(&mux);
    /* Safety latch bypasses the queue, including on overflow. */
    audio_service_interrupt();
}

static void post_link(profile_event_t *e, const uint8_t bda[6], bool up)
{
    portENTER_CRITICAL(&mux);
    link_activity = true;
    if (!callback_claimed && incoming_allowed && up && same(bda, incoming_peer)) {
        memcpy(callback_peer, bda, 6);
        callback_claimed = true;
        incoming_allowed = false;
    }
    bool current = callback_claimed && same(callback_peer, bda);
    if (current && e->kind == EV_A2D) {
        if (callback_hdl && callback_hdl != e->p.a2d.conn_stat.conn_hdl) {
            portEXIT_CRITICAL(&mux);
            return;
        }
        callback_hdl = e->p.a2d.conn_stat.conn_hdl;
    }
    unsigned slot = current ? 0 : 1;
    e->generation = callback_generation;
    e->sequence = ++revision;
    links[slot][e->kind] = *e;
    if (current && e->kind == EV_A2D && !up) callback_ended = true;
    if (!current || (e->kind == EV_A2D && !up)) {
        writable = readable = false;
        if (current) callback_link = false;
        if (!current && up) overflow = true;
    }
    portEXIT_CRITICAL(&mux);
    if ((!current && up) || (current && e->kind == EV_A2D && !up)) audio_service_interrupt();
}

static void a2d_callback(esp_a2d_cb_event_t id, esp_a2d_cb_param_t *p)
{
    if (id == ESP_A2D_PROF_STATE_EVT) {
        completion(2, p->a2d_prof_stat.init_state);
        return;
    }
    switch (id) {
    case ESP_A2D_CONNECTION_STATE_EVT: {
        profile_event_t e = {.kind = EV_A2D, .id = id, .p.a2d = *p};
        post_link(&e, p->conn_stat.remote_bda,
                  p->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED ||
                  p->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTING);
        return;
    }
    case ESP_A2D_AUDIO_STATE_EVT:
    case ESP_A2D_AUDIO_CFG_EVT:
    case ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT:
    case ESP_A2D_SRC_SET_PREF_MCC_EVT:
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
        break;
    default: return; /* never copy callback-owned pointer events */
    }
    profile_event_t e = {.kind = EV_A2D, .id = id, .p.a2d = *p};
    post(&e);
}

static void ct_callback(esp_avrc_ct_cb_event_t id, esp_avrc_ct_cb_param_t *p)
{
    if (id == ESP_AVRC_CT_PROF_STATE_EVT) {
        completion(0, p->avrc_ct_init_stat.state);
        return;
    }
    if (id == ESP_AVRC_CT_CONNECTION_STATE_EVT) {
        profile_event_t e = {.kind = EV_CT, .id = id, .p.ct = *p};
        post_link(&e, p->conn_stat.remote_bda, p->conn_stat.connected);
        return;
    }
    switch (id) {
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
    case ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT:
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT: break;
    default: return;
    }
    profile_event_t e = {.kind = EV_CT, .id = id, .p.ct = *p};
    post(&e);
}

static void tg_callback(esp_avrc_tg_cb_event_t id, esp_avrc_tg_cb_param_t *p)
{
    if (id == ESP_AVRC_TG_PROF_STATE_EVT) {
        completion(1, p->avrc_tg_init_stat.state);
        return;
    }
    if (id == ESP_AVRC_TG_CONNECTION_STATE_EVT) {
        profile_event_t e = {.kind = EV_TG, .id = id, .p.tg = *p};
        post_link(&e, p->conn_stat.remote_bda, p->conn_stat.connected);
        return;
    }
    if (id != ESP_AVRC_TG_PASSTHROUGH_CMD_EVT) return;
    profile_event_t e = {.kind = EV_TG, .id = id, .p.tg = *p};
    post(&e);
}

static void fail(esp_err_t err)
{
    s.last_error = err;
    s.fault = true;
    s.streaming = false;
    bt_audio_profile_interrupt();
}

static bool one_bit(uint8_t n) { return n && !(n & (n - 1)); }
static uint8_t pick(uint8_t mask) { return mask & (uint8_t)(-mask); }

static bool valid_config(const esp_a2d_mcc_t *m)
{
    if (!have_caps || m->type != ESP_A2D_MCT_SBC) return false;
    const esp_a2d_cie_sbc_t *c = &m->cie.sbc_info, *r = &caps.cie.sbc_info;
    return one_bit(c->samp_freq) && (c->samp_freq & r->samp_freq & BT_AUDIO_LOCAL_SBC_RATES) &&
        one_bit(c->ch_mode) && (c->ch_mode & r->ch_mode) &&
        one_bit(c->block_len) && (c->block_len & r->block_len) &&
        one_bit(c->num_subbands) && (c->num_subbands & r->num_subbands) &&
        one_bit(c->alloc_mthd) && (c->alloc_mthd & r->alloc_mthd) &&
        c->min_bitpool >= 2 && c->min_bitpool >= r->min_bitpool &&
        c->max_bitpool <= 53 && c->max_bitpool <= r->max_bitpool &&
        c->min_bitpool <= c->max_bitpool;
}

static void configure(void)
{
    if (!s.connected || !have_caps || !have_cfg || !pref_done || pref_pending) return;
    if (!valid_config(&actual)) { fail(ESP_ERR_NOT_SUPPORTED); return; }
    /* Only AUDIO_CFG establishes the PCM clock; preference ACK is not a CFG. */
    const esp_a2d_cie_sbc_t *c = &actual.cie.sbc_info;
    uint32_t rate = c->samp_freq == ESP_A2D_SBC_CIE_SF_48K ? 48000 :
        c->samp_freq == ESP_A2D_SBC_CIE_SF_44K ? 44100 :
        c->samp_freq == ESP_A2D_SBC_CIE_SF_32K ? 32000 : 16000;
    uint8_t channels = c->ch_mode == ESP_A2D_SBC_CIE_CH_MODE_MONO ? 1 : 2;
    if (s.configured && (s.sample_rate != rate || s.channels != channels)) {
        /* Unexpected midstream reconfiguration cannot reinterpret buffered PCM. */
        fail(ESP_ERR_INVALID_STATE);
        return;
    }
    portENTER_CRITICAL(&mux);
    if (pcm_channels != channels) reset_pcm_locked();
    pcm_channels = channels;
    portEXIT_CRITICAL(&mux);
    s.channels = channels;
    s.sample_rate = rate;
    s.configured = true;
    link_deadline = 0;
    publish();
}

static void choose_preference(void)
{
    if (!s.connected || !have_caps || pref_pending || pref_done) return;
    const esp_a2d_cie_sbc_t *r = &caps.cie.sbc_info;
    esp_a2d_mcc_t m = {.type = ESP_A2D_MCT_SBC};
    esp_a2d_cie_sbc_t *c = &m.cie.sbc_info;
    /* Lowest set bit = 48, 44.1, 32, 16; joint, stereo, dual, mono. */
    c->samp_freq = pick(r->samp_freq & BT_AUDIO_LOCAL_SBC_RATES);
    c->ch_mode = pick(r->ch_mode);
    c->block_len = pick(r->block_len);
    c->num_subbands = pick(r->num_subbands);
    c->alloc_mthd = pick(r->alloc_mthd);
    c->min_bitpool = r->min_bitpool < 2 ? 2 : r->min_bitpool;
    c->max_bitpool = r->max_bitpool > 53 ? 53 : r->max_bitpool;
    if (!valid_config(&m)) { fail(ESP_ERR_NOT_SUPPORTED); return; }
    const esp_a2d_cie_sbc_t *a = &actual.cie.sbc_info;
    if (have_cfg && valid_config(&actual) && a->samp_freq == c->samp_freq &&
        a->ch_mode == c->ch_mode && a->block_len == c->block_len &&
        a->num_subbands == c->num_subbands && a->alloc_mthd == c->alloc_mthd) {
        pref_done = true;
        configure();
        return;
    }
    esp_err_t err = esp_a2d_source_set_pref_mcc(hdl, &m);
    if (err != ESP_OK) { fail(err); return; }
    pref_pending = true;
    pref_deadline = now_ms() + ACK_MS;
}

static bool identity(const uint8_t *bda, uint16_t handle)
{
    return same(bda, s.peer_bda) && (!hdl_valid || hdl == handle);
}

static void send_media(esp_a2d_media_ctrl_t cmd)
{
    if (pending != ESP_A2D_MEDIA_CTRL_NONE) return;
    esp_err_t err = esp_a2d_media_ctrl(cmd);
    if (err != ESP_OK) { fail(err); return; }
    pending = cmd;
    ack_deadline = now_ms() + ACK_MS;
}

/* Some sinks keep their own (often maximum) level until the audio path is
 * actually running, so absolute volume sent during signalling never reaches
 * their amplifier. Re-assert the user's level when streaming really starts;
 * the dirty flag survives the pending/ack round and is then re-sent. */
static void request_volume_refresh(void)
{
    if (stream_volume_refreshed) return;
    stream_volume_refreshed = true;
    portENTER_CRITICAL(&mux);
    if (volume_cap && ct_link && !vol_blocked && s.absolute_volume)
        volume_dirty = true;
    portEXIT_CRITICAL(&mux);
}

static void handle_a2d(int id, esp_a2d_cb_param_t *p)
{
    if (id == ESP_A2D_CONNECTION_STATE_EVT) {
        if (!identity(p->conn_stat.remote_bda, p->conn_stat.conn_hdl)) {
            if (p->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED)
                esp_a2d_source_disconnect(p->conn_stat.remote_bda);
            return;
        }
        switch (p->conn_stat.state) {
        case ESP_A2D_CONNECTION_STATE_CONNECTING:
            if (!s.connecting || shutting) return;
            hdl = p->conn_stat.conn_hdl;
            hdl_valid = true;
            break;
        case ESP_A2D_CONNECTION_STATE_CONNECTED:
            if (!s.connecting || s.disconnecting || shutting || s.fault) {
                s.connected = s.disconnecting = true;
                esp_a2d_source_disconnect(p->conn_stat.remote_bda);
                return;
            }
            hdl = p->conn_stat.conn_hdl;
            hdl_valid = true;
            s.connected = true;
            s.connecting = false;
            portENTER_CRITICAL(&mux);
            callback_link = !callback_ended;
            callback_hdl = hdl;
            portEXIT_CRITICAL(&mux);
            choose_preference();
            configure();
            publish();
            break;
        case ESP_A2D_CONNECTION_STATE_DISCONNECTING:
            s.disconnecting = true;
            bt_audio_profile_interrupt();
            if (!link_deadline) link_deadline = now_ms() + 5000;
            break;
        case ESP_A2D_CONNECTION_STATE_DISCONNECTED:
            bt_audio_profile_interrupt();
            s.connected = s.connecting = s.configured = s.streaming = s.disconnecting = false;
            /* ACKs carry no address. Require profile completion before reuse,
             * even on a normal disconnect, rather than guessing a delay. */
            s.fault = true;
            if (!shutting && s.last_error == ESP_OK) s.last_error = ESP_ERR_INVALID_STATE;
            portENTER_CRITICAL(&mux);
            callback_link = false;
            portEXIT_CRITICAL(&mux);
            break;
        }
        return;
    }
    if (s.disconnecting || shutting || s.fault) return;
    switch (id) {
    case ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT:
        if (!hdl_valid || p->a2d_report_snk_codec_caps_stat.conn_hdl != hdl) return;
        caps = p->a2d_report_snk_codec_caps_stat.mcc;
        have_caps = caps.type == ESP_A2D_MCT_SBC;
        if (!have_caps) { fail(ESP_ERR_NOT_SUPPORTED); break; }
        choose_preference();
        configure();
        break;
    case ESP_A2D_AUDIO_CFG_EVT:
        if (!identity(p->audio_cfg.remote_bda, p->audio_cfg.conn_hdl)) return;
        actual = p->audio_cfg.mcc;
        have_cfg = true;
        configure();
        break;
    case ESP_A2D_SRC_SET_PREF_MCC_EVT:
        if (!pref_pending || p->a2d_set_pref_mcc_stat.conn_hdl != hdl) return;
        pref_pending = false;
        pref_done = true;
        if (p->a2d_set_pref_mcc_stat.set_status != ESP_BT_STATUS_SUCCESS &&
            (!have_cfg || !valid_config(&actual))) {
            fail(ESP_ERR_NOT_SUPPORTED);
            break;
        }
        configure();
        break;
    case ESP_A2D_AUDIO_STATE_EVT:
        if (!s.connected || !identity(p->audio_stat.remote_bda, p->audio_stat.conn_hdl)) return;
        started = p->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED;
        bool was_streaming = s.streaming;
        s.streaming = started && start_ack && s.configured;
        if (s.streaming && !was_streaming) {
            portENTER_CRITICAL(&mux);
            reset_pcm_stats_locked();
            pcm_started_at = now_ms();
            portEXIT_CRITICAL(&mux);
            request_volume_refresh();
        }
        if (s.streaming) attempts = 0;
        if (!started) start_ack = false;
        publish();
        break;
    case ESP_A2D_MEDIA_CTRL_ACK_EVT: {
        if (!s.connected || pending == ESP_A2D_MEDIA_CTRL_NONE || p->media_ctrl_stat.cmd != pending) return;
        esp_a2d_media_ctrl_t cmd = pending;
        pending = ESP_A2D_MEDIA_CTRL_NONE;
        if (p->media_ctrl_stat.status != ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
            start_ack = false;
            retry_at = now_ms() + 200;
            if (cmd == ESP_A2D_MEDIA_CTRL_SUSPEND || attempts >= START_ATTEMPTS) fail(ESP_FAIL);
            return;
        }
        if (cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY) {
            portENTER_CRITICAL(&mux);
            bool wanted = want_stream;
            portEXIT_CRITICAL(&mux);
            if (wanted) send_media(ESP_A2D_MEDIA_CTRL_START);
        } else if (cmd == ESP_A2D_MEDIA_CTRL_START) {
            start_ack = true;
            bool was_streaming = s.streaming;
            s.streaming = started && s.configured;
            if (s.streaming && !was_streaming) {
                portENTER_CRITICAL(&mux);
                reset_pcm_stats_locked();
                pcm_started_at = now_ms();
                portEXIT_CRITICAL(&mux);
                request_volume_refresh();
            }
            if (s.streaming) attempts = 0;
            /* START ACK is not STARTED. Bound the second half as well. */
            retry_at = now_ms() + ACK_MS;
            publish();
        } else {
            started = start_ack = s.streaming = false;
            attempts = 0;
            publish();
        }
        break;
    }
    default: break;
    }
}

static void register_notify(void)
{
    if (!volume_cap || !ct_link || notify_registered) return;
    notify_registered = esp_avrc_ct_send_register_notification_cmd(next_tl(), ESP_AVRC_RN_VOLUME_CHANGE, 0) == ESP_OK;
}

static void handle_ct(int id, esp_avrc_ct_cb_param_t *p)
{
    if (id == ESP_AVRC_CT_CONNECTION_STATE_EVT) {
        if (!same(s.peer_bda, p->conn_stat.remote_bda)) return;
        ct_link = p->conn_stat.connected;
        if (!ct_link) {
            caps_pending = vol_pending = notify_registered = false;
            sent_volume_valid = volume_acked = false;
            s.absolute_volume = false;
            /* No-identity responses must not be reused on the same profile. */
            vol_blocked = true;
            publish();
        } else if (!shutting && !s.fault && !vol_blocked) {
            caps_pending = esp_avrc_ct_send_get_rn_capabilities_cmd(next_tl()) == ESP_OK;
            caps_deadline = now_ms() + ACK_MS;
            uint8_t desired = audio_service_volume();
            portENTER_CRITICAL(&mux);
            volume = desired > 30 ? 30 : desired;
            volume_dirty = true;
            sent_volume_valid = false;
            volume_acked = false;
            stream_volume_refreshed = false;
            portEXIT_CRITICAL(&mux);
        }
        return;
    }
    if (!ct_link || shutting || s.fault || vol_blocked) return;
    if (id == ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT && caps_pending) {
        caps_pending = false;
        volume_cap = esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST,
            &p->get_rn_caps_rsp.evt_set, ESP_AVRC_RN_VOLUME_CHANGE);
    } else if (id == ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT && vol_pending) {
        vol_pending = false;
        uint8_t applied = p->set_volume_rsp.volume;
        uint8_t expected = (uint8_t)((sent_volume * 127u + 15u) / 30u);
        int8_t error = applied > expected ? (int8_t)(applied - expected) :
                       (int8_t)(expected - applied);
        /* Zero means this peer does not report the applied level; +/-2 covers
         * rounding in the 0..127 scale. A larger mismatch means the target
         * acknowledged but kept a different (usually its own, louder) level:
         * the local software volume must stay in charge. */
        bool applied_ok = applied == 0 || !sent_volume_valid || error <= 2;
        volume_acked = applied_ok;
        s.absolute_volume = applied_ok;
        if (applied_ok) register_notify();
        else notify_registered = false;
        publish();
    } else if (id == ESP_AVRC_CT_CHANGE_NOTIFY_EVT && notify_registered &&
               p->change_ntf.event_id == ESP_AVRC_RN_VOLUME_CHANGE) {
        uint8_t v = (p->change_ntf.event_parameter.volume * 30u + 63u) / 127u;
        portENTER_CRITICAL(&mux);
        bool local_pending = volume_dirty || vol_pending || !s.absolute_volume;
        bool echo = volume_acked && sent_volume_valid && v == sent_volume;
        if (!local_pending && !echo) {
            volume = v;
            portEXIT_CRITICAL(&mux);
            audio_service_remote_volume(v);
        } else {
            portEXIT_CRITICAL(&mux);
        }
        notify_registered = false;
        register_notify();
    }
}

static void handle_tg(int id, esp_avrc_tg_cb_param_t *p)
{
    if (id == ESP_AVRC_TG_CONNECTION_STATE_EVT) {
        if (!same(s.peer_bda, p->conn_stat.remote_bda)) return;
        tg_link = p->conn_stat.connected;
        memset(keys, 0, sizeof(keys));
        return;
    }
    if (!tg_link || !s.connected || shutting || s.fault || s.disconnecting) return;
    uint8_t k = p->psth_cmd.key_code;
    if (k >= 128) return;
    uint8_t mask = 1u << (k & 7);
    if (p->psth_cmd.key_state == ESP_AVRC_PT_CMD_STATE_RELEASED) {
        keys[k >> 3] &= ~mask;
        return;
    }
    if (p->psth_cmd.key_state != ESP_AVRC_PT_CMD_STATE_PRESSED || (keys[k >> 3] & mask)) return;
    keys[k >> 3] |= mask;
    switch (k) {
    case ESP_AVRC_PT_CMD_PLAY: audio_service_session_command(AUDIO_COMMAND_PLAY); break;
    case ESP_AVRC_PT_CMD_PAUSE: audio_service_session_command(AUDIO_COMMAND_PAUSE); break;
    case ESP_AVRC_PT_CMD_STOP: audio_service_session_command(AUDIO_COMMAND_STOP); break;
    case ESP_AVRC_PT_CMD_FORWARD: audio_service_session_command(AUDIO_COMMAND_NEXT); break;
    case ESP_AVRC_PT_CMD_BACKWARD: audio_service_session_command(AUDIO_COMMAND_PREVIOUS); break;
    default: break;
    }
}

static void converge_links(void)
{
    portENTER_CRITICAL(&mux);
    bool claimed = callback_claimed, ended = callback_ended;
    uint8_t peer[6];
    memcpy(peer, callback_peer, 6);
    portEXIT_CRITICAL(&mux);
    if (claimed && !epoch_used) {
        epoch_used = true;
        memcpy(s.peer_bda, peer, 6);
        s.connecting = true; /* AVRCP may precede A2DP by the SDK's 3s timer. */
        link_deadline = now_ms() + 10000;
    }
    if (ended && !s.fault) fail(ESP_ERR_INVALID_STATE);
    for (unsigned slot = 0; slot < 2; ++slot) {
        for (unsigned k = 0; k < 3; ++k) {
            portENTER_CRITICAL(&mux);
            profile_event_t e = links[slot][k];
            portEXIT_CRITICAL(&mux);
            if (!e.sequence || e.sequence == applied[slot][k] || e.generation != s.generation) continue;
            applied[slot][k] = e.sequence;
            if (!slot) {
                if (k == EV_A2D) handle_a2d(e.id, &e.p.a2d);
                else if (k == EV_CT) handle_ct(e.id, &e.p.ct);
                else handle_tg(e.id, &e.p.tg);
            } else {
                bool up = k == EV_A2D ? e.p.a2d.conn_stat.state != ESP_A2D_CONNECTION_STATE_DISCONNECTED :
                    k == EV_CT ? e.p.ct.conn_stat.connected : e.p.tg.conn_stat.connected;
                rejected_link[k] = up;
                if (up && !s.fault) fail(ESP_ERR_INVALID_STATE);
                if (k == EV_A2D) {
                    if (!up) rejected_disconnect = false;
                    else if (!rejected_disconnect && e.p.a2d.conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
                        rejected_disconnect = true;
                        esp_a2d_source_disconnect(e.p.a2d.conn_stat.remote_bda);
                    }
                }
            }
        }
    }
}

static void process(profile_event_t *e)
{
    converge_links();
    portENTER_CRITICAL(&mux);
    bool lost = overflow;
    portEXIT_CRITICAL(&mux);
    if (lost && !s.fault) fail(ESP_ERR_NO_MEM);
    if (e->generation != s.generation) return;
    /* All connection events are exclusively consumed from the ordered mailboxes. */
    if ((e->kind == EV_A2D && e->id == ESP_A2D_CONNECTION_STATE_EVT) ||
        (e->kind == EV_CT && e->id == ESP_AVRC_CT_CONNECTION_STATE_EVT) ||
        (e->kind == EV_TG && e->id == ESP_AVRC_TG_CONNECTION_STATE_EVT)) return;
    if (e->kind == EV_A2D) handle_a2d(e->id, &e->p.a2d);
    else if (e->kind == EV_CT) handle_ct(e->id, &e->p.ct);
    else handle_tg(e->id, &e->p.tg);
}

static void report_pcm_start(int64_t now)
{
    portENTER_CRITICAL(&mux);
    int64_t started = pcm_started_at, first = pcm_first_at;
    uint32_t callbacks = pcm_callbacks, short_reads = pcm_short_reads;
    uint32_t missing = pcm_missing_frames, peak = pcm_peak_frames, gap = pcm_gap_max_ms;
    uint32_t queued = (uint32_t)used;
    bool report = started && !pcm_start_reported && now - started >= 500;
    if (report) pcm_start_reported = true;
    portEXIT_CRITICAL(&mux);
    if (report) {
        ESP_LOGI(TAG, "PCM start: first=%lldms callbacks=%u short=%u missing=%u frames peak=%u queued=%u gap_max=%ums rate=%u ch=%u",
                 first ? (long long)(first - started) : -1LL, callbacks, short_reads,
                 missing, peak, queued, gap, s.sample_rate, s.channels);
    }
}

void bt_audio_profile_poll(void)
{
    converge_links();
    if (!events) return;
    profile_event_t e;
    for (unsigned i = 0; i < EVENT_COUNT && xQueueReceive(events, &e, 0) == pdTRUE; ++i) process(&e);
    portENTER_CRITICAL(&mux);
    bool lost = overflow, wanted = want_stream, dirty = volume_dirty;
    uint8_t v = volume;
    portEXIT_CRITICAL(&mux);
    if (lost && !s.fault) fail(ESP_ERR_NO_MEM);
    if (shutting || !s.ready || s.fault) return;
    int64_t now = now_ms();
    report_pcm_start(now);
    if ((link_deadline && now >= link_deadline) ||
        (pref_pending && now >= pref_deadline) ||
        (pending != ESP_A2D_MEDIA_CTRL_NONE && now >= ack_deadline)) {
        /* Never retry an unacknowledged identity-less command in this epoch. */
        fail(ESP_ERR_TIMEOUT);
        return;
    }
    if (ct_link && !vol_blocked) {
        if (caps_pending && now >= caps_deadline) caps_pending = false;
        if (vol_pending && now >= vol_deadline) {
            vol_pending = false;
            vol_blocked = true;
            s.absolute_volume = false;
            publish();
        } else if (!vol_pending && !caps_pending && dirty) {
            portENTER_CRITICAL(&mux);
            if (volume == v) volume_dirty = false;
            portEXIT_CRITICAL(&mux);
            vol_pending = esp_avrc_ct_send_set_absolute_volume_cmd(next_tl(), (v * 127u + 15u) / 30u) == ESP_OK;
            vol_deadline = now + ACK_MS;
            if (vol_pending) {
                portENTER_CRITICAL(&mux);
                sent_volume = v;
                sent_volume_valid = true;
                volume_acked = false;
                portEXIT_CRITICAL(&mux);
            } else {
                vol_blocked = true;
                s.absolute_volume = false;
                publish();
            }
        }
    }
    if (!s.connected || !s.configured || s.disconnecting || pending != ESP_A2D_MEDIA_CTRL_NONE) {
        if (!wanted) volume_start_deadline = 0;
        return;
    }
    portENTER_CRITICAL(&mux);
    bool local_volume_dirty = volume_dirty;
    portEXIT_CRITICAL(&mux);
    bool volume_wait = ct_link && !vol_blocked &&
                       (caps_pending || local_volume_dirty || vol_pending ||
                        (!stream_volume_refreshed && volume_cap && !s.absolute_volume));
    if (!wanted || !volume_wait) volume_start_deadline = 0;
    if (wanted && !s.streaming && volume_wait) {
        if (!volume_start_deadline) volume_start_deadline = now + VOLUME_START_WAIT_MS;
        if (now < volume_start_deadline) return;
    }
    if (wanted && !s.streaming && !inquiry_busy) {
        if (start_ack) {
            if (now >= retry_at) fail(ESP_ERR_TIMEOUT);
        } else if (now >= retry_at) {
            if (attempts >= START_ATTEMPTS) { fail(ESP_FAIL); return; }
            ++attempts;
            send_media(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
        }
    } else if (!wanted && (s.streaming || start_ack || started)) {
        send_media(ESP_A2D_MEDIA_CTRL_SUSPEND);
    } else if (!wanted) {
        attempts = 0;
    }
}

void bt_audio_profile_set_inquiry_busy(bool busy) { inquiry_busy = busy; }

void bt_audio_profile_status(bt_audio_profile_status_t *out)
{
    if (!out) return;
    *out = s;
    portENTER_CRITICAL(&mux);
    out->stream_requested = want_stream;
    portEXIT_CRITICAL(&mux);
}

void bt_audio_profile_allow_incoming(const uint8_t *peer)
{
    portENTER_CRITICAL(&mux);
    incoming_allowed = peer && s.ready && !shutting && !s.fault && !epoch_used && !callback_claimed;
    if (incoming_allowed) memcpy(incoming_peer, peer, 6);
    portEXIT_CRITICAL(&mux);
}

uint32_t bt_audio_profile_revision(void)
{
    portENTER_CRITICAL(&mux);
    uint32_t value = revision;
    portEXIT_CRITICAL(&mux);
    return value;
}

esp_err_t bt_audio_profile_connect(const uint8_t bda[6], uint32_t timeout_ms)
{
    bt_audio_profile_allow_incoming(NULL);
    converge_links();
    if (!bda) return ESP_ERR_INVALID_ARG;
    if (!s.ready || s.fault || shutting || s.connected || s.connecting || s.disconnecting) return ESP_ERR_INVALID_STATE;
    /* A profile epoch accepts one peer only; net_infra recycles before reuse. */
    if (epoch_used) return ESP_ERR_INVALID_STATE;
    epoch_used = true;
    memcpy(s.peer_bda, bda, 6);
    portENTER_CRITICAL(&mux);
    callback_claimed = true;
    memcpy(callback_peer, bda, 6);
    portEXIT_CRITICAL(&mux);
    s.connecting = true;
    s.last_error = ESP_OK;
    link_deadline = now_ms() + timeout_ms;
    esp_err_t err = esp_a2d_source_connect((uint8_t *)bda);
    if (err != ESP_OK) { s.connecting = false; fail(err); }
    return err;
}

esp_err_t bt_audio_profile_disconnect(void)
{
    bt_audio_profile_allow_incoming(NULL);
    converge_links();
    bt_audio_profile_interrupt();
    if (!s.connected && !s.connecting) return ESP_OK;
    if (s.disconnecting) return ESP_OK;
    s.disconnecting = true;
    s.streaming = false;
    link_deadline = now_ms() + 5000;
    esp_err_t err = esp_a2d_source_disconnect(s.peer_bda);
    if (err != ESP_OK) fail(err);
    return err;
}

/* Only net_ctrl waits here. Protocol callbacks only update completion slots /
 * queue data. Deadline waits consume events, never wait for the control task. */
static esp_err_t wait_life(int index, bool init, int64_t deadline)
{
    for (;;) {
        converge_links();
        int state = completion_get(index);
        if (index == 2) {
            if (state == (init ? ESP_A2D_INIT_SUCCESS : ESP_A2D_DEINIT_SUCCESS)) return ESP_OK;
        } else {
            if (state == (init ? ESP_AVRC_INIT_SUCCESS : ESP_AVRC_DEINIT_SUCCESS) ||
                (!init && state == ESP_AVRC_DEINIT_ALREADY)) return ESP_OK;
            if (state == ESP_AVRC_INIT_FAIL || state == ESP_AVRC_DEINIT_FAIL ||
                state == ESP_AVRC_INIT_ALREADY) return ESP_FAIL;
        }
        int64_t left = deadline - now_ms();
        if (left <= 0) return ESP_ERR_TIMEOUT;
        profile_event_t e;
        TickType_t ticks = pdMS_TO_TICKS(left > 20 ? 20 : left);
        if (xQueueReceive(events, &e, ticks ? ticks : 1) == pdTRUE) process(&e);
    }
}

esp_err_t bt_audio_profile_open(uint32_t timeout_ms)
{
    if (issued[0] || issued[1] || issued[2]) return ESP_ERR_INVALID_STATE;
    if (!events) events = xQueueCreateStatic(EVENT_COUNT, sizeof(profile_event_t), event_storage, &event_tcb);
    if (!events) return ESP_ERR_NO_MEM;
    xQueueReset(events); /* previous epoch completed all three deinitializations */
    uint32_t generation = s.generation + 1;
    uint8_t initial_volume = audio_service_volume();
    memset(&s, 0, sizeof(s));
    s.generation = generation;
    hdl_valid = have_caps = have_cfg = pref_pending = pref_done = false;
    shutting = opened = epoch_used = init_fenced = host_reset_required = rejected_disconnect = false;
    memset(rejected_link, 0, sizeof(rejected_link));
    memset(applied, 0, sizeof(applied));
    pending = ESP_A2D_MEDIA_CTRL_NONE;
    start_ack = started = false;
    attempts = 0;
    link_deadline = retry_at = 0;
    ct_link = tg_link = caps_pending = vol_pending = vol_blocked = notify_registered = volume_cap = false;
    memset(keys, 0, sizeof(keys));
    int16_t *buffer = heap_caps_malloc(PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    portENTER_CRITICAL(&mux);
    pcm = buffer;
    volume = initial_volume > 30 ? 30 : initial_volume;
    volume_dirty = false;
    sent_volume_valid = volume_acked = false;
    stream_volume_refreshed = false;
    volume_start_deadline = 0;
    callback_generation = generation;
    memset(callback_peer, 0, sizeof(callback_peer));
    callback_link = overflow = writable = readable = want_stream = false;
    callback_claimed = callback_ended = incoming_allowed = link_activity = false;
    callback_hdl = 0;
    memset(links, 0, sizeof(links));
    pcm_channels = 2;
    reset_pcm_locked();
    reset_pcm_stats_locked();
    portEXIT_CRITICAL(&mux);
    if (!buffer) { fail(ESP_ERR_NO_MEM); return ESP_ERR_NO_MEM; }
    int64_t deadline = now_ms() + timeout_ms;
    esp_err_t err = esp_avrc_ct_register_callback(ct_callback);
    if (err != ESP_OK) goto failed;
    err = esp_avrc_tg_register_callback(tg_callback);
    if (err != ESP_OK) goto failed;
    err = esp_a2d_register_callback(a2d_callback);
    if (err != ESP_OK) goto failed;
    err = esp_a2d_source_register_data_callback(pcm_callback);
    if (err != ESP_OK) goto failed;
    for (int i = 0; i < 3; ++i) {
        completion_set(i, -1);
        err = i == 0 ? esp_avrc_ct_init() : i == 1 ? esp_avrc_tg_init() : esp_a2d_source_init();
        if (err != ESP_OK) goto failed;
        issued[i] = true;
        closing[i] = false;
        err = wait_life(i, true, deadline);
        if (err != ESP_OK) goto failed;
        if (i == 1) {
            esp_avrc_psth_bit_mask_t filter = {0};
            const uint8_t cmds[] = {ESP_AVRC_PT_CMD_PLAY, ESP_AVRC_PT_CMD_PAUSE, ESP_AVRC_PT_CMD_STOP,
                                  ESP_AVRC_PT_CMD_FORWARD, ESP_AVRC_PT_CMD_BACKWARD};
            for (unsigned k = 0; k < sizeof(cmds); ++k)
                esp_avrc_psth_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &filter, cmds[k]);
            err = esp_avrc_tg_set_psth_cmd_filter(ESP_AVRC_PSTH_FILTER_SUPPORTED_CMD, &filter);
            if (err != ESP_OK) goto failed;
        }
    }
    s.ready = opened = true;
    publish();
    return ESP_OK;
failed:
    fail(err);
    return err; /* owner MUST call close, even on partial initialization */
}

static void release_pcm(void)
{
    portENTER_CRITICAL(&mux);
    int16_t *buffer = pcm;
    pcm = NULL;
    writable = readable = callback_link = incoming_allowed = false;
    reset_pcm_locked();
    portEXIT_CRITICAL(&mux);
    heap_caps_free(buffer);
    s.connected = s.connecting = s.configured = s.streaming = s.disconnecting = false;
    s.absolute_volume = false;
}

bool bt_audio_profile_needs_host_reset(void) { return host_reset_required; }

esp_err_t bt_audio_profile_host_stopped(void)
{
    if (!host_reset_required || esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_UNINITIALIZED)
        return ESP_ERR_INVALID_STATE;
    memset(issued, 0, sizeof(issued));
    memset(closing, 0, sizeof(closing));
    host_reset_required = false;
    release_pcm();
    return ESP_OK;
}

esp_err_t bt_audio_profile_close(uint32_t timeout_ms)
{
    bt_audio_profile_allow_incoming(NULL);
    converge_links();
    shutting = true;
    s.ready = false;
    bt_audio_profile_interrupt();
    int64_t deadline = now_ms() + timeout_ms;
    if (s.connected || s.connecting) {
        esp_err_t err = bt_audio_profile_disconnect();
        if (err != ESP_OK) { s.last_error = err; return err; }
    }
    /* Collect physical A2DP and BOTH AVRCP close events before removing their
     * callbacks. A timeout retains all resources and can be retried later. */
    for (;;) {
        converge_links();
        if (!(s.connected || s.connecting || s.disconnecting || ct_link || tg_link ||
              rejected_link[0] || rejected_link[1] || rejected_link[2])) break;
        int64_t left = deadline - now_ms();
        if (left <= 0) { s.last_error = ESP_ERR_TIMEOUT; return ESP_ERR_TIMEOUT; }
        profile_event_t e;
        TickType_t ticks = pdMS_TO_TICKS(left > 20 ? 20 : left);
        if (xQueueReceive(events, &e, ticks ? ticks : 1) == pdTRUE) process(&e);
    }
    /* CT/TG deinit before A2DP per IDF API. A2DP deinit completion is the
     * media-task quiescence barrier, not the API's immediate return value. */
    for (int i = 0; i < 3; ++i) {
        if (!issued[i]) continue;
        if (!closing[i]) {
            int previous = completion_get(i);
            portENTER_CRITICAL(&mux);
            bool partial = !opened && !link_activity && !callback_claimed;
            portEXIT_CRITICAL(&mux);
            bool missing_init = i == 2 && previous != ESP_A2D_INIT_SUCCESS;
            if (missing_init && !(partial && init_fenced)) return ESP_ERR_INVALID_STATE;
            completion_set(i, -1);
            esp_err_t err = i == 0 ? esp_avrc_ct_deinit() : i == 1 ? esp_avrc_tg_deinit() : esp_a2d_source_deinit();
            if (err != ESP_OK) {
                completion_set(i, previous);
                /* CT/TG FIFO completions fence BTC init; INVALID_STATE proves silent startup failure. */
                if (missing_init && err == ESP_ERR_INVALID_STATE &&
                    esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED)
                    host_reset_required = true;
                s.last_error = err;
                return err;
            }
            closing[i] = true;
        }
        esp_err_t err = wait_life(i, false, deadline);
        if (err != ESP_OK) { s.last_error = err; return err; }
        if (i < 2) init_fenced = true;
        issued[i] = closing[i] = false;
    }
    release_pcm();
    return ESP_OK;
}
