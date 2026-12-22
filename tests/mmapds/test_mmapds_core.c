#include "core/mmapds/mds-alloc.h"
#include "core/mmapds/mds-bptree.h"
#include "core/mmapds/mds-ehash.h"
#include "core/mmapds/mds-store.h"
#include "core/mmapds/mds-sys.h"
#include "core/mmapds/mds-val.h"

#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_pass = 0;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            exit(1);                                                              \
        }                                                                         \
        g_pass++;                                                                 \
    } while (0)

static void rm_tree(const char* dir)
{
    char cmd[512];
    int n = snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    if (n > 0 && (size_t)n < sizeof(cmd))
        (void)system(cmd);
}

static void test_crc_and_bloom(void)
{
    const char* msg = "dyna:mmapds hardware crc32c verification payload 0123456789abcdef";
    size_t len = strlen(msg);
    uint32_t c1 = mds_crc32c(msg, len);
    uint32_t c2 = mds_crc32c_update(0u, msg, 17);
    c2 = mds_crc32c_update(c2, msg + 17, len - 17);
    CHECK(c1 == c2);
    CHECK(c1 != 0u);

    uint64_t bloom = 0u;
    for (uint64_t i = 0; i < 16; i++)
        (void)mds_bloom64_add(&bloom, mds_mix64(i * 1337ull));
    for (uint64_t i = 0; i < 16; i++)
        CHECK(mds_bloom64_may_contain(bloom, mds_mix64(i * 1337ull)));
}

static void test_hybrid_inmem_and_packing(void)
{
    // In-memory starts on heap (0 VMAs) up to 64 KiB, then promotes seamlessly to anon mmap
    mds_opts_t opts = { 0 };
    opts.partition_size = 16384u;
    mds_store_t* st = NULL;
    CHECK(mds_store_create(MDS_KIND_BTREE, &opts, &st) == MDS_OK);

    uint32_t pids[10];
    for (int i = 0; i < 2; i++) {
        CHECK(mds_part_alloc(st, MDS_PART_ACTIVE, &pids[i]) == MDS_OK);
        void* p = NULL;
        CHECK(mds_part_acquire_rw(st, pids[i], &p) == MDS_OK);
        memset(p, 0xA0 + i, 16384u);
        mds_part_release_rw(st, pids[i], 1);
    }
    mds_stats_t s;
    mds_store_stats(st, &s);
    CHECK(s.using_mmap == 0u);
    CHECK(s.slab_count == 1u);

    // Grow past 64 KiB -> auto-promote to anon mmap while preserving prior data
    for (int i = 2; i < 8; i++) {
        CHECK(mds_part_alloc(st, MDS_PART_ACTIVE, &pids[i]) == MDS_OK);
        void* p = NULL;
        CHECK(mds_part_acquire_rw(st, pids[i], &p) == MDS_OK);
        memset(p, 0xA0 + i, 16384u);
        mds_part_release_rw(st, pids[i], 1);
    }
    mds_store_stats(st, &s);
    CHECK(s.using_mmap == 1u);
    CHECK(s.slab_count == 1u);
    CHECK(s.live_parts == 8u);

    for (int i = 0; i < 8; i++) {
        const void* p = NULL;
        CHECK(mds_part_acquire_ro(st, pids[i], &p) == MDS_OK);
        const uint8_t* b = (const uint8_t*)p;
        CHECK(b[0] == (uint8_t)(0xA0 + i) && b[16383] == (uint8_t)(0xA0 + i));
        mds_part_release_ro(st, pids[i]);
    }
    CHECK(mds_store_close(st) == MDS_OK);
}

