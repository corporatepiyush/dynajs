#include "core/dyn-smppk.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_smppk: oracle failed at line %d\n", line);
    abort();
}

#define FZ(c)                 \
    do {                      \
        if (!(c))             \
            fz_die(__LINE__); \
    } while (0)

static uint32_t be32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static size_t chunk_of(unsigned split, size_t at, size_t left)
{
    size_t c;
    if (!split)
        return left;
    c = 1 + (split * 31u + at * 7u) % (split & 15u ? split & 15u : 3u);
    return c < left ? c : left;
}

typedef struct {
    const uint8_t* p;
    size_t n, at;
    int bad;
} rd_t;

static uint8_t rd_u8(rd_t* r)
{
    if (r->at >= r->n) {
        r->bad = 1;
        return 0;
    }
    return r->p[r->at++];
}

static size_t rd_cstr(rd_t* r, const uint8_t** s)
{
    size_t k = r->at;
    while (k < r->n && r->p[k])
        k++;
    if (k >= r->n) {
        r->bad = 1;
        *s = r->p + r->n;
        return 0;
    }
    *s = r->p + r->at;
    k -= r->at;
    r->at += k + 1;
    return k;
}

static int str_eq(smppk_str_t a, const uint8_t* b, size_t bn)
{
    return a.n == bn && (bn == 0 || !memcmp(a.p, b, bn));
}

static int time_len_ok(size_t n)
{
    return n == 0 || n == 16;
}

static void model_message(const uint8_t* raw, size_t n, const smppk_pdu_t* d, uint32_t st)
{
    rd_t r = { raw + 16, n - 16, 0, 0 };
    const uint8_t *svc, *src, *dst, *sch, *val, *sm;
    size_t svcn, srcn, dstn, schn, valn, smn;
    uint8_t stn, snp, dtn, dnp, esm, proto, prio, reg, repl, dc, def;
    int ok;
    svcn = rd_cstr(&r, &svc);
    stn = rd_u8(&r);
    snp = rd_u8(&r);
    srcn = rd_cstr(&r, &src);
    dtn = rd_u8(&r);
    dnp = rd_u8(&r);
    dstn = rd_cstr(&r, &dst);
    esm = rd_u8(&r);
    proto = rd_u8(&r);
    prio = rd_u8(&r);
    schn = rd_cstr(&r, &sch);
    valn = rd_cstr(&r, &val);
    reg = rd_u8(&r);
    repl = rd_u8(&r);
    dc = rd_u8(&r);
    def = rd_u8(&r);
    smn = rd_u8(&r);
    sm = r.p + r.at;
    if (r.at + smn > r.n)
        r.bad = 1;
    else
        r.at += smn;
    while (!r.bad && r.at < r.n) {
        size_t l;
        if (r.at + 4 > r.n) {
            r.bad = 1;
            break;
        }
        l = (size_t)r.p[r.at + 2] << 8 | r.p[r.at + 3];
        if (r.at + 4 + l > r.n)
            r.bad = 1;
        else
            r.at += 4 + l;
    }
    ok = !r.bad && time_len_ok(schn) && time_len_ok(valn);
    if (st == 0) {
        FZ(ok);
        FZ(str_eq(d->s[SS_SVC], svc, svcn) && str_eq(d->s[SS_SRC], src, srcn) && str_eq(d->s[SS_DST], dst, dstn) && str_eq(d->s[SS_SCHED], sch, schn) && str_eq(d->s[SS_VALID], val, valn));
        FZ(d->v[SV_SRCTON] == stn && d->v[SV_SRCNPI] == snp && d->v[SV_DSTTON] == dtn && d->v[SV_DSTNPI] == dnp && d->v[SV_ESM] == esm && d->v[SV_PROTO] == proto && d->v[SV_PRIO] == prio);
        FZ(d->v[SV_REGDLV] == reg && d->v[SV_REPL] == repl && d->v[SV_DC] == dc && d->v[SV_DEFMSG] == def);
        FZ(d->sm_len == smn && (smn == 0 || !memcmp(d->sm, sm, smn)));
    } else
        FZ(!ok || st != 0);
    if (ok && !r.bad)
        FZ(st == 0);
}

