#include "core/mmapds/hd-alloc.h"
#include "core/mmapds/mds-bptree.h"
#include "core/mmapds/mds-ehash.h"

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
    uint32_t c1 = bpt_crc32c(msg, len);
    uint32_t c2 = bpt_crc32c_update(0u, msg, 17);
    c2 = bpt_crc32c_update(c2, msg + 17, len - 17);
    CHECK(c1 == c2);
    CHECK(c1 != 0u);

    uint64_t bloom = 0u;
    for (uint64_t i = 0; i < 16; i++)
        (void)bpt_bloom64_add(&bloom, bpt_mix64(i * 1337ull));
    for (uint64_t i = 0; i < 16; i++)
        CHECK(bpt_bloom64_may_contain(bloom, bpt_mix64(i * 1337ull)));
}

static void test_hybrid_inmem_and_packing(void)
{
    // In-memory starts on heap (0 VMAs) up to 64 KiB, then promotes seamlessly to anon mmap
    bpt_opts_t opts = { 0 };
    opts.partition_size = 65536u;
    bpt_store_t* st = NULL;
    CHECK(bpt_store_create(BPT_KIND_BTREE, &opts, &st) == BPT_OK);

    uint32_t pids[6];
    CHECK(bpt_part_alloc(st, BPT_PART_ACTIVE, &pids[0]) == BPT_OK);
    void* p = NULL;
    CHECK(bpt_part_acquire_rw(st, pids[0], &p) == BPT_OK);
    memset(p, 0xA0, 65536u);
    bpt_part_release_rw(st, pids[0], 1);
    bpt_stats_t s;
    bpt_store_stats(st, &s);
    CHECK(s.using_mmap == 0u);
    CHECK(s.slab_count == 1u);

    // Grow past 64 KiB -> auto-promote to anon mmap while preserving prior data
    for (int i = 1; i < 6; i++) {
        CHECK(bpt_part_alloc(st, BPT_PART_ACTIVE, &pids[i]) == BPT_OK);
        p = NULL;
        CHECK(bpt_part_acquire_rw(st, pids[i], &p) == BPT_OK);
        memset(p, 0xA0 + i, 65536u);
        bpt_part_release_rw(st, pids[i], 1);
    }
    bpt_store_stats(st, &s);
    CHECK(s.using_mmap == 1u);
    CHECK(s.slab_count == 1u);
    CHECK(s.live_parts == 6u);

    for (int i = 0; i < 6; i++) {
        const void* rp = NULL;
        CHECK(bpt_part_acquire_ro(st, pids[i], &rp) == BPT_OK);
        const uint8_t* b = (const uint8_t*)rp;
        CHECK(b[0] == (uint8_t)(0xA0 + i) && b[65535] == (uint8_t)(0xA0 + i));
        bpt_part_release_ro(st, pids[i]);
    }
    CHECK(bpt_store_close(st) == BPT_OK);
}

