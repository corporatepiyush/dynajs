#include "sketchk_model.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FS_TEXT 256u
#define FS_BASE 64u
#define FS_N 17000u
#define FS_W 96u
#define FS_MH_N 2048u
#define FS_MH_WORK (DYN_SK_MAX_HASHES * 2u + 1600u)

static void fs_fail(const char* why)
{
    fprintf(stderr, "fuzz_sketchk oracle: %s\n", why);
    abort();
}

typedef struct {
    skm_list_t got;
    size_t calls, stop_at;
} fs_sink_t;

static int fs_take(void* ctx, const uint64_t* h, size_t n)
{
    fs_sink_t* s = ctx;
    size_t i;
    if (n > DYN_SK_BATCH || (s->stop_at && s->calls >= s->stop_at))
        fs_fail("batch over the limit or call after stop");
    s->calls++;
    for (i = 0; i < n; i++)
        skm_push(&s->got, h[i]);
    return s->calls == s->stop_at;
}

static void fs_features(const uint8_t* data, size_t size)
{
    static skm_list_t want;
    static fs_sink_t k;
    dyn_sk_featopt_t o;
    const uint8_t* text = data + 8;
    size_t n = size - 8 < FS_TEXT ? size - 8 : FS_TEXT;
    int rc;
    o.unit = data[1] & 1;
    o.size = 1 + (data[2] & 0x80 ? data[2] % DYN_SK_MAX_SHINGLE : data[2] % 4u);
    o.chunk = data[3];
    o.seed = data[4];
    skm_features(text, n, o.unit, o.size, o.seed, &want);
    k.got.n = 0;
    k.calls = 0;
    k.stop_at = data[5];
    rc = dyn_sk_features(text, n, &o, fs_take, &k);
    if (k.stop_at && k.calls == k.stop_at) {
        if (rc != DYN_SK_STOP || k.got.n > want.n || (k.got.n && memcmp(k.got.h, want.h, k.got.n * 8)))
            fs_fail("stopped run is not a prefix");
        return;
    }
    if (rc != DYN_SK_OK || k.got.n != want.n || (want.n && memcmp(k.got.h, want.h, want.n * 8)))
        fs_fail("features differ from the model");
}

static void fs_counts(const uint8_t* data, size_t size)
{
    static uint64_t base[FS_BASE], h[FS_N];
    uint64_t want[64], part[64], got[64], v = 0;
    const dyn_sk_kern_t* kern;
    size_t nb = (size - 8) / 8 < FS_BASE ? (size - 8) / 8 : FS_BASE, n, i;
    unsigned b, k;
    if (!nb)
        return;
    memcpy(base, data + 8, nb * 8);
    n = data[1] | (size_t)data[2] << 8;
    n %= (data[3] & 63) ? 300 : FS_N;
    for (i = 0; i < n; i += nb)
        memcpy(h + i, base, (n - i < nb ? n - i : nb) * 8);
    skm_counts(base, nb, part);
    skm_counts(base, n % nb, want);
    for (b = 0; b < 64; b++)
        want[b] += part[b] * (n / nb);
    for (b = 0; b < 64; b++)
        v |= (uint64_t)(want[b] > n - want[b]) << b;
    for (k = 0; (kern = dyn_sk_kernel(k)) != NULL; k++) {
        dyn_sk_simhash_t st;
        size_t at = 0;
        unsigned step = 0;
        for (b = 0; b < 64; b++)
            got[b] = b;
        kern->count(h, n, got);
        for (b = 0; b < 64; b++)
            if (got[b] != want[b] + b)
                fs_fail("kernel counts");
        dyn_sk_simhash_init(&st, kern);
        while (at < n) {
            size_t m = data[4 + step % 4] + 1u;
            if (n > 1000)
                m *= 37;
            step++;
            if (m > n - at)
                m = n - at;
            dyn_sk_simhash_add(&st, h + at, m);
            at += m;
        }
        dyn_sk_simhash_counts(&st, got);
        if (memcmp(got, want, sizeof want) || dyn_sk_simhash_value(&st) != v)
            fs_fail("streamed counts");
    }
    if (dyn_sk_simhash_of(h, NULL, n) != v)
        fs_fail("one-shot value");
}