static void model_bind(const uint8_t* raw, size_t n, const smppk_pdu_t* d, uint32_t st)
{
    rd_t r = { raw + 16, n - 16, 0, 0 };
    const uint8_t *sid, *pw, *stp, *rng;
    size_t a = rd_cstr(&r, &sid), b = rd_cstr(&r, &pw), c = rd_cstr(&r, &stp);
    uint8_t ver = rd_u8(&r), ton = rd_u8(&r), npi = rd_u8(&r);
    size_t e = rd_cstr(&r, &rng);
    if (st == 0) {
        FZ(!r.bad);
        FZ(str_eq(d->s[SS_SYSID], sid, a) && str_eq(d->s[SS_PASSWORD], pw, b) && str_eq(d->s[SS_SYSTYPE], stp, c) && str_eq(d->s[SS_RANGE], rng, e));
        FZ(d->v[SV_VERSION] == ver && d->v[SV_SRCTON] == ton && d->v[SV_SRCNPI] == npi);
    }
}

static int tlv_eq(const smppk_pdu_t* a, const smppk_pdu_t* b)
{
    uint32_t i;
    if (a->ntlv != b->ntlv)
        return 0;
    for (i = 0; i < a->ntlv; i++)
        if (a->tlv[i].tag != b->tlv[i].tag || a->tlv[i].len != b->tlv[i].len || (a->tlv[i].len && memcmp(a->tlv[i].p, b->tlv[i].p, a->tlv[i].len)))
            return 0;
    return 1;
}

static int pdu_same(const smppk_pdu_t* a, const smppk_pdu_t* b)
{
    int i;
    if (a->id != b->id || a->status != b->status || a->seq != b->seq || a->sm_len != b->sm_len || (a->sm_len && memcmp(a->sm, b->sm, a->sm_len)))
        return 0;
    for (i = 0; i < SS_COUNT; i++)
        if (a->s[i].n != b->s[i].n || (a->s[i].n && memcmp(a->s[i].p, b->s[i].p, a->s[i].n)))
            return 0;
    for (i = 0; i < SV_COUNT; i++)
        if (a->v[i] != b->v[i])
            return 0;
    return a->ndests == b->ndests && a->nunsuc == b->nunsuc && tlv_eq(a, b);
}

static void check_pdu(const uint8_t* raw, size_t n)
{
    smppk_pdu_t d, e;
    uint32_t st;
    dyn_sb_t o;
    uint32_t id;
    FZ(n >= 16 && be32(raw) == n);
    id = be32(raw + 4);
    smppk_pdu_init(&d);
    st = smppk_decode(raw, n, &d);
    FZ(d.id == id && d.seq == be32(raw + 12) && d.status == be32(raw + 8));
    if (id == SMPPK_SUBMIT_SM || id == SMPPK_DELIVER_SM)
        model_message(raw, n, &d, st);
    if (id == SMPPK_BIND_TRANSMITTER || id == SMPPK_BIND_RECEIVER || id == SMPPK_BIND_TRANSCEIVER)
        model_bind(raw, n, &d, st);
    if (st == 0) {
        int rc;
        dyn_sb_init(&o);
        rc = smppk_encode(&o, &d);
        if (rc == SMPPK_OK) {
            FZ(be32((const uint8_t*)o.p) == o.n);
            smppk_pdu_init(&e);
            FZ(smppk_decode((const uint8_t*)o.p, o.n, &e) == 0);
            FZ(pdu_same(&d, &e));
            smppk_pdu_free(&e);
        } else
            FZ(rc == SMPPK_EARG);
        dyn_sb_free(&o);
    } else
        FZ(st == SMPPK_RINVCMDLEN || st == SMPPK_RINVMSGLEN || st == SMPPK_RINVCMDID || st == SMPPK_RINVTLVSTREAM || st == SMPPK_RINVTLVLEN || st == SMPPK_RUNKNOWNERR || st == SMPPK_RSYSERR || st < 0x1000);
    smppk_pdu_free(&d);
}

