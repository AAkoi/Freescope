#include "ws_proto.h"

#include <string.h>
#include <stdio.h>

static uint32_t rol32(uint32_t v, unsigned n) { return (v << n) | (v >> (32u - n)); }
static size_t text_len(const char *s) { size_t n = 0u; while (s[n] != '\0') ++n; return n; }
static char *find_text(char *s, const char *needle)
{
    size_t n = text_len(needle);
    for (; *s != '\0'; ++s) if (memcmp(s, needle, n) == 0) return s;
    return NULL;
}
static int exact(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { ++a; ++b; }
    return *a == '\0' && *b == '\0';
}

static void sha1(const uint8_t *src, size_t len, uint8_t digest[20])
{
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint64_t bit_len = (uint64_t)len * 8u;
    size_t padded_len = ((len + 9u + 63u) / 64u) * 64u;
    for (size_t base = 0u; base < padded_len; base += 64u) {
        uint32_t w[80];
        for (size_t i = 0u; i < 16u; ++i) {
            uint32_t word = 0u;
            for (size_t b = 0u; b < 4u; ++b) {
                size_t pos = base + i * 4u + b;
                uint8_t value = pos < len ? src[pos] :
                    (pos == len ? 0x80u : (pos >= padded_len - 8u ?
                    (uint8_t)(bit_len >> ((padded_len - 1u - pos) * 8u)) : 0u));
                word = (word << 8) | value;
            }
            w[i] = word;
        }
        for (size_t i = 16u; i < 80u; ++i) w[i] = rol32(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (size_t i = 0u; i < 80u; ++i) {
            uint32_t f, k;
            if (i < 20u) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40u) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60u) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            uint32_t temp = rol32(a, 5u) + f + e + k + w[i];
            e = d; d = c; c = rol32(b, 30u); b = a; a = temp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (size_t i = 0u; i < 5u; ++i) {
        digest[i * 4u] = (uint8_t)(h[i] >> 24); digest[i * 4u + 1u] = (uint8_t)(h[i] >> 16);
        digest[i * 4u + 2u] = (uint8_t)(h[i] >> 8); digest[i * 4u + 3u] = (uint8_t)h[i];
    }
}

size_t freescope_ws_accept_value(const char *key, char out[29])
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (key == NULL || out == NULL) return 0u;
    size_t key_len = text_len(key);
    if (key_len == 0u || key_len > 64u) return 0u;
    uint8_t input[101], digest[20];
    memcpy(input, key, key_len); memcpy(input + key_len, guid, sizeof(guid) - 1u);
    sha1(input, key_len + sizeof(guid) - 1u, digest);
    size_t o = 0u;
    for (size_t i = 0u; i < sizeof(digest); i += 3u) {
        uint32_t v = (uint32_t)digest[i] << 16;
        if (i + 1u < sizeof(digest)) v |= (uint32_t)digest[i + 1u] << 8;
        if (i + 2u < sizeof(digest)) v |= digest[i + 2u];
        out[o++] = alphabet[(v >> 18) & 63u]; out[o++] = alphabet[(v >> 12) & 63u];
        out[o++] = i + 1u < sizeof(digest) ? alphabet[(v >> 6) & 63u] : '=';
        out[o++] = i + 2u < sizeof(digest) ? alphabet[v & 63u] : '=';
    }
    out[o] = '\0';
    return o;
}

