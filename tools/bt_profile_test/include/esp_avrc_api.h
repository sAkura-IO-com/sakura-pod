#pragma once
/* Host mock of the ESP-IDF AVRCP CT/TG API, mirroring esp_avrc_api.h semantics. */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_a2dp_api.h"

typedef enum {
    ESP_AVRC_INIT_SUCCESS = 0,
    ESP_AVRC_INIT_ALREADY,
    ESP_AVRC_INIT_FAIL,
    ESP_AVRC_DEINIT_SUCCESS,
    ESP_AVRC_DEINIT_ALREADY,
    ESP_AVRC_DEINIT_FAIL,
} esp_avrc_init_state_t;

typedef enum {
    ESP_AVRC_PT_CMD_PLAY = 0x44,
    ESP_AVRC_PT_CMD_STOP = 0x45,
    ESP_AVRC_PT_CMD_PAUSE = 0x46,
    ESP_AVRC_PT_CMD_FORWARD = 0x4B,
    ESP_AVRC_PT_CMD_BACKWARD = 0x4C,
} esp_avrc_pt_cmd_t;

typedef enum {
    ESP_AVRC_PT_CMD_STATE_PRESSED = 0,
    ESP_AVRC_PT_CMD_STATE_RELEASED = 1,
} esp_avrc_pt_cmd_state_t;

typedef enum {
    ESP_AVRC_BIT_MASK_OP_TEST = 0,
    ESP_AVRC_BIT_MASK_OP_SET = 1,
} esp_avrc_bit_mask_op_t;

typedef enum {
    ESP_AVRC_RN_VOLUME_CHANGE = 0x0d,
} esp_avrc_rn_event_id_t;

typedef struct { uint16_t bits; } esp_avrc_rn_evt_cap_mask_t;
typedef struct { uint16_t bits[8]; } esp_avrc_psth_bit_mask_t;

typedef enum {
    ESP_AVRC_PSTH_FILTER_ALLOWED_CMD = 0,
    ESP_AVRC_PSTH_FILTER_SUPPORTED_CMD = 1,
} esp_avrc_psth_filter_t;

typedef enum {
    ESP_AVRC_CT_PROF_STATE_EVT = 0,
    ESP_AVRC_CT_CONNECTION_STATE_EVT,
    ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT,
    ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT,
    ESP_AVRC_CT_CHANGE_NOTIFY_EVT,
} esp_avrc_ct_cb_event_t;

typedef enum {
    ESP_AVRC_TG_PROF_STATE_EVT = 0,
    ESP_AVRC_TG_CONNECTION_STATE_EVT,
    ESP_AVRC_TG_PASSTHROUGH_CMD_EVT,
} esp_avrc_tg_cb_event_t;

typedef union {
    struct {
        bool connected;
        esp_bd_addr_t remote_bda;
    } conn_stat;
    struct {
        esp_avrc_init_state_t state;
    } avrc_ct_init_stat;
    struct {
        esp_avrc_rn_evt_cap_mask_t evt_set;
    } get_rn_caps_rsp;
    struct {
        uint8_t volume; /* level actually applied by the target, 0..0x7f */
    } set_volume_rsp;
    struct {
        uint8_t event_id;
        union { uint8_t volume; } event_parameter;
    } change_ntf;
} esp_avrc_ct_cb_param_t;

typedef union {
    struct {
        bool connected;
        esp_bd_addr_t remote_bda;
    } conn_stat;
    struct {
        esp_avrc_init_state_t state;
    } avrc_tg_init_stat;
    struct {
        uint8_t key_code;
        uint8_t key_state;
    } psth_cmd;
} esp_avrc_tg_cb_param_t;

typedef void (*esp_avrc_ct_cb_t)(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param);
typedef void (*esp_avrc_tg_cb_t)(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param);

esp_err_t esp_avrc_ct_register_callback(esp_avrc_ct_cb_t cb);
esp_err_t esp_avrc_tg_register_callback(esp_avrc_tg_cb_t cb);
esp_err_t esp_avrc_ct_init(void);
esp_err_t esp_avrc_ct_deinit(void);
esp_err_t esp_avrc_tg_init(void);
esp_err_t esp_avrc_tg_deinit(void);
esp_err_t esp_avrc_ct_send_get_rn_capabilities_cmd(uint8_t tl);
esp_err_t esp_avrc_ct_send_register_notification_cmd(uint8_t tl, uint8_t event_id, uint32_t param);
esp_err_t esp_avrc_ct_send_set_absolute_volume_cmd(uint8_t tl, uint8_t volume);
esp_err_t esp_avrc_tg_set_psth_cmd_filter(esp_avrc_psth_filter_t filter, esp_avrc_psth_bit_mask_t *mask);
bool esp_avrc_rn_evt_bit_mask_operation(esp_avrc_bit_mask_op_t op,
                                        esp_avrc_rn_evt_cap_mask_t *mask, uint8_t event_id);
bool esp_avrc_psth_bit_mask_operation(esp_avrc_bit_mask_op_t op,
                                      esp_avrc_psth_bit_mask_t *mask, uint8_t cmd);