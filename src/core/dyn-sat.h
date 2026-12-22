#ifndef DYN_SAT_H
#define DYN_SAT_H

#include <stddef.h>
#include <stdint.h>

/* Allocation sizes: a result that does not fit becomes DYN_SAT_MAX, which no
   allocator serves, so the caller's out-of-memory path reports the overflow. */
#define DYN_SAT_MAX (SIZE_MAX / 2)

/* a * b, saturating at DYN_SAT_MAX. */
static inline size_t dyn_sat_mul(size_t a, size_t b)
{
    size_t r;
    return __builtin_mul_overflow(a, b, &r) || r > DYN_SAT_MAX ? DYN_SAT_MAX : r;
}

/* a + b, saturating at DYN_SAT_MAX. */
static inline size_t dyn_sat_add(size_t a, size_t b)
{
    size_t r;
    return __builtin_add_overflow(a, b, &r) || r > DYN_SAT_MAX ? DYN_SAT_MAX : r;
}

/* a * b * c, saturating at DYN_SAT_MAX. */
static inline size_t dyn_sat_mul3(size_t a, size_t b, size_t c)
{
    return dyn_sat_mul(dyn_sat_mul(a, b), c);
}

/* a * b + c, saturating at DYN_SAT_MAX. */
static inline size_t dyn_sat_mla(size_t a, size_t b, size_t c)
{
    return dyn_sat_add(dyn_sat_mul(a, b), c);
}

/* Next capacity: 2 * cap (first, at least 1, when cap is 0), doubled until it
   holds need; saturates at DYN_SAT_MAX. */
static inline size_t dyn_sat_grow(size_t cap, size_t need, size_t first)
{
    size_t n = cap ? dyn_sat_mul(cap, 2) : !first ? 1 : first < DYN_SAT_MAX ? first : DYN_SAT_MAX;
    while (n < need && n < DYN_SAT_MAX)
        n = dyn_sat_mul(n, 2);
    return n;
}

/* Offset after an snprintf that returned r at offset o of a cap-byte buffer:
   clamped to cap - 1 (the terminator) and unchanged when r < 0. */
static inline size_t dyn_snp_adv(size_t o, size_t cap, int r)
{
    size_t room = cap ? cap - 1 : 0;
    if (o >= room || r < 0)
        return o < room ? o : room;
    return (size_t)r > room - o ? room : o + (size_t)r;
}

#endif
