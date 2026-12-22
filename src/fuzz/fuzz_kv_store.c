#include "core/dyn-kv.h"
#include "core/kv/kv-int.h"
#include "core/kv/kv-man.h"

#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fs_die(int line)
{
    fprintf(stderr, "fuzz_kv_store: oracle failed at line %d\n", line);
    abort();
}

#define FS(c)                 \
    do {                      \
        if (!(c))             \
            fs_die(__LINE__); \
    } while (0)

typedef struct {
    const uint8_t* p;
    size_t n, at;
} fz_t;

static unsigned fz_u8(fz_t* z)
{
    return z->at < z->n ? z->p[z->at++] : 0u;
}

#define ST_KEYS 24

typedef struct {
    int set[ST_KEYS];
    unsigned stamp[ST_KEYS];
} map_t;

static size_t st_key(unsigned k, uint8_t* out)
{
    out[0] = (uint8_t)('a' + (k / 6));
    out[1] = (uint8_t)('0' + (k % 6));
    return 2;
}

static size_t st_val(unsigned k, unsigned stamp, uint8_t* out, size_t cap)
{
    size_t n = (k * 37u + stamp * 101u) % cap;
    for (size_t i = 0; i < n; i++)
        out[i] = (uint8_t)(k + stamp + i);
    return n;
}

static void st_check(kv_store_t* s, const map_t* m, unsigned k)
{
    uint8_t key[2], want[800];
    size_t klen = st_key(k, key), vlen = 0;
    const uint8_t* val = NULL;
    int rc = kv_store_get(s, key, klen, &val, &vlen);
    if (!m->set[k]) {
        FS(rc == KV_NOTFOUND);
        return;
    }
    FS(rc == KV_OK && vlen == st_val(k, m->stamp[k], want, sizeof want) && (!vlen || !memcmp(val, want, vlen)));
}

static void fz_rm_dir(const char* dir)
{
    DIR* d = opendir(dir);
    struct dirent* e;
    char path[256];
    if (!d)
        return;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        unlink(path);
    }
    closedir(d);
    rmdir(dir);
}

static void run_store_mode(fz_t* z, int disk)
{
    char dir[96];
    kv_store_opts_t o;
    kv_store_t* s = NULL;
    map_t m;
    unsigned stamp = 0, cfg = fz_u8(z);
    memset(&m, 0, sizeof m);
    memset(&o, 0, sizeof o);
    o.partition_size = KV_MIN_PART_SIZE;
    o.meta_partition_size = KV_MIN_META_PART_SIZE;
    o.create_if_missing = 1;
    o.flush_bytes = (cfg & 1u) ? 512u : 4096u;
    o.value_threshold = (cfg & 2u) ? 64u : 512u;
    o.l0_trigger = 2u;
    o.level_bytes = 2048u;
    o.level_mult = 2u;
    o.table_bytes = 2048u;
    o.background = 0;
    if (disk) {
        snprintf(dir, sizeof dir, "/tmp/kvfz_%d_%u", (int)getpid(), cfg);
        fz_rm_dir(dir);
        FS(kv_store_open(dir, &o, &s) == KV_OK);
    } else {
        FS(kv_store_open(NULL, &o, &s) == KV_OK);
    }
    for (unsigned step = 0; step < 60 && z->at < z->n; step++) {
        unsigned what = fz_u8(z) % 10u;
        if (what < 4) {
            kv_batch_t b;
            unsigned n = 1 + fz_u8(z) % 4u;
            kv_batch_init(&b);
            for (unsigned i = 0; i < n; i++) {
                uint8_t key[2], val[800];
                unsigned c = fz_u8(z);
                unsigned k = c % ST_KEYS;
                size_t klen = st_key(k, key);
                if (c >= 200) {
                    FS(kv_batch_del(&b, key, klen) == KV_OK);
                    m.set[k] = 0;
                } else {
                    size_t vlen = st_val(k, ++stamp, val, sizeof val);
                    FS(kv_batch_put(&b, key, klen, val, vlen) == KV_OK);
                    m.set[k] = 1;
                    m.stamp[k] = stamp;
                }
            }
            FS(kv_store_write(s, &b) == KV_OK);
            kv_batch_free(&b);
        } else if (what == 4) {
            unsigned a = fz_u8(z) % ST_KEYS, b_k = fz_u8(z) % ST_KEYS;
            uint8_t ka[2], kb[2];
            kv_batch_t b;
            if (a > b_k) {
                unsigned tmp = a;
                a = b_k;
                b_k = tmp;
            }
            st_key(a, ka);
            st_key(b_k, kb);
            kv_batch_init(&b);
            FS(kv_batch_del_range(&b, ka, 2, kb, 2) == KV_OK);
            FS(kv_store_write(s, &b) == KV_OK);
            kv_batch_free(&b);
            for (unsigned k = a; k < b_k; k++)
                m.set[k] = 0;
        } else if (what == 5) {
            FS(kv_store_flush(s) == KV_OK);
        } else if (what == 6) {
            FS(kv_store_compact(s) == KV_OK);
        } else if (what == 7 && disk) {
            FS(kv_store_persist(s, 0) == KV_OK);
            FS(kv_store_verify(s) == KV_OK);
            FS(kv_store_close(s) == KV_OK);
            FS(kv_store_open(dir, &o, &s) == KV_OK);
        } else {
            st_check(s, &m, fz_u8(z) % ST_KEYS);
        }
    }
    for (unsigned k = 0; k < ST_KEYS; k++)
        st_check(s, &m, k);
    FS(kv_store_close(s) == KV_OK);
    if (disk)
        fz_rm_dir(dir);
}

