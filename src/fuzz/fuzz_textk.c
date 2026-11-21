#include "textk_lre.h"
#include "textk_model.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_MAXTEXT 480

static const char* const FZ_AL[8] = { "ab", "abc", "a b", "ab \n", "aab.'", "ab \xC3\xA9", "aA1 \n", "<|e|>ab" };

static const dyn_tk_special_t FZ_SP[2] = { { (const uint8_t*)"<|e|>", 5, 4000 }, { (const uint8_t*)"<|", 2, 4001 } };

static tkl_t fz_lre;
static int fz_lre_ok;
static long fz_calls, fz_fail_at;

static struct {
    int valid;
    uint64_t key;
    tkm_vocab_t m;
    char* text;
    size_t textn;
    dyn_tk_vocab_t* v;
} fz_cache;

static void fz_die(const char* what)
{
    fprintf(stderr, "fuzz_textk oracle: %s\n", what);
    abort();
}

static void* fz_malloc(size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    return malloc(n);
}

static void* fz_realloc(void* p, size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    return realloc(p, n);
}

static void fz_drop(void)
{
    if (!fz_cache.valid)
        return;
    dyn_tk_vocab_unref(fz_cache.v);
    free(fz_cache.text);
    tkm_free(&fz_cache.m);
    fz_cache.valid = 0;
}

static int fz_vocab(uint8_t s0, uint8_t s1, uint8_t s2, const uint8_t* seed, int pat, int specials)
{
    uint64_t key = ((uint64_t)s1 << 24) | ((uint64_t)s2 << 16) | ((uint64_t)(unsigned)pat << 8) | (uint64_t)(unsigned)specials;
    tkm_rng_t r;
    size_t i;
    dyn_tk_err_t err;
    for (i = 0; i < 4; i++)
        key = key * 1099511628211ULL + seed[i];
    if (fz_cache.valid && fz_cache.key == key)
        return 1;
    fz_drop();
    r.s = key;
    tkm_make(&r, FZ_AL[s1 & 7], (uint32_t)s2 * 3u, 2u + ((s1 >> 3) & 15u), &fz_cache.m);
    fz_cache.text = tkm_serialize(&fz_cache.m, &fz_cache.textn, (s0 >> 5) & 1);
    fz_cache.v = dyn_tk_vocab_parse((const uint8_t*)fz_cache.text, fz_cache.textn, pat, specials ? FZ_SP : NULL, specials ? 2 : 0, &err);
    if (!fz_cache.v)
        fz_die("a generated vocabulary does not parse");
    fz_cache.key = key;
    fz_cache.valid = 1;
    return 1;
}

static size_t fz_model(const tkm_vocab_t* m, int pat, const uint8_t* s, size_t n, uint32_t* out, int* skip)
{
    size_t pos = 0, c = 0;
    while (pos < n) {
        size_t e = dyn_tk_split_next(pat, s, n, pos);
        if (e - pos > 400) {
            *skip = 1;
            return 0;
        }
        c += tkm_bpe(m, s + pos, e - pos, out + c);
        pos = e;
    }
    return c;
}

static void fz_check_split(int pat, const uint8_t* s, size_t n)
{
    size_t ends[FZ_MAXTEXT + 8], oe[FZ_MAXTEXT + 8], k = 0, ok = 0, pos = 0;
    if (!fz_lre_ok)
        return;
    while (pos < n) {
        size_t e = dyn_tk_split_next(pat, s, n, pos);
        if (e <= pos || e > n)
            fz_die("split_next made no progress or overran");
        ends[k++] = e;
        pos = e;
    }
    if (tkl_oracle_pieces(&fz_lre, pat, s, n, oe, &ok) != 0)
        fz_die("libregexp failed");
    if (ok != k || memcmp(ends, oe, k * sizeof ends[0]) != 0)
        fz_die("pre-token split differs from libregexp");
}

