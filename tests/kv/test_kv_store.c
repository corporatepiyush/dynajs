/* dyna:kv Wave 1: No-WAL Partitioned MMap Store, Dual-Slot A/B meta.kv, Value Separation, delRange, MVCC, Concurrency. */
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../lib/dyn-fuzzkit.h"
#include "core/dyn-kv.h"
#include "core/kv/kv-int.h"
#include "core/kv/kv-man.h"

#undef malloc
#undef calloc
#undef realloc

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static _Atomic long oom_at = -1, oom_seen;

static int oom_hit(void)
{
    return atomic_fetch_add(&oom_seen, 1) == atomic_load(&oom_at);
}

void* kv_t_malloc(size_t n)
{
    return oom_hit() ? NULL : malloc(n);
}

void* kv_t_calloc(size_t a, size_t b)
{
    return oom_hit() ? NULL : calloc(a, b);
}

void* kv_t_realloc(void* p, size_t n)
{
    return oom_hit() ? NULL : realloc(p, n);
}

static void rm_dir_all(const char* dir)
{
    DIR* d;
    struct dirent* e;
    char path[512];
    (void)chmod(dir, 0755);
    d = opendir(dir);
    while (d && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        (void)chmod(path, 0644);
        unlink(path);
    }
    if (d)
        closedir(d);
    rmdir(dir);
}

static void test_compare(void)
{
    static uint8_t a[200], b[200];
    fk_rng_t r = { fk_seed };
    fk_case = "compare";
    for (int i = 0; i < 100000; i++) {
        size_t an = fk_below(&r, i % 9 ? 40 : 200), bn = fk_chance(&r, 50) ? an : fk_below(&r, 40);
        size_t min = an < bn ? an : bn;
        int want, got;
        for (size_t j = 0; j < 200; j++)
            a[j] = b[j] = (uint8_t)(j % 3 * 127u);
        for (size_t j = 0; j < 3; j++)
            a[fk_below(&r, 40)] = b[fk_below(&r, 40)] = (uint8_t)fk_next(&r);
        if (min && fk_chance(&r, 70))
            b[fk_below(&r, (uint32_t)min)] ^= (uint8_t)(1u + fk_below(&r, 255));
        want = min ? memcmp(a, b, min) : 0;
        want = want ? (want > 0) - (want < 0) : (an > bn) - (an < bn);
        got = kv_cmp(a, an, b, bn);
        FK_CHECK((got > 0) - (got < 0) == want, "compare %zu %zu: %d want %d", an, bn, got, want);
    }
}

static void test_mem_filter(void)
{
    kv_mem_t* m = kv_mem_new(777u);
    int pass = 0, held = 0;
    fk_case = "mem-filter";
    FK_CHECK(kv_mem_may_hold(m, 12345), "empty memtable passes all");
    for (int i = 0; i < 4000; i++) {
        kv_op_t op = { KV_OP_PUT, (const uint8_t*)&i, sizeof i, NULL, 0 };
        uint32_t ref = kv_mem_alloc(m, (uint64_t)i + 1u, &op);
        FK_CHECK(ref != 0, "alloc %d", i);
        kv_mem_link(m, ref);
    }
    for (int i = 0; i < 40000; i++) {
        int may = kv_mem_may_hold(m, kv_sst_hash(&i, sizeof i, KV_SST_SEED));
        if (i < 4000)
            held += may;
        else
            pass += may;
    }
    FK_CHECK(held == 4000, "held %d", held);
    FK_CHECK(pass < 36000 / 20, "fp %d of 36000", pass);
    kv_mem_free(m);
}

