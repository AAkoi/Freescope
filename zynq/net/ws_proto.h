#ifndef FREESCOPE_WS_PROTO_H
#define FREESCOPE_WS_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define FREESCOPE_HTTP_HEADER_MAX 2048u
#define FREESCOPE_WS_PAYLOAD_MAX 512u

typedef enum {
    WEB_ROUTE_NONE = 0,
    WEB_ROUTE_INDEX,
    WEB_ROUTE_HEALTH,
    WEB_ROUTE_API_STATUS,
    WEB_ROUTE_WS_UPGRADE,
    WEB_ROUTE_FS_LIST,
    WEB_ROUTE_FS_FILE_GET,
    WEB_ROUTE_FS_FILE_DELETE,
    WEB_ROUTE_FS_FILE_PATCH
} FreescopeWebRoute;

typedef struct {
    char data[FREESCOPE_HTTP_HEADER_MAX + 1u];
    size_t used;
    uint16_t status;
    FreescopeWebRoute route;
    char websocket_key[65];
    char query[1024];
    uint8_t complete;
} FreescopeHttpParser;

typedef struct {
    uint8_t bytes[FREESCOPE_WS_PAYLOAD_MAX];
    uint8_t message_opcode;
    uint8_t fin;
    size_t payload_len;
    uint8_t data[520];
    size_t used;
    uint16_t close_code;
    uint8_t failed;
} FreescopeWsDecoder;

typedef void (*FreescopeWsMessageCallback)(uint8_t opcode, const uint8_t *payload,
                                            size_t payload_len, void *ctx);

void freescope_http_parser_init(FreescopeHttpParser *parser);
/* Returns 1 when a complete request is parsed, 0 while incomplete, and -1 on parser error. */
int freescope_http_parser_feed(FreescopeHttpParser *parser, const uint8_t *data, size_t len);
/* Extract and percent-decode query parameter `key` from `query` (UTF-8 safe, rejects %00 / bad %XX).
 * Returns 1 if found & decoded cleanly, 0 if key absent, -1 on malformed encoding or overflow. */
int freescope_http_query_param(const char *query, const char *key, char *out, size_t out_cap);
size_t freescope_ws_accept_value(const char *key, char out[29]);
size_t freescope_ws_encode_header(uint8_t opcode, uint8_t fin, size_t payload_len,
                                  uint8_t *out, size_t out_cap);
void freescope_ws_decoder_init(FreescopeWsDecoder *decoder);
/* Returns 0 on success or a WebSocket close code on protocol error. */
uint16_t freescope_ws_decoder_feed(FreescopeWsDecoder *decoder, const uint8_t *data, size_t len,
                                   FreescopeWsMessageCallback callback, void *ctx);

#endif
