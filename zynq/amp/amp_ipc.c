#include "amp_ipc.h"

#include <string.h>

void freescope_amp_dmb(void)
{
#if defined(__arm__) || defined(__aarch64__)
    __asm__ volatile("dmb sy" ::: "memory");
#elif defined(_MSC_VER)
    _ReadWriteBarrier();
#else
    __asm__ volatile("" ::: "memory");
#endif
}

int freescope_amp_command_push(volatile FreescopeAmpIpc *ipc, uint32_t seq, const char *cmd)
{
    uint32_t head = ipc->cmd_head;
    uint32_t tail = ipc->cmd_tail;
    if (cmd == NULL || (uint32_t)(head - tail) >= FREESCOPE_AMP_COMMAND_COUNT) return 0;

    volatile FreescopeAmpCommand *slot = &ipc->commands[head % FREESCOPE_AMP_COMMAND_COUNT];
    slot->seq = seq;
    slot->reserved = 0u;
    size_t i = 0u;
    while (i + 1u < FREESCOPE_AMP_COMMAND_BYTES && cmd[i] != '\0') {
        slot->cmd[i] = cmd[i];
        ++i;
    }
    slot->cmd[i] = '\0';
    for (++i; i < FREESCOPE_AMP_COMMAND_BYTES; ++i) slot->cmd[i] = '\0';
    freescope_amp_dmb();
    ipc->cmd_head = head + 1u;
    return 1;
}

int freescope_amp_command_pop(volatile FreescopeAmpIpc *ipc, FreescopeAmpCommand *out)
{
    uint32_t tail = ipc->cmd_tail;
    uint32_t head = ipc->cmd_head;
    if (out == NULL || tail == head) return 0;

    freescope_amp_dmb();
    const volatile FreescopeAmpCommand *slot = &ipc->commands[tail % FREESCOPE_AMP_COMMAND_COUNT];
    out->seq = slot->seq;
    out->reserved = slot->reserved;
    for (size_t i = 0u; i < FREESCOPE_AMP_COMMAND_BYTES; ++i) out->cmd[i] = slot->cmd[i];
    freescope_amp_dmb();
    ipc->cmd_tail = tail + 1u;
    return 1;
}

void freescope_amp_set_response(volatile FreescopeAmpIpc *ipc, uint32_t seq, const char *response)
{
    size_t i = 0u;
    if (response != NULL) {
        while (i + 1u < sizeof(ipc->resp) && response[i] != '\0') {
            ipc->resp[i] = response[i];
            ++i;
        }
    }
    ipc->resp[i] = '\0';
    for (++i; i < sizeof(ipc->resp); ++i) ipc->resp[i] = '\0';
    freescope_amp_dmb();
    ipc->resp_seq = seq;
}

int freescope_amp_publish_wave(volatile FreescopeAmpIpc *ipc, const FreescopeAmpWaveSlot *wave)
{
    if (ipc == NULL || wave == NULL) return 0;
    uint32_t index = ipc->wave_write_idx % FREESCOPE_AMP_WAVE_SLOTS;
    volatile FreescopeAmpWaveSlot *destination = &ipc->waves[index];
    uint32_t generation = ipc->wave_generation[index];
    ipc->wave_generation[index] = generation + 1u;
    freescope_amp_dmb();
    const unsigned char *source_bytes = (const unsigned char *)wave;
    volatile unsigned char *destination_bytes = (volatile unsigned char *)destination;
    for (size_t i = 0u; i < sizeof(*wave); ++i) destination_bytes[i] = source_bytes[i];
    freescope_amp_dmb();
    ipc->wave_generation[index] = generation + 2u;
    freescope_amp_dmb();
    ipc->wave_latest_idx = index;
    ipc->wave_seq = wave->seq;
    ipc->wave_write_idx = (index + 1u) % FREESCOPE_AMP_WAVE_SLOTS;
    return 1;
}

int freescope_amp_copy_latest_wave(const volatile FreescopeAmpIpc *ipc, FreescopeAmpWaveSlot *out)
{
    if (ipc == NULL || out == NULL) return 0;
    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        uint32_t index = ipc->wave_latest_idx;
        if (index >= FREESCOPE_AMP_WAVE_SLOTS) return 0;
        uint32_t before = ipc->wave_generation[index];
        if ((before & 1u) != 0u) continue;
        freescope_amp_dmb();
        const volatile unsigned char *source =
            (const volatile unsigned char *)&ipc->waves[index];
        unsigned char *destination = (unsigned char *)out;
        for (size_t i = 0u; i < sizeof(*out); ++i) destination[i] = source[i];
        freescope_amp_dmb();
        uint32_t after = ipc->wave_generation[index];
        if (before == after && (after & 1u) == 0u && index == ipc->wave_latest_idx) return 1;
    }
    return 0;
}