static void test_memory_mode(void)
{
    kv_store_t* s = NULL;
    kv_store_opts_t o;
    kv_batch_t b;
    kv_snap_t* snap = NULL;
    kv_store_info_t info1, info2;
    const uint8_t* val = NULL;
    size_t vlen = 0;
    fk_case = "memory-mode";
    memset(&o, 0, sizeof o);
    FK_CHECK(kv_store_open(NULL, &o, &s) == KV_OK, "open memory");
    kv_batch_init(&b);
    for (int i = 0; i < 200; i++) {
        char k[16], v[128];
        int kn = snprintf(k, sizeof k, "k%04d", i);
        int vn = snprintf(v, sizeof v, "v%04d-payload-xxxxxxxxxxxxxxxxxxxxxxxxxxxx", i);
        FK_CHECK(kv_batch_put(&b, k, (size_t)kn, v, (size_t)vn) == KV_OK, "put");
    }
    FK_CHECK(kv_store_write(s, &b) == KV_OK, "write");
    kv_batch_clear(&b);
    FK_CHECK(kv_store_snap(s, &snap) == KV_OK, "snap");
    // Delete [k0050, k0150)
    FK_CHECK(kv_batch_del_range(&b, "k0050", 5, "k0150", 5) == KV_OK && kv_store_write(s, &b) == KV_OK, "delRange");
    FK_CHECK(kv_store_get(s, "k0075", 5, &val, &vlen) == KV_NOTFOUND, "live hidden");
    FK_CHECK(kv_store_get_at(s, "k0075", 5, kv_snap_seq(snap), &val, &vlen) == KV_OK, "snap sees k0075");
    kv_store_info(s, &info1);
    kv_store_unsnap(s, snap);
    FK_CHECK(kv_store_compact(s) == KV_OK, "compact mem");
    kv_store_info(s, &info2);
    FK_CHECK(!info2.is_disk && info2.range_tombstones == 0 && info2.mem_bytes < info1.mem_bytes,
        "mem compact reclaimed: %zu -> %zu", info1.mem_bytes, info2.mem_bytes);
    FK_CHECK(kv_store_get(s, "k0049", 5, &val, &vlen) == KV_OK, "k0049 kept");
    FK_CHECK(kv_store_get(s, "k0050", 5, &val, &vlen) == KV_NOTFOUND, "k0050 gone");
    FK_CHECK(kv_store_get(s, "k0150", 5, &val, &vlen) == KV_OK, "k0150 kept");
    kv_batch_free(&b);
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
}

static void test_disk_lifecycle(const char* root)
{
    static const uint32_t pss[] = { 65536u, 262144u };
    static const uint32_t mpss[] = { 16384u, 65536u };
    fk_case = "disk-lifecycle";
    for (int ci = 0; ci < 2; ci++) {
        char dir[160];
        kv_store_opts_t o;
        kv_store_t* s = NULL;
        kv_batch_t b;
        kv_store_info_t st1, st2;
        uint8_t big[4096];
        const uint8_t* val = NULL;
        size_t vlen = 0;
        snprintf(dir, sizeof dir, "%s/disk_%d", root, ci);
        rm_dir_all(dir);
        memset(&o, 0, sizeof o);
        o.partition_size = pss[ci];
        o.meta_partition_size = mpss[ci];
        o.create_if_missing = 1;
        o.flush_bytes = 32768u;
        o.value_threshold = 512u;
        o.l0_trigger = 2u;
        o.background = ci; // test both sync (0) and 2-thread bg (1)
        FK_CHECK(kv_store_open(dir, &o, &s) == KV_OK, "open %d", ci);
        kv_batch_init(&b);
        for (int i = 0; i < 160; i++) {
            char k[16];
            int kn = snprintf(k, sizeof k, "L%04d", i);
            memset(big, (uint8_t)(i & 0xff), sizeof big);
            FK_CHECK(kv_batch_put(&b, k, (size_t)kn, big, sizeof big) == KV_OK, "put big");
            if ((i & 15) == 15) {
                FK_CHECK(kv_store_write(s, &b) == KV_OK, "write");
                kv_batch_clear(&b);
            }
        }
        FK_CHECK(kv_store_persist(s, 0) == KV_OK, "persist 1");
        kv_store_info(s, &st1);
        FK_CHECK(st1.vslabs >= 1 && st1.vslab_live_bytes == 160u * sizeof big, "vslabs live %llu",
            (unsigned long long)st1.vslab_live_bytes);
        // Delete 50% of large keys and compact -> reclaims disk + vslabs!
        for (int i = 0; i < 160; i += 2) {
            char k[16];
            int kn = snprintf(k, sizeof k, "L%04d", i);
            FK_CHECK(kv_batch_del(&b, k, (size_t)kn) == KV_OK, "del");
        }
        FK_CHECK(kv_store_write(s, &b) == KV_OK, "write dels");
        kv_batch_clear(&b);
        FK_CHECK(kv_store_compact(s) == KV_OK, "compact");
        FK_CHECK(kv_store_persist(s, 1) == KV_OK, "persist full");
        FK_CHECK(kv_store_verify(s) == KV_OK, "verify");
        kv_store_info(s, &st2);
        FK_CHECK(st2.vslab_live_bytes == 80u * sizeof big && st2.disk_bytes < st1.disk_bytes * 72 / 100,
            "reclaimed %llu -> %llu", (unsigned long long)st1.disk_bytes, (unsigned long long)st2.disk_bytes);
        kv_store_evict_cold(s);
        FK_CHECK(kv_store_close(s) == KV_OK, "close");
        // Reopen with 0 (adopt persisted partition sizes)
        memset(&o, 0, sizeof o);
        o.create_if_missing = 1;
        o.background = 1;
        FK_CHECK(kv_store_open(dir, &o, &s) == KV_OK, "reopen");
        FK_CHECK(kv_store_verify(s) == KV_OK, "verify reopened");
        for (int i = 0; i < 160; i++) {
            char k[16];
            int kn = snprintf(k, sizeof k, "L%04d", i);
            int rc = kv_store_get(s, k, (size_t)kn, &val, &vlen);
            if (i % 2 == 0)
                FK_CHECK(rc == KV_NOTFOUND, "deleted %d", i);
            else
                FK_CHECK(rc == KV_OK && vlen == sizeof big && val[0] == (uint8_t)(i & 0xff), "live %d", i);
        }
        kv_batch_free(&b);
        FK_CHECK(kv_store_close(s) == KV_OK, "close 2");
        rm_dir_all(dir);
    }
}