static int b64_index(char c)
{
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a') + 26;
    if (c >= '0' && c <= '9') return (int)(c - '0') + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* RFC 6455 §4.2.1: Sec-WebSocket-Key must be canonical Base64 of a 16-byte nonce (24 chars ending "=="). */
static int valid_ws_key(const char *key)
{
    if (key == NULL || text_len(key) != 24u) return 0;
    if (key[22] != '=' || key[23] != '=') return 0;
    for (size_t i = 0u; i < 22u; ++i) {
        if (b64_index(key[i]) < 0) return 0;
    }
    return (b64_index(key[21]) & 0x0F) == 0;
}

static char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c; }
static int equal_ci(const char *a, const char *b)
{
    while (*a && *b && lower_ascii(*a) == lower_ascii(*b)) { ++a; ++b; }
    return *a == '\0' && *b == '\0';
}
/* Parse HTTP Connection header as a comma-separated token list (RFC 7230 §7). */
static int contains_token_ci(const char *value, const char *token)
{
    size_t n = text_len(token);
    const char *p = value;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == ',') ++p;
        const char *start = p;
        while (*p != '\0' && *p != ',') ++p;
        const char *end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if ((size_t)(end - start) == n) {
            size_t j = 0u;
            while (j < n && lower_ascii(start[j]) == lower_ascii(token[j])) ++j;
            if (j == n) return 1;
        }
    }
    return 0;
}

void freescope_http_parser_init(FreescopeHttpParser *parser)
{
    if (parser != NULL) memset(parser, 0, sizeof(*parser));
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'A' && c <= 'F') return (int)(c - 'A') + 10;
    if (c >= 'a' && c <= 'f') return (int)(c - 'a') + 10;
    return -1;
}

int freescope_http_query_param(const char *query, const char *key, char *out, size_t out_cap)
{
    if (query == NULL || key == NULL || out == NULL || out_cap == 0u) return -1;
    out[0] = '\0';
    size_t key_len = text_len(key);
    if (key_len == 0u) return -1;
    const char *p = query;
    while (*p != '\0') {
        const char *seg_end = p;
        while (*seg_end != '\0' && *seg_end != '&') ++seg_end;
        const char *eq = p;
        while (eq < seg_end && *eq != '=') ++eq;
        if ((size_t)(eq - p) == key_len && memcmp(p, key, key_len) == 0) {
            const char *val = (eq < seg_end) ? (eq + 1) : seg_end;
            size_t used = 0u;
            while (val < seg_end) {
                char ch = *val++;
                if (ch == '%') {
                    if (val + 2 > seg_end) return -1;
                    int hi = hex_nibble(val[0]);
                    int lo = hex_nibble(val[1]);
                    if (hi < 0 || lo < 0) return -1;
                    uint8_t byte = (uint8_t)((hi << 4) | lo);
                    if (byte == 0u) return -1; /* reject embedded NUL */
                    ch = (char)byte;
                    val += 2;
                } else if (ch == '+') {
                    ch = ' ';
                }
                if (used + 1u >= out_cap) return -1;
                out[used++] = ch;
            }
            out[used] = '\0';
            return 1;
        }
        p = (*seg_end == '&') ? (seg_end + 1) : seg_end;
    }
    return 0;
}

