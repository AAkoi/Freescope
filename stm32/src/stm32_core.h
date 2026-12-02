#ifndef FREESCOPE_STM32_CORE_H
#define FREESCOPE_STM32_CORE_H

#include "link_proto.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STM32_CHANNEL_COUNT 4u
#define STM32_BUTTON_COUNT  16u
#define STM32_KNOB_COUNT    4u
#define STM32_EVENT_QUEUE   32u

typedef enum {
    STM32_FE_ACCEPTED = 0u, /* Accepted & in-flight to hardware */
    STM32_FE_APPLIED  = 1u, /* Verified applied to hardware */
    STM32_FE_FAILED   = 2u  /* Rejected, HAL failed, or timed out */
} Stm32FrontendAckState;

typedef struct {
    uint8_t term_50ohm; /* 0 = 1 MOhm, 1 = 50 Ohm */
    uint8_t atten_10x;  /* 0 = 1x, 1 = 10x */
    uint8_t coupling;   /* 0 = DC, 1 = AC, 2 = GND */
} Stm32FrontendConfig;

/* Full 3-state frontend channel record: desired / in_flight / applied + token + timeout tracking */
typedef struct {
    Stm32FrontendConfig desired;
    Stm32FrontendConfig in_flight;
    Stm32FrontendConfig applied;
    uint8_t  has_in_flight;
    uint8_t  status; /* Stm32FrontendAckState */
    uint32_t in_flight_token;
    uint32_t in_flight_started_ms;
    uint32_t in_flight_timeout_ms;
} Stm32FrontendChannel;

/* Platform hardware abstraction (placeholders for ADC/LT9211C/DAC awaiting datasheets).
 * apply_frontend return contract:
 *   0  -> synchronously applied (transitions directly to STM32_FE_APPLIED)
 *  >0  -> accepted asynchronously (stays in_flight / STM32_FE_ACCEPTED until
 *         stm32_core_complete_frontend() or timeout in stm32_core_tick())
 *  <0  -> immediate failure (STM32_FE_FAILED, applied config preserved) */
typedef struct {
    void* ctx;
    int (*apply_frontend)(void* ctx, uint8_t ch, uint8_t term_50ohm, uint8_t atten_10x, uint8_t coupling);
    int (*configure_adc_placeholder)(void* ctx, uint8_t mode_quad_dual_single);
    int (*configure_bridge_placeholder)(void* ctx);
    int (*set_dac_offset_placeholder)(void* ctx, uint8_t ch, int32_t offset_uv);
} Stm32BoardHal;

typedef struct {
    uint8_t  stable_state;
    uint8_t  candidate_state;
    uint16_t stable_ms;
    uint16_t hold_ms;
    uint8_t  long_reported;
} Stm32ButtonState;

typedef struct {
    uint8_t  prev_ab;
    int8_t   quarter_accum;
    uint32_t last_detent_ms;
} Stm32KnobState;

typedef struct {
    uint16_t cmd;
    uint8_t  payload[8];
    uint8_t  len;
} Stm32QueuedEvent;

typedef struct {
    uint32_t session_id;
    uint16_t event_seq;
    uint16_t debounce_ms;
    uint16_t long_press_ms;
    uint32_t now_ms;
    uint32_t fe_timeout_ms;
    uint32_t next_fe_token;
    Stm32BoardHal hal;
    Stm32FrontendChannel fe[STM32_CHANNEL_COUNT];
    Stm32ButtonState buttons[STM32_BUTTON_COUNT];
    Stm32KnobState knobs[STM32_KNOB_COUNT];
    Stm32QueuedEvent ev_q[STM32_EVENT_QUEUE];
    uint8_t ev_head;
    uint8_t ev_tail;
    uint8_t ev_count;
    /* Idempotent replay cache keyed on full request identity:
     * (req_session_id, seq, channel, cmd, payload_len, payload_crc32) */
    uint8_t  has_last_ctrl;
    uint8_t  last_ctrl_channel;
    uint16_t last_ctrl_seq;
    uint16_t last_ctrl_cmd;
    uint32_t last_ctrl_req_session_id;
    uint32_t last_ctrl_req_len;
    uint32_t last_ctrl_req_crc;
    uint8_t  last_ctrl_resp[64];
    size_t   last_ctrl_resp_len;
} Stm32Core;

void stm32_core_init(Stm32Core* core, uint32_t session_id, const Stm32BoardHal* hal);
void stm32_core_tick(Stm32Core* core, uint32_t now_ms);
int  stm32_core_complete_frontend(Stm32Core* core, uint8_t ch, uint32_t token, int applied_ok, uint32_t now_ms);
void stm32_core_poll_button(Stm32Core* core, uint8_t key_id, uint8_t raw_pressed, uint16_t dt_ms);
void stm32_core_poll_knob(Stm32Core* core, uint8_t knob_id, uint8_t ab_bits, uint32_t now_ms);
void stm32_core_push_touch(Stm32Core* core, uint8_t state, uint16_t x, uint16_t y);
int  stm32_core_pop_event_frame(Stm32Core* core, uint8_t* out_buf, size_t out_cap, size_t* out_len);

/* Process one incoming Zynq->STM32 frame (Control/Sync) and produce encoded response frame. */
int  stm32_core_handle_frame(Stm32Core* core,
                             const uint8_t* rx_frame, size_t rx_len,
                             uint8_t* tx_frame, size_t tx_cap, size_t* out_tx_len);

#ifdef __cplusplus
}
#endif

#endif /* FREESCOPE_STM32_CORE_H */
