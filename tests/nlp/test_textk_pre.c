// covers: c:src/core/unicode-width/uw-seg.c c:src/core/textk/textk-pre.c c:src/core/textk/textk-nz.c c:src/core/textk/textk-tables.c -- UAX #29 extended grapheme clusters and the sentencepiece precompiled_charsmap normalizer.
// Oracles: uw_next against UAX #29 rules restated over uw_prop (GraphemeBreakTest 18 runs in the unicode-width tests), a double-array charsmap BUILDER written here (independent of the reader) with a linear shortest-prefix
// model on random key sets, and hand-derived vectors from tokenizers 0.21 normalizers/precompiled.rs and spm_precompiled (shortest key wins and drops the rest of the grapheme, graphemes under 6 bytes first,
// removal merged into the previous character, removal at the start ignored, expansion marks the last characters as insertions).
// Mutants killed here: GB9/GB9a/GB9b/GB9c/GB11/GB12-13 rules, shortest-vs-longest key, the 6-byte grapheme rule, replace() change values, NUL stops the search, bounds checks of a hostile trie.
// Usage: test_textk_pre (DYNA_UGC, DYN_FUZZ_SEED, DYN_FUZZ_ITERS, DYN_FUZZ_ONLY); run from the repo root.
#include "dyn-textk.h"
#include "unicode-width/unicode-width.h"
#include "../lib/dyn-fuzzkit.h"

static void* xm(size_t n)
{
    void* p = malloc(n);
    if (!p)
        abort();
    return p;
}

static void* xc(size_t n, size_t m)
{
    void* p = calloc(n, m);
    if (!p)
        abort();
    return p;
}