static void run_frames(const uint8_t* p, size_t n, unsigned split, dyn_sb_t* sig, int check)
{
    smppk_frame_t f;
    size_t at = 0, guard = 0;
    int rc = SMPPK_NEED;
    char h[32];
    smppk_frame_init(&f, 4096);
    while (at < n && guard++ < 2 * n + 8) {
        size_t c = chunk_of(split, at, n - at), u = 0;
        rc = smppk_frame_feed(&f, p + at, c, &u);
        FZ(u <= c);
        at += u;
        if (rc == SMPPK_OK) {
            FZ(f.buf.n >= 16 && be32((const uint8_t*)f.buf.p) == f.buf.n);
            if (check)
                check_pdu((const uint8_t*)f.buf.p, f.buf.n);
            snprintf(h, sizeof h, "%zu|", f.buf.n);
            dyn_sb_puts(sig, h);
            dyn_sb_put(sig, f.buf.p, f.buf.n);
            smppk_frame_reset(&f);
            rc = SMPPK_NEED;
        } else if (rc != SMPPK_NEED)
            break;
    }
    snprintf(h, sizeof h, "end%d", rc);
    dyn_sb_puts(sig, h);
    smppk_frame_free(&f);
}

static int utf8_model(const uint8_t* s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint32_t c = s[i], m;
        size_t k, j;
        if (c < 0x80) {
            i++;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF)
            k = 1, m = 0x80, c &= 0x1F;
        else if (c >= 0xE0 && c <= 0xEF)
            k = 2, m = 0x800, c &= 0x0F;
        else if (c >= 0xF0 && c <= 0xF4)
            k = 3, m = 0x10000, c &= 0x07;
        else
            return 0;
        if (i + k >= n)
            return 0;
        for (j = 1; j <= k; j++) {
            if ((s[i + j] & 0xC0) != 0x80)
                return 0;
            c = c << 6 | (s[i + j] & 0x3F);
        }
        if (c < m || c > 0x10FFFFu || (c >= 0xD800 && c <= 0xDFFF))
            return 0;
        i += k + 1;
    }
    return 1;
}

static void pack_model(const uint8_t* s, size_t n, unsigned fill, uint8_t* out, size_t* on)
{
    size_t bits = fill, i, b;
    memset(out, 0, (n * 7 + fill + 7) / 8 + 1);
    for (i = 0; i < n; i++)
        for (b = 0; b < 7; b++, bits++)
            if ((s[i] >> b) & 1u)
                out[bits / 8] |= (uint8_t)(1u << (bits % 8));
    *on = n ? (bits + 7) / 8 : 0;
}