static void fs_weighted(const uint8_t* data, size_t size)
{
    uint64_t h[FS_W];
    int32_t w[FS_W];
    size_t n = (size - 8) / 12 < FS_W ? (size - 8) / 12 : FS_W, i;
    for (i = 0; i < n; i++) {
        memcpy(&h[i], data + 8 + 12 * i, 8);
        memcpy(&w[i], data + 16 + 12 * i, 4);
        if (data[1] & 1)
            w[i] %= 3;
    }
    {
        dyn_sk_wsimhash_t st;
        size_t cut = n ? data[2] % (n + 1) : 0;
        dyn_sk_wsimhash_init(&st);
        dyn_sk_wsimhash_add(&st, h, w, cut);
        dyn_sk_wsimhash_add(&st, h + cut, w + cut, n - cut);
        if (dyn_sk_wsimhash_value(&st) != skm_simhash(h, w, n))
            fs_fail("weighted split value");
    }
    if (dyn_sk_simhash_of(h, w, n) != skm_simhash(h, w, n))
        fs_fail("weighted value");
}

static void fs_minhash(const uint8_t* data, size_t size)
{
    static uint64_t h[FS_MH_N], work[FS_MH_WORK];
    static uint32_t got[DYN_SK_MAX_HASHES], want[DYN_SK_MAX_HASHES];
    dyn_sk_minhash_t st;
    unsigned k = data[1] == 255 ? 512u : data[1] >= 240 ? 64u + 8u * (data[1] - 240u) : 1u + data[1] % 24u;
    size_t n = (size_t)data[2] | (size_t)(data[3] & 7u) << 8, nb = (size - 8) / 8 < 64 ? (size - 8) / 8 : 64, distinct, at = 0, i;
    uint64_t seed = data[5], salt = 0;
    unsigned step = 0, mid = data[7];
    int thrash = data[0] % 6 == 5;
    if ((data[3] & 0xF8u) != 0xF8u || (data[6] & 7u) != 1u)
        n %= 32;
    if (k > 24)
        n %= k > 200 ? 8 : 32;
    distinct = data[4] < 200 ? 1u + data[4] : data[4] < 240 ? 400u + 8u * data[4] : FS_MH_N;
    if (nb)
        memcpy(&salt, data + 8, 8);
    for (i = 0; i < n; i++) {
        uint64_t id = (i * (1u + data[6]) + (i >> 3)) % distinct;
        if (id < nb)
            memcpy(&h[i], data + 8 + 8 * id, 8);
        else
            h[i] = skm_mix(salt + id);
        if (thrash)
            h[i] = skm_unmix((id << 8) | (data[6] & 3u)) ^ skm_seedmix(seed);
    }
    if (dyn_sk_minhash_bytes(k) > sizeof work || dyn_sk_minhash_init(&st, k, seed, work) != DYN_SK_OK)
        fs_fail("minhash init");
    while (at < n) {
        size_t m = size > 8 ? data[8 + step % (size - 8)] + 1u : data[6] + 1u;
        step++;
        if (m > n - at)
            m = n - at;
        dyn_sk_minhash_add(&st, h + at, m);
        at += m;
        if (mid < 8 && step == mid) {
            dyn_sk_minhash_get(&st, got);
            skm_minhash(h, at, k, seed, want);
            if (memcmp(got, want, k * sizeof *got))
                fs_fail("minhash mid-stream");
        }
    }
    dyn_sk_minhash_get(&st, got);
    skm_minhash(h, n, k, seed, want);
    if (memcmp(got, want, k * sizeof *got))
        fs_fail("minhash differs from the model");
    if (n && dyn_sk_minhash_jaccard(got, want, k) != 1.0)
        fs_fail("minhash self similarity");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size < 8)
        return 0;
    switch (data[0] % 6) {
    case 0:
    case 1:
        fs_features(data, size);
        break;
    case 2:
        fs_counts(data, size);
        break;
    case 3:
        fs_weighted(data, size);
        break;
    default:
        fs_minhash(data, size);
        break;
    }
    return 0;
}