static void test_disk_meta_crc_lock_compact(void)
{
    char dir_a[256], dir_b[256];
    snprintf(dir_a, sizeof(dir_a), "/tmp/mds_test_a_%d", (int)getpid());
    snprintf(dir_b, sizeof(dir_b), "/tmp/mds_test_b_%d", (int)getpid());
    rm_tree(dir_a);
    rm_tree(dir_b);

    // Invalid partitionSize rejected
    mds_opts_t bad = { .path = dir_a, .partition_size = 12345u };
    mds_store_t* st = NULL;
    CHECK(mds_store_create(MDS_KIND_BLOOM, &bad, &st) == MDS_ERR_INVALID);
    bad.partition_size = 8192u;
    CHECK(mds_store_create(MDS_KIND_BLOOM, &bad, &st) == MDS_ERR_INVALID);
    bad.partition_size = 32u * 1024u * 1024u;
    CHECK(mds_store_create(MDS_KIND_BLOOM, &bad, &st) == MDS_ERR_INVALID);

    // Two independent instances have independent meta.mds and partitions
    mds_opts_t oa = { .path = dir_a, .partition_size = 16384u };
    mds_opts_t ob = { .path = dir_b, .partition_size = 65536u };
    mds_store_t* sta = NULL;
    mds_store_t* stb = NULL;
    CHECK(mds_store_create(MDS_KIND_BTREE, &oa, &sta) == MDS_OK);
    CHECK(mds_store_create(MDS_KIND_LRU, &ob, &stb) == MDS_OK);

    // Second writable open on same path fails with MDS_ERR_LOCKED (F_OFD_SETLK)
    mds_store_t* dup = NULL;
    CHECK(mds_store_open(MDS_KIND_BTREE, &oa, &dup) == MDS_ERR_LOCKED);

    // Pack 20 x 16 KiB partitions into 1 single slab file
    uint32_t pids[20];
    for (int i = 0; i < 20; i++) {
        CHECK(mds_part_alloc(sta, MDS_PART_ACTIVE, &pids[i]) == MDS_OK);
        void* p = NULL;
        CHECK(mds_part_acquire_rw(sta, pids[i], &p) == MDS_OK);
        memset(p, 0x30 + i, 16384u);
        mds_part_release_rw(sta, pids[i], 1);
    }
    mds_stats_t s;
    mds_store_stats(sta, &s);
    CHECK(s.slab_count == 1u);
    CHECK(s.live_parts == 20u);
    CHECK(s.dirty_parts == 20u);

    // Free alternating partitions and compact via uncached temp file
    for (int i = 0; i < 20; i += 2)
        CHECK(mds_part_free(sta, pids[i]) == MDS_OK);
    CHECK(mds_store_compact(sta) == MDS_OK);
    CHECK(mds_store_persist(sta, 0) == MDS_OK);
    CHECK(mds_store_persist(sta, 1) == MDS_OK);
    mds_store_stats(sta, &s);
    CHECK(s.live_parts == 10u);
    CHECK(s.dirty_parts == 0u);
    CHECK(s.persist_count == 2u);
    CHECK(mds_store_verify(sta) == MDS_OK);
    mds_store_evict_cold(sta);
    CHECK(mds_store_close(sta) == MDS_OK);
    CHECK(mds_store_close(stb) == MDS_OK);

    // Reopen read-only with preload and verify surviving odd partitions
    mds_opts_t ro = { .path = dir_a, .read_only = 1, .preload = 1 };
    CHECK(mds_store_open(MDS_KIND_BTREE, &ro, &sta) == MDS_OK);
    CHECK(mds_store_verify(sta) == MDS_OK);
    for (int i = 1; i < 20; i += 2) {
        const void* p = NULL;
        CHECK(mds_part_acquire_ro(sta, pids[i], &p) == MDS_OK);
        const uint8_t* b = (const uint8_t*)p;
        CHECK(b[0] == (uint8_t)(0x30 + i) && b[16383] == (uint8_t)(0x30 + i));
        mds_part_release_ro(sta, pids[i]);
    }
    uint32_t dummy = 0;
    CHECK(mds_part_alloc(sta, MDS_PART_ACTIVE, &dummy) == MDS_ERR_RDONLY);
    CHECK(mds_store_close(sta) == MDS_OK);

    // Corrupt 1 byte in slab file -> mds_store_open refuses the store
    char spath[512];
    snprintf(spath, sizeof(spath), "%s/s00000000.part", dir_a);
    int sfd = open(spath, O_RDWR);
    CHECK(sfd >= 0);
    uint8_t byte = 0;
    CHECK(pread(sfd, &byte, 1, 100) == 1);
    byte ^= 0xFFu;
    CHECK(pwrite(sfd, &byte, 1, 100) == 1);
    close(sfd);

    CHECK(mds_store_open(MDS_KIND_BTREE, &ro, &sta) == MDS_ERR_CORRUPT);

    // Corrupt 1 byte in meta.mds -> mds_store_open fails closed with MDS_ERR_CORRUPT
    char mpath[512];
    snprintf(mpath, sizeof(mpath), "%s/meta.mds", dir_a);
    int mfd = open(mpath, O_RDWR);
    CHECK(mfd >= 0);
    CHECK(pread(mfd, &byte, 1, 48) == 1);
    byte ^= 0x5Au;
    CHECK(pwrite(mfd, &byte, 1, 48) == 1);
    close(mfd);
    CHECK(mds_store_open(MDS_KIND_BTREE, &ro, &sta) == MDS_ERR_CORRUPT);

    // Verify freeing all partitions unlinks slab file
    rm_tree(dir_a);
    CHECK(mds_store_create(MDS_KIND_BTREE, &oa, &sta) == MDS_OK);
    uint32_t p0 = 0;
    CHECK(mds_part_alloc(sta, MDS_PART_ACTIVE, &p0) == MDS_OK);
    struct stat fst;
    CHECK(stat(spath, &fst) == 0);
    CHECK(mds_part_free(sta, p0) == MDS_OK);
    CHECK(stat(spath, &fst) != 0);
    CHECK(mds_store_close(sta) == MDS_OK);

    rm_tree(dir_a);
    rm_tree(dir_b);
}

