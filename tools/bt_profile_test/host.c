/* Host fault-injection harness for main/core/net/bt_audio_profile.c.
 * Mocks the BT SDK/audio-service surface; deterministic single-thread time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_bt_main.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "core/net/bt_audio_profile.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)

/* ---------------- mock runtime ---------------- */
static int64_t mock_ms;
static unsigned critical_depth;
static size_t live_bytes;
void host_enter_critical(portMUX_TYPE *m) { (void)m; CHECK(critical_depth++ == 0); }
void host_exit_critical(portMUX_TYPE *m) { (void)m; CHECK(critical_depth-- == 1); }
int64_t esp_timer_get_time(void) { return mock_ms * 1000; }
static void advance(int64_t ms) { mock_ms += ms; }
void *heap_caps_malloc(size_t n, unsigned caps) {
    (void)caps; void *p = malloc(n); CHECK(p); live_bytes += n; return p;
}
void heap_caps_free(void *p) {
    if (!p) return;
    CHECK(live_bytes >= 32 * 1024); live_bytes -= 32 * 1024; free(p);
}

QueueHandle_t xQueueCreateStatic(unsigned length, unsigned item_size,
                                 uint8_t *storage, StaticQueue_t *tcb) {
    tcb->storage = storage; tcb->length = length; tcb->item_size = item_size;
    tcb->head = tcb->count = 0; return tcb;
}
int xQueueSend(QueueHandle_t q, const void *item, TickType_t ticks) {
    CHECK(ticks == 0);
    if (q->count == q->length) return pdFALSE;
    memcpy(q->storage + ((q->head + q->count) % q->length) * q->item_size, item, q->item_size);
    q->count++; return pdTRUE;
}
int xQueueReceive(QueueHandle_t q, void *out, TickType_t ticks) {
    if (q->count) {
        memcpy(out, q->storage + q->head * q->item_size, q->item_size);
        q->head = (q->head + 1) % q->length; q->count--; return pdTRUE;
    }
    mock_ms += ticks; /* bounded deadline waits terminate deterministically */
    return pdFALSE;
}
void xQueueReset(QueueHandle_t q) { q->head = q->count = 0; }

/* ---------------- mock SDK state ---------------- */
static esp_a2d_cb_t a2d_cb;
static esp_a2d_source_data_cb_t data_cb;
static esp_avrc_ct_cb_t ct_cb;
static esp_avrc_tg_cb_t tg_cb;
static esp_bluedroid_status_t bluedroid_status = ESP_BLUEDROID_STATUS_ENABLED;
static bool a2d_init_no_event, a2d_deinit_invalid;
static uint8_t last_connect_bda[6], last_disconnect_bda[6];
static unsigned connect_calls, disconnect_calls;
static esp_a2d_media_ctrl_t media_log[16];
static unsigned media_calls;
static unsigned rn_caps_calls, notify_calls, setvol_calls, last_setvol;
static esp_a2d_mcc_t last_pref;

esp_bluedroid_status_t esp_bluedroid_get_status(void) { return bluedroid_status; }
esp_err_t esp_a2d_register_callback(esp_a2d_cb_t cb) { a2d_cb = cb; return ESP_OK; }
esp_err_t esp_a2d_source_register_data_callback(esp_a2d_source_data_cb_t cb) { data_cb = cb; return ESP_OK; }
esp_err_t esp_avrc_ct_register_callback(esp_avrc_ct_cb_t cb) { ct_cb = cb; return ESP_OK; }
esp_err_t esp_avrc_tg_register_callback(esp_avrc_tg_cb_t cb) { tg_cb = cb; return ESP_OK; }

