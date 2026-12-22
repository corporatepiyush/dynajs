#ifndef DYN_TOKBUCKET_H
#define DYN_TOKBUCKET_H

#include <stdint.h>

/* Token-bucket arithmetic, in thousandths of a token: rate tokens per second is rate units per millisecond. */
#define DYN_TB_SCALE 1000

/* Tokens at now_ms; needs 0 <= tokens <= burst <= 2^61 and rate > 0. A clock that stepped back adds nothing. */
static inline int64_t dyn_tb_refill(int64_t tokens, int64_t burst, uint32_t rate, uint64_t last_ms, uint64_t now_ms)
{
    if (now_ms > last_ms) {
        uint64_t cap_ms = (uint64_t)(burst / rate) + 2;
        uint64_t dt = now_ms - last_ms;
        tokens += dt >= cap_ms ? burst : (int64_t)(dt * (uint64_t)rate);
        if (tokens > burst)
            tokens = burst;
    }
    return tokens;
}

/* Takes cost whole tokens (cost >= 0) when the bucket holds them and returns 1, else leaves it and returns 0. */
static inline int dyn_tb_take(int64_t* tokens, int64_t burst, int64_t cost)
{
    if (cost > burst / DYN_TB_SCALE || *tokens < cost * DYN_TB_SCALE)
        return 0;
    *tokens -= cost * DYN_TB_SCALE;
    return 1;
}

/* Milliseconds until the bucket holds `need`, rounded up; 0 when it does already. */
static inline uint64_t dyn_tb_wait_ms(int64_t tokens, uint32_t rate, int64_t need)
{
    return tokens >= need ? 0 : ((uint64_t)(need - tokens) + rate - 1) / rate;
}

#endif