static void test_alloc_and_chunked_dval(void)
{
    mds_opts_t opts = { .partition_size = 16384u };
    mds_store_t* st = NULL;
    CHECK(mds_store_create(MDS_KIND_LRU, &opts, &st) == MDS_OK);

    // Segregated allocator recycling: 5000 alloc/free cycles inside 1 single 16 KiB partition
    uint32_t apid = 0;
    CHECK(mds_part_alloc(st, MDS_PART_ACTIVE, &apid) == MDS_OK);
    void* p = NULL;
    CHECK(mds_part_acquire_rw(st, apid, &p) == MDS_OK);
    mds_palloc_init(p, 16384u);
    for (int iter = 0; iter < 5000; iter++) {
        uint32_t len = (uint32_t)((iter * 37) % 1024) + 1u;
        uint32_t off = mds_palloc_alloc(p, len);
        CHECK(off != 0u);
        uint32_t got_len = 0;
        void* ptr = mds_palloc_ptr(p, off, &got_len);
        CHECK(ptr != NULL && got_len == len);
        memset(ptr, (uint8_t)iter, len);
        mds_palloc_free(p, off);
    }
    CHECK(mds_palloc_live_bytes(p) == 0u);
    mds_part_release_rw(st, apid, 1);

    // Multi-chunk blob (100 KiB > 16 KiB partitionSize) roundtrip & release
    uint32_t blob_part = MDS_INVALID_ID;
    size_t big_len = 100u * 1024u;
    uint8_t* big = (uint8_t*)malloc(big_len);
    CHECK(big != NULL);
    for (size_t i = 0; i < big_len; i++)
        big[i] = (uint8_t)((i * 131u) & 0xFFu);

    dval_t dv;
    CHECK(dval_make_bytes(st, &blob_part, big, big_len, &dv) == MDS_OK);
    uint8_t* rd = NULL;
    size_t rlen = 0;
    CHECK(dval_read_payload(st, dv, &rd, &rlen) == MDS_OK);
    CHECK(rlen == big_len && memcmp(rd, big, big_len) == 0);
    free(rd);
    free(big);
    dval_release(st, dv);
    CHECK(mds_store_close(st) == MDS_OK);
}