static void a2d_prof_event(esp_a2d_init_state_t state) {
    esp_a2d_cb_param_t p = {0}; p.a2d_prof_stat.init_state = state;
    a2d_cb(ESP_A2D_PROF_STATE_EVT, &p);
}
static void ct_prof_event(esp_avrc_init_state_t state) {
    esp_avrc_ct_cb_param_t p = {0}; p.avrc_ct_init_stat.state = state;
    ct_cb(ESP_AVRC_CT_PROF_STATE_EVT, &p);
}
static void tg_prof_event(esp_avrc_init_state_t state) {
    esp_avrc_tg_cb_param_t p = {0}; p.avrc_tg_init_stat.state = state;
    tg_cb(ESP_AVRC_TG_PROF_STATE_EVT, &p);
}
esp_err_t esp_avrc_ct_init(void) { ct_prof_event(ESP_AVRC_INIT_SUCCESS); return ESP_OK; }
esp_err_t esp_avrc_tg_init(void) { tg_prof_event(ESP_AVRC_INIT_SUCCESS); return ESP_OK; }
esp_err_t esp_avrc_ct_deinit(void) { ct_prof_event(ESP_AVRC_DEINIT_SUCCESS); return ESP_OK; }
esp_err_t esp_avrc_tg_deinit(void) { tg_prof_event(ESP_AVRC_DEINIT_SUCCESS); return ESP_OK; }
esp_err_t esp_a2d_source_init(void) {
    /* BTC OOM: request accepted, no completion event ever arrives. */
    if (!a2d_init_no_event) a2d_prof_event(ESP_A2D_INIT_SUCCESS);
    return ESP_OK;
}
esp_err_t esp_a2d_source_deinit(void) {
    if (a2d_deinit_invalid) return ESP_ERR_INVALID_STATE;
    a2d_prof_event(ESP_A2D_DEINIT_SUCCESS); return ESP_OK;
}
esp_err_t esp_a2d_source_connect(uint8_t *bda) {
    memcpy(last_connect_bda, bda, 6); connect_calls++; return ESP_OK;
}
esp_err_t esp_a2d_source_disconnect(uint8_t *bda) {
    memcpy(last_disconnect_bda, bda, 6); disconnect_calls++; return ESP_OK;
}
esp_err_t esp_a2d_media_ctrl(esp_a2d_media_ctrl_t cmd) {
    CHECK(media_calls < 16); media_log[media_calls++] = cmd; return ESP_OK;
}
esp_err_t esp_a2d_source_set_pref_mcc(esp_a2d_conn_hdl_t hdl, esp_a2d_mcc_t *mcc) {
    CHECK(hdl == 1); last_pref = *mcc; return ESP_OK;
}
esp_err_t esp_avrc_ct_send_get_rn_capabilities_cmd(uint8_t tl) { (void)tl; rn_caps_calls++; return ESP_OK; }
esp_err_t esp_avrc_ct_send_register_notification_cmd(uint8_t tl, uint8_t evt, uint32_t param) {
    (void)tl; (void)param; CHECK(evt == ESP_AVRC_RN_VOLUME_CHANGE); notify_calls++; return ESP_OK;
}
esp_err_t esp_avrc_ct_send_set_absolute_volume_cmd(uint8_t tl, uint8_t volume) {
    (void)tl; setvol_calls++; last_setvol = volume; return ESP_OK;
}
esp_err_t esp_avrc_tg_set_psth_cmd_filter(esp_avrc_psth_filter_t f, esp_avrc_psth_bit_mask_t *m) {
    (void)f; (void)m; return ESP_OK;
}
bool esp_avrc_rn_evt_bit_mask_operation(esp_avrc_bit_mask_op_t op,
                                        esp_avrc_rn_evt_cap_mask_t *mask, uint8_t evt) {
    uint16_t bit = (uint16_t)(1u << evt);
    if (op == ESP_AVRC_BIT_MASK_OP_SET) { mask->bits |= bit; return true; }
    return (mask->bits & bit) != 0;
}
bool esp_avrc_psth_bit_mask_operation(esp_avrc_bit_mask_op_t op,
                                      esp_avrc_psth_bit_mask_t *mask, uint8_t cmd) {
    uint16_t bit = (uint16_t)(1u << (cmd & 15));
    if (op == ESP_AVRC_BIT_MASK_OP_SET) { mask->bits[cmd >> 4] |= bit; return true; }
    return (mask->bits[cmd >> 4] & bit) != 0;
}