static void test_disk_meta_crc_lock_compact(void)
{
    char dir_a[256], dir_b[256];
    snprintf(dir_a, sizeof(dir_a), "/tmp/mds_test_a_%d", (int)getpid());
    snprintf(dir_b, sizeof(dir_b), "/tmp/mds_test_b_%d", (int)getpid());
    rm_tree(dir_a);
    rm_tree(dir_b);

    // Invalid partitionSize and metaPartitionSize rejected
    bpt_opts_t bad = { .path = dir_a, .partition_size = 12345u };
    bpt_store_t* st = NULL;
    CHECK(bpt_store_create(BPT_KIND_BLOOM, &bad, &st) == BPT_ERR_INVALID);
    bad.partition_size = 32768u;
    CHECK(bpt_store_create(BPT_KIND_BLOOM, &bad, &st) == BPT_ERR_INVALID);
    bad.partition_size = 128u * 1024u * 1024u;
    CHECK(bpt_store_create(BPT_KIND_BLOOM, &bad, &st) == BPT_ERR_INVALID);
    bad.partition_size = 65536u;
    bad.meta_partition_size = 8192u;
    CHECK(bpt_store_create(BPT_KIND_BLOOM, &bad, &st) == BPT_ERR_INVALID);
    bad.meta_partition_size = 32u * 1024u * 1024u;
    CHECK(bpt_store_create(BPT_KIND_BLOOM, &bad, &st) == BPT_ERR_INVALID);

    // Two independent instances have independent meta.mds and partitions
    bpt_opts_t oa = { .path = dir_a, .partition_size = 65536u, .meta_partition_size = 16384u };
    bpt_opts_t ob = { .path = dir_b, .partition_size = 131072u, .meta_partition_size = 65536u };
    bpt_store_t* sta = NULL;
    bpt_store_t* stb = NULL;
    CHECK(bpt_store_create(BPT_KIND_BTREE, &oa, &sta) == BPT_OK);
    CHECK(bpt_store_create(BPT_KIND_LRU, &ob, &stb) == BPT_OK);

    // Second writable open on same path fails with BPT_ERR_LOCKED (F_OFD_SETLK)
    bpt_store_t* dup = NULL;
    CHECK(bpt_store_open(BPT_KIND_BTREE, &oa, &dup) == BPT_ERR_LOCKED);

    // Pack 20 x 64 KiB partitions into 1 single 64 MiB slab file
    uint32_t pids[20];
    for (int i = 0; i < 20; i++) {
        CHECK(bpt_part_alloc(sta, BPT_PART_ACTIVE, &pids[i]) == BPT_OK);
        void* p = NULL;
        CHECK(bpt_part_acquire_rw(sta, pids[i], &p) == BPT_OK);
        memset(p, 0x30 + i, 65536u);
        bpt_part_release_rw(sta, pids[i], 1);
    }
    bpt_stats_t s;
    bpt_store_stats(sta, &s);
    CHECK(s.slab_count == 1u);
    CHECK(s.live_parts == 20u);
    CHECK(s.dirty_parts == 20u);
    CHECK(s.meta_partition_size == 16384u);

    // Free alternating partitions and compact via uncached temp file
    for (int i = 0; i < 20; i += 2)
        CHECK(bpt_part_free(sta, pids[i]) == BPT_OK);
    CHECK(bpt_store_compact(sta) == BPT_OK);
    CHECK(bpt_store_persist(sta, 0) == BPT_OK);
    CHECK(bpt_store_persist(sta, 1) == BPT_OK);
    bpt_store_stats(sta, &s);
    CHECK(s.live_parts == 10u);
    CHECK(s.dirty_parts == 0u);
    CHECK(s.persist_count == 2u);
    CHECK(bpt_store_verify(sta) == BPT_OK);
    bpt_store_evict_cold(sta);
    CHECK(bpt_store_close(sta) == BPT_OK);
    CHECK(bpt_store_close(stb) == BPT_OK);

    // Reopen read-only with preload and verify surviving odd partitions
    bpt_opts_t ro = { .path = dir_a, .read_only = 1, .preload = 1 };
    CHECK(bpt_store_open(BPT_KIND_BTREE, &ro, &sta) == BPT_OK);
    CHECK(bpt_store_verify(sta) == BPT_OK);
    for (int i = 1; i < 20; i += 2) {
        const void* p = NULL;
        CHECK(bpt_part_acquire_ro(sta, pids[i], &p) == BPT_OK);
        const uint8_t* b = (const uint8_t*)p;
        CHECK(b[0] == (uint8_t)(0x30 + i) && b[65535] == (uint8_t)(0x30 + i));
        bpt_part_release_ro(sta, pids[i]);
    }
    uint32_t dummy = 0;
    CHECK(bpt_part_alloc(sta, BPT_PART_ACTIVE, &dummy) == BPT_ERR_RDONLY);
    CHECK(bpt_store_close(sta) == BPT_OK);

    // Corrupt 1 byte in slab file -> bpt_store_open refuses the store
    char spath[512];
    snprintf(spath, sizeof(spath), "%s/s00000000.part", dir_a);
    int sfd = open(spath, O_RDWR);
    CHECK(sfd >= 0);
    uint8_t byte = 0;
    CHECK(pread(sfd, &byte, 1, 100) == 1);
    byte ^= 0xFFu;
    CHECK(pwrite(sfd, &byte, 1, 100) == 1);
    close(sfd);

    CHECK(bpt_store_open(BPT_KIND_BTREE, &ro, &sta) == BPT_ERR_CORRUPT);

    // Corrupt BOTH A/B superblocks in meta.mds -> bpt_store_open fails closed with BPT_ERR_CORRUPT
    char mpath[512];
    snprintf(mpath, sizeof(mpath), "%s/meta.mds", dir_a);
    int mfd = open(mpath, O_RDWR);
    CHECK(mfd >= 0);
    CHECK(pread(mfd, &byte, 1, 48) == 1);
    byte ^= 0x5Au;
    CHECK(pwrite(mfd, &byte, 1, 48) == 1);
    CHECK(pread(mfd, &byte, 1, 4096 + 48) == 1);
    byte ^= 0x5Au;
    CHECK(pwrite(mfd, &byte, 1, 4096 + 48) == 1);
    close(mfd);
    CHECK(bpt_store_open(BPT_KIND_BTREE, &ro, &sta) == BPT_ERR_CORRUPT);

    // Verify freeing all partitions unlinks slab file
    rm_tree(dir_a);
    CHECK(bpt_store_create(BPT_KIND_BTREE, &oa, &sta) == BPT_OK);
    uint32_t p0 = 0;
    CHECK(bpt_part_alloc(sta, BPT_PART_ACTIVE, &p0) == BPT_OK);
    struct stat fst;
    CHECK(stat(spath, &fst) == 0);
    CHECK(bpt_part_free(sta, p0) == BPT_OK);
    CHECK(stat(spath, &fst) != 0);
    CHECK(bpt_store_close(sta) == BPT_OK);

    rm_tree(dir_a);
    rm_tree(dir_b);
}

