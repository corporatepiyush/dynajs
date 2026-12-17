#include "common.h"
#include FV_KERNEL

#ifndef NS
#define NS 2
#endif
#define HLEN (160u + 40u * NS)
#ifndef ELEM
#define ELEM 8
#endif
#ifndef NSV
#define NSV 1
#endif
#ifndef SLOT
#define SLOT 256u
#endif

uint32_t dyn_crc32c(const uint8_t* data, size_t len)
{
    uint32_t s = 0, i;
    for (i = 0; i < len; i++)
        s ^= (uint32_t)data[i] << ((i & 3u) * 8u);
    return s;
}

static uint32_t l32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t l64(const uint8_t* p) { return (uint64_t)l32(p) | ((uint64_t)l32(p + 4) << 32); }
static void s32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void s64(uint8_t* p, uint64_t v) { s32(p, (uint32_t)v); s32(p + 4, (uint32_t)(v >> 32)); }
static void rnd(uint8_t* p, size_t n) { size_t i; for (i = 0; i < n; i++) p[i] = nondet_u8(); }

static int m_slot_ok(const uint8_t* h, uint32_t slot_size, uint32_t idx)
{
    uint8_t cp[SLOT];
    uint32_t nsect = l32(h + 24), hlen, i;
    static const uint8_t magic[8] = { 'D', 'Y', 'N', 'A', 'P', 'F', '\n', 0x1a };
    if (memcmp(h, magic, 8) != 0 || l32(h + 8) != 1u || l32(h + 132) != idx || l32(h + 12) != 0x01020304u)
        return 0;
    if (nsect > 4096u || 160u + nsect * 40u > slot_size)
        return 0;
    hlen = 160u + nsect * 40u;
    for (i = 0; i < hlen; i++)
        cp[i] = (i >= 128 && i < 132) ? 0 : h[i];
    return dyn_crc32c(cp, hlen) == l32(h + 128);
}

static void build_slot(uint8_t* h, uint32_t idx, uint32_t ns, int fix)
{
    static const uint8_t magic[8] = { 'D', 'Y', 'N', 'A', 'P', 'F', '\n', 0x1a };
    memset(h, 0, SLOT);
    memcpy(h, magic, 8);
    s32(h + 8, 1u);
    s32(h + 12, 0x01020304u);
    rnd(h + 16, 4);
    rnd(h + 20, 4);
    s32(h + 24, ns);
    s32(h + 28, 16384u);
    rnd(h + 32, 32);
    s32(h + 132, idx);
    rnd(h + 136, 24);
    rnd(h + 160, ns * 40u);
    s32(h + 128, 0);
    if (fix)
        s32(h + 128, dyn_crc32c(h, 160u + ns * 40u));
    else
        rnd(h + 128, 4);
}

void h_slot_ok(void)
{
    uint32_t idx = nondet_u32(), i, nsect;
    uint8_t* h = malloc(HLEN);
    int got, want;
    __CPROVER_assume(h != NULL);
    for (i = 0; i < HLEN; i++)
        h[i] = nondet_u8();
    s32(h + 24, NS);
    want = m_slot_ok(h, HLEN, idx);
    got = pf_slot_ok(h, HLEN, idx);
    nsect = l32(h + 24);
    __CPROVER_assert(nsect == NS, "harness fixes the section count");
    __CPROVER_assert(got == want, "slot validity equals the model");
    free(h);
}

