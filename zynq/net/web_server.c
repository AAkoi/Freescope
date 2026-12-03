#include "web_server.h"

#include "fs_scpi.h"
#include "scope_server.h"
#include "scope_proto.h"
#include "ws_proto.h"
#include "web_assets.h"
#include "timer.h"
#if defined(FREESCOPE_AMP_BUILD)
#include "amp_ipc.h"
#endif
#include "lwip/tcp.h"
#include "lwip/pbuf.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define WEB_HTTP_TIMEOUT_US 10000000ULL
#define WEB_WS_IDLE_TIMEOUT_US 30000000ULL
#define WEB_FRAME_MAX (4u + FREESCOPE_WAVE_V2_HDR_BYTES + 4u * 2048u)
#define WEB_CONTROL_QUEUE_SLOTS 8u
#define WEB_CONTROL_SLOT_BYTES 800u

typedef struct WebClient WebClient;
struct WebClient {
    struct tcp_pcb *pcb;
    uint8_t active;
    uint8_t websocket;
    uint8_t tx_busy;
    uint8_t tx_is_control;
    uint8_t close_after_tx;
    uint8_t pending_state;
    uint8_t streaming;
    uint8_t crc_enabled;
    uint32_t ws_fps;
    uint32_t eff_fps;
    uint32_t ws_depth;
    uint8_t sample_fmt; /* 1 = int16 LE (default), 0 = compact int8 */
    uint8_t consec_ok;
    uint8_t consec_drop;
    uint8_t http_done;
    uint64_t started;
    uint64_t activity;
    uint64_t ws_frame_start;
    uint64_t next_frame;
    uint64_t http_queued;
    uint64_t http_acked;
    size_t tx_len;
    size_t tx_acked;
    size_t tx_ignore_acked;
    size_t asset_sent;
    uint8_t fs_streaming;
    uint64_t fs_offset;
    uint64_t fs_size;
    char fs_path[256];
    uint8_t fs_chunk[1400];
    uint16_t fs_chunk_len;
    uint16_t fs_chunk_pos;
    uint32_t sequence;
    uint32_t dropped;
    FreescopeHttpParser http;
    FreescopeWsDecoder ws;
    uint8_t control[WEB_CONTROL_QUEUE_SLOTS][WEB_CONTROL_SLOT_BYTES];
    size_t control_len[WEB_CONTROL_QUEUE_SLOTS];
    uint8_t control_head;
    uint8_t control_tail;
    uint8_t control_count;
#if defined(FREESCOPE_AMP_BUILD)
    uint32_t last_ui_gen;
    uint32_t last_spec_gen;
    uint8_t zoom_stream_enabled;
    uint8_t send_zoom_next;
    uint8_t spec_stream_enabled;
    uint8_t ui_tx[FREESCOPE_AMP_UI_JSON_BYTES + 16u] __attribute__((aligned(64)));
#endif
    uint8_t frame[WEB_FRAME_MAX] __attribute__((aligned(64)));
};

static WebClient g_clients[MAX_WEB_CLIENTS];
static struct tcp_pcb *g_listener;
static uint32_t g_http_requests;
static uint32_t g_ws_frames_sent;
static uint32_t g_ws_frames_dropped;
static FreescopeFsBackend g_fs_backend;

void freescope_web_server_set_fs_backend(const FreescopeFsBackend *backend)
{
    if (backend != NULL) g_fs_backend = *backend;
    else memset(&g_fs_backend, 0, sizeof(g_fs_backend));
}
#if defined(FREESCOPE_AMP_BUILD)
static volatile FreescopeAmpIpc *g_amp_ipc =
    (volatile FreescopeAmpIpc *)(uintptr_t)0x0F000000u;
#endif

static uint64_t now_cycles(void) { return freescope_timer_cycles(); }
static uint64_t elapsed_us(uint64_t from) { return freescope_cycles_to_us(now_cycles() - from, freescope_timer_hz()); }
static size_t append_text(char *out, size_t cap, size_t pos, const char *text)
{
    while (*text != '\0' && pos + 1u < cap) out[pos++] = *text++;
    if (cap != 0u) out[pos] = '\0';
    return pos;
}
static size_t append_uint(char *out, size_t cap, size_t pos, uint32_t value)
{
    char digits[10]; size_t count = 0u;
    do { digits[count++] = (char)('0' + value % 10u); value /= 10u; } while (value != 0u);
    while (count > 0u && pos + 1u < cap) out[pos++] = digits[--count];
    if (cap != 0u) out[pos] = '\0';
    return pos;
}
static int text_equal(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0' && *a == *b) { ++a; ++b; }
    return *a == '\0' && *b == '\0';
}
static int text_starts(const char *text, const char *prefix)
{
    while (*prefix != '\0' && *text == *prefix) { ++text; ++prefix; }
    return *prefix == '\0';
}
static uint32_t parse_decimal(const char *text)
{
    uint32_t value = 0u;
    if (*text == '\0') return 0u;
    while (*text >= '0' && *text <= '9') {
        uint32_t digit = (uint32_t)(*text - '0');
        if (value > (UINT32_MAX - digit) / 10u) return 0u;
        value = value * 10u + digit;
        ++text;
    }
    return *text == '\0' ? value : 0u;
}

static void client_detach(WebClient *client)
{
    if (client->pcb != NULL) {
        tcp_arg(client->pcb, NULL); tcp_recv(client->pcb, NULL); tcp_sent(client->pcb, NULL);
        tcp_err(client->pcb, NULL); tcp_poll(client->pcb, NULL, 0u);
    }
    client->pcb = NULL; client->active = 0u; client->tx_busy = 0u;
}