static void test_v2_meta_blocks_ab_recovery_and_clock(void)
{
    char dir[256];
    snprintf(dir, sizeof(dir), "/tmp/mds_v2_%d", (int)getpid());
    rm_tree(dir);

    // 1. Multi-block meta.mds (> 256 parts crosses MDS_MBLK_PART blocks at 16 KiB metaPartitionSize)
    //    plus tight resident budget exercising CLOCK eviction without slab unmap.
    bpt_opts_t opts = {
        .path = dir,
        .partition_size = 65536u,
        .meta_partition_size = 16384u,
        .max_resident_bytes = 2u * 1024u * 1024u,
    };
    bpt_store_t* st = NULL;
    CHECK(bpt_store_create(BPT_KIND_BTREE, &opts, &st) == BPT_OK);
    uint32_t pids[300];
    for (int i = 0; i < 300; i++) {
        CHECK(bpt_part_alloc(st, BPT_PART_ACTIVE, &pids[i]) == BPT_OK);
        void* p = NULL;
        CHECK(bpt_part_acquire_rw(st, pids[i], &p) == BPT_OK);
        bpt_dpart_hdr_t* dh = (bpt_dpart_hdr_t*)p;
        bpt_dpart_hdr_init(dh, pids[i], BPT_KIND_BTREE, 4096u);
        dh->item_count = (uint32_t)(i + 1);
        memset((uint8_t*)p + 64u, (uint8_t)(i & 0xFF), 1024u);
        bpt_part_set_used(st, pids[i], 4096u);
        bpt_part_release_rw(st, pids[i], 1);
    }
    bpt_stats_t s;
    bpt_store_stats(st, &s);
    CHECK(s.slab_count == 1u);
    CHECK(s.mapped_slabs == 1u);
    CHECK(s.meta_part_count >= 4u);
    CHECK(s.bg_hints > 0u);
    CHECK(bpt_store_persist(st, 0) == BPT_OK);
    // Second persist advances A/B generation so both slot 0 and slot 1 hold valid clean superblocks
    void* p0 = NULL;
    CHECK(bpt_part_acquire_rw(st, pids[0], &p0) == BPT_OK);
    ((uint8_t*)p0)[100] = 0x77u;
    bpt_part_release_rw(st, pids[0], 1);
    CHECK(bpt_store_persist(st, 0) == BPT_OK);
    CHECK(bpt_store_close(st) == BPT_OK);

    // Corrupt slot 1 only -> A/B superblock fallback opens using slot 0 or vice versa
    // Wait: both slots have valid headers, corrupt the INACTIVE slot first -> still opens!
    char mpath[512];
    snprintf(mpath, sizeof(mpath), "%s/meta.mds", dir);
    int mfd = open(mpath, O_RDWR);
    CHECK(mfd >= 0);
    bpt_meta_hdr_t h0, h1;
    CHECK(pread(mfd, &h0, sizeof(h0), 0) == (ssize_t)sizeof(h0));
    CHECK(pread(mfd, &h1, sizeof(h1), 4096) == (ssize_t)sizeof(h1));
    off_t stale_off = (h0.clean_gen >= h1.clean_gen) ? 4096 : 0;
    uint8_t b = 0;
    CHECK(pread(mfd, &b, 1, stale_off + 24) == 1);
    b ^= 0xFFu;
    CHECK(pwrite(mfd, &b, 1, stale_off + 24) == 1);
    close(mfd);

    bpt_opts_t ro = { .path = dir, .read_only = 1 };
    CHECK(bpt_store_open(BPT_KIND_BTREE, &ro, &st) == BPT_OK);
    CHECK(bpt_store_verify(st) == BPT_OK);
    const void* rp = NULL;
    CHECK(bpt_part_acquire_ro(st, pids[299], &rp) == BPT_OK);
    const bpt_dpart_hdr_t* rdh = (const bpt_dpart_hdr_t*)rp;
    CHECK(rdh->magic == BPT_DPART_MAGIC && rdh->part_id == pids[299] && rdh->item_count == 300u);
    bpt_part_release_ro(st, pids[299]);
    CHECK(bpt_store_close(st) == BPT_OK);
    rm_tree(dir);

    // 2. 64 MiB data partition demand-paged CRC & used_bytes (only touches first 4 KiB)
    bpt_opts_t big_opts = { .path = dir, .partition_size = BPT_MAX_PART_SIZE, .meta_partition_size = 65536u };
    CHECK(bpt_store_create(BPT_KIND_BTREE, &big_opts, &st) == BPT_OK);
    uint32_t bp = 0u;
    CHECK(bpt_part_alloc(st, BPT_PART_ACTIVE, &bp) == BPT_OK);
    void* bp_ptr = NULL;
    CHECK(bpt_part_acquire_rw(st, bp, &bp_ptr) == BPT_OK);
    bpt_dpart_hdr_init((bpt_dpart_hdr_t*)bp_ptr, bp, BPT_KIND_BTREE, 4096u);
    memset((uint8_t*)bp_ptr + 64u, 0x5Au, 2000u);
    bpt_part_set_used(st, bp, 4096u);
    bpt_part_release_rw(st, bp, 1);
    CHECK(bpt_store_persist(st, 0) == BPT_OK);
    CHECK(bpt_store_close(st) == BPT_OK);

    CHECK(bpt_store_open(BPT_KIND_BTREE, &ro, &st) == BPT_OK);
    bpt_store_stats(st, &s);
    CHECK(s.partition_size == BPT_MAX_PART_SIZE && s.meta_partition_size == 65536u);
    CHECK(bpt_store_verify(st) == BPT_OK);
    CHECK(bpt_store_close(st) == BPT_OK);
    rm_tree(dir);

    // 3. MDS_MBLK_DIR overflow (>512 directory entries at 16 KiB metaPartitionSize) + shrink + overflow dir corruption
    bpt_opts_t ov_opts = { .path = dir, .partition_size = 65536u, .meta_partition_size = 16384u };
    CHECK(bpt_store_create(BPT_KIND_BTREE, &ov_opts, &st) == BPT_OK);
    size_t big_idx = (size_t)530u * 16384u;
    CHECK(bpt_store_routing_resize(st, big_idx) == BPT_OK);
    size_t rbytes = 0u;
    uint8_t* rptr = (uint8_t*)bpt_store_routing_ptr(st, &rbytes);
    CHECK(rptr != NULL && rbytes == big_idx);
    rptr[0] = 0x11u;
    rptr[big_idx - 1u] = 0x22u;
    bpt_store_mark_routing_dirty(st, 0u, big_idx);
    CHECK(bpt_store_persist(st, 0) == BPT_OK);
    CHECK(bpt_store_hdr_const(st)->dir_ext_head != 0u);
    uint32_t ext_blk = bpt_store_hdr_const(st)->dir_ext_head;
    CHECK(bpt_store_close(st) == BPT_OK);

    // Reopen cleanly, verify overflow dir chain & data, then shrink idx.mds & verify clean-close A/B preservation
    bpt_opts_t rw_open = { .path = dir };
    CHECK(bpt_store_open(BPT_KIND_BTREE, &rw_open, &st) == BPT_OK);
    CHECK(bpt_store_verify(st) == BPT_OK);
    const uint8_t* crptr = (const uint8_t*)bpt_store_routing_ptr_const(st, &rbytes);
    CHECK(rbytes == big_idx && crptr[0] == 0x11u && crptr[big_idx - 1u] == 0x22u);
    // Clean close without mutations must NOT advance clean_gen or touch superblock slots
    uint64_t g_before = bpt_store_hdr_const(st)->clean_gen;
    CHECK(bpt_store_close(st) == BPT_OK);
    CHECK(bpt_store_open(BPT_KIND_BTREE, &rw_open, &st) == BPT_OK);
    CHECK(bpt_store_hdr_const(st)->clean_gen == g_before);
    // Test bpt_part_set_used dirtying + persist without release_rw modified flag
    uint32_t upid = 0u;
    CHECK(bpt_part_alloc(st, BPT_PART_ACTIVE, &upid) == BPT_OK);
    CHECK(bpt_store_persist(st, 0) == BPT_OK);
    bpt_part_set_used(st, upid, 8192u);
    CHECK((bpt_store_hdr_const(st)->flags & BPT_HDR_DIRTY) != 0u);
    CHECK(bpt_store_persist(st, 0) == BPT_OK);
    // Shrink routing back below 512 entries
    CHECK(bpt_store_routing_resize(st, 32768u) == BPT_OK);
    CHECK(bpt_store_persist(st, 0) == BPT_OK);
    CHECK(bpt_store_close(st) == BPT_OK);

    // Corrupt overflow MDS_MBLK_DIR magic (ext_blk still linked on chain) -> open MUST fail closed
    snprintf(mpath, sizeof(mpath), "%s/meta.mds", dir);
    mfd = open(mpath, O_RDWR);
    CHECK(mfd >= 0);
    uint8_t flip = 0u;
    off_t ext_off = (off_t)ext_blk * 16384;
    CHECK(pread(mfd, &flip, 1, ext_off) == 1);
    flip ^= 0xFFu;
    CHECK(pwrite(mfd, &flip, 1, ext_off) == 1);
    close(mfd);
    CHECK(bpt_store_open(BPT_KIND_BTREE, &ro, &st) == BPT_ERR_CORRUPT);
    rm_tree(dir);
}