static int parse_http(FreescopeHttpParser *p)
{
    char *line_end = find_text(p->data, "\r\n");
    if (line_end == NULL) { p->status = 400u; return -1; }
    *line_end = '\0';
    char method[10] = {0}, target[1088] = {0}, version[16] = {0};
    char *cursor = p->data;
    char *tokens[3] = {method, target, version};
    const size_t caps[3] = {sizeof(method), sizeof(target), sizeof(version)};
    for (size_t t = 0u; t < 3u; ++t) {
        while (*cursor == ' ' || *cursor == '\t') ++cursor;
        size_t used = 0u;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t' && used + 1u < caps[t]) tokens[t][used++] = *cursor++;
        if (used == 0u || (*cursor != '\0' && *cursor != ' ' && *cursor != '\t')) {
            p->status = (t == 1u && used + 1u >= caps[t]) ? 414u : 400u;
            return -1;
        }
    }
    int is_get = exact(method, "GET");
    int is_del = exact(method, "DELETE");
    int is_patch = exact(method, "PATCH");
    if (!is_get && !is_del && !is_patch) { p->status = 405u; return -1; }
    if (!exact(version, "HTTP/1.1") && !exact(version, "HTTP/1.0")) { p->status = 400u; return -1; }

    /* Split optional ?query from request target */
    p->query[0] = '\0';
    char *qmark = NULL;
    for (char *scan = target; *scan != '\0'; ++scan) {
        if (*scan == '?') { qmark = scan; break; }
    }
    if (qmark != NULL) {
        *qmark++ = '\0';
        size_t qlen = text_len(qmark);
        if (qlen >= sizeof(p->query)) { p->status = 414u; return -1; }
        memcpy(p->query, qmark, qlen + 1u);
    }

    char upgrade[32] = {0}, connection[96] = {0}, ws_version[16] = {0};
    char *line = line_end + 2;
    while (*line != '\0') {
        char *end = find_text(line, "\r\n");
        if (end == NULL) break;
        if (end == line) break;
        *end = '\0';
        char *colon = NULL; for (char *scan = line; *scan != '\0'; ++scan) if (*scan == ':') { colon = scan; break; }
        if (colon != NULL) {
            *colon++ = '\0'; while (*colon == ' ' || *colon == '\t') ++colon;
            size_t value_len = text_len(colon);
            if (equal_ci(line, "Upgrade")) { if (value_len >= sizeof(upgrade)) value_len = sizeof(upgrade)-1u; memcpy(upgrade, colon, value_len); }
            else if (equal_ci(line, "Connection")) { if (value_len >= sizeof(connection)) value_len = sizeof(connection)-1u; memcpy(connection, colon, value_len); }
            else if (equal_ci(line, "Sec-WebSocket-Version")) { if (value_len >= sizeof(ws_version)) value_len = sizeof(ws_version)-1u; memcpy(ws_version, colon, value_len); }
            else if (equal_ci(line, "Sec-WebSocket-Key")) { if (value_len >= sizeof(p->websocket_key)) value_len = sizeof(p->websocket_key)-1u; memcpy(p->websocket_key, colon, value_len); }
        }
        line = end + 2;
    }

    if (exact(target, "/fs/file")) {
        if (is_get) p->route = WEB_ROUTE_FS_FILE_GET;
        else if (is_del) p->route = WEB_ROUTE_FS_FILE_DELETE;
        else p->route = WEB_ROUTE_FS_FILE_PATCH;
        p->status = 200u;
        return 1;
    }
    if (!is_get) { p->status = 405u; return -1; }

    if (exact(target, "/") || exact(target, "/index.html")) p->route = WEB_ROUTE_INDEX;
    else if (exact(target, "/health")) p->route = WEB_ROUTE_HEALTH;
    else if (exact(target, "/api/status")) p->route = WEB_ROUTE_API_STATUS;
    else if (exact(target, "/fs/list")) p->route = WEB_ROUTE_FS_LIST;
    else if (exact(target, "/ws")) {
        if (!equal_ci(upgrade, "websocket") || !contains_token_ci(connection, "upgrade") ||
            strcmp(ws_version, "13") != 0 || !valid_ws_key(p->websocket_key)) {
            p->status = 400u; return -1;
        }
        p->route = WEB_ROUTE_WS_UPGRADE;
    } else { p->status = 404u; return -1; }
    p->status = 200u;
    return 1;
}

int freescope_http_parser_feed(FreescopeHttpParser *parser, const uint8_t *data, size_t len)
{
    if (parser == NULL || data == NULL || parser->complete != 0u) return -1;
    for (size_t i = 0u; i < len; ++i) {
        if (data[i] == 0u) { parser->status = 400u; parser->complete = 1u; return -1; }
        if (parser->used >= sizeof(parser->data) - 1u) { parser->status = 431u; parser->complete = 1u; return -1; }
        parser->data[parser->used++] = (char)data[i];
        parser->data[parser->used] = '\0';
        if (parser->used >= 4u && memcmp(parser->data + parser->used - 4u, "\r\n\r\n", 4u) == 0) {
            parser->complete = 1u;
            return parse_http(parser);
        }
    }
    return 0;
}