static void test_ab_rollback_and_dirty(const char* root)
{
    char dir[160], mpath[192];
    kv_store_opts_t o;
    kv_store_t* s = NULL;
    kv_batch_t b;
    const uint8_t* val = NULL;
    size_t vlen = 0;
    uint8_t* orig = NULL;
    struct stat st;
    int fd;
    fk_case = "ab-rollback";
    snprintf(dir, sizeof dir, "%s/ab", root);
    snprintf(mpath, sizeof mpath, "%s/meta.kv", dir);
    rm_dir_all(dir);
    memset(&o, 0, sizeof o);
    o.create_if_missing = 1;
    FK_CHECK(kv_store_open(dir, &o, &s) == KV_OK, "open");
    kv_batch_init(&b);
    FK_CHECK(kv_batch_put(&b, "g", 1, "gen1", 4) == KV_OK && kv_store_write(s, &b) == KV_OK, "gen1");
    FK_CHECK(kv_store_persist(s, 1) == KV_OK, "persist gen1");
    kv_batch_clear(&b);
    FK_CHECK(kv_batch_put(&b, "g", 1, "gen2", 4) == KV_OK && kv_store_write(s, &b) == KV_OK, "gen2");
    FK_CHECK(kv_store_persist(s, 1) == KV_OK, "persist gen2");
    kv_batch_free(&b);
    FK_CHECK(kv_store_close(s) == KV_OK, "close");

    FK_CHECK(stat(mpath, &st) == 0 && st.st_size >= 8192, "meta size");
    orig = (uint8_t*)malloc((size_t)st.st_size);
    FK_CHECK(orig != NULL, "malloc");
    fd = open(mpath, O_RDONLY);
    FK_CHECK(fd >= 0 && pread(fd, orig, (size_t)st.st_size, 0) == st.st_size, "read meta");
    close(fd);

    // Corrupt active Slot 0 -> falls back to Slot 1 (gen1)!
    {
        uint8_t flip = orig[0] ^ 0xffu;
        fd = open(mpath, O_RDWR);
        FK_CHECK(fd >= 0 && pwrite(fd, &flip, 1, 0) == 1, "flip slot 0");
        close(fd);
        memset(&o, 0, sizeof o);
        o.read_only = 1;
        FK_CHECK(kv_store_open(dir, &o, &s) == KV_OK, "rollback open");
        FK_CHECK(kv_store_get(s, "g", 1, &val, &vlen) == KV_OK && vlen == 4 && memcmp(val, "gen1", 4) == 0,
            "rolled back to gen1");
        FK_CHECK(kv_store_close(s) == KV_OK, "close rb");
    }

    // Corrupt BOTH slots -> fails closed with KV_ECORRUPT
    {
        uint8_t flip = orig[4096] ^ 0xffu;
        fd = open(mpath, O_RDWR);
        FK_CHECK(fd >= 0 && pwrite(fd, &flip, 1, 4096) == 1, "flip slot 1");
        close(fd);
        FK_CHECK(kv_store_open(dir, &o, &s) == KV_ECORRUPT, "both corrupt refused");
    }

    // Restore original, test readOnly rejects writes with KV_ERO
    fd = open(mpath, O_RDWR);
    FK_CHECK(fd >= 0 && pwrite(fd, orig, (size_t)st.st_size, 0) == st.st_size, "restore meta");
    close(fd);
    free(orig);
    FK_CHECK(kv_store_open(dir, &o, &s) == KV_OK, "ro open");
    kv_batch_init(&b);
    FK_CHECK(kv_batch_put(&b, "x", 1, "1", 1) == KV_OK && kv_store_write(s, &b) == KV_ERO, "ro rejects write");
    FK_CHECK(kv_store_persist(s, 0) == KV_ERO && kv_store_compact(s) == KV_ERO && kv_store_flush(s) == KV_ERO,
        "ro rejects maint");
    kv_batch_free(&b);
    FK_CHECK(kv_store_close(s) == KV_OK, "ro close");
    rm_dir_all(dir);
}

