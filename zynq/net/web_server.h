#ifndef FREESCOPE_WEB_SERVER_H
#define FREESCOPE_WEB_SERVER_H

#include "fs_backend_c.h"

#include <stdint.h>

#define FREESCOPE_WEB_PORT 80u
#define MAX_WEB_CLIENTS 4u

int freescope_web_server_init(void);
uint32_t freescope_web_server_poll(void);
void freescope_web_server_teardown(void);
void freescope_web_server_set_fs_backend(const FreescopeFsBackend *backend);
void freescope_web_server_get_stats(uint32_t *http_requests, uint32_t *ws_clients,
                                    uint32_t *frames_sent, uint32_t *frames_dropped);

#endif