static void run_text(const uint8_t* p, size_t n, unsigned par)
{
    int valid = utf8_model(p, n), kind;
    dyn_sb_t a, b, c;
    FZ(smppk_utf8_valid(p, n) == valid);
    kind = smppk_text_kind(p, n);
    if (!valid) {
        FZ(kind == SMPPK_EBAD);
        return;
    }
    FZ(kind == SMPPK_ENC_GSM7 || kind == SMPPK_ENC_UCS2);
    dyn_sb_init(&a);
    dyn_sb_init(&b);
    dyn_sb_init(&c);
    FZ(smppk_ucs2_encode(p, n, &a) == SMPPK_OK && (a.n & 1) == 0);
    FZ(smppk_ucs2_to_utf8((const uint8_t*)a.p, a.n, &b) == SMPPK_OK && b.n == n && (n == 0 || !memcmp(b.p, p, n)));
    dyn_sb_free(&a);
    dyn_sb_free(&b);
    if (smppk_gsm_septets(p, n, &a) == SMPPK_OK) {
        unsigned fill = par % 7;
        uint8_t pm[2048];
        size_t pmn = 0, i;
        FZ(kind == SMPPK_ENC_GSM7 && a.n * 7 / 8 + 2 <= sizeof pm);
        for (i = 0; i < a.n; i++)
            FZ(((const uint8_t*)a.p)[i] < 0x80);
        FZ(smppk_gsm_to_utf8((const uint8_t*)a.p, a.n, &b) == SMPPK_OK && b.n == n && (n == 0 || !memcmp(b.p, p, n)));
        FZ(smppk_gsm_pack((const uint8_t*)a.p, a.n, fill, &c) == SMPPK_OK);
        pack_model((const uint8_t*)a.p, a.n, fill, pm, &pmn);
        FZ(c.n == pmn && (pmn == 0 || !memcmp(c.p, pm, pmn)));
        dyn_sb_free(&b);
        dyn_sb_init(&b);
        FZ(smppk_gsm_unpack((const uint8_t*)c.p, c.n, fill, &b) == SMPPK_OK);
        FZ(b.n == a.n || (b.n + 1 == a.n && a.n > 0 && ((const uint8_t*)a.p)[a.n - 1] == 0) || (b.n == a.n + 1 && ((const uint8_t*)b.p)[b.n - 1] == 0));
        FZ(!memcmp(b.p, a.p, b.n < a.n ? b.n : a.n));
    } else
        FZ(kind == SMPPK_ENC_UCS2);
    dyn_sb_free(&a);
    dyn_sb_free(&b);
    dyn_sb_free(&c);
    dyn_sb_init(&a);
    if (smppk_latin1_encode(p, n, 0, &a) == SMPPK_OK) {
        dyn_sb_init(&b);
        FZ(smppk_latin1_to_utf8((const uint8_t*)a.p, a.n, 0, &b) == SMPPK_OK && b.n == n && (n == 0 || !memcmp(b.p, p, n)));
        dyn_sb_free(&b);
    }
    dyn_sb_free(&a);
}

static void run_split(const uint8_t* p, size_t n, unsigned par)
{
    uint32_t off[255], len[255];
    size_t np = 0, i, tot = 0;
    int kind = (int)(par % 3), rc;
    size_t first = kind == SMPPK_U_GSM7 ? 160 : 140, part = kind == SMPPK_U_GSM7 ? 153 : 134;
    if (kind == SMPPK_U_UCS2)
        n &= ~(size_t)1;
    rc = smppk_split(p, n, kind, first, part, off, len, 255, &np);
    FZ(rc == SMPPK_OK);
    FZ(np >= 1 && np <= 255);
    if (n <= first)
        FZ(np == 1);
    for (i = 0; i < np; i++) {
        FZ(off[i] == tot);
        FZ(len[i] <= (np == 1 ? first : part));
        if (np > 1 && len[i] == 0)
            fz_die(__LINE__);
        if (kind == SMPPK_U_GSM7) {
            size_t w = off[i];
            while (w < off[i] + len[i])
                w += (p[w] == 0x1B && w + 1 < n) ? 2 : 1;
            FZ(w == off[i] + len[i]);
        }
        if (kind == SMPPK_U_UCS2 && len[i] >= 2 && i + 1 < np)
            FZ(!((p[off[i] + len[i] - 2] & 0xFC) == 0xD8 && (p[off[i] + len[i]] & 0xFC) == 0xDC));
        tot += len[i];
    }
    FZ(tot == n);
}

typedef struct {
    int live;
    uint32_t seq, cmd;
    uint64_t dl;
    void* ck;
    size_t ord;
} wm_t;

