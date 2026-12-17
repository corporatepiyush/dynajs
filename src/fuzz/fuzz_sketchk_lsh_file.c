#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sketchk/sketchk-lsh-file.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FF_ITEMS 24u
#define FF_K 12u

typedef struct {
    const uint8_t* p;
    size_t n, i;
} ff_t;

static void ff_fail(const char* why)
{
    fprintf(stderr, "fuzz_sketchk_lsh_file oracle: %s\n", why);
    abort();
}

static unsigned ff_byte(ff_t* f)
{
    return f->i < f->n ? f->p[f->i++] : 0;
}

static void ff_sig(unsigned pick, unsigned k, uint32_t* sig)
{
    unsigned i;
    for (i = 0; i < k; i++)
        sig[i] = (pick >> (i % 6)) & 1u ? pick : i;
}

static void ff_roundtrip(dyn_lsh_t* L, const uint8_t* img, size_t len, int exact)
{
    dyn_lsh_pack_t pk;
    uint8_t* out = NULL;
    size_t n = 0, i;
    if (dyn_lsh_pack(L, &pk) || dyn_persist_w_image(&pk.w, &out, &n))
        ff_fail("pack");
    for (i = 0; i < L->live; i++)
        if (!dyn_lsh_has(L, pk.id[i]))
            ff_fail("a packed id is not stored");
    if (exact && (n != len || memcmp(out, img, n)))
        ff_fail("a loaded image packs to other bytes");
    dyn_lsh_pack_free(&pk);
    free(out);
}

static int ff_load(const uint8_t* img, size_t len, dyn_lsh_t* L)
{
    dyn_persist_r r;
    dyn_persist_err e;
    const char* why = NULL;
    uint8_t* copy = (uint8_t*)malloc(len ? len : 1);
    int rc = -100;
    if (!copy)
        abort();
    if (len)
        memcpy(copy, img, len);
    memset(L, 0, sizeof *L);
    memset(&r, 0, sizeof r);
    if (!dyn_persist_validate(copy, len, 0, DYN_LSH_PERSIST_TYPE, &r, &e)) {
        rc = dyn_lsh_unpack(L, &r, NULL, &why, NULL, NULL);
        if (rc == DYN_SK_E_ARG && !why)
            ff_fail("a rejected file names no reason");
        dyn_persist_r_clear(&r);
    }
    free(copy);
    return rc;
}

static void ff_forged(ff_t* f)
{
    static uint64_t id[FF_ITEMS], key[FF_ITEMS * FF_K];
    static uint32_t sig[FF_K], q[FF_K];
    uint64_t par[8] = { DYN_LSH_PERSIST_FORMAT, DYN_LSH_BAND_HASH, 0, 0, 0, 0, 0, 0 }, count, k, bands, rows;
    unsigned i, j, b, n, bad = ff_byte(f), valid = 1;
    static const uint64_t nil = 0;
    dyn_persist_w w;
    dyn_lsh_t L, probe;
    dyn_lsh_ids_t out = { NULL, 0, 0 };
    dyn_ds_mem mem;
    uint8_t* img = NULL;
    size_t len = 0, nid, nkey;
    int rc;
    k = 1 + ff_byte(f) % FF_K;
    bands = 1 + ff_byte(f) % k;
    rows = 1 + ff_byte(f) % (k / bands);
    par[2] = k;
    par[3] = bands;
    par[4] = rows;
    par[5] = ff_byte(f);
    n = ff_byte(f) % (FF_ITEMS + 1);
    count = n;
    if (dyn_lsh_init(&probe, (unsigned)k, (unsigned)bands, (unsigned)rows, par[5], NULL))
        ff_fail("probe init");
    for (i = 0; i < n; i++) {
        unsigned t = ff_byte(f);
        id[i] = t % 8 == 0 ? UINT64_MAX - (t >> 3) % 3 : t % 48;
        ff_sig(ff_byte(f) % 16, (unsigned)k, sig);
        for (b = 0; b < bands; b++)
            key[i * bands + b] = ff_byte(f) % 8 ? dyn_lsh_band_key(&probe, sig, b) : ff_byte(f);
        valid &= id[i] != UINT64_MAX;
        for (j = 0; j < i; j++)
            valid &= id[j] != id[i];
    }
    nid = n;
    nkey = (size_t)n * bands;
    if (bad % 3 == 0) {
        unsigned at = ff_byte(f) % 11;
        uint64_t v = ff_byte(f);
        v = ff_byte(f) & 1 ? v : v << 32 | v;
        if (at < 8)
            par[at] = v;
        else if (at == 8)
            count = v;
        else if (at == 9 && nid)
            nid--;
        else if (at == 10 && nkey)
            nkey--;
    }
    valid &= par[0] == 1 && par[1] == 1 && !par[6] && !par[7] && par[2] >= 1 && par[2] <= DYN_SK_MAX_HASHES && par[3] >= 1 && par[3] <= par[2];
    valid = valid && par[4] >= 1 && par[4] <= par[2] / par[3] && count == n && nid == n && (uint64_t)nkey == count * par[3];
    dyn_persist_w_init(&w);
    (void)dyn_persist_w_begin(&w, DYN_LSH_PERSIST_TYPE, count);
    for (i = 0; i < 8; i++)
        dyn_persist_w_param(&w, i, par[i]);
    (void)dyn_persist_w_ref(&w, 1, 0, 8, 0, nid ? id : &nil, nid * 8);
    (void)dyn_persist_w_ref(&w, 2, 0, 8, 0, nkey ? key : &nil, nkey * 8);
    w.lineage = 0x31764853486E694Dull;
    w.gen = 0;
    if (dyn_persist_w_image(&w, &img, &len))
        ff_fail("forge");
    rc = ff_load(img, len, &L);
    if ((rc == 0) != (valid != 0))
        ff_fail(valid ? "a well-formed file is rejected" : "a malformed file loads");
    if (!rc) {
        mem = L.mem;
        if (L.live != n)
            ff_fail("size after load");
        ff_roundtrip(&L, img, len, 1);
        if (L.bands == bands && L.rows == rows && L.k == k && L.seed == probe.seed) {
            ff_sig(ff_byte(f) % 16, (unsigned)k, q);
            if (dyn_lsh_query(&L, q, &out, &mem))
                ff_fail("query");
            for (i = 0; i < n; i++) {
                int want = 0, got = 0;
                size_t at;
                for (b = 0; b < bands; b++)
                    want |= key[i * bands + b] == dyn_lsh_band_key(&probe, q, b);
                for (at = 0; at < out.n; at++)
                    got |= out.v[at] == id[i];
                if (got != want)
                    ff_fail("query differs from the keys in the file");
            }
            free(out.v);
        }
        for (i = 0; i < n; i += 2)
            if (!dyn_lsh_remove(&L, id[i]))
                ff_fail("remove after load");
        ff_roundtrip(&L, NULL, 0, 0);
        dyn_lsh_free(&L);
    }
    dyn_lsh_free(&probe);
    dyn_persist_w_free(&w);
    free(img);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    ff_t f = { data, size, 0 };
    if (ff_byte(&f) & 1) {
        ff_forged(&f);
    } else if (size > 1) {
        dyn_lsh_t L;
        if (!ff_load(data + 1, size - 1, &L)) {
            ff_roundtrip(&L, NULL, 0, 0);
            dyn_lsh_free(&L);
        }
    }
    return 0;
}