static void run_ver_mode(fz_t* z)
{
    kv_ver_t v;
    kv_ver_init(&v);
    for (unsigned step = 0; step < 50 && z->at < z->n; step++) {
        unsigned what = fz_u8(z) % 4u;
        if (what == 0) {
            kv_tab_t t;
            uint8_t lo = (uint8_t)('a' + (fz_u8(z) % 20u));
            uint8_t hi = (uint8_t)(lo + (fz_u8(z) % 4u));
            memset(&t, 0, sizeof t);
            t.num = v.next_num++;
            t.level = fz_u8(z) % KV_LEVELS;
            t.entries = 1u + fz_u8(z);
            t.bytes = 64u + fz_u8(z);
            t.max_seq = 1u + step;
            t.lo = 1;
            t.hi = 1;
            t.key = (uint8_t*)malloc(3);
            FS(t.key != NULL);
            t.key[0] = lo;
            t.key[1] = hi;
            t.key[2] = 0;
            if (kv_ver_insert_tab(&v, &t) != KV_OK)
                free(t.key);
        } else if (what == 1) {
            kv_vslab_ent_t e;
            memset(&e, 0, sizeof e);
            e.num = 1u + (fz_u8(z) % 16u);
            e.total_bytes = 1000u;
            e.live_bytes = 500u;
            e.total_count = 10u;
            e.live_count = 5u;
            (void)kv_ver_add_vslab(&v, &e);
            (void)kv_ver_find_vslab(&v, e.num);
        } else if (what == 2) {
            uint8_t a = (uint8_t)('a' + (fz_u8(z) % 20u));
            uint8_t b = (uint8_t)('a' + (fz_u8(z) % 20u));
            FS(kv_ver_add_rtomb(&v, &a, 1, &b, 1, 1u + step) == KV_OK);
            (void)kv_ver_rtomb_max_seq(v.rtombs, v.nrtombs, &a, 1, UINT64_MAX);
        } else {
            (void)kv_ver_remove_tab(&v, 1u + (fz_u8(z) % 16u), NULL);
            kv_ver_remove_vslab(&v, 1u + (fz_u8(z) % 16u));
        }
    }
    kv_ver_free(&v);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_t z = { data, size, 0 };
    unsigned mode;
    if (!size || size > 4096)
        return 0;
    mode = fz_u8(&z) & 3u;
    if (mode == 0)
        run_ver_mode(&z);
    else if (mode == 1)
        run_store_mode(&z, 0);
    else if (mode == 2)
        run_store_mode(&z, 1);
    else {
        // Hostile batch decoding
        size_t at = 0;
        kv_op_t op;
        int r;
        while ((r = kv_batch_next(data + 1, size - 1, &at, &op)) > 0) {
            FS(op.type == KV_OP_PUT || op.type == KV_OP_DEL || op.type == KV_OP_DELRANGE);
        }
        FS(r == 0 || r == -1);
    }
    return 0;
}