typedef struct {
    kv_store_t* s;
    pthread_rwlock_t* rw;
    int id, bad;
} rworker_t;

static int rcheck_cb(void* ud, const uint8_t* val, size_t vlen)
{
    int expect = *(int*)ud;
    if (vlen != 1024u || val[0] != (uint8_t)(expect & 0xff) || val[1023] != (uint8_t)(expect & 0xff))
        return KV_ECORRUPT;
    return KV_OK;
}

static void* rworker_fn(void* arg)
{
    rworker_t* w = (rworker_t*)arg;
    fk_rng_t g = { (uint64_t)w->id * 997u + 13u };
    for (int i = 0; i < 3000; i++) {
        int k = (int)fk_below(&g, 200);
        char key[16];
        int kn = snprintf(key, sizeof key, "c%04d", k);
        pthread_rwlock_rdlock(w->rw);
        int rc = kv_store_get_copy_at(w->s, key, (size_t)kn, UINT64_MAX, rcheck_cb, &k);
        pthread_rwlock_unlock(w->rw);
        if (rc != KV_OK)
            w->bad++;
    }
    return NULL;
}

static void test_concurrent_readers(const char* root)
{
    char dir[160];
    kv_store_opts_t o;
    kv_store_t* s = NULL;
    kv_batch_t b;
    pthread_rwlock_t rw;
    pthread_t th[4];
    rworker_t ws[4];
    uint8_t buf[1024];
    fk_case = "concurrent-readers";
    snprintf(dir, sizeof dir, "%s/conc", root);
    rm_dir_all(dir);
    memset(&o, 0, sizeof o);
    o.create_if_missing = 1;
    o.value_threshold = 512u;
    o.flush_bytes = 16384u;
    FK_CHECK(kv_store_open(dir, &o, &s) == KV_OK, "open");
    kv_batch_init(&b);
    for (int i = 0; i < 200; i++) {
        char k[16];
        int kn = snprintf(k, sizeof k, "c%04d", i);
        memset(buf, (uint8_t)(i & 0xff), sizeof buf);
        FK_CHECK(kv_batch_put(&b, k, (size_t)kn, buf, sizeof buf) == KV_OK, "put");
    }
    FK_CHECK(kv_store_write(s, &b) == KV_OK && kv_store_persist(s, 0) == KV_OK, "seed");
    kv_batch_free(&b);
    pthread_rwlock_init(&rw, NULL);
    for (int i = 0; i < 4; i++) {
        ws[i].s = s;
        ws[i].rw = &rw;
        ws[i].id = i + 1;
        ws[i].bad = 0;
        FK_CHECK(pthread_create(&th[i], NULL, rworker_fn, &ws[i]) == 0, "spawn %d", i);
    }
    for (int i = 0; i < 4; i++) {
        pthread_join(th[i], NULL);
        FK_CHECK(ws[i].bad == 0, "worker %d bad=%d", i, ws[i].bad);
    }
    pthread_rwlock_destroy(&rw);
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    rm_dir_all(dir);
}

