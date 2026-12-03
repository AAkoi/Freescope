#include "fs_ram_backend.h"

#include <string.h>

static int is_valid_int_path(const char *path, char norm[256])
{
    if (path == NULL || path[0] == '\0') return 0;
    const char *rel = NULL;
    if (strncmp(path, "int:/", 5u) == 0) rel = path + 5u;
    else if (strncmp(path, "/int/", 5u) == 0) rel = path + 5u;
    else return 0;
    if (rel[0] == '\0' || strlen(rel) >= 240u) return 0;
    /* Reject path traversal, backslashes, NUL/control bytes, or subdirectory separators. */
    for (const char *p = rel; *p != '\0'; ++p) {
        unsigned char ch = (unsigned char)*p;
        if (ch < 0x20u || ch == 0x7Fu || ch == '/' || ch == '\\') return 0;
        if (p[0] == '.' && p[1] == '.') return 0;
    }
    if (strcmp(rel, ".") == 0 || strcmp(rel, "..") == 0) return 0;
    size_t rlen = strlen(rel);
    if (5u + rlen >= 256u) return 0;
    memcpy(norm, "int:/", 5u);
    memcpy(norm + 5u, rel, rlen + 1u);
    return 1;
}

static FreescopeRamFsSlot *find_slot(FreescopeRamFs *fs, const char *norm)
{
    for (size_t i = 0u; i < FREESCOPE_RAM_FS_MAX_FILES; ++i) {
        if (fs->slots[i].used != 0u && strcmp(fs->slots[i].name, norm) == 0) {
            return &fs->slots[i];
        }
    }
    return NULL;
}

static int ram_is_sd_online(void *ctx)
{
    (void)ctx;
    return 0;
}

static int ram_list_page(void *ctx, const char *path, uint32_t cursor,
                         FreescopeFsEntry *entries, size_t max_entries,
                         size_t *out_count, uint32_t *out_next_cursor, uint8_t *out_eof)
{
    FreescopeRamFs *fs = (FreescopeRamFs *)ctx;
    if (fs == NULL || entries == NULL || max_entries == 0u) return FREESCOPE_FS_ERR_INVALID_PATH;
    if (path != NULL && path[0] != '\0' && strcmp(path, "/") != 0 &&
        strcmp(path, "/int") != 0 && strcmp(path, "int:") != 0 && strcmp(path, "int:/") != 0) {
        return FREESCOPE_FS_ERR_NOT_FOUND;
    }
    size_t count = 0u;
    uint32_t seen = 0u;
    uint8_t more = 0u;
    for (size_t i = 0u; i < FREESCOPE_RAM_FS_MAX_FILES; ++i) {
        if (fs->slots[i].used == 0u) continue;
        if (seen < cursor) {
            ++seen;
            continue;
        }
        if (count >= max_entries) {
            more = 1u;
            break;
        }
        memcpy(entries[count].name, fs->slots[i].name, sizeof(entries[count].name));
        entries[count].name[sizeof(entries[count].name) - 1u] = '\0';
        entries[count].size = (uint64_t)fs->slots[i].size;
        entries[count].is_dir = 0u;
        ++count;
        ++seen;
    }
    if (out_count != NULL) *out_count = count;
    if (out_next_cursor != NULL) *out_next_cursor = more ? seen : 0u;
    if (out_eof != NULL) *out_eof = (uint8_t)(more ? 0u : 1u);
    return FREESCOPE_FS_OK;
}

static int ram_stat_file(void *ctx, const char *path, uint64_t *out_size, uint8_t *out_is_dir)
{
    FreescopeRamFs *fs = (FreescopeRamFs *)ctx;
    char norm[256];
    if (fs == NULL || !is_valid_int_path(path, norm)) return FREESCOPE_FS_ERR_INVALID_PATH;
    FreescopeRamFsSlot *slot = find_slot(fs, norm);
    if (slot == NULL) return FREESCOPE_FS_ERR_NOT_FOUND;
    if (out_size != NULL) *out_size = (uint64_t)slot->size;
    if (out_is_dir != NULL) *out_is_dir = 0u;
    return FREESCOPE_FS_OK;
}

static int ram_read_range(void *ctx, const char *path, uint64_t offset,
                          uint8_t *out_buf, size_t max_len, size_t *out_len)
{
    FreescopeRamFs *fs = (FreescopeRamFs *)ctx;
    char norm[256];
    if (fs == NULL || out_buf == NULL || !is_valid_int_path(path, norm)) return FREESCOPE_FS_ERR_INVALID_PATH;
    FreescopeRamFsSlot *slot = find_slot(fs, norm);
    if (slot == NULL) return FREESCOPE_FS_ERR_NOT_FOUND;
    if (offset >= (uint64_t)slot->size || max_len == 0u) {
        if (out_len != NULL) *out_len = 0u;
        return FREESCOPE_FS_OK;
    }
    size_t avail = slot->size - (size_t)offset;
    size_t take = avail < max_len ? avail : max_len;
    memcpy(out_buf, slot->data + (size_t)offset, take);
    if (out_len != NULL) *out_len = take;
    return FREESCOPE_FS_OK;
}