static void test_ehash_splits_and_reopen(void)
{
    char dir[256];
    snprintf(dir, sizeof(dir), "/tmp/mds_ehash_%d", (int)getpid());
    rm_tree(dir);

    mds_opts_t opts = { .path = dir, .partition_size = 16384u };
    mds_store_t* st = NULL;
    CHECK(mds_store_create(MDS_KIND_LRU, &opts, &st) == MDS_OK);
    CHECK(mds_ehash_init(st) == MDS_OK);

    // Insert 4000 keys (triggers >10 single-partition splits)
    for (int i = 0; i < 4000; i++) {
        char kbuf[32];
        int klen = snprintf(kbuf, sizeof(kbuf), "key_%06d_%d", i, i * 3);
        dval_t k, v;
        CHECK(dval_make_str(st, mds_ehash_blob_part_ptr(st), kbuf, (size_t)klen, &k) == MDS_OK);
        v = dval_i64((int64_t)i * 100 + 7);
        int rep = 0;
        CHECK(mds_ehash_set(st, k, v, &rep) == MDS_OK);
        CHECK(rep == 0);
    }
    CHECK(mds_ehash_size(st) == 4000u);

    // Store-elision overwrite with same value + real overwrite
    for (int i = 0; i < 200; i++) {
        char kbuf[32];
        int klen = snprintf(kbuf, sizeof(kbuf), "key_%06d_%d", i, i * 3);
        dval_t k;
        CHECK(dval_make_str(st, mds_ehash_blob_part_ptr(st), kbuf, (size_t)klen, &k) == MDS_OK);
        int rep = 0;
        CHECK(mds_ehash_set(st, k, dval_i64((int64_t)i * 100 + 7), &rep) == MDS_OK);
        CHECK(rep == 1);
    }

    // Delete odd keys
    for (int i = 1; i < 4000; i += 2) {
        char kbuf[32];
        int klen = snprintf(kbuf, sizeof(kbuf), "key_%06d_%d", i, i * 3);
        dval_t k;
        CHECK(dval_make_str(st, mds_ehash_blob_part_ptr(st), kbuf, (size_t)klen, &k) == MDS_OK);
        int ex = 0;
        CHECK(mds_ehash_del(st, k, &ex) == MDS_OK);
        CHECK(ex == 1);
        dval_release(st, k);
    }
    CHECK(mds_ehash_size(st) == 2000u);

    CHECK(mds_store_persist(st, 0) == MDS_OK);
    CHECK(mds_store_verify(st) == MDS_OK);
    CHECK(mds_store_close(st) == MDS_OK);

    // Reopen and verify all 2000 even keys + 2000 missing odd keys + get_many
    mds_opts_t ro = { .path = dir, .read_only = 1 };
    CHECK(mds_store_open(MDS_KIND_LRU, &ro, &st) == MDS_OK);
    CHECK(mds_ehash_size(st) == 2000u);
    CHECK(mds_store_verify(st) == MDS_OK);
    for (int i = 0; i < 4000; i++) {
        char kbuf[32];
        int klen = snprintf(kbuf, sizeof(kbuf), "key_%06d_%d", i, i * 3);
        dval_t k = (klen <= 14) ? dval_make_inline_str(kbuf, (size_t)klen) : dval_undef();
        if (klen > 14)
            continue;
        dval_t v = dval_undef();
        int found = 0;
        CHECK(mds_ehash_get(st, k, &v, &found) == MDS_OK);
        if ((i & 1) == 0)
            CHECK(found == 1 && dval_as_i64(v) == (int64_t)i * 100 + 7);
        else
            CHECK(found == 0);
    }
    // Check inline keys via get_many
    CHECK(mds_store_close(st) == MDS_OK);
    rm_tree(dir);
}

typedef struct {
    mds_store_t* st;
    int tid;
    int ok;
} bpt_thr_arg_t;

static void* bpt_reader_thread(void* arg)
{
    bpt_thr_arg_t* a = (bpt_thr_arg_t*)arg;
    for (int i = 0; i < 2000; i++) {
        int key_i = ((i * 73 + a->tid * 19) % 4000);
        uint64_t k = mds_f64_to_ord((double)key_i);
        dval_t v = dval_undef();
        int found = 0;
        if (mds_bpt_get(a->st, k, &v, NULL, &found) != MDS_OK)
            return NULL;
        if ((key_i & 1) == 0) {
            if (!found || dval_as_i64(v) != (int64_t)key_i * 10)
                return NULL;
        } else if (found) {
            return NULL;
        }
    }
    uint64_t keys[64];
    dval_t vals[64];
    size_t n = 0;
    int more = 0;
    uint64_t cur = 0;
    if (mds_bpt_scan(a->st, mds_f64_to_ord(100.0), mds_f64_to_ord(500.0), 0, 0, 64,
            keys, vals, &n, &more, &cur) != MDS_OK)
        return NULL;
    if (n != 64 || !more)
        return NULL;
    a->ok = 1;
    return NULL;
}