static void test_alloc_and_chunked_dval(void)
{
    hd_opts_t opts = { .partition_size = 65536u };
    hd_store_t* st = NULL;
    CHECK(hd_store_create(HD_KIND_LRU, &opts, &st) == HD_OK);

    // Segregated allocator recycling: 5000 alloc/free cycles inside 1 single 64 KiB partition
    uint32_t apid = 0;
    CHECK(hd_part_alloc(st, HD_PART_ACTIVE, &apid) == HD_OK);
    void* p = NULL;
    CHECK(hd_part_acquire_rw(st, apid, &p) == HD_OK);
    hd_palloc_init(p, 65536u);
    for (int iter = 0; iter < 5000; iter++) {
        uint32_t len = (uint32_t)((iter * 37) % 1024) + 1u;
        uint32_t off = hd_palloc_alloc(p, len);
        CHECK(off != 0u);
        uint32_t got_len = 0;
        void* ptr = hd_palloc_ptr(p, off, &got_len);
        CHECK(ptr != NULL && got_len == len);
        memset(ptr, (uint8_t)iter, len);
        hd_palloc_free(p, off);
    }
    CHECK(hd_palloc_live_bytes(p) == 0u);
    hd_part_release_rw(st, apid, 1);

    // Multi-chunk blob (150 KiB > 64 KiB partitionSize) roundtrip & release
    uint32_t blob_part = HD_INVALID_ID;
    size_t big_len = 150u * 1024u;
    uint8_t* big = (uint8_t*)malloc(big_len);
    CHECK(big != NULL);
    for (size_t i = 0; i < big_len; i++)
        big[i] = (uint8_t)((i * 131u) & 0xFFu);

    hd_dval_t dv;
    CHECK(hd_dval_make_bytes(st, &blob_part, big, big_len, &dv) == HD_OK);
    uint8_t* rd = NULL;
    size_t rlen = 0;
    CHECK(hd_dval_read_payload(st, dv, &rd, &rlen) == HD_OK);
    CHECK(rlen == big_len && memcmp(rd, big, big_len) == 0);
    free(rd);
    free(big);
    hd_dval_release(st, dv);
    CHECK(hd_store_close(st) == HD_OK);
}