/* ---------------- mock audio service ---------------- */
static const audio_bt_sink_t *sink;
static audio_bt_status_t last_bt;
static unsigned interrupts, remote_vol_calls, remote_vol_value, bt_updates;
static audio_command_t commands[32];
static unsigned command_calls;
static uint8_t host_local_volume = 16;
void audio_service_register_bt(const audio_bt_sink_t *s) { sink = s; }
void audio_service_bt_update(const audio_bt_status_t *s) { last_bt = *s; bt_updates++; }
void audio_service_interrupt(void) { interrupts++; }
uint8_t audio_service_volume(void) { return host_local_volume; }
void audio_service_remote_volume(uint8_t v) { remote_vol_calls++; remote_vol_value = v; }
void audio_service_session_command(audio_command_t c) {
    CHECK(command_calls < 32); commands[command_calls++] = c;
}

/* ---------------- event helpers ---------------- */
static const uint8_t PEER_A[6] = {1, 2, 3, 4, 5, 6};
static const uint8_t PEER_B[6] = {7, 8, 9, 10, 11, 12};

static void ev_conn(esp_a2d_connection_state_t state, const uint8_t *bda, uint16_t hdl) {
    esp_a2d_cb_param_t p = {0};
    p.conn_stat.state = state; memcpy(p.conn_stat.remote_bda, bda, 6); p.conn_stat.conn_hdl = hdl;
    a2d_cb(ESP_A2D_CONNECTION_STATE_EVT, &p);
}
static void ev_ct_conn(const uint8_t *bda, bool up) {
    esp_avrc_ct_cb_param_t p = {0};
    p.conn_stat.connected = up; memcpy(p.conn_stat.remote_bda, bda, 6);
    ct_cb(ESP_AVRC_CT_CONNECTION_STATE_EVT, &p);
}
static void ev_tg_conn(const uint8_t *bda, bool up) {
    esp_avrc_tg_cb_param_t p = {0};
    p.conn_stat.connected = up; memcpy(p.conn_stat.remote_bda, bda, 6);
    tg_cb(ESP_AVRC_TG_CONNECTION_STATE_EVT, &p);
}
static void ev_key(uint8_t key, uint8_t state) {
    esp_avrc_tg_cb_param_t p = {0};
    p.psth_cmd.key_code = key; p.psth_cmd.key_state = state;
    tg_cb(ESP_AVRC_TG_PASSTHROUGH_CMD_EVT, &p);
}
static esp_a2d_mcc_t sbc(uint8_t rate, uint8_t ch) {
    esp_a2d_mcc_t m = {0};
    m.type = ESP_A2D_MCT_SBC;
    m.cie.sbc_info.samp_freq = rate; m.cie.sbc_info.ch_mode = ch;
    m.cie.sbc_info.block_len = ESP_A2D_SBC_CIE_BLOCK_LEN_16;
    m.cie.sbc_info.num_subbands = ESP_A2D_SBC_CIE_NUM_SUBBANDS_8;
    m.cie.sbc_info.alloc_mthd = ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS;
    m.cie.sbc_info.min_bitpool = 2; m.cie.sbc_info.max_bitpool = 53;
    return m;
}
static void ev_caps(esp_a2d_mcc_t m) {
    esp_a2d_cb_param_t p = {0};
    p.a2d_report_snk_codec_caps_stat.conn_hdl = 1; p.a2d_report_snk_codec_caps_stat.mcc = m;
    a2d_cb(ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT, &p);
}
static void ev_pref_ack(esp_bt_status_t status) {
    esp_a2d_cb_param_t p = {0};
    p.a2d_set_pref_mcc_stat.conn_hdl = 1; p.a2d_set_pref_mcc_stat.set_status = status;
    a2d_cb(ESP_A2D_SRC_SET_PREF_MCC_EVT, &p);
}
static void ev_cfg(const uint8_t *bda, esp_a2d_mcc_t m) {
    esp_a2d_cb_param_t p = {0};
    memcpy(p.audio_cfg.remote_bda, bda, 6); p.audio_cfg.conn_hdl = 1; p.audio_cfg.mcc = m;
    a2d_cb(ESP_A2D_AUDIO_CFG_EVT, &p);
}
static void ev_media_ack(esp_a2d_media_ctrl_t cmd, esp_a2d_media_ctrl_ack_t status) {
    esp_a2d_cb_param_t p = {0};
    p.media_ctrl_stat.cmd = cmd; p.media_ctrl_stat.status = status;
    a2d_cb(ESP_A2D_MEDIA_CTRL_ACK_EVT, &p);
}
static void ev_audio_state(const uint8_t *bda, bool started) {
    esp_a2d_cb_param_t p = {0};
    memcpy(p.audio_stat.remote_bda, bda, 6); p.audio_stat.conn_hdl = 1;
    p.audio_stat.state = started ? ESP_A2D_AUDIO_STATE_STARTED : ESP_A2D_AUDIO_STATE_STOPPED;
    a2d_cb(ESP_A2D_AUDIO_STATE_EVT, &p);
}
static void ev_ct_caps_rsp(bool volume_cap) {
    esp_avrc_ct_cb_param_t p = {0};
    if (volume_cap) p.get_rn_caps_rsp.evt_set.bits = (uint16_t)(1u << ESP_AVRC_RN_VOLUME_CHANGE);
    ct_cb(ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT, &p);
}
static void ev_ct_vol_rsp(void) {
    esp_avrc_ct_cb_param_t p = {0};
    ct_cb(ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT, &p);
}
static void ev_ct_vol_rsp_applied(uint8_t vol127) {
    esp_avrc_ct_cb_param_t p = {0};
    p.set_volume_rsp.volume = vol127;
    ct_cb(ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT, &p);
}
static void ev_ct_notify(uint8_t vol127) {
    esp_avrc_ct_cb_param_t p = {0};
    p.change_ntf.event_id = ESP_AVRC_RN_VOLUME_CHANGE;
    p.change_ntf.event_parameter.volume = vol127;
    ct_cb(ESP_AVRC_CT_CHANGE_NOTIFY_EVT, &p);
}
static void fill_queue(unsigned n) {
    for (unsigned i = 0; i < n; ++i) ev_key(ESP_AVRC_PT_CMD_PLAY, ESP_AVRC_PT_CMD_STATE_PRESSED);
}
static bt_audio_profile_status_t status(void) {
    bt_audio_profile_status_t s; bt_audio_profile_status(&s); return s;
}