size_t freescope_ws_encode_header(uint8_t opcode, uint8_t fin, size_t payload_len,
                                  uint8_t *out, size_t out_cap)
{
    size_t n = payload_len <= 125u ? 2u : (payload_len <= 65535u ? 4u : 10u);
    if (out == NULL || out_cap < n) return 0u;
    out[0] = (uint8_t)((fin ? 0x80u : 0u) | (opcode & 0x0Fu));
    if (payload_len <= 125u) out[1] = (uint8_t)payload_len;
    else if (payload_len <= 65535u) { out[1] = 126u; out[2] = (uint8_t)(payload_len >> 8); out[3] = (uint8_t)payload_len; }
    else {
        uint64_t len64 = (uint64_t)payload_len;
        out[1] = 127u;
        for (size_t i = 0u; i < 8u; ++i) out[2u + i] = (uint8_t)(len64 >> ((7u - i) * 8u));
    }
    return n;
}

void freescope_ws_decoder_init(FreescopeWsDecoder *decoder)
{
    if (decoder != NULL) memset(decoder, 0, sizeof(*decoder));
}

uint16_t freescope_ws_decoder_feed(FreescopeWsDecoder *d, const uint8_t *data, size_t len,
                                   FreescopeWsMessageCallback callback, void *ctx)
{
    if (d == NULL || (data == NULL && len != 0u) || d->failed != 0u) return 1002u;
    for (size_t input = 0u; input < len; ++input) {
        if (d->used >= sizeof(d->data)) { d->failed = 1u; d->close_code = 1009u; return 1009u; }
        d->data[d->used++] = data[input];
        for (;;) {
            if (d->used < 2u) break;
        const uint8_t *f = d->data;
        uint8_t fin = (uint8_t)(f[0] >> 7), opcode = (uint8_t)(f[0] & 0x0Fu);
        if ((f[0] & 0x70u) != 0u || (f[1] & 0x80u) == 0u) { d->failed = 1u; d->close_code = 1002u; return 1002u; }
        size_t header = 2u, payload_len = (size_t)(f[1] & 0x7Fu);
        if (payload_len == 126u) { if (d->used < 4u) break; payload_len = ((size_t)f[2] << 8) | f[3]; header = 4u; }
        else if (payload_len == 127u) { d->failed = 1u; d->close_code = 1009u; return 1009u; }
        if (payload_len > FREESCOPE_WS_PAYLOAD_MAX) { d->failed = 1u; d->close_code = 1009u; return 1009u; }
        if (d->used < header + 4u + payload_len) break;
        uint8_t mask[4]; memcpy(mask, f + header, 4u);
        uint8_t payload[FREESCOPE_WS_PAYLOAD_MAX];
        for (size_t i = 0u; i < payload_len; ++i) payload[i] = (uint8_t)(f[header + 4u + i] ^ mask[i & 3u]);
        if (opcode >= 0x8u && (fin == 0u || payload_len > 125u)) { d->failed = 1u; d->close_code = 1002u; return 1002u; }
        if (opcode == 0x8u) {
            if (payload_len == 1u) { d->failed = 1u; d->close_code = 1002u; return 1002u; }
            if (payload_len >= 2u) {
                uint16_t cc = (uint16_t)(((uint16_t)payload[0] << 8) | payload[1]);
                int ok = (cc >= 1000u && cc <= 1003u) || (cc >= 1007u && cc <= 1011u) || (cc >= 3000u && cc <= 4999u);
                if (!ok) { d->failed = 1u; d->close_code = 1002u; return 1002u; }
            }
        }
        if (opcode == 0x0u || (fin == 0u && opcode != 0x8u && opcode != 0x9u && opcode != 0xAu)) {
            d->failed = 1u; d->close_code = 1003u; return 1003u;
        }
        if (opcode != 0x1u && opcode != 0x8u && opcode != 0x9u && opcode != 0xAu) { d->failed = 1u; d->close_code = 1002u; return 1002u; }
        if (callback != NULL) callback(opcode, payload, payload_len, ctx);
        size_t consumed = header + 4u + payload_len;
        memmove(d->data, d->data + consumed, d->used - consumed); d->used -= consumed;
        }
    }
    return 0u;
}