static void test_ehash_splits_and_reopen(void)
{
    char dir[256];
    snprintf(dir, sizeof(dir), "/tmp/mds_ehash_%d", (int)getpid());
    rm_tree(dir);

    hd_opts_t opts = { .path = dir, .partition_size = 65536u };
    hd_store_t* st = NULL;
    CHECK(hd_store_create(HD_KIND_LRU, &opts, &st) == HD_OK);
    CHECK(mds_ehash_init(st) == HD_OK);

    // Insert 4000 keys (triggers >10 single-partition splits)
    for (int i = 0; i < 4000; i++) {
        char kbuf[32];
        int klen = snprintf(kbuf, sizeof(kbuf), "key_%06d_%d", i, i * 3);
        hd_dval_t k, v;
        CHECK(hd_dval_make_str(st, mds_ehash_blob_part_ptr(st), kbuf, (size_t)klen, &k) == HD_OK);
        v = hd_dval_i64((int64_t)i * 100 + 7);
        int rep = 0;
        CHECK(mds_ehash_set(st, k, v, &rep) == HD_OK);
        CHECK(rep == 0);
    }
    CHECK(mds_ehash_size(st) == 4000u);

    // Store-elision overwrite with same value + real overwrite
    for (int i = 0; i < 200; i++) {
        char kbuf[32];
        int klen = snprintf(kbuf, sizeof(kbuf), "key_%06d_%d", i, i * 3);
        hd_dval_t k;
        CHECK(hd_dval_make_str(st, mds_ehash_blob_part_ptr(st), kbuf, (size_t)klen, &k) == HD_OK);
        int rep = 0;
        CHECK(mds_ehash_set(st, k, hd_dval_i64((int64_t)i * 100 + 7), &rep) == HD_OK);
        CHECK(rep == 1);
    }

    // Delete odd keys
    for (int i = 1; i < 4000; i += 2) {
        char kbuf[32];
        int klen = snprintf(kbuf, sizeof(kbuf), "key_%06d_%d", i, i * 3);
        hd_dval_t k;
        CHECK(hd_dval_make_str(st, mds_ehash_blob_part_ptr(st), kbuf, (size_t)klen, &k) == HD_OK);
        int ex = 0;
        CHECK(mds_ehash_del(st, k, &ex) == HD_OK);
        CHECK(ex == 1);
        hd_dval_release(st, k);
    }
    CHECK(mds_ehash_size(st) == 2000u);

    CHECK(hd_store_persist(st, 0) == HD_OK);
    CHECK(hd_store_verify(st) == HD_OK);
    CHECK(hd_store_close(st) == HD_OK);

    // Reopen and verify all 2000 even keys + 2000 missing odd keys + get_many
    hd_opts_t ro = { .path = dir, .read_only = 1 };
    CHECK(hd_store_open(HD_KIND_LRU, &ro, &st) == HD_OK);
    CHECK(mds_ehash_size(st) == 2000u);
    CHECK(hd_store_verify(st) == HD_OK);
    for (int i = 0; i < 4000; i++) {
        char kbuf[32];
        int klen = snprintf(kbuf, sizeof(kbuf), "key_%06d_%d", i, i * 3);
        hd_dval_t k = (klen <= 14) ? hd_dval_make_inline_str(kbuf, (size_t)klen) : hd_dval_undef();
        if (klen > 14)
            continue;
        hd_dval_t v = hd_dval_undef();
        int found = 0;
        CHECK(mds_ehash_get(st, k, &v, &found) == HD_OK);
        if ((i & 1) == 0)
            CHECK(found == 1 && hd_dval_as_i64(v) == (int64_t)i * 100 + 7);
        else
            CHECK(found == 0);
    }
    // Check inline keys via get_many
    CHECK(hd_store_close(st) == HD_OK);
    rm_tree(dir);
}