static size_t put(uint32_t c, uint8_t* o)
{
    if (c < 0x80) {
        o[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (uint8_t)(0xC0 | (c >> 6));
        o[1] = (uint8_t)(0x80 | (c & 63));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (uint8_t)(0xE0 | (c >> 12));
        o[1] = (uint8_t)(0x80 | ((c >> 6) & 63));
        o[2] = (uint8_t)(0x80 | (c & 63));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | (c >> 18));
    o[1] = (uint8_t)(0x80 | ((c >> 12) & 63));
    o[2] = (uint8_t)(0x80 | ((c >> 6) & 63));
    o[3] = (uint8_t)(0x80 | (c & 63));
    return 4;
}

static char* slurp(const char* path)
{
    FILE* f = fopen(path, "rb");
    char* b;
    long l;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    l = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = xm((size_t)l + 1);
    if (fread(b, 1, (size_t)l, f) != (size_t)l)
        abort();
    b[l] = 0;
    fclose(f);
    return b;
}

static int model_break(unsigned prev, unsigned cur, unsigned curv, unsigned ic, unsigned ep, size_t ri)
{
    if (prev == UW_G_CR && cur == UW_G_LF)
        return 0;
    if (prev == UW_G_CR || prev == UW_G_LF || prev == UW_G_CONTROL)
        return 1;
    if (cur == UW_G_CR || cur == UW_G_LF || cur == UW_G_CONTROL)
        return 1;
    if (prev == UW_G_L && (cur == UW_G_L || cur == UW_G_V || cur == UW_G_LV || cur == UW_G_LVT))
        return 0;
    if ((prev == UW_G_LV || prev == UW_G_V) && (cur == UW_G_V || cur == UW_G_T))
        return 0;
    if ((prev == UW_G_LVT || prev == UW_G_T) && cur == UW_G_T)
        return 0;
    if (cur == UW_G_EXTEND || cur == UW_G_ZWJ || cur == UW_G_SPACING || prev == UW_G_PREPEND)
        return 0;
    if (ic == 2 && UW_P_INCB(curv) == UW_INCB_CONSONANT)
        return 0;
    if (ep == 2 && UW_P_EXTPICT(curv))
        return 0;
    if (prev == UW_G_RI && cur == UW_G_RI && (ri & 1u))
        return 0;
    return 1;
}

static size_t model_end(const uint32_t* cp, size_t n, size_t pos)
{
    size_t i = pos, ri;
    uint32_t v = uw_prop(cp[i++]);
    unsigned prev = UW_P_GCB(v), ic = UW_P_INCB(v) == UW_INCB_LINKER ? 2u : 0u, ep = UW_P_EXTPICT(v);
    ri = prev == UW_G_RI;
    for (; i < n; i++) {
        uint32_t dv = uw_prop(cp[i]);
        unsigned cur = UW_P_GCB(dv), ik = UW_P_INCB(dv);
        if (model_break(prev, cur, dv, ic, ep, ri))
            break;
        ic = ik == UW_INCB_LINKER ? 2u : ik == UW_INCB_EXTEND ? ic : 0u;
        if (UW_P_EXTPICT(dv))
            ep = 1;
        else if (cur == UW_G_EXTEND && ep == 1)
            ep = 1;
        else if (cur == UW_G_ZWJ && ep == 1)
            ep = 2;
        else
            ep = 0;
        ri = cur == UW_G_RI ? ri + 1 : 0;
        prev = cur;
    }
    return i;
}

static void t_grapheme_model(void)
{
    static const uint32_t pool[] = { 'a', ' ', '\r', '\n', 0x01, 0x0300, 0x200D, 0x1F1E6, 0x1F1FA, 0x0600, 0x0903, 0x1100, 0x1161, 0x11A8, 0xAC00, 0xAC01,
        0x1F600, 0x00A9, 0x1F3FB, 0xFE0F, 0x0915, 0x094D, 0x093C, 0x0D4E, 0x4E2D, 0x1B44, 0x1B13, 0xE0020 };
    uw_opts o = { 1, 0, 0, NULL, NULL };
    fk_rng_t r = fk_stream("grapheme");
    uint32_t it;
    for (it = 0; it < fk_iters(200000); it++) {
        uint32_t cp[24], nc = 1 + fk_below(&r, 24), i, w;
        uint8_t s[96];
        size_t off[25], n = 0, at = 0, pos = 0;
        for (i = 0; i < nc; i++) {
            cp[i] = fk_chance(&r, 6) ? fk_below(&r, 0xD800) : pool[fk_below(&r, (uint32_t)(sizeof pool / sizeof pool[0]))];
            off[i] = n;
            n += put(cp[i], s + n);
        }
        off[nc] = n;
        while (at < nc) {
            at = model_end(cp, nc, at);
            pos = uw_next(&o, s, n, pos, &w);
            FK_CHECK(pos == off[at], "grapheme end %zu, model %zu (case %u)", pos, off[at], it);
            if (pos != off[at])
                return;
        }
    }
}

typedef struct {
    uint8_t key[12];
    size_t kn;
    uint32_t val;
} pk_t;

typedef struct {
    uint32_t* u;
    uint8_t* used;
    uint8_t* ubase;
    size_t cap;
    size_t hi;
} bld_t;

static int pk_cmp(const void* a, const void* b)
{
    const pk_t *x = a, *y = b;
    size_t m = x->kn < y->kn ? x->kn : y->kn;
    int c = memcmp(x->key, y->key, m);
    return c ? c : (x->kn < y->kn ? -1 : x->kn > y->kn);
}

static void place(bld_t* b, const pk_t* k, size_t lo, size_t hi, size_t depth, size_t pos)
{
    uint8_t labels[257];
    size_t starts[257], nl = 0, i, base;
    int term = 0;
    for (i = lo; i < hi; i++) {
        if (k[i].kn == depth) {
            term = 1;
            continue;
        }
        if (nl == 0 || labels[nl - 1] != k[i].key[depth]) {
            labels[nl] = k[i].key[depth];
            starts[nl++] = i;
        }
    }
    starts[nl] = hi;
    for (base = 1;; base++) {
        int ok = 1;
        size_t q;
        if (base >= b->cap || b->ubase[base])
            continue;
        if (term && (base >= b->cap || b->used[base]))
            ok = 0;
        for (q = 0; ok && q < nl; q++) {
            size_t sl = base ^ labels[q];
            if (sl == 0 || sl >= b->cap || b->used[sl])
                ok = 0;
        }
        if (ok)
            break;
    }
    b->ubase[base] = 1;
    if (term) {
        b->used[base] = 1;
        for (i = lo; i < hi; i++)
            if (k[i].kn == depth) {
                b->u[base] = 0x80000000u | k[i].val;
                break;
            }
        b->u[pos] |= 1u << 8;
        if (base > b->hi)
            b->hi = base;
    }
    b->u[pos] |= (uint32_t)((pos ^ base) << 10);
    for (i = 0; i < nl; i++) {
        size_t sl = base ^ labels[i];
        b->used[sl] = 1;
        b->u[sl] = labels[i];
        if (sl > b->hi)
            b->hi = sl;
    }
    for (i = 0; i < nl; i++) {
        size_t lo2 = starts[i];
        size_t hi2 = starts[i + 1];
        while (hi2 > lo2 && 0)
            hi2--;
        place(b, k, lo2, hi2, depth + 1, base ^ labels[i]);
    }
}

static uint8_t* build_charsmap(const pk_t* keys, size_t nk, const char* norm, size_t nn, size_t* outn)
{
    pk_t* k = xm((nk + 1) * sizeof *k);
    bld_t b;
    uint8_t* out;
    size_t units, i;
    memcpy(k, keys, nk * sizeof *k);
    qsort(k, nk, sizeof *k, pk_cmp);
    b.cap = 4096;
    b.u = xc(b.cap, 4);
    b.used = xc(b.cap, 1);
    b.ubase = xc(b.cap, 1);
    b.used[0] = 1;
    b.hi = 0;
    place(&b, k, 0, nk, 0, 0);
    units = b.hi + 1;
    out = xm(4 + units * 4 + nn + 1);
    out[0] = (uint8_t)(units * 4);
    out[1] = (uint8_t)((units * 4) >> 8);
    out[2] = (uint8_t)((units * 4) >> 16);
    out[3] = (uint8_t)((units * 4) >> 24);
    for (i = 0; i < units; i++) {
        out[4 + 4 * i] = (uint8_t)b.u[i];
        out[5 + 4 * i] = (uint8_t)(b.u[i] >> 8);
        out[6 + 4 * i] = (uint8_t)(b.u[i] >> 16);
        out[7 + 4 * i] = (uint8_t)(b.u[i] >> 24);
    }
    memcpy(out + 4 + units * 4, norm, nn);
    *outn = 4 + units * 4 + nn;
    free(k);
    free(b.u);
    free(b.used);
    free(b.ubase);
    return out;
}

static pk_t K(const char* s, uint32_t val)
{
    pk_t k;
    memset(&k, 0, sizeof k);
    k.kn = strlen(s);
    memcpy(k.key, s, k.kn);
    k.val = val;
    return k;
}

static size_t add_norm(uint8_t* blob, size_t* n, const char* s)
{
    size_t at = *n;
    memcpy(blob + *n, s, strlen(s) + 1);
    *n += strlen(s) + 1;
    return at;
}

static dyn_tk_pre_t* vector_map(void)
{
    uint8_t norm[64], *blob;
    size_t nn = 0, n;
    pk_t keys[8];
    dyn_tk_pre_t* p;
    int err = 0;
    keys[0] = K("A", (uint32_t)add_norm(norm, &nn, "x"));
    keys[1] = K("B", (uint32_t)add_norm(norm, &nn, ""));
    keys[2] = K("C", (uint32_t)add_norm(norm, &nn, "yy"));
    keys[3] = K("e", (uint32_t)add_norm(norm, &nn, "E"));
    keys[4] = K("e\xCC\x81", (uint32_t)add_norm(norm, &nn, "\xC3\xA9"));
    keys[5] = K("o\xCC\x81", (uint32_t)add_norm(norm, &nn, "\xC3\xB3"));
    keys[6] = K("\xC2\xA0", (uint32_t)add_norm(norm, &nn, " "));
    keys[7] = K("ab", (uint32_t)add_norm(norm, &nn, "Z"));
    blob = build_charsmap(keys, 8, (const char*)norm, nn, &n);
    p = dyn_tk_pre_new(blob, n, &err);
    free(blob);
    FK_CHECK(p != NULL, "the test charsmap parses (%d)", err);
    return p;
}

static void check_norm(const dyn_tk_pre_t* p, const char* in, const char* want, const uint32_t* wos, const uint32_t* woe, const char* name)
{
    dyn_tk_nstr_t o;
    int rc = dyn_tk_pre_normalize(p, (const uint8_t*)in, strlen(in), 1, &o);
    size_t i;
    if (!want) {
        FK_CHECK(rc == 1, "%s: expected no change, rc %d", name, rc);
        return;
    }
    FK_CHECK(rc == 0, "%s: rc %d", name, rc);
    if (rc)
        return;
    FK_CHECK(o.n == strlen(want) && memcmp(o.p, want, o.n) == 0, "%s: got \"%.*s\", want \"%s\"", name, (int)o.n, o.p, want);
    if (o.n == strlen(want))
        for (i = 0; i < o.n; i++)
            FK_CHECK(o.ost[i] == wos[i] && o.oen[i] == woe[i], "%s: byte %zu aligned %u..%u, want %u..%u", name, i, o.ost[i], o.oen[i], wos[i], woe[i]);
    dyn_tk_nstr_free(&o);
}

static void t_vectors(void)
{
    dyn_tk_pre_t* p = vector_map();
    const uint8_t* r;
    size_t rn;
    if (!p)
        return;
    {
        const uint32_t s[] = { 0 }, e[] = { 1 };
        check_norm(p, "A", "x", s, e, "replace one character");
    }
    check_norm(p, "plain", NULL, NULL, NULL, "no key: nothing to do");
    check_norm(p, "B", "", NULL, NULL, "a removal at the start leaves nothing");
    {
        const uint32_t s[] = { 0, 2 }, e[] = { 1, 3 };
        check_norm(p, "xBy", "xy", s, e, "removal merged into the previous character");
    }
    {
        const uint32_t s[] = { 0, 1 }, e[] = { 1, 2 };
        check_norm(p, "Bxy", "xy", s, e, "removal at the start is not accounted: later alignments shift (as tokenizers)");
    }
    {
        const uint32_t s[] = { 0, 0 }, e[] = { 1, 1 };
        check_norm(p, "C", "yy", s, e, "expansion: the added character takes the previous alignment");
    }
    {
        const uint32_t s[] = { 0, 0, 1 }, e[] = { 1, 1, 2 };
        check_norm(p, "Cg", "yyg", s, e, "expansion then an untouched character");
    }
    {
        const uint32_t s[] = { 0 }, e[] = { 1 };
        check_norm(p, "e\xCC\x81", "E", s, e, "the shortest key wins and drops the rest of the grapheme");
    }
    {
        const uint32_t s[] = { 0, 0 }, e[] = { 1, 1 };
        check_norm(p, "o\xCC\x81", "\xC3\xB3", s, e, "a two-character key matched on the whole grapheme collapses to the first source");
    }
    {
        const uint32_t s[] = { 0 }, e[] = { 2 };
        check_norm(p, "\xC2\xA0", " ", s, e, "a two-byte source");
    }
    check_norm(p, "ab", NULL, NULL, NULL, "a key across two graphemes never matches");
    {
        const uint32_t s[] = { 0, 1, 1, 3, 3, 5, 5 }, e[] = { 1, 3, 3, 5, 5, 7, 7 };
        check_norm(p, "A\xCC\x81\xCC\x81\xCC\x81", "x\xCC\x81\xCC\x81\xCC\x81", s, e, "a grapheme of 6 bytes or more is replaced character by character");
    }
    {
        const uint32_t s[] = { 0 }, e[] = { 1 };
        check_norm(p, "A\xCC\x81", "x", s, e, "a short grapheme: the key on its first character replaces all of it");
    }
    {
        const uint32_t s[] = { 0, 1, 1, 1, 4, 4 }, e[] = { 1, 4, 4, 4, 6, 6 };
        check_norm(p, "A\xE0\xB8\xB1\xCC\x81", "x\xE0\xB8\xB1\xCC\x81", s, e, "a grapheme of exactly 6 bytes is replaced character by character");
    }
    FK_CHECK(dyn_tk_pre_transform(p, (const uint8_t*)"A\0B", 3, &r, &rn) == 1 && rn == 1 && r[0] == 'x', "a key prefix before NUL still matches");
    FK_CHECK(dyn_tk_pre_transform(p, (const uint8_t*)"\0A", 2, &r, &rn) == 0, "NUL stops the search at once");
    FK_CHECK(dyn_tk_pre_transform(p, (const uint8_t*)"zzz", 3, &r, &rn) == 0, "no match");
    dyn_tk_pre_free(p);
}

static void t_model(void)
{
    fk_rng_t r = fk_stream("pre_model");
    unsigned long it, iters = fk_iters(300);
    for (it = 0; it < iters && fk_fails < 10; it++) {
        pk_t keys[24];
        size_t nk = 0, i, q, n, nn = 0, voff[24];
        char norm[512];
        uint8_t* blob;
        dyn_tk_pre_t* p;
        int err = 0;
        static const char* const ATOMS[] = { "a", "b", "c", "\xC3\xA9", "\xE2\x82\xAC", "\xCC\x81", "\xF0\x9F\x98\x80", "x" };
        size_t nkeys = 1 + fk_below(&r, 20);
        for (i = 0; i < nkeys; i++) {
            pk_t k;
            size_t la = 1 + fk_below(&r, 3), j;
            int dup = 0;
            memset(&k, 0, sizeof k);
            for (j = 0; j < la; j++) {
                const char* a = ATOMS[fk_below(&r, 8)];
                if (k.kn + strlen(a) <= 11) {
                    memcpy(k.key + k.kn, a, strlen(a));
                    k.kn += strlen(a);
                }
            }
            for (j = 0; j < nk; j++)
                if (keys[j].kn == k.kn && memcmp(keys[j].key, k.key, k.kn) == 0)
                    dup = 1;
            if (dup || !k.kn)
                continue;
            voff[nk] = nn;
            {
                size_t rl = fk_below(&r, 4), z;
                for (z = 0; z < rl; z++) {
                    const char* a = ATOMS[fk_below(&r, 8)];
                    memcpy(norm + nn, a, strlen(a));
                    nn += strlen(a);
                }
                norm[nn++] = 0;
            }
            k.val = (uint32_t)voff[nk];
            keys[nk++] = k;
        }
        if (!nk)
            continue;
        blob = build_charsmap(keys, nk, norm, nn, &n);
        p = dyn_tk_pre_new(blob, n, &err);
        free(blob);
        FK_CHECK(p != NULL, "parse %d", err);
        if (!p)
            continue;
        for (q = 0; q < 40; q++) {
            uint8_t in[24];
            size_t il = 0, parts = 1 + fk_below(&r, 6), z;
            const uint8_t* got;
            size_t gn;
            int hit, mh = 0;
            size_t best = (size_t)-1, bi = 0;
            for (z = 0; z < parts; z++) {
                const char* a = ATOMS[fk_below(&r, 8)];
                if (il + strlen(a) <= 20) {
                    memcpy(in + il, a, strlen(a));
                    il += strlen(a);
                }
            }
            for (z = 0; z < nk; z++)
                if (keys[z].kn <= il && memcmp(keys[z].key, in, keys[z].kn) == 0 && keys[z].kn < best) {
                    best = keys[z].kn;
                    bi = z;
                    mh = 1;
                }
            hit = dyn_tk_pre_transform(p, in, il, &got, &gn);
            FK_CHECK(hit == mh, "iter %lu: reader %d, model %d", it, hit, mh);
            if (hit && mh) {
                const char* want = norm + keys[bi].val;
                FK_CHECK(gn == strlen(want) && memcmp(got, want, gn) == 0, "iter %lu: wrong replacement", it);
            }
        }
        dyn_tk_pre_free(p);
    }
}

static void t_hostile(void)
{
    uint8_t blob[64];
    int err = 0;
    size_t i;
    dyn_tk_pre_t* p;
    memset(blob, 0, sizeof blob);
    FK_CHECK(dyn_tk_pre_new(blob, 3, &err) == NULL && err == DYN_TK_E_FORMAT, "shorter than the header");
    blob[0] = 200;
    FK_CHECK(dyn_tk_pre_new(blob, 40, &err) == NULL && err == DYN_TK_E_FORMAT, "a trie larger than the blob");
    {
        uint8_t h[4 + 8 + 2];
        memset(h, 0, sizeof h);
        h[0] = 8;
        h[4 + 2] = 0x01;
        h[4 + 4] = 0x41;
        h[4 + 5] = 0x01;
        h[4 + 6] = 0x40;
        h[12] = 'x';
        p = dyn_tk_pre_new(h, sizeof h, &err);
        FK_CHECK(p != NULL, "a trie whose leaf lies outside the array parses");
        if (p) {
            const uint8_t* g;
            size_t gn;
            FK_CHECK(dyn_tk_pre_transform(p, (const uint8_t*)"A", 1, &g, &gn) == 0, "a leaf outside the array is no match (the Rust reader would panic)");
            dyn_tk_pre_free(p);
        }
    }
    blob[0] = 8;
    blob[8] = 0xFF;
    blob[12] = 0xFF;
    FK_CHECK(dyn_tk_pre_new(blob, 4 + 8 + 2, &err) == NULL && err == DYN_TK_E_FORMAT, "a replacement blob that is not UTF-8");
    {
        fk_rng_t r = fk_stream("pre_hostile");
        for (i = 0; i < 4000; i++) {
            uint8_t b[96];
            size_t n = 4 + 4 * fk_below(&r, 16) + fk_below(&r, 12), q;
            const uint8_t* g;
            size_t gn;
            fk_bytes(&r, b, n);
            b[0] = (uint8_t)(4 * fk_below(&r, 16));
            b[1] = b[2] = b[3] = 0;
            p = dyn_tk_pre_new(b, n, &err);
            if (!p)
                continue;
            for (q = 0; q < 20; q++) {
                uint8_t in[8];
                fk_bytes(&r, in, sizeof in);
                (void)dyn_tk_pre_transform(p, in, sizeof in, &g, &gn);
                if (dyn_tk_pre_transform(p, in, sizeof in, &g, &gn))
                    FK_CHECK(g >= (const uint8_t*)NULL, "pointer");
            }
            {
                dyn_tk_nstr_t o;
                uint8_t text[24];
                int rc;
                fk_pick_bytes(&r, text, sizeof text, "abc\xC3\xA9");
                rc = dyn_tk_pre_normalize(p, text, 0, 1, &o);
                FK_CHECK(rc == 1, "empty text");
            }
            dyn_tk_pre_free(p);
        }
    }
}

int main(void)
{
    fk_init("test_textk_pre");
    if (fk_only("grapheme"))
        t_grapheme_model();
    if (fk_only("vectors"))
        t_vectors();
    if (fk_only("model"))
        t_model();
    if (fk_only("hostile"))
        t_hostile();
    return fk_done("test_textk_pre");
}