static void client_abort(WebClient *client)
{
    struct tcp_pcb *pcb = client->pcb;
    client_detach(client);
    if (pcb != NULL) tcp_abort(pcb);
}

static void client_error(void *arg, err_t err)
{
    (void)err;
    WebClient *client = (WebClient *)arg;
    if (client != NULL) { client->pcb = NULL; client->active = 0u; client->tx_busy = 0u; }
}

static err_t queue_copy(WebClient *client, const void *data, size_t len)
{
    if (client == NULL || client->pcb == NULL || len > tcp_sndbuf(client->pcb)) return ERR_MEM;
    err_t err = tcp_write(client->pcb, data, (u16_t)len, TCP_WRITE_FLAG_COPY);
    if (err == ERR_OK) tcp_output(client->pcb);
    return err;
}

static err_t close_after_send(WebClient *client)
{
    if (client->pcb == NULL) return ERR_OK;
    struct tcp_pcb *pcb = client->pcb;
    uint8_t must_abort = client->tx_busy;
    client_detach(client);
    if (must_abort != 0u) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    if (tcp_close(pcb) != ERR_OK) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    return ERR_OK;
}

static err_t http_send_error(WebClient *client, uint16_t status)
{
    const char *response = status == 404u ? "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" :
        status == 403u ? "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" :
        status == 405u ? "HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" :
        status == 409u ? "HTTP/1.1 409 Conflict\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" :
        status == 414u ? "HTTP/1.1 414 URI Too Long\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" :
        status == 431u ? "HTTP/1.1 431 Request Header Fields Too Large\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" :
        status == 500u ? "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" :
        status == 503u ? "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n" :
        "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    size_t len = 0u; while (response[len] != '\0') ++len;
    if (queue_copy(client, response, len) == ERR_OK) return close_after_send(client);
    client_abort(client);
    return ERR_ABRT;
}

static uint16_t map_fs_http_status(int rc)
{
    switch (rc) {
        case FREESCOPE_FS_ERR_INVALID_PATH: return 400u;
        case FREESCOPE_FS_ERR_NOT_FOUND: return 404u;
        case FREESCOPE_FS_ERR_READ_ONLY: return 403u;
        case FREESCOPE_FS_ERR_EXISTS: return 409u;
        case FREESCOPE_FS_ERR_OFFLINE: return 503u;
        default: return 500u;
    }
}

static const char *fs_content_type(const char *path)
{
    size_t n = strlen(path);
    if (n >= 4u && strcmp(path + n - 4u, ".png") == 0) return "image/png";
    if (n >= 4u && strcmp(path + n - 4u, ".pdf") == 0) return "application/pdf";
    if (n >= 4u && strcmp(path + n - 4u, ".csv") == 0) return "text/csv; charset=utf-8";
    return "application/octet-stream";
}