static void run_win(const uint8_t* p, size_t n, unsigned par)
{
    uint32_t window = 1 + par % 8, seq, cmd, live = 0;
    smppk_win_t* w = smppk_win_new(window, 100 + par);
    wm_t m[8];
    uint64_t now = 1000;
    size_t i;
    void* ck;
    memset(m, 0, sizeof m);
    FZ(w);
    for (i = 0; i < n; i++) {
        unsigned op = p[i] & 3u, k;
        now += (p[i] >> 2) & 31u;
        if (op <= 1) {
            uint32_t s = smppk_win_open(w, now, 4u + op, (void*)(uintptr_t)(i + 1));
            if (live >= window)
                FZ(s == 0);
            else {
                FZ(s != 0 && s <= SMPPK_SEQ_MAX);
                for (k = 0; k < 8; k++)
                    FZ(!(m[k].live && m[k].seq == s));
                for (k = 0; m[k].live; k++)
                    ;
                m[k] = (wm_t){ 1, s, 4u + op, now + 100 + par, (void*)(uintptr_t)(i + 1), i };
                live++;
            }
        } else if (op == 2 && live) {
            k = (p[i] >> 2) & 7u;
            while (!m[k % 8].live)
                k++;
            k %= 8;
            FZ(smppk_win_close(w, m[k].seq, &cmd, &ck) == 1 && cmd == m[k].cmd && ck == m[k].ck);
            m[k].live = 0;
            live--;
        } else if (op == 3) {
            size_t best = 8, j;
            uint32_t es;
            void* ec;
            for (j = 0; j < 8; j++)
                if (m[j].live && (best == 8 || m[j].dl < m[best].dl || (m[j].dl == m[best].dl && m[j].ord < m[best].ord)))
                    best = j;
            if (best != 8 && m[best].dl <= now) {
                FZ(smppk_win_expire(w, now, &es, &ec) == 1 && es == m[best].seq && ec == m[best].ck);
                m[best].live = 0;
                live--;
            } else
                FZ(smppk_win_expire(w, now, &es, &ec) == 0);
        }
        FZ(smppk_win_inflight(w) == live);
    }
    while (smppk_win_drain(w, &seq, &ck))
        live--;
    FZ(live == 0);
    smppk_win_free(w);
}

typedef struct {
    int live;
    uint8_t key;
    unsigned ref, total, have;
    uint8_t got[4];
    uint8_t d[4][2];
} rm_t;

#define RM_SLOTS 24

