#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "core/audio/audio_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* All functions except register_sink are net_ctrl-only. No controller/host/GAP
 * ownership here. Call poll at least every 20ms while the host is enabled. */
typedef struct {
    bool ready;
    bool connecting;
    bool connected;
    bool configured;
    bool streaming;
    bool stream_requested;
    bool disconnecting;
    bool fault;                 /* recycle profiles before another transaction */
    bool absolute_volume;
    uint8_t peer_bda[6];
    uint32_t generation;
    uint32_t sample_rate;
    uint8_t channels;
    esp_err_t last_error;
} bt_audio_profile_status_t;

void bt_audio_profile_register_sink(void); /* safe before audio_service_init */
esp_err_t bt_audio_profile_open(uint32_t timeout_ms);
/* timeout=0 advances teardown without waiting; retry on revision changes.
 * Failure retains buffers. Only needs_host_reset permits the owner to stop the host. */
esp_err_t bt_audio_profile_close(uint32_t timeout_ms);
uint32_t bt_audio_profile_revision(void); /* callback completion/link revision */
bool bt_audio_profile_needs_host_reset(void); /* fenced, never-connected failed startup only */
esp_err_t bt_audio_profile_host_stopped(void); /* reclaim only after synchronous host deinit */
/* net_ctrl supplies ONLY the most recent still-bonded peer, or NULL to revoke. */
void bt_audio_profile_allow_incoming(const uint8_t *peer);
void bt_audio_profile_poll(void);
void bt_audio_profile_set_inquiry_busy(bool busy);
void bt_audio_profile_status(bt_audio_profile_status_t *out);
esp_err_t bt_audio_profile_connect(const uint8_t bda[6], uint32_t timeout_ms);
esp_err_t bt_audio_profile_disconnect(void);
/* Latch silence + notify disconnected before any asynchronous teardown. */
void bt_audio_profile_interrupt(void);

#ifdef __cplusplus
}
#endif