const volatile FreescopeAmpWaveSlot *freescope_amp_latest_wave(const volatile FreescopeAmpIpc *ipc)
{
    uint32_t index = ipc->wave_latest_idx;
    freescope_amp_dmb();
    if (index >= FREESCOPE_AMP_WAVE_SLOTS) return NULL;
    return &ipc->waves[index];
}

int freescope_amp_ui_publish(volatile FreescopeAmpIpc *ipc, const char *json, size_t len)
{
    if (ipc == NULL || json == NULL || len == 0u || len >= FREESCOPE_AMP_UI_JSON_BYTES) return 0;
    uint32_t generation = ipc->ui_gen;
    generation = (generation + 1u) | 1u;          /* odd: writer active */
    ipc->ui_gen = generation;
    freescope_amp_dmb();
    for (size_t i = 0u; i < len; ++i) ipc->ui_json[i] = json[i];
    ipc->ui_json[len] = '\0';
    ipc->ui_len = (uint32_t)len;
    freescope_amp_dmb();
    ipc->ui_gen = generation + 1u;                /* even: stable */
    freescope_amp_dmb();
    return 1;
}

size_t freescope_amp_ui_copy(const volatile FreescopeAmpIpc *ipc, char *out, size_t capacity, uint32_t *generation)
{
    if (ipc == NULL || out == NULL || capacity == 0u) return 0u;
    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        uint32_t before = ipc->ui_gen;
        if (before == 0u || (before & 1u) != 0u) continue;
        freescope_amp_dmb();
        size_t len = ipc->ui_len;
        if (len == 0u || len + 1u > capacity || len >= FREESCOPE_AMP_UI_JSON_BYTES) return 0u;
        for (size_t i = 0u; i < len; ++i) out[i] = ipc->ui_json[i];
        out[len] = '\0';
        freescope_amp_dmb();
        if (ipc->ui_gen == before) {
            if (generation != NULL) *generation = before;
            return len;
        }
    }
    return 0u;
}

int freescope_amp_spec_publish(volatile FreescopeAmpIpc *ipc, const FreescopeAmpSpectrum *spec)
{
    if (ipc == NULL || spec == NULL) return 0;
    uint32_t generation = ipc->spec_gen;
    generation = (generation + 1u) | 1u;
    ipc->spec_gen = generation;
    freescope_amp_dmb();
    const unsigned char *src = (const unsigned char *)spec;
    volatile unsigned char *dst = (volatile unsigned char *)&ipc->spectrum;
    for (size_t i = 0u; i < sizeof(*spec); ++i) dst[i] = src[i];
    freescope_amp_dmb();
    ipc->spec_gen = generation + 1u;
    freescope_amp_dmb();
    return 1;
}

int freescope_amp_spec_copy(const volatile FreescopeAmpIpc *ipc, FreescopeAmpSpectrum *out, uint32_t *generation)
{
    if (ipc == NULL || out == NULL) return 0;
    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        uint32_t before = ipc->spec_gen;
        if (before == 0u || (before & 1u) != 0u) continue;
        freescope_amp_dmb();
        const volatile unsigned char *src = (const volatile unsigned char *)&ipc->spectrum;
        unsigned char *dst = (unsigned char *)out;
        for (size_t i = 0u; i < sizeof(*out); ++i) dst[i] = src[i];
        freescope_amp_dmb();
        if (ipc->spec_gen == before) {
            if (generation != NULL) *generation = before;
            return 1;
        }
    }
    return 0;
}

int freescope_amp_ref_publish(volatile FreescopeAmpIpc *ipc, const FreescopeAmpRefSnapshot *ref)
{
    if (ipc == NULL || ref == NULL) return 0;
    uint32_t generation = ipc->ref_seq;
    generation = (generation + 1u) | 1u;
    ipc->ref_seq = generation;
    freescope_amp_dmb();
    const unsigned char *src = (const unsigned char *)ref;
    volatile unsigned char *dst = (volatile unsigned char *)&ipc->ref_snap;
    for (size_t i = 0u; i < sizeof(*ref); ++i) dst[i] = src[i];
    freescope_amp_dmb();
    ipc->ref_seq = generation + 1u;
    freescope_amp_dmb();
    return 1;
}

int freescope_amp_ref_copy(const volatile FreescopeAmpIpc *ipc, FreescopeAmpRefSnapshot *out, uint32_t *generation)
{
    if (ipc == NULL || out == NULL) return 0;
    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        uint32_t before = ipc->ref_seq;
        if (before == 0u || (before & 1u) != 0u) continue;
        freescope_amp_dmb();
        const volatile unsigned char *src = (const volatile unsigned char *)&ipc->ref_snap;
        unsigned char *dst = (unsigned char *)out;
        for (size_t i = 0u; i < sizeof(*out); ++i) dst[i] = src[i];
        freescope_amp_dmb();
        if (ipc->ref_seq == before) {
            if (generation != NULL) *generation = before;
            return 1;
        }
    }
    return 0;
}