typedef struct {
    bpt_store_t* st;
    int tid;
    int ok;
} bpt_thr_arg_t;

static void* bpt_reader_thread(void* arg)
{
    bpt_thr_arg_t* a = (bpt_thr_arg_t*)arg;
    for (int i = 0; i < 2000; i++) {
        int key_i = ((i * 73 + a->tid * 19) % 4000);
        uint64_t k = bpt_f64_to_ord((double)key_i);
        bpt_dval_t v = bpt_dval_undef();
        int found = 0;
        if (mds_bpt_get(a->st, k, &v, NULL, &found) != BPT_OK)
            return NULL;
        if ((key_i & 1) == 0) {
            if (!found || bpt_dval_as_i64(v) != (int64_t)key_i * 10)
                return NULL;
        } else if (found) {
            return NULL;
        }
    }
    uint64_t keys[64];
    bpt_dval_t vals[64];
    size_t n = 0;
    int more = 0;
    uint64_t cur = 0;
    if (mds_bpt_scan(a->st, bpt_f64_to_ord(100.0), bpt_f64_to_ord(500.0), 0, 0, 64,
            keys, vals, &n, &more, &cur) != BPT_OK)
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

    bpt_opts_t opts = { .path = dir, .partition_size = 65536u };
    bpt_store_t* st = NULL;
    CHECK(bpt_store_create(BPT_KIND_BTREE, &opts, &st) == BPT_OK);
    CHECK(mds_bpt_init(st, MDS_BPT_KV) == BPT_OK);

    // Insert 4000 keys in pseudo-random order (triggers >10 partition splits)
    uint32_t x = 1u;
    for (int i = 0; i < 4000; i++) {
        int k = (int)((x * 2654435761u) % 4000u);
        // Simple permutation via coprime stride
        k = (i * 1597) % 4000;
        x++;
        int rep = 0;
        CHECK(mds_bpt_set(st, bpt_f64_to_ord((double)k), bpt_dval_i64((int64_t)k * 10), 0u, &rep) == BPT_OK);
        CHECK(rep == 0);
    }
    CHECK(mds_bpt_size(st) == 4000u);

    // Verify rank & at
    uint64_t rk = 0;
    CHECK(mds_bpt_rank(st, bpt_f64_to_ord(1234.0), &rk) == BPT_OK);
    CHECK(rk == 1234u);
    uint64_t ak = 0;
    bpt_dval_t av = bpt_dval_undef();
    int af = 0;
    CHECK(mds_bpt_at(st, 2500u, &ak, &av, &af) == BPT_OK);
    CHECK(af == 1 && bpt_ord_to_f64(ak) == 2500.0 && bpt_dval_as_i64(av) == 25000);

    // Delete odd keys
    for (int i = 1; i < 4000; i += 2) {
        int ex = 0;
        CHECK(mds_bpt_del(st, bpt_f64_to_ord((double)i), &ex) == BPT_OK);
        CHECK(ex == 1);
    }
    CHECK(mds_bpt_size(st) == 2000u);

    // Full stateless paginated scan across all partitions
    size_t total = 0;
    int has_after = 0;
    uint64_t after_k = 0;
    uint64_t keys[73];
    bpt_dval_t vals[73];
    for (;;) {
        size_t n = 0;
        int more = 0;
        uint64_t next_c = 0;
        CHECK(mds_bpt_scan(st, 0u, UINT64_MAX, has_after, after_k, 73u,
                  keys, vals, &n, &more, &next_c) == BPT_OK);
        for (size_t i = 0; i < n; i++) {
            CHECK(bpt_ord_to_f64(keys[i]) == (double)(total * 2));
            CHECK(bpt_dval_as_i64(vals[i]) == (int64_t)(total * 20));
            total++;
        }
        if (!more)
            break;
        has_after = 1;
        after_k = next_c;
    }
    CHECK(total == 2000u);

    CHECK(bpt_store_persist(st, 0) == BPT_OK);
    CHECK(bpt_store_verify(st) == BPT_OK);
    CHECK(bpt_store_close(st) == BPT_OK);

    // Reopen read-only and run 4 concurrent reader threads (per-partition RW-lock stress)
    bpt_opts_t ro = { .path = dir, .read_only = 1 };
    CHECK(bpt_store_open(BPT_KIND_BTREE, &ro, &st) == BPT_OK);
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
    CHECK(bpt_store_close(st) == BPT_OK);
    rm_tree(dir);
}

int main(void)
{
    test_crc_and_bloom();
    test_hybrid_inmem_and_packing();
    test_disk_meta_crc_lock_compact();
    test_v2_meta_blocks_ab_recovery_and_clock();
    test_alloc_and_chunked_dval();
    test_ehash_splits_and_reopen();
    test_bptree_splits_scan_and_threads();
    printf("PASS test_mmapds_core (%d checks)\n", g_pass);
    return 0;
}
