#ifndef FREESCOPE_LINK_ZYNQ_CLIENT_H
#define FREESCOPE_LINK_ZYNQ_CLIENT_H

#include "link_proto.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t term_50ohm;
    uint8_t atten_10x;
    uint8_t coupling;
} FsZynqFrontendConfig;

typedef struct {
    FsZynqFrontendConfig desired;
    FsZynqFrontendConfig in_flight;
    FsZynqFrontendConfig applied;
    uint8_t has_in_flight;
    uint8_t status; /* 0 = ACCEPTED, 1 = APPLIED, 2 = FAILED */
} FsZynqFrontendState;

typedef struct {
    FsLinkTransport transport;
    uint32_t peer_session_id;
    uint8_t  needs_resync;
    uint16_t next_seq;
    uint8_t  max_retries;
    uint32_t base_backoff_ms;
    uint32_t max_backoff_ms;
    uint32_t resync_count;
    uint32_t send_errors;
    uint32_t crc_errors;
    uint32_t timeouts;
    uint32_t total_backoff_ms;
    FsZynqFrontendState fe[4];
} FsLinkZynqClient;

void fslink_client_init(FsLinkZynqClient* cli, const FsLinkTransport* transport);
int  fslink_client_ping(FsLinkZynqClient* cli);
int  fslink_client_set_frontend(FsLinkZynqClient* cli, uint8_t ch,
                                uint8_t term_50ohm, uint8_t atten_10x, uint8_t coupling,
                                uint8_t* out_ack_status);
int  fslink_client_resync_all(FsLinkZynqClient* cli);

/* Poll transport IRQ & drain one queued STM32 Event frame via transport.recv_frame().
 * Returns 1 if an event was received & handled, 0 if none pending, <0 on error. */
int  fslink_client_poll_event(FsLinkZynqClient* cli, char* out_cmd, size_t out_cap);

/* Process one STM32 Event frame: updates applied/failed frontend status on FRONTEND_STATUS events,
 * or converts KEY/KNOB/TOUCH events into an ASCII UI/SCPI command string. */
int  fslink_client_handle_event(FsLinkZynqClient* cli,
                                const uint8_t* frame, size_t len,
                                char* out_cmd, size_t out_cap);

/* Stateless converter from STM32 Event frame (KEY / KNOB / TOUCH) to ASCII UI/SCPI command. */
int  fslink_event_to_ui_cmd(const uint8_t* frame, size_t len, char* out_cmd, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* FREESCOPE_LINK_ZYNQ_CLIENT_H */