/* ---------------- shared flows ---------------- */
static void open_ok(void) {
    bt_audio_profile_register_sink();
    CHECK(bt_audio_profile_open(1000) == ESP_OK); CHECK(sink);
}
static void connect_a(void) {
    CHECK(bt_audio_profile_connect(PEER_A, 10000) == ESP_OK);
    ev_conn(ESP_A2D_CONNECTION_STATE_CONNECTING, PEER_A, 1);
    ev_conn(ESP_A2D_CONNECTION_STATE_CONNECTED, PEER_A, 1);
    bt_audio_profile_poll();
    CHECK(status().connected);
}
static void configure(uint8_t rate, uint8_t ch) {
    ev_caps(sbc(ESP_A2D_SBC_CIE_SF_44K | ESP_A2D_SBC_CIE_SF_48K,
                ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO | ESP_A2D_SBC_CIE_CH_MODE_MONO));
    bt_audio_profile_poll(); /* sends set_pref_mcc */
    ev_pref_ack(ESP_BT_STATUS_SUCCESS);
    ev_cfg(PEER_A, sbc(rate, ch));
    bt_audio_profile_poll();
    CHECK(status().configured);
}
static void start_stream(void) {
    sink->request_stream(true);
    bt_audio_profile_poll();
    CHECK(media_calls >= 1 && media_log[media_calls - 1] == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
    ev_media_ack(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY, ESP_A2D_MEDIA_CTRL_ACK_SUCCESS);
    bt_audio_profile_poll();
    CHECK(media_log[media_calls - 1] == ESP_A2D_MEDIA_CTRL_START);
    ev_media_ack(ESP_A2D_MEDIA_CTRL_START, ESP_A2D_MEDIA_CTRL_ACK_SUCCESS);
    ev_audio_state(PEER_A, true);
    bt_audio_profile_poll();
    CHECK(status().streaming);
}
static void close_ok(void) {
    bt_audio_profile_status_t s = status();
    if (s.connected || s.connecting || s.disconnecting) {
        /* model the SDK's asynchronous link teardown completions */
        ev_conn(ESP_A2D_CONNECTION_STATE_DISCONNECTING, s.peer_bda, 1);
        ev_conn(ESP_A2D_CONNECTION_STATE_DISCONNECTED, s.peer_bda, 1);
        ev_ct_conn(s.peer_bda, false);
        ev_tg_conn(s.peer_bda, false);
        bt_audio_profile_poll();
    }
    CHECK(bt_audio_profile_close(2000) == ESP_OK);
    CHECK(live_bytes == 0 && critical_depth == 0);
}

/* ---------------- cases ---------------- */
static void test_open_close_reopen(void) {
    open_ok(); CHECK(status().ready);
    close_ok();
    open_ok(); close_ok();
}
static void test_queue_full_disconnect(void) {
    open_ok(); connect_a();
    configure(ESP_A2D_SBC_CIE_SF_44K, ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO);
    int16_t pcm[4] = {0}; size_t written = 99;
    audio_bt_progress_t prog; sink->progress(&prog);
    CHECK(sink->write(pcm, 2, prog.epoch, &written) == ESP_OK && written == 2);
    fill_queue(70); /* overflow: ordinary queue loses events */
    unsigned before = interrupts;
    CHECK(before > 0);
    CHECK(sink->write(pcm, 2, prog.epoch, &written) == ESP_ERR_INVALID_STATE && written == 0);
    /* terminal disconnect states bypass the full queue via the link mailboxes */
    ev_conn(ESP_A2D_CONNECTION_STATE_DISCONNECTED, PEER_A, 1);
    ev_ct_conn(PEER_A, false); ev_tg_conn(PEER_A, false);
    bt_audio_profile_poll();
    CHECK(status().fault && interrupts > before);
    close_ok();
}
static void test_late_disconnect_after_timeout(void) {
    open_ok(); connect_a();
    advance(11000); /* link deadline expires before caps/cfg arrive */
    bt_audio_profile_poll();
    CHECK(status().fault && status().last_error == ESP_ERR_TIMEOUT);
    ev_conn(ESP_A2D_CONNECTION_STATE_DISCONNECTED, PEER_A, 1); /* late */
    esp_err_t err = ESP_ERR_TIMEOUT;
    for (unsigned i = 0; i < 100 && err != ESP_OK; ++i) err = bt_audio_profile_close(0);
    CHECK(err == ESP_OK && live_bytes == 0);
}
static void test_init_oom_host_reset(void) {
    a2d_init_no_event = true; a2d_deinit_invalid = true;
    bt_audio_profile_register_sink();
    CHECK(bt_audio_profile_open(50) == ESP_ERR_TIMEOUT);
    CHECK(bt_audio_profile_close(50) == ESP_ERR_INVALID_STATE);
    CHECK(bt_audio_profile_needs_host_reset());
    CHECK(live_bytes > 0); /* buffers retained until the host barrier */
    bluedroid_status = ESP_BLUEDROID_STATUS_UNINITIALIZED; /* host_down() done */
    CHECK(bt_audio_profile_host_stopped() == ESP_OK);
    CHECK(live_bytes == 0 && !bt_audio_profile_needs_host_reset());
    a2d_init_no_event = false; a2d_deinit_invalid = false;
    open_ok(); close_ok();
}
static void test_incoming_claim_rejects_other(void) {
    open_ok();
    bt_audio_profile_allow_incoming(PEER_A);
    ev_ct_conn(PEER_A, true); /* AVRCP may precede A2DP */
    bt_audio_profile_poll();
    CHECK(status().connecting && !status().fault);
    ev_conn(ESP_A2D_CONNECTION_STATE_CONNECTED, PEER_B, 2);
    bt_audio_profile_poll();
    CHECK(status().fault);
    CHECK(disconnect_calls == 1 && !memcmp(last_disconnect_bda, PEER_B, 6));
    CHECK(bt_audio_profile_connect(PEER_A, 5000) == ESP_ERR_INVALID_STATE); /* epoch used */
    ev_conn(ESP_A2D_CONNECTION_STATE_DISCONNECTED, PEER_B, 2);
    close_ok();
}
static void test_pcm_epoch_mono(void) {
    open_ok(); connect_a();
    configure(ESP_A2D_SBC_CIE_SF_44K, ESP_A2D_SBC_CIE_CH_MODE_MONO);
    CHECK(status().channels == 1 && status().sample_rate == 44100);
    CHECK(last_pref.cie.sbc_info.samp_freq == ESP_A2D_SBC_CIE_SF_48K); /* preference, not truth */
    start_stream(); /* PCM is only readable while streaming */
    audio_bt_progress_t prog; sink->progress(&prog);
    int16_t pcm[300 * 2]; for (unsigned i = 0; i < 600; ++i) pcm[i] = (int16_t)i;
    size_t written = 0;
    CHECK(sink->write(pcm, 300, prog.epoch + 1, &written) == ESP_ERR_INVALID_STATE && written == 0);
    CHECK(sink->write(pcm, 300, prog.epoch, &written) == ESP_OK && written == 128);
    uint8_t dst[256];
    CHECK(data_cb(dst, (int32_t)sizeof(dst)) == (int32_t)sizeof(dst));
    sink->progress(&prog);
    CHECK(prog.consumed_frames == 128); /* mono storage still counts stereo input */
    CHECK(dst[0] == 0 && dst[1] == 0); /* (0+1)/2 == 0 */
    uint32_t flushed = sink->flush();
    CHECK(flushed != prog.epoch);
    CHECK(sink->write(pcm, 4, prog.epoch, &written) == ESP_ERR_INVALID_STATE && written == 0);
    CHECK(data_cb(dst, -1) == 0); /* SDK flush request */
    audio_bt_progress_t after; sink->progress(&after);
    CHECK(after.epoch != flushed && after.consumed_frames == 0);
    close_ok();
}
static void test_pcm_start_flush_preserves_prebuffer(void) {
    open_ok(); connect_a();
    configure(ESP_A2D_SBC_CIE_SF_48K, ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO);
    int16_t pcm[256 * 2];
    for (unsigned i = 0; i < 256 * 2; ++i) pcm[i] = (int16_t)(500 + i);
    audio_bt_progress_t before; sink->progress(&before);
    size_t written = 0;
    CHECK(sink->write(pcm, 128, before.epoch, &written) == ESP_OK && written == 128);
    CHECK(sink->write(pcm + 256, 128, before.epoch, &written) == ESP_OK && written == 128);
    CHECK(sink->buffered_frames() == 256);
    sink->request_stream(true);
    CHECK(data_cb(NULL, -1) == 0); /* IDF START flush */
    audio_bt_progress_t after; sink->progress(&after);
    CHECK(after.epoch == before.epoch && after.consumed_frames == 0);
    CHECK(sink->buffered_frames() == 256);
    start_stream();
    uint8_t dst[512];
    CHECK(data_cb(dst, sizeof(dst)) == (int32_t)sizeof(dst));
    CHECK(!memcmp(dst, pcm, sizeof(dst)));
    sink->progress(&after);
    CHECK(after.consumed_frames == 128 && sink->buffered_frames() == 128);
    close_ok();
}
static void test_pcm_short_read(void) {
    open_ok(); connect_a();
    configure(ESP_A2D_SBC_CIE_SF_48K, ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO);
    start_stream();
    int16_t pcm[192 * 2];
    for (unsigned i = 0; i < 192 * 2; ++i) pcm[i] = (int16_t)(100 + i);
    audio_bt_progress_t prog; sink->progress(&prog);
    size_t written = 0;
    CHECK(sink->write(pcm, 128, prog.epoch, &written) == ESP_OK && written == 128);
    uint8_t dst[512];
    CHECK(data_cb(dst, sizeof(dst)) == (int32_t)sizeof(dst));
    CHECK(!memcmp(dst, pcm, sizeof(dst)));
    sink->progress(&prog);
    CHECK(prog.consumed_frames == 128);
    memset(dst, 0xa5, sizeof(dst));
    CHECK(data_cb(dst, sizeof(dst)) == 0);
    sink->progress(&prog);
    CHECK(prog.consumed_frames == 128);
    CHECK(sink->write(pcm + 256, 64, prog.epoch, &written) == ESP_OK && written == 64);
    CHECK(data_cb(dst, sizeof(dst)) == 256);
    CHECK(!memcmp(dst, pcm + 256, 256));
    sink->progress(&prog);
    CHECK(prog.consumed_frames == 192);
    close_ok();
}
static void test_start_ack_timeout(void) {
    open_ok(); connect_a();
    configure(ESP_A2D_SBC_CIE_SF_48K, ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO);
    sink->request_stream(true);
    bt_audio_profile_poll();
    CHECK(media_calls == 1 && media_log[0] == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
    advance(1600); /* no ACK */
    bt_audio_profile_poll();
    CHECK(status().fault && status().last_error == ESP_ERR_TIMEOUT);
    CHECK(media_calls == 1); /* never blind-retry an identity-less command */
    close_ok();
}
static void test_manual_disconnect_silence(void) {
    open_ok(); connect_a();
    configure(ESP_A2D_SBC_CIE_SF_44K, ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO);
    start_stream();
    int16_t pcm[4] = {0}; size_t written = 0;
    audio_bt_progress_t prog; sink->progress(&prog);
    CHECK(sink->write(pcm, 2, prog.epoch, &written) == ESP_OK);
    unsigned before = interrupts;
    CHECK(bt_audio_profile_disconnect() == ESP_OK);
    CHECK(interrupts > before);
    CHECK(sink->write(pcm, 2, prog.epoch, &written) == ESP_ERR_INVALID_STATE && written == 0);
    ev_conn(ESP_A2D_CONNECTION_STATE_DISCONNECTING, PEER_A, 1);
    ev_conn(ESP_A2D_CONNECTION_STATE_DISCONNECTED, PEER_A, 1);
    bt_audio_profile_poll();
    CHECK(!status().connected && !status().streaming);
    close_ok();
}
static void test_tg_key_dedup(void) {
    open_ok(); connect_a();
    ev_tg_conn(PEER_A, true);
    bt_audio_profile_poll();
    ev_key(ESP_AVRC_PT_CMD_PLAY, ESP_AVRC_PT_CMD_STATE_PRESSED);
    ev_key(ESP_AVRC_PT_CMD_PLAY, ESP_AVRC_PT_CMD_STATE_PRESSED);
    bt_audio_profile_poll();
    CHECK(command_calls == 1 && commands[0] == AUDIO_COMMAND_PLAY);
    ev_key(ESP_AVRC_PT_CMD_PLAY, ESP_AVRC_PT_CMD_STATE_RELEASED);
    ev_key(ESP_AVRC_PT_CMD_PLAY, ESP_AVRC_PT_CMD_STATE_PRESSED);
    ev_key(ESP_AVRC_PT_CMD_PAUSE, ESP_AVRC_PT_CMD_STATE_PRESSED);
    bt_audio_profile_poll();
    CHECK(command_calls == 3 && commands[1] == AUDIO_COMMAND_PLAY && commands[2] == AUDIO_COMMAND_PAUSE);
    close_ok();
}
static void test_volume_remote_no_echo(void) {
    open_ok(); connect_a();
    ev_ct_conn(PEER_A, true);
    bt_audio_profile_poll();
    CHECK(rn_caps_calls == 1);
    ev_ct_caps_rsp(true);
    bt_audio_profile_poll();
    /* RN capability alone is not proof: notify registration is deferred until
     * SetAbsoluteVolume is acknowledged, so no notification may arrive yet. */
    CHECK(notify_calls == 0 && setvol_calls == 1);
    ev_ct_vol_rsp();
    bt_audio_profile_poll();
    CHECK(status().absolute_volume && notify_calls == 1);
    ev_ct_notify(64);
    bt_audio_profile_poll();
    CHECK(remote_vol_calls == 1 && remote_vol_value == 15);
    CHECK(setvol_calls == 1); /* remote intent must not echo back */
    CHECK(notify_calls == 2); /* re-registered */
    close_ok();
}

/* 首次连接：连接时取控制面板音量；协商完成前不得推流；协商完成后按该值
 * 下发；流真正启动后再确认一次，避免耳机在流启动前忽略绝对音量。 */
static void test_volume_first_connect(void) {
    host_local_volume = 9; /* panel level: 9/30 -> 38/127 */
    open_ok(); connect_a();
    configure(ESP_A2D_SBC_CIE_SF_48K, ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO);
    ev_ct_conn(PEER_A, true);
    bt_audio_profile_poll();
    CHECK(rn_caps_calls == 1);
    ev_ct_caps_rsp(true);
    bt_audio_profile_poll();
    CHECK(setvol_calls == 1 && last_setvol == 38);
    /* Absolute volume is not confirmed yet: the first stream must wait. */
    sink->request_stream(true);
    bt_audio_profile_poll();
    CHECK(media_calls == 0);
    ev_ct_vol_rsp();
    bt_audio_profile_poll();
    CHECK(status().absolute_volume);
    unsigned before = setvol_calls;
    start_stream();
    CHECK(setvol_calls == before + 1 && last_setvol == 38);
    /* A sink reporting its own maximum at stream start must not override us. */
    ev_ct_notify(127);
    bt_audio_profile_poll();
    CHECK(remote_vol_calls == 0);
    close_ok();
}

/* 耳机应答了 SetAbsoluteVolume，但实际仍保持自身满音量（返回 127）：不得
 * 认为绝对音量生效，必须让 audio_service 的软件音量继续作为权威。 */
static void test_volume_peer_ignores_absolute(void) {
    host_local_volume = 9;
    open_ok(); connect_a();
    configure(ESP_A2D_SBC_CIE_SF_48K, ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO);
    ev_ct_conn(PEER_A, true);
    bt_audio_profile_poll();
    ev_ct_caps_rsp(true);
    bt_audio_profile_poll();
    CHECK(setvol_calls == 1 && last_setvol == 38);
    ev_ct_vol_rsp_applied(127); /* acknowledged, but the panel level was ignored */
    bt_audio_profile_poll();
    CHECK(!status().absolute_volume);
    CHECK(notify_calls == 0); /* no notification registration for a lying peer */
    close_ok();
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
#define DISPATCH(name) if (!strcmp(argv[1], #name)) { test_##name(); CHECK(critical_depth == 0); return 0; }
    DISPATCH(open_close_reopen)
    DISPATCH(queue_full_disconnect)
    DISPATCH(late_disconnect_after_timeout)
    DISPATCH(init_oom_host_reset)
    DISPATCH(incoming_claim_rejects_other)
    DISPATCH(pcm_epoch_mono)
    DISPATCH(pcm_start_flush_preserves_prebuffer)
    DISPATCH(pcm_short_read)
    DISPATCH(start_ack_timeout)
    DISPATCH(manual_disconnect_silence)
    DISPATCH(tg_key_dedup)
    DISPATCH(volume_remote_no_echo)
    DISPATCH(volume_first_connect)
    DISPATCH(volume_peer_ignores_absolute)
#undef DISPATCH
    return 2;
}