void h_encode_ok(void)
{
    dyn_persist_w w;
    dyn_persist_sect sc[2];
    pf_slot_info si;
    uint8_t* h;
    uint32_t i, pos = nondet_u32();
    memset(&w, 0, sizeof w);
    memset(sc, 0, sizeof sc);
    memset(&si, 0, sizeof si);
    w.ns = NS;
    w.s = sc;
    w.type_id = nondet_u32();
    w.flags = nondet_u32();
    w.count = nondet_u64();
    w.lineage = nondet_u64();
    for (i = 0; i < NS; i++) {
        sc[i].kind = nondet_u32();
        sc[i].tag = nondet_u32();
        sc[i].elem = nondet_u32();
        sc[i].flags = nondet_u32();
        sc[i].off = nondet_u64();
        sc[i].len = nondet_u64();
        sc[i].crc = nondet_u32();
    }
    for (i = 0; i < DYN_PERSIST_NPARAMS; i++)
        w.params[i] = nondet_u64();
    w.slot_size = HLEN;
    si.slot = nondet_u32() & 1u;
    si.gen = nondet_u64();
    si.file_size = nondet_u64();
    si.base_end = nondet_u64();
    si.ov_off = nondet_u64();
    si.ov_count = nondet_u32();
    si.ov_crc = nondet_u32();
    h = malloc(HLEN);
    __CPROVER_assume(h != NULL);
    pf_slot_encode(h, &w, &si);
    __CPROVER_assert(pf_slot_ok(h, HLEN, si.slot) == 1, "an encoded slot validates");
    __CPROVER_assert(pf_slot_ok(h, HLEN, si.slot ^ 1u) == 0, "an encoded slot is bound to its index");
    __CPROVER_assert(l64(h + 56) == si.gen && l64(h + 40) == si.file_size && l32(h + 24) == NS, "encoded fields read back");
    __CPROVER_assume(pos < HLEN && (pos < 24u || pos > 27u));
    h[pos] ^= (uint8_t)(nondet_u8() | 1u);
    __CPROVER_assert(pf_slot_ok(h, HLEN, si.slot) == 0, "any single-byte change inside the header is detected");
    free(h);
}

int fv_ok[2];

int fv_slot_stub(const uint8_t* h, uint32_t slot_size, uint32_t idx)
{
    uint32_t nsect = l32(h + 24);
    int r = fv_ok[idx & 1u];
    if (r)
        __CPROVER_assume(nsect <= 4096u && 160u + (uint64_t)nsect * 40u <= slot_size);
    return r;
}

void h_parse(void)
{
    size_t total = 64u + 2u * SLOT, i;
    uint64_t fsize = nondet_u64();
    uint32_t expect = nondet_u32(), want;
    uint8_t h[64u + 2u * SLOT];
    pf_hdr out;
    int rc;
    for (i = 0; i < total; i++)
        h[i] = nondet_u8();
    s32(h + 16, SLOT);
    s32(h + 64 + 24, NSV);
    s32(h + 64 + SLOT + 24, NSV);
    if (NSV) {
        s32(h + 64 + 160 + 8, ELEM);
        s32(h + 64 + SLOT + 160 + 8, ELEM);
    }
    fv_ok[0] = nondet_int() & 1;
    fv_ok[1] = nondet_int() & 1;
    rc = pf_parse(h, total, fsize, expect, &out, NULL);
    if (rc != 0)
        return;
    __CPROVER_assert(fv_ok[0] || fv_ok[1], "success needs an intact slot");
    want = fv_ok[0] && fv_ok[1] ? (l64(h + 64 + SLOT + 56) > l64(h + 64 + 56) ? 1u : 0u) : (fv_ok[0] ? 0u : 1u);
    __CPROVER_assert(out.slot == want, "recovery picks the intact slot with the newest generation");
    __CPROVER_assert(out.gen == l64(h + 64 + (size_t)want * SLOT + 56), "reported generation is the picked slot's");
    __CPROVER_assert(out.file_size <= fsize, "declared size does not exceed the file");
    __CPROVER_assert(out.nsect == NSV && out.table >= h && out.table + (size_t)out.nsect * DYN_PERSIST_SEC <= h + total, "section table inside the buffer");
    __CPROVER_assert(out.base_end >= 64u + 2u * (uint64_t)SLOT && out.base_end <= out.file_size, "base extent inside the file");
    for (i = 0; i < 2; i++) {
        const uint8_t* t = out.table + i * DYN_PERSIST_SEC;
        uint64_t off, len;
        if (i >= out.nsect)
            break;
        off = l64(t + 16);
        len = l64(t + 24);
        __CPROVER_assert(off >= 64u + 2u * (uint64_t)SLOT && off <= out.file_size && len <= out.file_size - off, "section data inside the file");
        __CPROVER_assert(l32(t + 8) != 0 && len % l32(t + 8) == 0, "section length is a multiple of the element size");
    }
}