static void test_args(void)
{
    kv_store_t* s = NULL;
    kv_store_opts_t o;
    fk_case = "args";
    memset(&o, 0, sizeof o);
    FK_CHECK(kv_store_open("", &o, &s) == KV_EINVAL, "empty dir");
    FK_CHECK(kv_store_open(NULL, &o, NULL) == KV_EINVAL, "null out");
    o.read_only = 1;
    FK_CHECK(kv_store_open(NULL, &o, &s) == KV_EINVAL, "ro memory");
    memset(&o, 0, sizeof o);
    o.partition_size = 65537u;
    FK_CHECK(kv_store_open(NULL, &o, &s) == KV_EINVAL, "non-pow2 ps");
    memset(&o, 0, sizeof o);
    o.partition_size = 16384u;
    FK_CHECK(kv_store_open(NULL, &o, &s) == KV_EINVAL, "ps too small");
    memset(&o, 0, sizeof o);
    o.meta_partition_size = 8192u;
    FK_CHECK(kv_store_open(NULL, &o, &s) == KV_EINVAL, "mps too small");
    memset(&o, 0, sizeof o);
    o.l0_trigger = 4u;
    o.l0_stop = 2u;
    FK_CHECK(kv_store_open(NULL, &o, &s) == KV_EINVAL, "stop < trigger");
    memset(&o, 0, sizeof o);
    o.level_mult = 1u;
    FK_CHECK(kv_store_open(NULL, &o, &s) == KV_EINVAL, "mult < 2");
    FK_CHECK(kv_store_close(NULL) == KV_OK, "close NULL");
}

static void test_oom(void)
{
    kv_store_opts_t o;
    int done = 0;
    long k;
    fk_case = "oom";
    memset(&o, 0, sizeof o);
    for (k = 0; !done && k < 120; k++) {
        kv_store_t* s = NULL;
        kv_batch_t b;
        int rc;
        kv_batch_init(&b);
        atomic_store(&oom_seen, 0);
        atomic_store(&oom_at, k);
        rc = kv_store_open(NULL, &o, &s);
        if (rc == KV_OK) {
            for (int i = 0; rc == KV_OK && i < 10; i++) {
                char key[8];
                snprintf(key, sizeof key, "k%d", i);
                rc = kv_batch_put(&b, key, strlen(key), "value", 5);
            }
            if (rc == KV_OK)
                rc = kv_store_write(s, &b);
            if (rc == KV_OK)
                rc = kv_store_compact(s);
        }
        done = atomic_load(&oom_seen) <= k;
        atomic_store(&oom_at, -1);
        FK_CHECK(rc == KV_OK || rc == KV_ENOMEM, "oom %ld rc %d", k, rc);
        kv_batch_free(&b);
        if (s)
            (void)kv_store_close(s);
    }
}

static void test_harness(void)
{
    static uint8_t in[512];
    fk_rng_t r = { fk_seed };
    size_t iters = 600u * (getenv("DYN_FUZZ_ITERS") ? (size_t)atoi(getenv("DYN_FUZZ_ITERS")) : 1);
    fk_case = "harness";
    for (size_t i = 0; i < iters; i++) {
        size_t n = 4 + fk_size(&r, sizeof in - 4);
        fk_bytes(&r, in, n);
        LLVMFuzzerTestOneInput(in, n);
    }
}

int main(void)
{
    char root[64];
    fk_init("test_kv_store");
    snprintf(root, sizeof root, ".obj/kvst.%d", (int)getpid());
    if (mkdir(root, 0700) != 0) {
        printf("FAIL mkdir %s\n", root);
        return 1;
    }
    test_compare();
    test_mem_filter();
    test_memory_mode();
    test_disk_lifecycle(root);
    test_ab_rollback_and_dirty(root);
    test_concurrent_readers(root);
    test_args();
    test_oom();
    test_harness();
    rm_dir_all(root);
    return fk_done("test_kv_store");
}