static int ram_remove_file(void *ctx, const char *path)
{
    FreescopeRamFs *fs = (FreescopeRamFs *)ctx;
    char norm[256];
    if (fs == NULL || !is_valid_int_path(path, norm)) return FREESCOPE_FS_ERR_INVALID_PATH;
    FreescopeRamFsSlot *slot = find_slot(fs, norm);
    if (slot == NULL) return FREESCOPE_FS_ERR_NOT_FOUND;
    memset(slot, 0, sizeof(*slot));
    return FREESCOPE_FS_OK;
}

static int ram_rename_file(void *ctx, const char *src_path, const char *dst_path)
{
    FreescopeRamFs *fs = (FreescopeRamFs *)ctx;
    char src_norm[256], dst_norm[256];
    if (fs == NULL || !is_valid_int_path(src_path, src_norm) || !is_valid_int_path(dst_path, dst_norm)) {
        return FREESCOPE_FS_ERR_INVALID_PATH;
    }
    FreescopeRamFsSlot *src = find_slot(fs, src_norm);
    if (src == NULL) return FREESCOPE_FS_ERR_NOT_FOUND;
    if (strcmp(src_norm, dst_norm) == 0) return FREESCOPE_FS_OK;
    if (find_slot(fs, dst_norm) != NULL) return FREESCOPE_FS_ERR_EXISTS;
    memcpy(src->name, dst_norm, sizeof(src->name));
    return FREESCOPE_FS_OK;
}

static int ram_trigger_hcopy(void *ctx, char *out_path, size_t out_cap)
{
    FreescopeRamFs *fs = (FreescopeRamFs *)ctx;
    if (fs == NULL) return FREESCOPE_FS_ERR_OFFLINE;
    FreescopeRamFsSlot *free_slot = NULL;
    for (size_t i = 0u; i < FREESCOPE_RAM_FS_MAX_FILES; ++i) {
        if (fs->slots[i].used == 0u) {
            free_slot = &fs->slots[i];
            break;
        }
    }
    if (free_slot == NULL) return FREESCOPE_FS_ERR_NO_SPACE;
    ++fs->next_seq;
    if (fs->next_seq == 0u) fs->next_seq = 1u;
    uint32_t seq = fs->next_seq;
    char digits[12];
    size_t dn = 0u;
    do {
        digits[dn++] = (char)('0' + (seq % 10u));
        seq /= 10u;
    } while (seq != 0u && dn < sizeof(digits));
    while (dn < 4u) digits[dn++] = '0';

    char name[64];
    size_t p = 0u;
    const char *prefix = "int:/Freescope_";
    while (*prefix != '\0') name[p++] = *prefix++;
    while (dn > 0u) name[p++] = digits[--dn];
    const char *ext = ".txt";
    while (*ext != '\0') name[p++] = *ext++;
    name[p] = '\0';

    static const char body[] = "Freescope volatile RAM snapshot (PS RAM only; QSPI Flash untouched)\n";
    free_slot->used = 1u;
    memcpy(free_slot->name, name, p + 1u);
    free_slot->size = sizeof(body) - 1u;
    memcpy(free_slot->data, body, free_slot->size);
    if (out_path != NULL && out_cap > 0u) {
        size_t copy = p < out_cap - 1u ? p : out_cap - 1u;
        memcpy(out_path, name, copy);
        out_path[copy] = '\0';
    }
    return FREESCOPE_FS_OK;
}

void freescope_ram_fs_init(FreescopeRamFs *fs)
{
    if (fs == NULL) return;
    memset(fs, 0, sizeof(*fs));
    static const char readme[] = "Freescope volatile PS-RAM storage active (no QSPI Flash writes).\n";
    fs->slots[0].used = 1u;
    memcpy(fs->slots[0].name, "int:/README.txt", 16u);
    fs->slots[0].size = sizeof(readme) - 1u;
    memcpy(fs->slots[0].data, readme, fs->slots[0].size);
}

FreescopeFsBackend freescope_ram_fs_make_backend(FreescopeRamFs *fs)
{
    FreescopeFsBackend b;
    memset(&b, 0, sizeof(b));
    b.ctx = fs;
    b.is_sd_online = ram_is_sd_online;
    b.list_page = ram_list_page;
    b.stat_file = ram_stat_file;
    b.read_range = ram_read_range;
    b.remove_file = ram_remove_file;
    b.rename_file = ram_rename_file;
    b.trigger_hcopy = ram_trigger_hcopy;
    return b;
}