static void run_reasm(const uint8_t* p, size_t n, unsigned par)
{
    size_t cap = 3 + par % 10;
    size_t bcap = ((par / 10) & 1u) ? 0 : 6 + (par / 20) % 10;
    smppk_reasm_t* a = smppk_reasm_new(cap, bcap, 100 + par);
    smppk_asm_t out;
    rm_t m[RM_SLOTS];
    size_t order[RM_SLOTS], nord = 0, i;
    uint64_t now = 0;
    memset(m, 0, sizeof m);
    FZ(a);
    for (i = 0; i + 1 < n; i += 2) {
        unsigned key = p[i] & 15u, ref = 1 + ((p[i] >> 4) & 1u), total = 1 + ((p[i] >> 5) & 3u), seq = 1 + (p[i + 1] % total);
        uint8_t kb = (uint8_t)('a' + key), d[2];
        int rc, idx = -1;
        size_t j;
        now += (p[i + 1] >> 4) * 4u;
        while (smppk_reasm_expire(a, now, &out) == 1) {
            int found = 0;
            for (j = 0; j < nord && !found; j++) {
                rm_t* e = &m[order[j]];
                size_t q, want = 0;
                for (q = 0; q < e->total; q++)
                    want += e->got[q] ? 2 : 0;
                if (e->have == out.have && e->total == out.total && want == out.data.n) {
                    found = 1;
                    e->live = 0;
                    memmove(&order[j], &order[j + 1], (nord - j - 1) * sizeof order[0]);
                    nord--;
                }
            }
            FZ(found);
            dyn_sb_free(&out.data);
            dyn_sb_free(&out.meta);
        }
        for (j = 0; j < RM_SLOTS; j++)
            if (m[j].live && m[j].key == kb && m[j].ref == ref)
                idx = (int)j;
        if (idx >= 0 && m[idx].total != total) {
            for (j = 0; j < nord; j++)
                if (order[j] == (size_t)idx) {
                    memmove(&order[j], &order[j + 1], (nord - j - 1) * sizeof order[0]);
                    nord--;
                    break;
                }
            m[idx].live = 0;
            idx = -1;
        }
        if (!(idx >= 0 && m[idx].got[seq - 1])) {
            for (;;) {
                unsigned bsum = 0;
                size_t vi, q;
                int over;
                for (q = 0; q < RM_SLOTS; q++)
                    if (m[q].live)
                        bsum += 2u * m[q].have + 1u;
                over = (idx < 0 && nord >= cap) || (bcap && bsum + 2 + (idx < 0) > bcap);
                if (!over || !nord)
                    break;
                vi = (idx >= 0 && order[0] == (size_t)idx) ? 1 : 0;
                if (vi >= nord) {
                    vi = 0;
                    idx = -1;
                }
                m[order[vi]].live = 0;
                memmove(&order[vi], &order[vi + 1], (nord - vi - 1) * sizeof order[0]);
                nord--;
            }
        }
        d[0] = (uint8_t)seq;
        d[1] = (uint8_t)(p[i + 1] | 1u);
        rc = smppk_reasm_add(a, now, &kb, 1, ref, total, seq, d, 2, (const uint8_t*)"m", 1, &out);
        if (idx < 0) {
            for (idx = 0; idx < RM_SLOTS && m[idx].live; idx++)
                ;
            memset(&m[idx], 0, sizeof m[idx]);
            m[idx].live = 1;
            m[idx].key = kb;
            m[idx].ref = ref;
            m[idx].total = total;
            order[nord++] = (size_t)idx;
        }
        if (!m[idx].got[seq - 1]) {
            m[idx].got[seq - 1] = 1;
            m[idx].have++;
            memcpy(m[idx].d[seq - 1], d, 2);
        }
        if (m[idx].have == m[idx].total) {
            FZ(rc == 1 && out.data.n == 2u * total && out.have == total && out.total == total);
            for (j = 0; j < total; j++)
                FZ(!memcmp(out.data.p + 2 * j, m[idx].d[j], 2));
            dyn_sb_free(&out.data);
            dyn_sb_free(&out.meta);
            m[idx].live = 0;
            for (j = 0; j < nord; j++)
                if (order[j] == (size_t)idx) {
                    memmove(&order[j], &order[j + 1], (nord - j - 1) * sizeof order[0]);
                    nord--;
                    break;
                }
        } else
            FZ(rc == 0);
        FZ(smppk_reasm_count(a) == nord);
        {
            unsigned bs = 0;
            size_t q;
            for (q = 0; q < RM_SLOTS; q++)
                if (m[q].live)
                    bs += 2u * m[q].have + 1u;
            FZ(smppk_reasm_bytes(a) == bs);
        }
    }
    smppk_reasm_free(a);
}

