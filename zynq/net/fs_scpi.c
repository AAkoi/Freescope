#include "fs_scpi.h"

#include <string.h>

static char upper_ch(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static int starts_ci(const char *s, const char *prefix)
{
    while (*prefix != '\0') {
        if (upper_ch(*s) != upper_ch(*prefix)) return 0;
        ++s;
        ++prefix;
    }
    return 1;
}

static size_t append_str(char *out, size_t cap, size_t pos, const char *s)
{
    if (out == NULL || cap == 0u) return 0u;
    while (*s != '\0' && pos + 1u < cap) {
        out[pos++] = *s++;
    }
    out[pos] = '\0';
    return pos;
}

static size_t append_u64(char *out, size_t cap, size_t pos, uint64_t v)
{
    char digits[24];
    size_t n = 0u;
    do {
        digits[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < sizeof(digits));
    while (n > 0u && pos + 1u < cap) {
        out[pos++] = digits[--n];
    }
    if (cap != 0u) out[pos] = '\0';
    return pos;
}

static size_t append_json_escaped(char *out, size_t cap, size_t pos, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    pos = append_str(out, cap, pos, "\"");
    while (*s != '\0' && pos + 7u < cap) {
        unsigned char ch = (unsigned char)*s++;
        if (ch == '"' || ch == '\\') {
            out[pos++] = '\\';
            out[pos++] = (char)ch;
        } else if (ch < 0x20u) {
            out[pos++] = '\\';
            out[pos++] = 'u';
            out[pos++] = '0';
            out[pos++] = '0';
            out[pos++] = hex[(ch >> 4u) & 0x0Fu];
            out[pos++] = hex[ch & 0x0Fu];
        } else {
            out[pos++] = (char)ch;
        }
    }
    if (pos + 1u < cap) out[pos++] = '"';
    if (cap != 0u) out[pos] = '\0';
    return pos;
}

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

static int parse_u64_token(const char *s, const char **end_ptr, uint64_t *out_val)
{
    uint64_t v = 0u;
    const char *p = skip_ws(s);
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        uint64_t d = (uint64_t)(*p - '0');
        if (v > (UINT64_MAX - d) / 10u) return 0;
        v = v * 10u + d;
        ++p;
    }
    if (end_ptr != NULL) *end_ptr = p;
    if (out_val != NULL) *out_val = v;
    return 1;
}

static int parse_path_arg(const char *s, const char **end_ptr, char *out, size_t cap)
{
    const char *p = skip_ws(s);
    size_t used = 0u;
    if (*p == '\0') return 0;
    if (*p == '"') {
        ++p;
        while (*p != '\0' && *p != '"') {
            if (used + 1u >= cap) return 0;
            out[used++] = *p++;
        }
        if (*p != '"' || used == 0u) return 0;
        ++p;
    } else {
        while (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            if (used + 1u >= cap) return 0;
            out[used++] = *p++;
        }
        if (used == 0u) return 0;
    }
    out[used] = '\0';
    if (end_ptr != NULL) *end_ptr = p;
    return 1;
}

static const char *fs_err_text(int rc)
{
    switch (rc) {
        case FREESCOPE_FS_ERR_INVALID_PATH: return "ERR INVALID_PATH\n";
        case FREESCOPE_FS_ERR_NOT_FOUND: return "ERR NOT_FOUND\n";
        case FREESCOPE_FS_ERR_EXISTS: return "ERR EXISTS\n";
        case FREESCOPE_FS_ERR_NO_SPACE: return "ERR NO_SPACE\n";
        case FREESCOPE_FS_ERR_READ_ONLY: return "ERR READ_ONLY\n";
        case FREESCOPE_FS_ERR_OFFLINE: return "ERR OFFLINE\n";
        default: return "ERR IO\n";
    }
}

int freescope_is_fs_scpi_command(const char *line)
{
    if (line == NULL) return 0;
    const char *p = skip_ws(line);
    return starts_ci(p, "MMEM:") || starts_ci(p, "MMEMORY:") ||
           starts_ci(p, "HCOP:") || starts_ci(p, "HCOPY:");
}

size_t freescope_fs_format_list_json(const FreescopeFsBackend *fs, const char *path,
                                     uint32_t cursor, char *out, size_t out_cap)
{
    if (out == NULL || out_cap < 64u) return 0u;
    if (fs == NULL || fs->list_page == NULL) {
        return append_str(out, out_cap, 0u, "{\"error\":\"storage_offline\"}\n");
    }
    FreescopeFsEntry entries[12];
    size_t count = 0u;
    uint32_t next_cursor = 0u;
    uint8_t eof = 1u;
    const char *req_path = (path != NULL) ? path : "";
    int rc = fs->list_page(fs->ctx, req_path, cursor, entries, 12u, &count, &next_cursor, &eof);
    if (rc != FREESCOPE_FS_OK) {
        return 0u;
    }
    int sd_on = (fs->is_sd_online != NULL) ? fs->is_sd_online(fs->ctx) : 0;
    size_t pos = 0u;
    pos = append_str(out, out_cap, pos, "{\"path\":");
    pos = append_json_escaped(out, out_cap, pos, req_path);
    pos = append_str(out, out_cap, pos, ",\"sd_online\":");
    pos = append_u64(out, out_cap, pos, sd_on ? 1u : 0u);
    pos = append_str(out, out_cap, pos, ",\"eof\":");
    pos = append_u64(out, out_cap, pos, eof ? 1u : 0u);
    pos = append_str(out, out_cap, pos, ",\"next_cursor\":");
    pos = append_u64(out, out_cap, pos, next_cursor);
    pos = append_str(out, out_cap, pos, ",\"entries\":[");
    for (size_t i = 0u; i < count; ++i) {
        if (i != 0u) pos = append_str(out, out_cap, pos, ",");
        pos = append_str(out, out_cap, pos, "{\"name\":");
        pos = append_json_escaped(out, out_cap, pos, entries[i].name);
        pos = append_str(out, out_cap, pos, ",\"size\":");
        pos = append_u64(out, out_cap, pos, entries[i].size);
        pos = append_str(out, out_cap, pos, ",\"dir\":");
        pos = append_u64(out, out_cap, pos, entries[i].is_dir ? 1u : 0u);
        pos = append_str(out, out_cap, pos, "}");
    }
    pos = append_str(out, out_cap, pos, "]}\n");
    return pos;
}

size_t freescope_fs_handle_scpi(const FreescopeFsBackend *fs, const char *line,
                                char *out, size_t out_cap)
{
    if (out == NULL || out_cap < 32u || line == NULL) return 0u;
    if (fs == NULL || fs->list_page == NULL) {
        return append_str(out, out_cap, 0u, "ERR STORAGE_OFFLINE\n");
    }
    const char *p = skip_ws(line);

    /* HCOP:IMM / HCOPy:IMMediate */
    if (starts_ci(p, "HCOP:IMM") || starts_ci(p, "HCOPY:IMMEDIATE")) {
        const char *rest = starts_ci(p, "HCOPY:IMMEDIATE") ? p + 15u : p + 8u;
        if (*skip_ws(rest) != '\0') return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
        if (fs->trigger_hcopy == NULL) return append_str(out, out_cap, 0u, "ERR OFFLINE\n");
        char saved[256];
        saved[0] = '\0';
        int rc = fs->trigger_hcopy(fs->ctx, saved, sizeof(saved));
        if (rc != FREESCOPE_FS_OK) return append_str(out, out_cap, 0u, fs_err_text(rc));
        size_t pos = append_str(out, out_cap, 0u, "OK ");
        pos = append_str(out, out_cap, pos, saved);
        return append_str(out, out_cap, pos, "\n");
    }

    /* Strip MMEM: or MMEMORY: prefix */
    if (starts_ci(p, "MMEMORY:")) p += 8u;
    else if (starts_ci(p, "MMEM:")) p += 5u;
    else return append_str(out, out_cap, 0u, "ERR SYNTAX\n");

    /* MMEM:CAT? [path] */
    if (starts_ci(p, "CAT?") || starts_ci(p, "CATALOG?")) {
        const char *rest = starts_ci(p, "CATALOG?") ? p + 8u : p + 4u;
        rest = skip_ws(rest);
        char path[256];
        path[0] = '\0';
        if (*rest != '\0') {
            const char *after = NULL;
            if (!parse_path_arg(rest, &after, path, sizeof(path)) || *skip_ws(after) != '\0') {
                return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
            }
        }
        FreescopeFsEntry entries[12];
        size_t count = 0u;
        uint32_t next_cur = 0u;
        uint8_t eof = 1u;
        int rc = fs->list_page(fs->ctx, path, 0u, entries, 12u, &count, &next_cur, &eof);
        if (rc != FREESCOPE_FS_OK) return append_str(out, out_cap, 0u, fs_err_text(rc));
        if (count == 0u) return append_str(out, out_cap, 0u, "EMPTY\n");
        size_t pos = 0u;
        for (size_t i = 0u; i < count; ++i) {
            if (i != 0u) pos = append_str(out, out_cap, pos, ";");
            pos = append_str(out, out_cap, pos, entries[i].name);
            pos = append_str(out, out_cap, pos, ",");
            pos = append_u64(out, out_cap, pos, entries[i].size);
        }
        return append_str(out, out_cap, pos, "\n");
    }

    /* MMEM:DATA? <path>[,<offset>,<len>] -> IEEE 488.2 definite-length block #<d><n><bytes>\n */
    if (starts_ci(p, "DATA?")) {
        const char *rest = skip_ws(p + 5u);
        char path[256];
        const char *after = NULL;
        if (!parse_path_arg(rest, &after, path, sizeof(path))) {
            return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
        }
        uint64_t offset = 0u;
        uint64_t req_len = 256u;
        after = skip_ws(after);
        if (*after == ',') {
            if (!parse_u64_token(after + 1u, &after, &offset)) {
                return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
            }
            after = skip_ws(after);
            if (*after == ',') {
                if (!parse_u64_token(after + 1u, &after, &req_len)) {
                    return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
                }
            }
        }
        if (*skip_ws(after) != '\0') return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
        if (fs->read_range == NULL) return append_str(out, out_cap, 0u, "ERR OFFLINE\n");
        size_t max_payload = (out_cap > 24u) ? (out_cap - 24u) : 0u;
        if (req_len > max_payload) req_len = max_payload;
        uint8_t chunk[512];
        if (req_len > sizeof(chunk)) req_len = sizeof(chunk);
        size_t got = 0u;
        int rc = fs->read_range(fs->ctx, path, offset, chunk, (size_t)req_len, &got);
        if (rc != FREESCOPE_FS_OK) return append_str(out, out_cap, 0u, fs_err_text(rc));
        char len_digits[16];
        size_t dlen = append_u64(len_digits, sizeof(len_digits), 0u, (uint64_t)got);
        size_t pos = 0u;
        if (pos + 2u + dlen + got + 2u > out_cap) return append_str(out, out_cap, 0u, "ERR NO_SPACE\n");
        out[pos++] = '#';
        out[pos++] = (char)('0' + dlen);
        memcpy(out + pos, len_digits, dlen);
        pos += dlen;
        if (got > 0u) {
            memcpy(out + pos, chunk, got);
            pos += got;
        }
        out[pos++] = '\n';
        out[pos] = '\0';
        return pos;
    }

    /* MMEM:DEL / MMEM:DELETE <path> */
    if (starts_ci(p, "DELETE ") || starts_ci(p, "DEL ")) {
        const char *rest = starts_ci(p, "DELETE ") ? p + 7u : p + 4u;
        char path[256];
        const char *after = NULL;
        if (!parse_path_arg(rest, &after, path, sizeof(path)) || *skip_ws(after) != '\0') {
            return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
        }
        if (fs->remove_file == NULL) return append_str(out, out_cap, 0u, "ERR OFFLINE\n");
        int rc = fs->remove_file(fs->ctx, path);
        return append_str(out, out_cap, 0u, rc == FREESCOPE_FS_OK ? "OK\n" : fs_err_text(rc));
    }

    /* MMEM:MOVE <src>,<dst> */
    if (starts_ci(p, "MOVE ")) {
        const char *rest = p + 5u;
        char src[256], dst[256];
        const char *after = NULL;
        if (!parse_path_arg(rest, &after, src, sizeof(src))) {
            return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
        }
        after = skip_ws(after);
        if (*after != ',') return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
        if (!parse_path_arg(after + 1u, &after, dst, sizeof(dst)) || *skip_ws(after) != '\0') {
            return append_str(out, out_cap, 0u, "ERR SYNTAX\n");
        }
        if (fs->rename_file == NULL) return append_str(out, out_cap, 0u, "ERR OFFLINE\n");
        int rc = fs->rename_file(fs->ctx, src, dst);
        return append_str(out, out_cap, 0u, rc == FREESCOPE_FS_OK ? "OK\n" : fs_err_text(rc));
    }

    return append_str(out, out_cap, 0u, "ERR UNKNOWN\n");
}
