#pragma once
/* Host mock of the ESP-IDF A2DP source API: field names, bit values and event
 * semantics mirror esp_a2dp_api.h; only the members used by the profile exist. */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_bt_main.h"

typedef uint8_t esp_bd_addr_t[6];
typedef uint16_t esp_a2d_conn_hdl_t;

#define ESP_A2D_SBC_CIE_SF_16K (0x8)
#define ESP_A2D_SBC_CIE_SF_32K (0x4)
#define ESP_A2D_SBC_CIE_SF_44K (0x2)
#define ESP_A2D_SBC_CIE_SF_48K (0x1)
#define ESP_A2D_SBC_CIE_CH_MODE_MONO (0x8)
#define ESP_A2D_SBC_CIE_CH_MODE_DUAL_CHANNEL (0x4)
#define ESP_A2D_SBC_CIE_CH_MODE_STEREO (0x2)
#define ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO (0x1)
#define ESP_A2D_SBC_CIE_BLOCK_LEN_4 (0x8)
#define ESP_A2D_SBC_CIE_BLOCK_LEN_8 (0x4)
#define ESP_A2D_SBC_CIE_BLOCK_LEN_12 (0x2)
#define ESP_A2D_SBC_CIE_BLOCK_LEN_16 (0x1)
#define ESP_A2D_SBC_CIE_NUM_SUBBANDS_4 (0x2)
#define ESP_A2D_SBC_CIE_NUM_SUBBANDS_8 (0x1)
#define ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR (0x2)
#define ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS (0x1)
#define ESP_A2D_MCT_SBC (0)

typedef struct {
    uint8_t ch_mode : 4;
    uint8_t samp_freq : 4;
    uint8_t alloc_mthd : 2;
    uint8_t num_subbands : 2;
    uint8_t block_len : 4;
    uint8_t min_bitpool;
    uint8_t max_bitpool;
} __attribute__((packed)) esp_a2d_cie_sbc_t;

typedef struct {
    uint8_t type;
    union {
        esp_a2d_cie_sbc_t sbc_info;
        uint8_t raw[8];
    } cie;
} esp_a2d_mcc_t;

typedef enum {
    ESP_A2D_CONNECTION_STATE_DISCONNECTED = 0,
    ESP_A2D_CONNECTION_STATE_CONNECTING,
    ESP_A2D_CONNECTION_STATE_CONNECTED,
    ESP_A2D_CONNECTION_STATE_DISCONNECTING,
} esp_a2d_connection_state_t;

typedef enum {
    ESP_A2D_AUDIO_STATE_STOPPED = 0,
    ESP_A2D_AUDIO_STATE_STARTED,
} esp_a2d_audio_state_t;

typedef enum {
    ESP_A2D_MEDIA_CTRL_NONE = 0,
    ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY,
    ESP_A2D_MEDIA_CTRL_START,
    ESP_A2D_MEDIA_CTRL_SUSPEND,
} esp_a2d_media_ctrl_t;

typedef enum {
    ESP_A2D_MEDIA_CTRL_ACK_SUCCESS = 0,
    ESP_A2D_MEDIA_CTRL_ACK_FAILURE,
} esp_a2d_media_ctrl_ack_t;

typedef enum {
    ESP_A2D_DEINIT_SUCCESS = 0,
    ESP_A2D_INIT_SUCCESS,
} esp_a2d_init_state_t;

typedef enum {
    ESP_A2D_PROF_STATE_EVT = 0,
    ESP_A2D_CONNECTION_STATE_EVT,
    ESP_A2D_AUDIO_STATE_EVT,
    ESP_A2D_AUDIO_CFG_EVT,
    ESP_A2D_MEDIA_CTRL_ACK_EVT,
    ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT,
    ESP_A2D_SRC_SET_PREF_MCC_EVT,
} esp_a2d_cb_event_t;

typedef union {
    struct {
        esp_a2d_connection_state_t state;
        esp_bd_addr_t remote_bda;
        esp_a2d_conn_hdl_t conn_hdl;
        uint16_t audio_mtu;
        uint8_t disc_rsn;
    } conn_stat;
    struct {
        esp_a2d_audio_state_t state;
        esp_bd_addr_t remote_bda;
        esp_a2d_conn_hdl_t conn_hdl;
    } audio_stat;
    struct {
        esp_bd_addr_t remote_bda;
        esp_a2d_conn_hdl_t conn_hdl;
        esp_a2d_mcc_t mcc;
    } audio_cfg;
    struct {
        esp_a2d_media_ctrl_t cmd;
        esp_a2d_media_ctrl_ack_t status;
    } media_ctrl_stat;
    struct {
        esp_a2d_init_state_t init_state;
    } a2d_prof_stat;
    struct {
        esp_a2d_conn_hdl_t conn_hdl;
        esp_a2d_mcc_t mcc;
    } a2d_report_snk_codec_caps_stat;
    struct {
        esp_bt_status_t set_status;
        esp_a2d_conn_hdl_t conn_hdl;
    } a2d_set_pref_mcc_stat;
} esp_a2d_cb_param_t;

typedef void (*esp_a2d_cb_t)(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param);
typedef int32_t (*esp_a2d_source_data_cb_t)(uint8_t *buf, int32_t len);

esp_err_t esp_a2d_register_callback(esp_a2d_cb_t cb);
esp_err_t esp_a2d_source_register_data_callback(esp_a2d_source_data_cb_t cb);
esp_err_t esp_a2d_source_init(void);
esp_err_t esp_a2d_source_deinit(void);
esp_err_t esp_a2d_source_connect(uint8_t *bda);
esp_err_t esp_a2d_source_disconnect(uint8_t *bda);
esp_err_t esp_a2d_media_ctrl(esp_a2d_media_ctrl_t cmd);
esp_err_t esp_a2d_source_set_pref_mcc(esp_a2d_conn_hdl_t hdl, esp_a2d_mcc_t *mcc);