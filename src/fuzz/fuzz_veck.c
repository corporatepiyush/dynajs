#include "veck_model.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_MAX_DIM 12u
#define FZ_MAX_K 32u
#define FZ_MAX_N 810u
#define FZ_HEAD 9u

typedef struct {
    int calls, stop;
} fz_poll;

static float fz_x[FZ_MAX_N * FZ_MAX_DIM], fz_cent[FZ_MAX_K * FZ_MAX_DIM], fz_ref[FZ_MAX_K * FZ_MAX_DIM];
static uint32_t fz_rows[FZ_MAX_N], fz_got[FZ_MAX_N], fz_want[FZ_MAX_N];

static int fz_stop(void* ud)
{
    fz_poll* s = (fz_poll*)ud;
    return ++s->calls == s->stop;
}

static float fz_value(const uint8_t* p, size_t n, size_t* at, unsigned mode)
{
    uint8_t b[4] = { 0 };
    uint32_t i, u;
    float f;
    for (i = 0; i < (mode == 2 ? 4u : 1u); i++, (*at)++)
        b[i] = n ? p[*at % n] : 0;
    if (mode == 0)
        return (float)(b[0] % 3);
    if (mode == 3)
        return (float)((int)(b[0] % 3) - 1) * DYN_VKM_MAX_ABS;
    if (mode == 1)
        return (float)(int8_t)b[0] / 16.0f;
    memcpy(&u, b, 4);
    memcpy(&f, &u, 4);
    return f;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    dyn_vkm_params_t p;
    fz_poll poll;
    uint32_t n, i, j, nx;
    unsigned mode;
    size_t at = FZ_HEAD, cells;
    int bad = 0, rc, use_rows, big, passes = 0;
    if (size < FZ_HEAD)
        return 0;
    memset(&p, 0, sizeof p);
    big = (data[4] & 12) == 12;
    p.dim = 1 + data[0] % (big ? 3u : FZ_MAX_DIM);
    p.k = 1 + data[1] % (big ? 8u : FZ_MAX_K);
    n = p.k + (big ? data[2] * 3u : data[2] % 80u);
    p.niter = 1 + data[3] % (big ? 3u : 12u);
    p.spherical = data[4] & 1;
    use_rows = (data[4] >> 1) & 1;
    mode = data[5] % 4;
    p.seed = data[6];
    nx = use_rows ? 1 + data[7] % n : n;
    poll.calls = 0;
    poll.stop = data[8] % 16;
    p.poll = fz_stop;
    p.ud = &poll;
    cells = (size_t)p.k * p.dim;
    for (i = 0; i < nx * p.dim; i++)
        fz_x[i] = fz_value(data, size, &at, mode);
    for (i = 0; i < n; i++)
        fz_rows[i] = use_rows ? (uint32_t)data[(at + i) % size] % nx : i;
    for (i = 0; i < n; i++)
        for (j = 0; j < p.dim; j++)
            bad |= !(fabsf(fz_x[(size_t)fz_rows[i] * p.dim + j]) <= DYN_VKM_MAX_ABS);
    if (!bad)
        passes = vkm_ref_train(&p, fz_x, fz_rows, n, fz_ref, fz_want, NULL);
    for (p.threads = 1; p.threads <= (data[6] % 4 ? 1u : 3u); p.threads += 2) {
        int interrupted = !bad && poll.stop && poll.stop <= passes;
        for (i = 0; i < FZ_MAX_K * FZ_MAX_DIM; i++)
            fz_cent[i] = -77.0f;
        memset(fz_got, 0xAB, sizeof fz_got);
        poll.calls = 0;
        rc = dyn_vkm_train(&p, fz_x, use_rows ? fz_rows : NULL, n, fz_cent, fz_got);
        if (rc != (bad ? DYN_VKM_ERANGE : interrupted ? DYN_VKM_EINTR : DYN_VKM_OK))
            abort();
        if (poll.calls != (bad ? 0 : interrupted ? poll.stop : passes))
            abort();
        for (i = rc ? 0 : (uint32_t)cells; i < FZ_MAX_K * FZ_MAX_DIM; i++)
            if (fz_cent[i] != -77.0f)
                abort();
        for (i = rc ? 0 : n; i < FZ_MAX_N; i++)
            if (fz_got[i] != 0xABABABABu)
                abort();
        for (i = 0; !rc && i < cells; i++)
            if (!(fabsf(fz_cent[i]) <= DYN_VKM_MAX_ABS))
                abort();
        if (!rc && (memcmp(fz_cent, fz_ref, cells * sizeof(float)) || memcmp(fz_got, fz_want, n * sizeof(uint32_t))))
            abort();
    }
    return 0;
}