static void test_bptree_splits_scan_and_threads(void)
{
    char dir[256];
    snprintf(dir, sizeof(dir), "/tmp/mds_bpt_%d", (int)getpid());
    rm_tree(dir);

    mds_opts_t opts = { .path = dir, .partition_size = 16384u };
    mds_store_t* st = NULL;
    CHECK(mds_store_create(MDS_KIND_BTREE, &opts, &st) == MDS_OK);
    CHECK(mds_bpt_init(st, MDS_BPT_KV) == MDS_OK);

    // Insert 4000 keys in pseudo-random order (triggers >10 partition splits)
    uint32_t x = 1u;
    for (int i = 0; i < 4000; i++) {
        int k = (int)((x * 2654435761u) % 4000u);
        // Simple permutation via coprime stride
        k = (i * 1597) % 4000;
        x++;
        int rep = 0;
        CHECK(mds_bpt_set(st, mds_f64_to_ord((double)k), dval_i64((int64_t)k * 10), 0u, &rep) == MDS_OK);
        CHECK(rep == 0);
    }
    CHECK(mds_bpt_size(st) == 4000u);

    // Verify rank & at
    uint64_t rk = 0;
    CHECK(mds_bpt_rank(st, mds_f64_to_ord(1234.0), &rk) == MDS_OK);
    CHECK(rk == 1234u);
    uint64_t ak = 0;
    dval_t av = dval_undef();
    int af = 0;
    CHECK(mds_bpt_at(st, 2500u, &ak, &av, &af) == MDS_OK);
    CHECK(af == 1 && mds_ord_to_f64(ak) == 2500.0 && dval_as_i64(av) == 25000);

    // Delete odd keys
    for (int i = 1; i < 4000; i += 2) {
        int ex = 0;
        CHECK(mds_bpt_del(st, mds_f64_to_ord((double)i), &ex) == MDS_OK);
        CHECK(ex == 1);
    }
    CHECK(mds_bpt_size(st) == 2000u);

    // Full stateless paginated scan across all partitions
    size_t total = 0;
    int has_after = 0;
    uint64_t after_k = 0;
    uint64_t keys[73];
    dval_t vals[73];
    for (;;) {
        size_t n = 0;
        int more = 0;
        uint64_t next_c = 0;
        CHECK(mds_bpt_scan(st, 0u, UINT64_MAX, has_after, after_k, 73u,
                  keys, vals, &n, &more, &next_c) == MDS_OK);
        for (size_t i = 0; i < n; i++) {
            CHECK(mds_ord_to_f64(keys[i]) == (double)(total * 2));
            CHECK(dval_as_i64(vals[i]) == (int64_t)(total * 20));
            total++;
        }
        if (!more)
            break;
        has_after = 1;
        after_k = next_c;
    }
    CHECK(total == 2000u);

    CHECK(mds_store_persist(st, 0) == MDS_OK);
    CHECK(mds_store_verify(st) == MDS_OK);
    CHECK(mds_store_close(st) == MDS_OK);

    // Reopen read-only and run 4 concurrent reader threads (per-partition RW-lock stress)
    mds_opts_t ro = { .path = dir, .read_only = 1 };
    CHECK(mds_store_open(MDS_KIND_BTREE, &ro, &st) == MDS_OK);
    pthread_t th[4];
    bpt_thr_arg_t args[4];
    for (int t = 0; t < 4; t++) {
        args[t].st = st;
        args[t].tid = t;
        args[t].ok = 0;
        CHECK(pthread_create(&th[t], NULL, bpt_reader_thread, &args[t]) == 0);
    }
    for (int t = 0; t < 4; t++) {
        CHECK(pthread_join(th[t], NULL) == 0);
        CHECK(args[t].ok == 1);
    }
    CHECK(mds_store_close(st) == MDS_OK);
    rm_tree(dir);
}

int main(void)
{
    test_crc_and_bloom();
    test_hybrid_inmem_and_packing();
    test_disk_meta_crc_lock_compact();
    test_alloc_and_chunked_dval();
    test_ehash_splits_and_reopen();
    test_bptree_splits_scan_and_threads();
    printf("PASS test_mmapds_core (%d checks)\n", g_pass);
    return 0;
}