static void run_dlr(const uint8_t* p, size_t n, unsigned par)
{
    smppk_dlr_t d;
    const char* s = (const char*)p;
    int rc = smppk_dlr_parse(s, n, &d);
    const char* fields[8];
    uint32_t lens[8];
    size_t i;
    fields[0] = d.id;
    lens[0] = d.id_n;
    fields[1] = d.sub;
    lens[1] = d.sub_n;
    fields[2] = d.dlvrd;
    lens[2] = d.dlvrd_n;
    fields[3] = d.submit_date;
    lens[3] = d.submit_date_n;
    fields[4] = d.done_date;
    lens[4] = d.done_date_n;
    fields[5] = d.stat;
    lens[5] = d.stat_n;
    fields[6] = d.err;
    lens[6] = d.err_n;
    fields[7] = d.text;
    lens[7] = d.text_n;
    if (rc)
        for (i = 0; i < 8; i++)
            FZ(lens[i] == 0 || (fields[i] >= s && fields[i] + lens[i] <= s + n));
    if (rc == 1) {
        dyn_sb_t o;
        smppk_dlr_t e;
        char id[24], st[12];
        size_t k;
        FZ(d.id && d.stat);
        for (k = 0; k < sizeof id - 1; k++)
            id[k] = (char)('a' + (p[k % (n ? n : 1)] + par) % 26);
        id[sizeof id - 1] = 0;
        memcpy(st, "DELIVRD", 8);
        dyn_sb_init(&o);
        smppk_dlr_format(&o, id, "001", "001", "2601011200", "2601011201", st, "000", "hello world");
        FZ(smppk_dlr_parse(o.p, o.n, &e) == 1);
        FZ(e.id_n == strlen(id) && !memcmp(e.id, id, e.id_n) && e.stat_n == 7 && !memcmp(e.stat, st, 7) && e.text_n == 11);
        dyn_sb_free(&o);
    }
}

static void run_udh(const uint8_t* p, size_t n)
{
    smppk_concat_t c;
    size_t ul = 99, pos = 1, end;
    int rc = smppk_udh_parse(p, n, &ul, &c), want = SMPPK_OK, found = 0;
    unsigned ref = 0, tot = 0, seq = 0;
    if (n < 1 || (size_t)p[0] + 1 > n)
        want = SMPPK_EBAD;
    else {
        end = (size_t)p[0] + 1;
        while (pos < end) {
            size_t l;
            if (pos + 2 > end) {
                want = SMPPK_EBAD;
                break;
            }
            l = p[pos + 1];
            if (pos + 2 + l > end) {
                want = SMPPK_EBAD;
                break;
            }
            if (!found && ((p[pos] == 0 && l == 3) || (p[pos] == 8 && l == 4))) {
                int w = p[pos] == 8;
                unsigned t = p[pos + 2 + (w ? 2 : 1)], q = p[pos + 2 + (w ? 3 : 2)];
                if (t >= 1 && q >= 1 && q <= t) {
                    found = 1;
                    ref = w ? (unsigned)p[pos + 2] << 8 | p[pos + 3] : p[pos + 2];
                    tot = t;
                    seq = q;
                }
            }
            pos += 2 + l;
        }
    }
    FZ(rc == want);
    if (rc == SMPPK_OK) {
        FZ(ul == (size_t)p[0] + 1 && c.found == found);
        if (found)
            FZ(c.ref == ref && c.total == tot && c.seq == seq);
    } else
        FZ(ul == 0);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    unsigned op, par;
    const uint8_t* p;
    size_t n;
    if (size < 2)
        return 0;
    op = data[0] % 8u;
    par = data[1];
    p = data + 2;
    n = size - 2;
    if (n > 4096)
        n = 4096;
    switch (op) {
    case 0:
    case 1: {
        dyn_sb_t a, b;
        dyn_sb_init(&a);
        dyn_sb_init(&b);
        run_frames(p, n, par, &a, 1);
        run_frames(p, n, 0, &b, 0);
        FZ(a.n == b.n && (a.n == 0 || !memcmp(a.p, b.p, a.n)));
        dyn_sb_free(&a);
        dyn_sb_free(&b);
        break;
    }
    case 2:
        run_text(p, n > 600 ? 600 : n, par);
        break;
    case 3:
        run_split(p, n, par);
        break;
    case 4:
        run_win(p, n, par);
        break;
    case 5:
        run_reasm(p, n, par);
        break;
    case 6:
        run_dlr(p, n, par);
        break;
    default:
        run_udh(p, n);
        break;
    }
    return 0;
}
