// covers: c:src/modules/smpp/smpp-eng.c -- forced allocation failure at every allocation of the CPU-side engine for deliver_sm
// A failed job may not leave a delivery frame the JS thread would hand to onDeliver (and acknowledge) unfinished, and may not leak.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static long live, allocs, fail_at;
static int failed;

static int fail_now(void)
{
    if (fail_at && ++allocs == fail_at) {
        failed = 1;
        return 1;
    }
    return 0;
}

static void* eh_malloc(size_t n)
{
    void* p = fail_now() ? NULL : malloc(n);
    live += p != NULL;
    return p;
}

static void* eh_calloc(size_t k, size_t n)
{
    void* p = fail_now() ? NULL : calloc(k, n);
    live += p != NULL;
    return p;
}

static void* eh_realloc(void* old, size_t n)
{
    void* p = fail_now() ? NULL : realloc(old, n);
    live += p != NULL && old == NULL;
    return p;
}

static void eh_free(void* p)
{
    live -= p != NULL;
    free(p);
}

#define malloc(n) eh_malloc(n)
#define calloc(k, n) eh_calloc(k, n)
#define realloc(p, n) eh_realloc(p, n)
#define free(p) eh_free(p)

#include "../../src/core/smppk/smppk-dlr.c"
#include "../../src/core/smppk/smppk-gsm.c"
#include "../../src/core/smppk/smppk-pdu.c"
// seg.c and win.c each have a static find()
#define find reasm_find
#include "../../src/core/smppk/smppk-seg.c"
#undef find
#include "../../src/core/smppk/smppk-win.c"
#include "../../src/modules/smpp/smpp-eng.c"

static int fails, checks;

static void check(int ok, const char* name, long at, const char* what)
{
    checks++;
    if (!ok && ++fails <= 12)
        printf("  FAIL: [%s, allocation %ld] %s\n", name, at, what);
}

static void put_deliver(dyn_sb_t* out, uint32_t seq, const char* text, unsigned total, unsigned part)
{
    uint8_t sm[200], udh[7];
    size_t n = 0;
    smppk_pdu_t p;
    smppk_pdu_init(&p);
    p.id = SMPPK_DELIVER_SM;
    p.seq = seq;
    p.s[SS_SRC].p = "111";
    p.s[SS_SRC].n = 3;
    p.s[SS_DST].p = "222";
    p.s[SS_DST].n = 3;
    p.v[SV_DC] = 3;
    if (total > 1) {
        n = smppk_udh_concat(udh, 7, total, part, 0);
        memcpy(sm, udh, n);
        p.v[SV_ESM] = 0x40;
    }
    memcpy(sm + n, text, strlen(text));
    p.sm = sm;
    p.sm_len = (uint32_t)(n + strlen(text));
    if (smppk_encode(out, &p) != SMPPK_OK) {
        printf("cannot build a PDU\n");
        exit(1);
    }
}

// first is fed with no faults; second (which may be empty) runs with allocation `at` failing
static int scenario(const char* name, const dyn_sb_t* first, const dyn_sb_t* second, int sweep, const char* want, long at)
{
    smpp_cfg_t cfg;
    smpp_eng_t e;
    smpp_job_t j;
    smpp_frame_t* f;
    int delivered = 0;
    memset(&cfg, 0, sizeof cfg);
    cfg.pdu_max = 65536;
    cfg.rx = 1;
    cfg.max_segments = 255;
    cfg.reasm_msgs = 8;
    cfg.reasm_bytes = 1u << 20;
    cfg.reasm_ms = 1000;
    live = 0;
    fail_at = 0;
    failed = 0;
    smpp_eng_init(&e, &cfg);
    if (first->n) {
        memset(&j, 0, sizeof j);
        j.in = (uint8_t*)first->p;
        j.n = first->n;
        j.now = 1000;
        smpp_eng_work(&e, &j);
        smpp_frames_free(j.fh);
    }
    memset(&j, 0, sizeof j);
    j.in = (uint8_t*)second->p;
    j.n = second->n;
    j.sweep = sweep;
    j.now = sweep ? 100000 : 1001;
    allocs = 0;
    fail_at = at;
    smpp_eng_work(&e, &j);
    fail_at = 0;
    for (f = j.fh; f; f = f->next) {
        if (f->kind != FK_DELIVER)
            continue;
        delivered++;
        check(f->has_text && f->text.n == strlen(want) && !memcmp(f->text.p, want, f->text.n), name, at, "a delivery frame is incomplete");
    }
    if (!j.rc && !delivered && sweep) {
        smpp_frames_free(j.fh);
        j.fh = j.ft = NULL;
        smpp_eng_work(&e, &j);
        for (f = j.fh; f; f = f->next)
            delivered += f->kind == FK_DELIVER && f->has_text && f->text.n == strlen(want);
    }
    if (!j.rc)
        check(delivered == 1, name, at, "the job reports success and the message is lost");
    smpp_frames_free(j.fh);
    smpp_eng_free(&e);
    check(live == 0, name, at, "allocations are left over");
    return failed;
}

static void sweep_all(const char* name, const dyn_sb_t* first, const dyn_sb_t* second, int sweep, const char* want)
{
    long at;
    scenario(name, first, second, sweep, want, 0);
    for (at = 1; at < 200 && scenario(name, first, second, sweep, want, at); at++)
        ;
    check(at > 1 && at < 200, name, at, "the fault sweep did not run to the end");
    printf("case: %s: %ld failing allocations\n", name, at - 1);
}

int main(void)
{
    dyn_sb_t none, one, part1, part2;
    dyn_sb_init(&none);
    dyn_sb_init(&one);
    dyn_sb_init(&part1);
    dyn_sb_init(&part2);
    put_deliver(&one, 1, "hello", 1, 1);
    put_deliver(&part1, 2, "hello ", 2, 1);
    put_deliver(&part2, 3, "world", 2, 2);
    sweep_all("single deliver_sm", &none, &one, 0, "hello");
    sweep_all("last part of a concatenated message", &part1, &part2, 0, "hello world");
    sweep_all("reassembly timeout", &part1, &none, 1, "hello ");
    dyn_sb_free(&one);
    dyn_sb_free(&part1);
    dyn_sb_free(&part2);
    printf("smpp_eng: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