static void fz_raw_vocab(const uint8_t* d, size_t n, uint8_t s0)
{
    size_t cut = 0, k;
    dyn_tk_err_t err;
    dyn_tk_vocab_t* v;
    while (cut < n && d[cut] != 0)
        cut++;
    for (k = 0; k < 2; k++) {
        fz_calls = 0;
        fz_fail_at = k ? 1 + (long)(s0 & 15u) : 0;
        dyn_tk_set_allocator(fz_malloc, fz_realloc, NULL);
        v = dyn_tk_vocab_parse(d, cut, (s0 >> 4) & 1, (s0 & 32) ? FZ_SP : NULL, (s0 & 32) ? 2 : 0, &err);
        dyn_tk_set_allocator(NULL, NULL, NULL);
        fz_fail_at = 0;
        if (!v) {
            if (err.code >= 0)
                fz_die("a failed parse reports no error");
            continue;
        }
        if (cut < n) {
            const uint8_t* t = d + cut + 1;
            size_t tn = n - cut - 1;
            if (tn <= FZ_MAXTEXT && dyn_tk_utf8_valid(t, tn, NULL)) {
                dyn_tk_enc_t* e = dyn_tk_enc_new(v, 16);
                dyn_tk_out_t out;
                size_t rd, total = 0, bad = 0;
                memset(&out, 0, sizeof out);
                out.grow = 1;
                if (e && dyn_tk_encode(e, t, tn, NULL, &out, &rd) == 0) {
                    if (rd != tn)
                        fz_die("raw vocab encode did not consume the text");
                    if (dyn_tk_decode_size(v, out.ids, out.n, &total, &bad) != 0)
                        fz_die("encoded ids do not decode");
                    if (total != tn)
                        fz_die("raw vocab decode size differs from the text");
                }
                free(out.ids);
                dyn_tk_enc_free(e);
            }
        }
        dyn_tk_vocab_unref(v);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    uint8_t s0, s1, s2;
    int pat, use_cache, lm2, specials;
    const uint8_t* text;
    size_t n, i;
    uint32_t want[FZ_MAXTEXT + 8], got[FZ_MAXTEXT + 8];
    dyn_tk_enc_t* e;
    dyn_tk_out_t out;
    uint8_t mode[2];
    size_t rd = 0;
    int skip = 0, rc;
    if (!fz_lre_ok && tkl_init(&fz_lre) == 0)
        fz_lre_ok = 1;
    if (size < 8)
        return 0;
    s0 = data[0];
    s1 = data[1];
    s2 = data[2];
    if (s0 & 0x80) {
        fz_raw_vocab(data + 1, size - 1, s0);
        return 0;
    }
    pat = s0 & 1;
    use_cache = (s0 >> 1) & 1;
    lm2 = (s0 >> 2) & 1;
    specials = (s0 >> 3) & 1;
    text = data + 8;
    n = size - 8;
    if (n > FZ_MAXTEXT)
        n = FZ_MAXTEXT;
    {
        size_t bad1 = 0, bad2 = 0;
        int v1 = dyn_tk_utf8_valid(text, n, &bad1), v2 = tkm_utf8_valid(text, n, &bad2);
        if (v1 != v2 || (!v1 && bad1 != bad2))
            fz_die("utf8_valid differs from the reference validator");
        {
            uint8_t sc[3 * FZ_MAXTEXT + 8];
            size_t so = dyn_tk_utf8_scrub(text, n, sc), sb = 0;
            if (!tkm_utf8_valid(sc, so, &sb))
                fz_die("scrubbed text is not valid UTF-8");
            if (v1 && (so != n || memcmp(sc, text, n) != 0))
                fz_die("scrub changed valid UTF-8");
        }
        if (!v1)
            return 0;
    }
    fz_vocab(s0, s1, s2, data + 3, pat, specials);
    fz_check_split(pat, text, n);
    mode[0] = (uint8_t)(1 + ((s0 >> 4) & 1));
    mode[1] = (uint8_t)((s0 >> 6) & 1 ? 1 : 0);
    e = dyn_tk_enc_new(fz_cache.v, use_cache ? 32 : 0);
    if (!e)
        fz_die("enc_new failed");
    if (lm2)
        dyn_tk_enc_set_large_min(e, 2);
    memset(&out, 0, sizeof out);
    out.ids = got;
    out.cap = FZ_MAXTEXT + 8;
    rc = dyn_tk_encode(e, text, n, specials ? mode : NULL, &out, &rd);
    if (specials && mode[0] == DYN_TK_MODE_DENY && memmem(text, n, "<|e|>", 5)) {
        if (rc != DYN_TK_E_SPECIAL)
            fz_die("a denied special was not reported");
        dyn_tk_enc_free(e);
        return 0;
    }
    if (rc != 0 || rd != n)
        fz_die("encode failed on valid UTF-8");
    if (!specials || !memmem(text, n, "<|", 2)) {
        size_t wn = fz_model(&fz_cache.m, pat, text, n, want, &skip);
        if (!skip && (wn != out.n || memcmp(want, got, wn * sizeof want[0]) != 0))
            fz_die("ids differ from the naive tiktoken model");
    }
    {
        size_t cnt, total = 0, bad = 0, at = 0, cw = 0, cap = 1 + (size_t)(s1 % 23u);
        uint32_t chunk[FZ_MAXTEXT + 8];
        dyn_tk_out_t c;
        memset(&c, 0, sizeof c);
        if (dyn_tk_encode(e, text, n, specials ? mode : NULL, &c, &rd) != 0 || rd != n)
            fz_die("count-only encode failed");
        cnt = c.n;
        if (cnt != out.n)
            fz_die("count-only differs from the ids written");
        while (at < n) {
            size_t step;
            memset(&c, 0, sizeof c);
            c.ids = chunk;
            c.cap = cap;
            if (dyn_tk_encode(e, text + at, n - at, specials ? mode : NULL, &c, &step) != 0)
                fz_die("resumable encode failed");
            if (step == 0) {
                if (c.n != 0)
                    fz_die("no progress with output");
                cap += 7;
                if (cap > FZ_MAXTEXT + 8)
                    break;
                continue;
            }
            if (cw + c.n > out.n || memcmp(chunk, got + cw, c.n * sizeof chunk[0]) != 0)
                fz_die("resumed chunk differs from the one-shot ids");
            cw += c.n;
            at += step;
        }
        if (at == n && cw != out.n)
            fz_die("resumed ids are not the one-shot ids");
        if (!specials && dyn_tk_decode_size(fz_cache.v, got, out.n, &total, &bad) == 0) {
            uint8_t back[FZ_MAXTEXT + 8];
            if (total != n)
                fz_die("decode size differs from the text");
            dyn_tk_decode_into(fz_cache.v, got, out.n, back);
            if (memcmp(back, text, n) != 0)
                fz_die("decode(encode(text)) differs from the text");
        } else if (!specials) {
            fz_die("encoded ids do not decode");
        }
    }
    dyn_tk_enc_free(e);
    if ((s0 & 0x40) && (s1 & 1)) {
        dyn_tk_vocab_t* v;
        dyn_tk_err_t err;
        fz_calls = 0;
        fz_fail_at = 1 + (long)(s2 % 31u);
        dyn_tk_set_allocator(fz_malloc, fz_realloc, NULL);
        v = dyn_tk_vocab_parse((const uint8_t*)fz_cache.text, fz_cache.textn, pat, NULL, 0, &err);
        e = v ? dyn_tk_enc_new(v, 8) : NULL;
        if (e) {
            memset(&out, 0, sizeof out);
            out.grow = 1;
            rc = dyn_tk_encode(e, text, n, NULL, &out, &rd);
            if (rc != 0 && rc != DYN_TK_E_NOMEM)
                fz_die("encode under allocation failure returned another error");
            free(out.ids);
            dyn_tk_enc_free(e);
        }
        dyn_tk_set_allocator(NULL, NULL, NULL);
        fz_fail_at = 0;
        if (!v && err.code != DYN_TK_E_NOMEM)
            fz_die("parse under allocation failure returned another error");
        dyn_tk_vocab_unref(v);
    }
    return 0;
}
