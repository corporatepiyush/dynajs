#ifndef DYN_ULID_H
#define DYN_ULID_H

#include <stdbool.h>
#include <stdint.h>

typedef struct DynUlidMono {
    bool set;
    uint64_t ms;
    uint64_t hi;
    uint16_t lo;
} DynUlidMono;

__attribute__((warn_unused_result)) static inline int dyn_ulid_mono_next(DynUlidMono* st, uint64_t ms,
    const uint8_t rnd[10], uint8_t out[16])
{
    uint64_t hi = 0;
    uint32_t lo;
    int i;

    if (st->set && ms < st->ms)
        ms = st->ms;
    if (st->set && ms == st->ms) {
        hi = st->hi;
        lo = (uint32_t)st->lo + 1u;
        if (lo > 0xFFFFu) {
            if (hi == UINT64_MAX)
                return -1;
            lo = 0;
            hi++;
        }
    } else {
        for (i = 0; i < 8; i++)
            hi = (hi << 8) | rnd[i];
        lo = ((uint32_t)rnd[8] << 8) | rnd[9];
    }
    st->set = true;
    st->ms = ms;
    st->hi = hi;
    st->lo = (uint16_t)lo;
    for (i = 0; i < 6; i++)
        out[i] = (uint8_t)(ms >> (40 - 8 * i));
    for (i = 0; i < 8; i++)
        out[6 + i] = (uint8_t)(hi >> (56 - 8 * i));
    out[14] = (uint8_t)(lo >> 8);
    out[15] = (uint8_t)lo;
    return 0;
}

#endif