static err_t http_route(WebClient *client)
{
    ++g_http_requests;
    if (client->http.status != 200u) return http_send_error(client, client->http.status);
    char header[256];
    if (client->http.route == WEB_ROUTE_WS_UPGRADE) {
        char accept[29];
        if (freescope_ws_accept_value(client->http.websocket_key, accept) == 0u) return http_send_error(client, 400u);
        size_t n = append_text(header, sizeof(header), 0u, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ");
        n = append_text(header, sizeof(header), n, accept); n = append_text(header, sizeof(header), n, "\r\n\r\n");
        if (queue_copy(client, header, n) != ERR_OK) { client_abort(client); return ERR_ABRT; }
        client->tx_ignore_acked = n;
        client->websocket = 1u; client->streaming = 1u; client->crc_enabled = 1u;
        client->ws_fps = 60u; client->eff_fps = 60u; client->ws_depth = 1024u;
        client->sample_fmt = 1u; client->consec_ok = 0u; client->consec_drop = 0u;
        freescope_ws_decoder_init(&client->ws); client->pending_state = 1u;
#if defined(FREESCOPE_AMP_BUILD)
        client->last_ui_gen = 0u;
#endif
        client->activity = now_cycles(); return ERR_OK;
    }
    if (client->http.route == WEB_ROUTE_HEALTH) {
        static const char body[] = "ok\n";
        size_t n = append_text(header, sizeof(header), 0u, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 3\r\nConnection: close\r\n\r\n");
        if (queue_copy(client, header, n) == ERR_OK && queue_copy(client, body, sizeof(body) - 1u) == ERR_OK) return close_after_send(client);
        client_abort(client);
        return ERR_ABRT;
    }
    if (client->http.route == WEB_ROUTE_API_STATUS) {
        FreescopeServerTelemetry tel; freescope_scope_server_get_telemetry(&tel);
        char body[384];
        size_t blen = append_text(body, sizeof(body), 0u, "{\"link_mbps\":");
        blen = append_uint(body, sizeof(body), blen, tel.link_speed_mbps); blen = append_text(body, sizeof(body), blen, ",\"mem_max\":");
        blen = append_uint(body, sizeof(body), blen, tel.lwip_mem_max); blen = append_text(body, sizeof(body), blen, ",\"hw_errors\":");
        blen = append_uint(body, sizeof(body), blen, tel.hw_fcs_errors + tel.hw_align_errors + tel.hw_rx_res_errors + tel.hw_rx_overruns + tel.hw_tx_underruns);
#if defined(FREESCOPE_AMP_BUILD)
        blen = append_text(body, sizeof(body), blen, ",\"cpu0_ui_fps\":");
        blen = append_uint(body, sizeof(body), blen, g_amp_ipc->ui_fps_milli / 1000u);
        blen = append_text(body, sizeof(body), blen, ",\"cpu0_mean_us\":");
        blen = append_uint(body, sizeof(body), blen, g_amp_ipc->ui_mean_frame_us);
        blen = append_text(body, sizeof(body), blen, ",\"cpu0_p95_us\":");
        blen = append_uint(body, sizeof(body), blen, g_amp_ipc->ui_p95_frame_us);
        blen = append_text(body, sizeof(body), blen, ",\"model_revision\":");
        blen = append_uint(body, sizeof(body), blen, g_amp_ipc->model_revision);
        blen = append_text(body, sizeof(body), blen, ",\"steady_heap_allocs\":");
        blen = append_uint(body, sizeof(body), blen, g_amp_ipc->steady_heap_allocs);
#endif
        blen = append_text(body, sizeof(body), blen, ",\"web_http_requests\":"); blen = append_uint(body, sizeof(body), blen, g_http_requests);
        blen = append_text(body, sizeof(body), blen, ",\"ws_clients\":"); blen = append_uint(body, sizeof(body), blen, tel.ws_clients);
        blen = append_text(body, sizeof(body), blen, ",\"ws_frames_sent\":"); blen = append_uint(body, sizeof(body), blen, g_ws_frames_sent);
        blen = append_text(body, sizeof(body), blen, ",\"ws_frames_dropped\":"); blen = append_uint(body, sizeof(body), blen, g_ws_frames_dropped); blen = append_text(body, sizeof(body), blen, "}\n");
        size_t hlen = append_text(header, sizeof(header), 0u, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: ");
        hlen = append_uint(header, sizeof(header), hlen, (uint32_t)blen); hlen = append_text(header, sizeof(header), hlen, "\r\nConnection: close\r\n\r\n");
        if (queue_copy(client, header, hlen) == ERR_OK && queue_copy(client, body, blen) == ERR_OK) return close_after_send(client);
        client_abort(client);
        return ERR_ABRT;
    }
    if (client->http.route == WEB_ROUTE_FS_LIST) {
        if (g_fs_backend.list_page == NULL) return http_send_error(client, 503u);
        char req_path[256]; req_path[0] = '\0';
        char cur_str[24]; cur_str[0] = '\0';
        int rp = freescope_http_query_param(client->http.query, "path", req_path, sizeof(req_path));
        int cp = freescope_http_query_param(client->http.query, "cursor", cur_str, sizeof(cur_str));
        if (rp < 0 || cp < 0) return http_send_error(client, 400u);
        uint32_t cursor = (cp > 0 && cur_str[0] != '\0') ? parse_decimal(cur_str) : 0u;
        static char list_json[4096];
        size_t blen = freescope_fs_format_list_json(&g_fs_backend, req_path, cursor, list_json, sizeof(list_json));
        if (blen == 0u) return http_send_error(client, 404u);
        size_t hlen = append_text(header, sizeof(header), 0u, "HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: ");
        hlen = append_uint(header, sizeof(header), hlen, (uint32_t)blen);
        hlen = append_text(header, sizeof(header), hlen, "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
        if (queue_copy(client, header, hlen) == ERR_OK && queue_copy(client, list_json, blen) == ERR_OK) return close_after_send(client);
        client_abort(client);
        return ERR_ABRT;
    }
    if (client->http.route == WEB_ROUTE_FS_FILE_GET) {
        if (g_fs_backend.stat_file == NULL || g_fs_backend.read_range == NULL) return http_send_error(client, 503u);
        char req_path[256]; req_path[0] = '\0';
        if (freescope_http_query_param(client->http.query, "path", req_path, sizeof(req_path)) <= 0 || req_path[0] == '\0') {
            return http_send_error(client, 400u);
        }
        uint64_t fsize = 0u; uint8_t is_dir = 0u;
        int rc = g_fs_backend.stat_file(g_fs_backend.ctx, req_path, &fsize, &is_dir);
        if (rc != FREESCOPE_FS_OK || is_dir != 0u) return http_send_error(client, is_dir ? 400u : map_fs_http_status(rc));
        if (fsize > 0xFFFFFFFFULL) return http_send_error(client, 500u);
        size_t hlen = append_text(header, sizeof(header), 0u, "HTTP/1.1 200 OK\r\nContent-Type: ");
        hlen = append_text(header, sizeof(header), hlen, fs_content_type(req_path));
        hlen = append_text(header, sizeof(header), hlen, "\r\nContent-Length: ");
        hlen = append_uint(header, sizeof(header), hlen, (uint32_t)fsize);
        hlen = append_text(header, sizeof(header), hlen, "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
        if (queue_copy(client, header, hlen) != ERR_OK) { client_abort(client); return ERR_ABRT; }
        if (fsize == 0u) return close_after_send(client);
        memcpy(client->fs_path, req_path, sizeof(client->fs_path));
        client->fs_streaming = 1u; client->fs_offset = 0u; client->fs_size = fsize;
        client->http_done = 1u; client->http_queued = hlen; client->http_acked = 0u;
        return ERR_OK;
    }
    if (client->http.route == WEB_ROUTE_FS_FILE_DELETE) {
        if (g_fs_backend.remove_file == NULL) return http_send_error(client, 503u);
        char req_path[256]; req_path[0] = '\0';
        if (freescope_http_query_param(client->http.query, "path", req_path, sizeof(req_path)) <= 0 || req_path[0] == '\0') {
            return http_send_error(client, 400u);
        }
        int rc = g_fs_backend.remove_file(g_fs_backend.ctx, req_path);
        if (rc != FREESCOPE_FS_OK) return http_send_error(client, map_fs_http_status(rc));
        static const char ok_body[] = "{\"ok\":true}\n";
        size_t hlen = append_text(header, sizeof(header), 0u, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 12\r\nConnection: close\r\n\r\n");
        if (queue_copy(client, header, hlen) == ERR_OK && queue_copy(client, ok_body, sizeof(ok_body) - 1u) == ERR_OK) return close_after_send(client);
        client_abort(client);
        return ERR_ABRT;
    }
    if (client->http.route == WEB_ROUTE_FS_FILE_PATCH) {
        if (g_fs_backend.rename_file == NULL) return http_send_error(client, 503u);
        char src_path[256], dst_path[256];
        src_path[0] = '\0'; dst_path[0] = '\0';
        if (freescope_http_query_param(client->http.query, "path", src_path, sizeof(src_path)) <= 0 ||
            freescope_http_query_param(client->http.query, "to", dst_path, sizeof(dst_path)) <= 0 ||
            src_path[0] == '\0' || dst_path[0] == '\0') {
            return http_send_error(client, 400u);
        }
        int rc = g_fs_backend.rename_file(g_fs_backend.ctx, src_path, dst_path);
        if (rc != FREESCOPE_FS_OK) return http_send_error(client, map_fs_http_status(rc));
        static const char ok_body[] = "{\"ok\":true}\n";
        size_t hlen = append_text(header, sizeof(header), 0u, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 12\r\nConnection: close\r\n\r\n");
        if (queue_copy(client, header, hlen) == ERR_OK && queue_copy(client, ok_body, sizeof(ok_body) - 1u) == ERR_OK) return close_after_send(client);
        client_abort(client);
        return ERR_ABRT;
    }
    size_t hlen = append_text(header, sizeof(header), 0u, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Encoding: gzip\r\nContent-Length: ");
    hlen = append_uint(header, sizeof(header), hlen, (uint32_t)g_web_index_gz_len); hlen = append_text(header, sizeof(header), hlen, "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
    if (queue_copy(client, header, hlen) != ERR_OK) { client_abort(client); return ERR_ABRT; }
    client->http_done = 1u; client->http_queued = hlen; client->http_acked = 0u; client->asset_sent = 0u;
    return ERR_OK;
}

static void send_ws_payload(WebClient *client, uint8_t opcode, const uint8_t *payload, size_t len)
{
    if (client->pcb == NULL || client->control_count >= WEB_CONTROL_QUEUE_SLOTS || len + 10u > WEB_CONTROL_SLOT_BYTES) return;
    uint8_t *control = client->control[client->control_tail];
    size_t h = freescope_ws_encode_header(opcode, 1u, len, control, WEB_CONTROL_SLOT_BYTES);
    if (h == 0u) return;
    memcpy(control + h, payload, len);
    client->control_len[client->control_tail] = h + len;
    client->control_tail = (uint8_t)((client->control_tail + 1u) % WEB_CONTROL_QUEUE_SLOTS);
    ++client->control_count;
}

static void pump_control_tx(WebClient *client)
{
    if (client->tx_busy != 0u || client->control_count == 0u || client->pcb == NULL) return;
    size_t len = client->control_len[client->control_head];
    if (len > tcp_sndbuf(client->pcb) || tcp_write(client->pcb, client->control[client->control_head], (u16_t)len, 0u) != ERR_OK) return;
    client->tx_busy = 1u; client->tx_is_control = 1u; client->tx_len = len; client->tx_acked = 0u;
    tcp_output(client->pcb);
}

static void ws_message(uint8_t opcode, const uint8_t *payload, size_t len, void *ctx)
{
    WebClient *client = (WebClient *)ctx;
    client->activity = now_cycles();
    if (opcode == 0x9u) { send_ws_payload(client, 0xAu, payload, len); return; }
    if (opcode == 0x8u) { client->streaming = 0u; client->close_after_tx = 1u; send_ws_payload(client, 0x8u, payload, len); return; }
    if (opcode != 0x1u || len >= FREESCOPE_CTRL_LINE_MAX) return;
    char command[FREESCOPE_CTRL_LINE_MAX], response[FREESCOPE_CTRL_RESP_MAX];
    memcpy(command, payload, len); command[len] = '\0';
    if (text_starts(command, "WS:FPS ")) {
        uint32_t fps = parse_decimal(command + 7u);
        if (fps >= 1u && fps <= 60u) {
            client->ws_fps = fps;
            client->eff_fps = fps;
            client->consec_ok = 0u;
            client->consec_drop = 0u;
        }
        client->pending_state = 1u; return;
    }
    if (text_equal(command, "WS:FMT 8")) { client->sample_fmt = 0u; return; }
    if (text_equal(command, "WS:FMT 16")) { client->sample_fmt = 1u; return; }
    if (text_starts(command, "WS:DEPTH ")) {
        uint32_t depth = parse_decimal(command + 9u);
        if (depth >= 256u && depth <= 2048u) client->ws_depth = depth;
        client->pending_state = 1u; return;
    }
    if (text_equal(command, "WS:STREAM OFF")) { client->streaming = 0u; client->pending_state = 1u; return; }
    if (text_equal(command, "WS:STREAM ON")) { client->streaming = 1u; client->pending_state = 1u; return; }
#if defined(FREESCOPE_AMP_BUILD)
    if (text_equal(command, "WS:ZOOM OFF")) { client->zoom_stream_enabled = 0u; client->send_zoom_next = 0u; return; }
    if (text_equal(command, "WS:ZOOM ON")) { client->zoom_stream_enabled = 1u; return; }
    if (text_equal(command, "WS:SPEC OFF")) { client->spec_stream_enabled = 0u; return; }
    if (text_equal(command, "WS:SPEC ON")) { client->spec_stream_enabled = 1u; client->last_spec_gen = 0u; return; }
#endif
    if (text_starts(command, "STREAM:CRC ")) {
        client->crc_enabled = text_equal(command + 11, "OFF") ? 0u : 1u; client->pending_state = 1u; return;
    }
#if defined(FREESCOPE_AMP_BUILD)
    if (text_equal(command, "UI?")) {
        client->last_ui_gen = 0u; return;
    }
#endif
    size_t n = freescope_scope_server_handle_command(command, response, sizeof(response));
    if (n > 0u) {
        send_ws_payload(client, 0x1u, (const uint8_t *)response, n);
        if (!text_equal(command, "STATE?")) client->pending_state = 1u;
    }
}

static err_t web_sent(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    (void)pcb;
    WebClient *client = (WebClient *)arg;
    if (client == NULL || client->active == 0u) return ERR_OK;
    if (client->websocket != 0u) {
        size_t acknowledged = len;
        if (client->tx_ignore_acked > 0u) {
            size_t ignored = acknowledged < client->tx_ignore_acked ? acknowledged : client->tx_ignore_acked;
            client->tx_ignore_acked -= ignored; acknowledged -= ignored;
        }
        client->tx_acked += acknowledged;
        if (client->tx_busy != 0u && client->tx_acked >= client->tx_len) {
            client->tx_busy = 0u; client->activity = now_cycles();
            if (client->tx_is_control != 0u) {
                client->control_head = (uint8_t)((client->control_head + 1u) % WEB_CONTROL_QUEUE_SLOTS);
                if (client->control_count > 0u) --client->control_count;
                client->tx_is_control = 0u;
            }
            if (client->close_after_tx != 0u && client->control_count == 0u) {
                return close_after_send(client);
            }
        }
    } else {
        client->http_acked += len;
        client->activity = now_cycles();
        if (client->http_done != 0u) {
            int body_done = client->fs_streaming != 0u
                ? (client->fs_offset >= client->fs_size && client->fs_chunk_pos >= client->fs_chunk_len)
                : (client->asset_sent == g_web_index_gz_len);
            if (body_done && client->http_acked >= client->http_queued) return close_after_send(client);
        }
    }
    return ERR_OK;
}

static err_t web_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    WebClient *client = (WebClient *)arg;
    if (p == NULL) {
        if (client == NULL) return ERR_OK;
        /* Respect HTTP peer half-close while response body is still draining. */
        if (client->websocket == 0u && client->http_done != 0u) {
            int body_done = client->fs_streaming != 0u
                ? (client->fs_offset >= client->fs_size && client->fs_chunk_pos >= client->fs_chunk_len)
                : (client->asset_sent == g_web_index_gz_len);
            if (!body_done || client->http_acked < client->http_queued) return ERR_OK;
        }
        return close_after_send(client);
    }
    if (err != ERR_OK || client == NULL || client->active == 0u) { pbuf_free(p); return ERR_OK; }
    /* Acknowledge consumed window before any handler can tcp_close/tcp_abort the PCB. */
    tcp_recved(pcb, p->tot_len);
    err_t ret = ERR_OK;
    struct pbuf *q = p;
    while (q != NULL && client->active != 0u && ret == ERR_OK) {
        if (client->websocket != 0u) {
            if (q->len > 0u && client->ws.used == 0u) {
                client->ws_frame_start = now_cycles();
            }
            uint16_t code = freescope_ws_decoder_feed(&client->ws, (const uint8_t *)q->payload, q->len, ws_message, client);
            if (code != 0u) {
                uint8_t close_payload[2] = {(uint8_t)(code >> 8), (uint8_t)code};
                client->streaming = 0u;
                client->close_after_tx = 1u;
                client->ws_frame_start = 0u;
                send_ws_payload(client, 0x8u, close_payload, 2u);
                break;
            }
            if (client->ws.used == 0u) {
                client->ws_frame_start = 0u;
            } else if (client->ws_frame_start == 0u) {
                client->ws_frame_start = now_cycles();
            }
        } else if (client->http_done != 0u) {
            /* Request already routed with Connection: close; ignore trailing bytes so it never routes twice. */
            break;
        } else {
            int result = freescope_http_parser_feed(&client->http, (const uint8_t *)q->payload, q->len);
            if (result != 0) {
                client->activity = now_cycles();
                ret = http_route(client);
                if (client->active == 0u || ret != ERR_OK) break;
            }
        }
        q = q->next;
    }
    pbuf_free(p);
    return ret;
}

static err_t web_poll_cb(void *arg, struct tcp_pcb *pcb)
{
    (void)pcb; WebClient *client = (WebClient *)arg;
    if (client == NULL || client->active == 0u) return ERR_OK;
    if (client->websocket != 0u && elapsed_us(client->activity) >= WEB_WS_IDLE_TIMEOUT_US) { client_abort(client); return ERR_ABRT; }
    return ERR_OK;
}

static err_t web_accept(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || pcb == NULL) return ERR_VAL;
    WebClient *slot = NULL;
    for (size_t i = 0u; i < MAX_WEB_CLIENTS; ++i) if (g_clients[i].active == 0u) { slot = &g_clients[i]; break; }
    if (slot == NULL) { tcp_abort(pcb); return ERR_ABRT; }
    memset(slot, 0, sizeof(*slot)); slot->pcb = pcb; slot->active = 1u;
    slot->started = now_cycles(); slot->activity = slot->started;
    freescope_http_parser_init(&slot->http); freescope_ws_decoder_init(&slot->ws);
    tcp_nagle_disable(pcb); tcp_arg(pcb, slot); tcp_recv(pcb, web_recv); tcp_sent(pcb, web_sent);
    tcp_err(pcb, client_error); tcp_poll(pcb, web_poll_cb, 2u);
    return ERR_OK;
}

int freescope_web_server_init(void)
{
    memset(g_clients, 0, sizeof(g_clients)); g_http_requests = 0u; g_ws_frames_sent = 0u; g_ws_frames_dropped = 0u;
    g_listener = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (g_listener == NULL || tcp_bind(g_listener, IP_ANY_TYPE, FREESCOPE_WEB_PORT) != ERR_OK) return 0;
    struct tcp_pcb *bound = tcp_listen_with_backlog(g_listener, MAX_WEB_CLIENTS);
    if (bound == NULL) { tcp_close(g_listener); g_listener = NULL; return 0; }
    g_listener = bound; tcp_accept(g_listener, web_accept);
    return 1;
}

uint32_t freescope_web_server_poll(void)
{
    uint32_t work = 0u;
    uint64_t now = now_cycles();
    for (size_t i = 0u; i < MAX_WEB_CLIENTS; ++i) {
        WebClient *c = &g_clients[i]; if (c->active == 0u || c->pcb == NULL) continue;
        if (c->websocket == 0u) {
            if (c->http.complete == 0u && freescope_cycles_to_us(now - c->started, freescope_timer_hz()) >= WEB_HTTP_TIMEOUT_US) client_abort(c);
            else if (c->http_done != 0u && freescope_cycles_to_us(now - c->activity, freescope_timer_hz()) >= WEB_HTTP_TIMEOUT_US) client_abort(c);
            else if (c->http_done != 0u && c->fs_streaming != 0u &&
                     (c->fs_chunk_pos < c->fs_chunk_len || c->fs_offset < c->fs_size) &&
                     g_fs_backend.read_range != NULL) {
                u16_t avail = tcp_sndbuf(c->pcb);
                if (avail > 0u) {
                    if (c->fs_chunk_pos >= c->fs_chunk_len && c->fs_offset < c->fs_size) {
                        uint64_t remain = c->fs_size - c->fs_offset;
                        size_t want = remain < sizeof(c->fs_chunk) ? (size_t)remain : sizeof(c->fs_chunk);
                        size_t got = 0u;
                        if (g_fs_backend.read_range(g_fs_backend.ctx, c->fs_path, c->fs_offset, c->fs_chunk, want, &got) != FREESCOPE_FS_OK || got == 0u) {
                            client_abort(c);
                            continue;
                        }
                        c->fs_offset += got;
                        c->fs_chunk_len = (uint16_t)got;
                        c->fs_chunk_pos = 0u;
                    }
                    uint16_t pending = (uint16_t)(c->fs_chunk_len - c->fs_chunk_pos);
                    uint16_t send_n = pending < avail ? pending : avail;
                    if (send_n > 0u && tcp_write(c->pcb, c->fs_chunk + c->fs_chunk_pos, send_n, TCP_WRITE_FLAG_COPY) == ERR_OK) {
                        c->fs_chunk_pos = (uint16_t)(c->fs_chunk_pos + send_n);
                        c->http_queued += send_n;
                        c->activity = now;
                        tcp_output(c->pcb);
                        ++work;
                    }
                }
            }
            else if (c->http_done != 0u && c->fs_streaming == 0u && c->asset_sent < g_web_index_gz_len) {
                u16_t avail = tcp_sndbuf(c->pcb); size_t remain = g_web_index_gz_len - c->asset_sent;
                size_t chunk = remain < avail ? remain : avail; if (chunk > 1400u) chunk = 1400u;
                if (chunk > 0u && tcp_write(c->pcb, g_web_index_gz + c->asset_sent, (u16_t)chunk, 0u) == ERR_OK) {
                    c->asset_sent += chunk; c->http_queued += chunk; c->activity = now; tcp_output(c->pcb); ++work;
                }
            }
            continue;
        }
        /* Evict clients holding an incomplete masked WS frame past the 10 s absolute deadline. */
        if (c->ws.used != 0u && c->ws_frame_start != 0u &&
            freescope_cycles_to_us(now - c->ws_frame_start, freescope_timer_hz()) >= WEB_HTTP_TIMEOUT_US) {
            client_abort(c);
            continue;
        }
        if (c->pending_state != 0u && c->tx_busy == 0u) {
            char state[FREESCOPE_CTRL_RESP_MAX]; size_t n = freescope_scope_server_handle_command("STATE?", state, sizeof(state));
            if (n > 0u) { send_ws_payload(c, 0x1u, (const uint8_t *)state, n); c->pending_state = 0u; ++work; }
        }
        pump_control_tx(c);
#if defined(FREESCOPE_AMP_BUILD)
        if (c->tx_busy == 0u && c->control_count == 0u && c->pcb != NULL &&
            g_amp_ipc->ui_gen != 0u && (g_amp_ipc->ui_gen & 1u) == 0u &&
            g_amp_ipc->ui_gen != c->last_ui_gen) {
            static char raw_ui[FREESCOPE_AMP_UI_JSON_BYTES];
            uint32_t gen = 0u;
            size_t ulen = freescope_amp_ui_copy(g_amp_ipc, raw_ui, sizeof(raw_ui), &gen);
            if (ulen > 0u) {
                size_t h = freescope_ws_encode_header(0x1u, 1u, ulen, c->ui_tx, sizeof(c->ui_tx));
                if (h > 0u && h + ulen <= sizeof(c->ui_tx) && (h + ulen) <= tcp_sndbuf(c->pcb)) {
                    memcpy(c->ui_tx + h, raw_ui, ulen);
                    if (tcp_write(c->pcb, c->ui_tx, (u16_t)(h + ulen), 0u) == ERR_OK) {
                        c->tx_busy = 1u; c->tx_is_control = 0u; c->tx_len = h + ulen; c->tx_acked = 0u;
                        c->last_ui_gen = gen;
                        tcp_output(c->pcb); ++work;
                    }
                }
            }
        }
        if (c->tx_busy == 0u && c->control_count == 0u && c->pcb != NULL &&
            c->spec_stream_enabled != 0u &&
            g_amp_ipc->spec_gen != 0u && (g_amp_ipc->spec_gen & 1u) == 0u &&
            g_amp_ipc->spec_gen != c->last_spec_gen) {
            FreescopeAmpSpectrum spec_copy;
            uint32_t sgen = 0u;
            if (freescope_amp_spec_copy(g_amp_ipc, &spec_copy, &sgen)) {
                if (spec_copy.active == 0u) {
                    c->last_spec_gen = sgen;
                } else {
                    size_t slen = sizeof(spec_copy);
                    size_t h = freescope_ws_encode_header(0x2u, 1u, slen, c->frame, 4u);
                    if (h > 0u && h + slen <= sizeof(c->frame) && (h + slen) <= tcp_sndbuf(c->pcb)) {
                        memcpy(c->frame + h, &spec_copy, slen);
                        if (tcp_write(c->pcb, c->frame, (u16_t)(h + slen), 0u) == ERR_OK) {
                            c->tx_busy = 1u; c->tx_is_control = 0u; c->tx_len = h + slen; c->tx_acked = 0u;
                            c->last_spec_gen = sgen;
                            tcp_output(c->pcb); ++work;
                        }
                    }
                }
            }
        }
#endif
        if (c->streaming != 0u && c->pcb != NULL && now >= c->next_frame) {
            uint32_t pace_fps = (c->eff_fps >= 1u && c->eff_fps <= c->ws_fps) ? c->eff_fps : c->ws_fps;
            if (pace_fps == 0u) pace_fps = 1u;
            if (c->control_count != 0u || (c->tx_busy != 0u && c->tx_is_control != 0u)) {
                c->next_frame = now + (uint64_t)freescope_timer_hz() / pace_fps;
                continue;
            }
            if (c->tx_busy != 0u) {
                ++c->dropped; ++g_ws_frames_dropped;
                c->consec_ok = 0u;
                if (++c->consec_drop >= 2u && c->eff_fps > 10u) {
                    uint32_t next_fps = (c->eff_fps * 3u) / 4u;
                    c->eff_fps = next_fps < 10u ? 10u : next_fps;
                    c->consec_drop = 0u;
                }
                pace_fps = c->eff_fps >= 1u ? c->eff_fps : 1u;
                c->next_frame = now + (uint64_t)freescope_timer_hz() / pace_fps;
                continue;
            }
#if defined(FREESCOPE_AMP_BUILD)
            FreescopeAmpWaveSlot wave_copy;
            const FreescopeAmpWaveSlot *wave = freescope_amp_copy_latest_wave(g_amp_ipc, &wave_copy)
                ? &wave_copy : NULL;
            size_t frame_len = 0u;
            uint8_t is_zoom_frame = 0u;
            if (wave != NULL && wave->zoom_active != 0u && c->zoom_stream_enabled != 0u && c->send_zoom_next != 0u) {
                /* Opt-in FSZM raw DDR3 zoom slice (does NOT consume wave sequence or halve main FPS). */
                uint8_t *zf = c->frame + 4u;
                uint8_t mask = wave->channel_mask;
                uint32_t zp = FREESCOPE_AMP_ZOOM_POINTS;
                zf[0] = 0x4Du; zf[1] = 0x5Au; zf[2] = 0x53u; zf[3] = 0x46u; /* "FSZM" LE */
                zf[4] = (uint8_t)(c->sequence & 0xFFu);
                zf[5] = (uint8_t)((c->sequence >> 8u) & 0xFFu);
                zf[6] = (uint8_t)((c->sequence >> 16u) & 0xFFu);
                zf[7] = (uint8_t)((c->sequence >> 24u) & 0xFFu);
                zf[8] = mask; zf[9] = 0u; zf[10] = 0u; zf[11] = 0u;
                zf[12] = (uint8_t)(zp & 0xFFu);
                zf[13] = (uint8_t)((zp >> 8u) & 0xFFu);
                zf[14] = (uint8_t)((zp >> 16u) & 0xFFu);
                zf[15] = (uint8_t)((zp >> 24u) & 0xFFu);
                size_t zi = 16u;
                const size_t chBytes = (size_t)zp * 2u;
                for (uint32_t ch = 0u; ch < FREESCOPE_MAX_CHANNELS; ++ch) {
                    if ((mask & (1u << ch)) == 0u) continue;
                    memcpy(zf + zi, wave->zoom_samples16[ch], chBytes);
                    zi += chBytes;
                }
                frame_len = zi;
                c->send_zoom_next = 0u;
                is_zoom_frame = 1u;
            } else if (wave != NULL && wave->point_count != 0u) {
                if (wave->zoom_active != 0u && c->zoom_stream_enabled != 0u) c->send_zoom_next = 1u;
                FreescopeWaveHeader header = {0};
                FreescopeWaveMetaV2 meta = {0};
                uint32_t points = wave->point_count;
                if (points > FREESCOPE_AMP_POINTS) points = FREESCOPE_AMP_POINTS;
                uint8_t mask = wave->channel_mask;
                uint32_t channel_count = freescope_active_channel_count(mask);
                const uint8_t use_i16 = (c->sample_fmt != 0u) ? 1u : 0u;
                const size_t sample_bytes = use_i16 ? 2u : 1u;
                header.magic = FREESCOPE_WAVE_MAGIC;
                header.version = FREESCOPE_WAVE_V2_VERSION;
                header.header_bytes = FREESCOPE_WAVE_V2_HDR_BYTES;
                header.seq = c->sequence;
                header.timestamp_us = wave->timestamp_us;
                header.channel_mask = mask;
                header.sample_format = use_i16; /* 1 = int16 LE (+/-25000), 0 = compact int8 (+/-125) */
                header.flags = c->crc_enabled ? 4u : 0u;
                header.point_count = points;
                header.payload_bytes = (uint32_t)(channel_count * points * sample_bytes);
                header.payload_crc32 = 0u;
                meta.sample_rate_hz = wave->sample_rate_hz;
                meta.trigger_offset_ps = 0;
                meta.timebase_ns_div = wave->timebase_ns_div;
                meta.trig_level_uv = wave->trig_level_uv;
                meta.acq_mode = wave->acq_mode;
                meta.trig_source = wave->trig_source;
                meta.trig_edge = wave->trig_edge;
                for (uint32_t ch = 0u; ch < FREESCOPE_MAX_CHANNELS; ++ch) {
                    meta.volts_per_div_uv[ch] = wave->volts_per_div_uv[ch];
                    meta.offset_uv[ch] = wave->offset_uv[ch];
                    meta.ch_coupling[ch] = wave->ch_coupling[ch];
                }
                uint8_t *payload = c->frame + 4u + FREESCOPE_WAVE_V2_HDR_BYTES;
                size_t payload_index = 0u;
                const size_t chBytes = (size_t)points * sample_bytes;
                for (uint32_t ch = 0u; ch < FREESCOPE_MAX_CHANNELS; ++ch) {
                    if ((mask & (1u << ch)) == 0u) continue;
                    if (use_i16) {
                        memcpy(payload + payload_index, wave->samples16[ch], chBytes);
                    } else {
                        memcpy(payload + payload_index, wave->samples[ch], chBytes);
                    }
                    payload_index += chBytes;
                }
                header.payload_bytes = (uint32_t)payload_index;
                if (c->crc_enabled) header.payload_crc32 = freescope_crc32(payload, payload_index);
                size_t header_bytes = freescope_pack_wave_header_v2(&header, &meta,
                    c->frame + 4u, sizeof(c->frame) - 4u);
                if (header_bytes == FREESCOPE_WAVE_V2_HDR_BYTES)
                    frame_len = header_bytes + payload_index;
            }
#else
            FreescopeScopeConfig frame_cfg = *freescope_scope_server_config();
            frame_cfg.depth_points = c->ws_depth;
            frame_cfg.stream_crc_enabled = c->crc_enabled;
            size_t frame_len = freescope_generate_wave_frame_v2(&frame_cfg, c->sequence, (uint32_t)freescope_cycles_to_us(now, freescope_timer_hz()), 0u, c->frame + 4u, sizeof(c->frame) - 4u);
#endif
            size_t hdr_len = freescope_ws_encode_header(0x2u, 1u, frame_len, c->frame, 4u);
            if (hdr_len > 0u && hdr_len < 4u) {
                memmove(c->frame + hdr_len, c->frame + 4u, frame_len);
            }
            size_t total = frame_len + hdr_len;
            if (frame_len > 0u && hdr_len > 0u && total <= tcp_sndbuf(c->pcb) && tcp_write(c->pcb, c->frame, (u16_t)total, 0u) == ERR_OK) {
                c->tx_busy = 1u; c->tx_len = total; c->tx_acked = 0u; tcp_output(c->pcb);
                c->consec_drop = 0u;
                if (++c->consec_ok >= 15u) {
                    c->consec_ok = 0u;
                    if (c->eff_fps < c->ws_fps) {
                        uint32_t up = c->eff_fps + 5u;
                        c->eff_fps = up > c->ws_fps ? c->ws_fps : up;
                    }
                }
#if defined(FREESCOPE_AMP_BUILD)
                if (!is_zoom_frame) { ++c->sequence; ++g_ws_frames_sent; }
#else
                ++c->sequence; ++g_ws_frames_sent;
#endif
                ++work;
            } else {
                ++c->dropped; ++g_ws_frames_dropped;
                c->consec_ok = 0u;
                if (++c->consec_drop >= 2u && c->eff_fps > 10u) {
                    uint32_t next_fps = (c->eff_fps * 3u) / 4u;
                    c->eff_fps = next_fps < 10u ? 10u : next_fps;
                    c->consec_drop = 0u;
                }
            }
            pace_fps = (c->eff_fps >= 1u && c->eff_fps <= c->ws_fps) ? c->eff_fps : c->ws_fps;
            if (pace_fps == 0u) pace_fps = 1u;
#if defined(FREESCOPE_AMP_BUILD)
            c->next_frame = is_zoom_frame ? now : (now + (uint64_t)freescope_timer_hz() / pace_fps);
#else
            c->next_frame = now + (uint64_t)freescope_timer_hz() / pace_fps;
#endif
        }
    }
    return work;
}

void freescope_web_server_get_stats(uint32_t *http_requests, uint32_t *ws_clients,
                                    uint32_t *frames_sent, uint32_t *frames_dropped)
{
    uint32_t active = 0u;
    for (size_t i = 0u; i < MAX_WEB_CLIENTS; ++i) {
        if (g_clients[i].active != 0u && g_clients[i].websocket != 0u) ++active;
    }
    if (http_requests != NULL) *http_requests = g_http_requests;
    if (ws_clients != NULL) *ws_clients = active;
    if (frames_sent != NULL) *frames_sent = g_ws_frames_sent;
    if (frames_dropped != NULL) *frames_dropped = g_ws_frames_dropped;
}

void freescope_web_server_teardown(void)
{
    for (size_t i = 0u; i < MAX_WEB_CLIENTS; ++i) if (g_clients[i].active != 0u) client_abort(&g_clients[i]);
    if (g_listener != NULL) { tcp_close(g_listener); g_listener = NULL; }
}
