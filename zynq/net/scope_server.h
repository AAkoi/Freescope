#ifndef FREESCOPE_SCOPE_SERVER_H
#define FREESCOPE_SCOPE_SERVER_H

#include "fs_backend_c.h"
#include "lwip/ip_addr.h"
#include "scope_proto.h"

#include <stdint.h>
#include <stddef.h>

#define FREESCOPE_CTRL_PORT 5025u
#define FREESCOPE_DATA_TCP_PORT 5026u
#define FREESCOPE_DATA_UDP_PORT 5027u

int freescope_scope_server_init(void);
uint32_t freescope_scope_server_poll(void);
void freescope_scope_server_teardown(void);
int freescope_scope_server_teardown_ready(void);
int freescope_scope_server_teardown_acked(void);
void freescope_scope_server_set_work_stats(uint64_t net_work_us, uint64_t loop_total_us);
void freescope_scope_server_set_fs_backend(const FreescopeFsBackend *backend);
void freescope_scope_server_get_telemetry(FreescopeServerTelemetry *out);
FreescopeScopeConfig *freescope_scope_server_config(void);
size_t freescope_scope_server_handle_command(const char *line, char *out, size_t out_cap);

#endif
