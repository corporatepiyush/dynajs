#include "textk-hfint.h"
#include "textk-json.h"

#define HF_JSON_NODES ((size_t)1 << 25)


int hf_what(dyn_tk_hferr_t* e, int code, size_t off, const char* a, const char* b)
{
    if (e) {
        size_t i = 0, j = 0;
        e->code = code;
        e->offset = off;
        while (a && a[i] && i < sizeof e->what - 1) {
            e->what[i] = a[i];
            i++;
        }
        while (b && b[j] && i < sizeof e->what - 1)
            e->what[i++] = b[j++];
        e->what[i] = 0;
    }
    return code;
}

void dyn_tk_hf_free(dyn_tk_hf_t* h)
{
    size_t i;
    if (!h)
        return;
    dyn_tk_wp_free(h->wp);
    dyn_tk_uni_free(h->uni);
    dyn_tk_hbpe_free(h->bpe);
    for (i = 0; i < HF_MAX_OPS; i++) {
        dyn_tk_pre_free(h->nz[i].pre);
        dyn_tk_free(h->nz[i].data);
        dyn_tk_free(h->nz[i].content);
    }
    for (i = 0; i < HF_MAX_OPS; i++)
        dyn_tk_free(h->pt[i].data);
    dyn_tk_free(h->added);
    dyn_tk_free(h->ablob);
    tk_trie_free(h->atrie);
    dyn_tk_free(h->aby_id);
    dyn_tk_free(h);
}

typedef struct {
    uint8_t* p;
    size_t n;
    size_t cap;
} hf_blob_t;

static int hf_blob_put(hf_blob_t* b, const uint8_t* s, size_t n, size_t* off)
{
    if (n > 0xFFFFFFF0u || b->n > 0xFFFFFFF0u - n)
        return DYN_TK_E_LIMIT;
    if (b->n + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 65536;
        uint8_t* np;
        while (nc < b->n + n)
            nc *= 2;
        np = dyn_tk_realloc(b->p, nc);
        if (!np)
            return DYN_TK_E_NOMEM;
        b->p = np;
        b->cap = nc;
    }
    *off = b->n;
    if (n)
        memcpy(b->p + b->n, s, n);
    b->n += n;
    return 0;
}

static int hf_str_copy(tkj_t* j, uint32_t v, char* out, size_t cap)
{
    const uint8_t* p;
    size_t n;
    if (tkj_kind(j, v) != TKJ_STR || tkj_str(j, v, &p, &n) || n >= cap)
        return 0;
    memcpy(out, p, n);
    out[n] = 0;
    return 1;
}

static int hf_bool(const tkj_t* j, uint32_t o, const char* key, int def, int* out)
{
    uint32_t v = tkj_get(j, o, key);
    if (v == TK_NONE || tkj_kind(j, v) == TKJ_NULL) {
        *out = def;
        return 1;
    }
    if (tkj_kind(j, v) == TKJ_TRUE) {
        *out = 1;
        return 1;
    }
    if (tkj_kind(j, v) == TKJ_FALSE) {
        *out = 0;
        return 1;
    }
    return 0;
}

static int hf_normalizer(tkj_t* j, uint32_t o, dyn_tk_hf_t* h, unsigned depth, dyn_tk_hferr_t* e)
{
    char ty[64];
    uint32_t t;
    if (o == TK_NONE || tkj_kind(j, o) == TKJ_NULL)
        return 0;
    t = tkj_get(j, o, "type");
    if (tkj_kind(j, o) != TKJ_OBJ || !hf_str_copy(j, t, ty, sizeof ty))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "normalizer is not an object with a type", NULL);
    if (strcmp(ty, "Sequence") == 0) {
        uint32_t arr = tkj_get(j, o, "normalizers"), k;
        if (depth > 4 || tkj_kind(j, arr) != TKJ_ARR)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "normalizer Sequence needs a normalizers array", NULL);
        for (k = tkj_first(j, arr); k != TK_NONE; k = tkj_next(j, k)) {
            int rc = hf_normalizer(j, k, h, depth + 1, e);
            if (rc)
                return rc;
        }
        return 0;
    }
    if (h->nnz >= HF_MAX_OPS)
        return hf_what(e, DYN_TK_E_LIMIT, 0, "too many normalizers", NULL);
    memset(&h->nz[h->nnz], 0, sizeof h->nz[0]);
    if (strcmp(ty, "BertNormalizer") == 0) {
        int clean, chinese, lower, strip, has_strip;
        uint32_t sa = tkj_get(j, o, "strip_accents");
        if (!hf_bool(j, o, "clean_text", 1, &clean) || !hf_bool(j, o, "handle_chinese_chars", 1, &chinese) || !hf_bool(j, o, "lowercase", 1, &lower))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "BertNormalizer option is not a boolean", NULL);
        has_strip = sa != TK_NONE && tkj_kind(j, sa) != TKJ_NULL;
        if (has_strip && !hf_bool(j, o, "strip_accents", 0, &strip))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "BertNormalizer strip_accents is not a boolean", NULL);
        if (!has_strip)
            strip = lower;
        h->nz[h->nnz].kind = NZ_BERT;
        h->nz[h->nnz].bert.clean = (uint8_t)clean;
        h->nz[h->nnz].bert.chinese = (uint8_t)chinese;
        h->nz[h->nnz].bert.strip = (uint8_t)strip;
        h->nz[h->nnz].bert.lower = (uint8_t)lower;
    } else if (strcmp(ty, "Lowercase") == 0) {
        h->nz[h->nnz].kind = NZ_BERT;
        h->nz[h->nnz].bert.lower = 1;
    } else if (strcmp(ty, "StripAccents") == 0) {
        h->nz[h->nnz].kind = NZ_BERT;
        h->nz[h->nnz].bert.marks = 1;
    } else if (strcmp(ty, "NFC") == 0 || strcmp(ty, "NFD") == 0 || strcmp(ty, "NFKC") == 0 || strcmp(ty, "NFKD") == 0) {
        h->nz[h->nnz].kind = NZ_NF;
        h->nz[h->nnz].form = (uint8_t)(strcmp(ty, "NFC") == 0 ? DYN_TK_NFC : strcmp(ty, "NFD") == 0 ? DYN_TK_NFD : strcmp(ty, "NFKC") == 0 ? DYN_TK_NFKC : DYN_TK_NFKD);
    } else if (strcmp(ty, "Precompiled") == 0) {
        uint32_t cm = tkj_get(j, o, "precompiled_charsmap");
        const uint8_t* b64;
        size_t bn, on = 0;
        uint8_t* raw;
        int err = 0;
        if (tkj_kind(j, cm) != TKJ_STR || tkj_str(j, cm, &b64, &bn))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Precompiled normalizer without a precompiled_charsmap string", NULL);
        raw = dyn_tk_malloc(bn / 4 * 3 + 4);
        if (!raw)
            return DYN_TK_E_NOMEM;
        if (tk_b64decode(b64, bn, raw, &on) != 0) {
            dyn_tk_free(raw);
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Precompiled precompiled_charsmap is not base64", NULL);
        }
        h->nz[h->nnz].pre = dyn_tk_pre_new(raw, on, &err);
        dyn_tk_free(raw);
        if (!h->nz[h->nnz].pre)
            return err == DYN_TK_E_NOMEM ? err : hf_what(e, DYN_TK_E_FORMAT, 0, "Precompiled charsmap is malformed", NULL);
        h->nz[h->nnz].kind = NZ_PRE;
    } else if (strcmp(ty, "Strip") == 0) {
        int l, r;
        if (!hf_bool(j, o, "strip_left", 1, &l) || !hf_bool(j, o, "strip_right", 1, &r))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Strip option is not a boolean", NULL);
        h->nz[h->nnz].kind = NZ_STRIP;
        h->nz[h->nnz].left = (uint8_t)l;
        h->nz[h->nnz].right = (uint8_t)r;
    } else if (strcmp(ty, "Prepend") == 0) {
        uint32_t pp = tkj_get(j, o, "prepend");
        const uint8_t* p;
        size_t pn;
        if (tkj_kind(j, pp) != TKJ_STR || tkj_str(j, pp, &p, &pn))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Prepend without a prepend string", NULL);
        if (pn > DYN_TK_MAX_TOKEN_LEN)
            return hf_what(e, DYN_TK_E_LIMIT, 0, "Prepend string longer than 65535 bytes", NULL);
        h->nz[h->nnz].data = dyn_tk_malloc(pn + 1);
        if (!h->nz[h->nnz].data)
            return DYN_TK_E_NOMEM;
        memcpy(h->nz[h->nnz].data, p, pn);
        h->nz[h->nnz].dlen = pn;
        h->nz[h->nnz].kind = NZ_PREPEND;
    } else if (strcmp(ty, "Replace") == 0) {
        uint32_t pat = tkj_get(j, o, "pattern"), ct = tkj_get(j, o, "content"), s = tkj_get(j, pat, "String"), rx = tkj_get(j, pat, "Regex");
        const uint8_t *p, *c;
        size_t pn, cn, run = 0;
        if (tkj_kind(j, ct) != TKJ_STR || tkj_str(j, ct, &c, &cn))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Replace without a content string", NULL);
        if (tkj_kind(j, s) == TKJ_STR) {
            if (tkj_str(j, s, &p, &pn))
                return DYN_TK_E_NOMEM;
        } else if (tkj_kind(j, rx) == TKJ_STR) {
            size_t k, lit;
            if (tkj_str(j, rx, &p, &pn))
                return DYN_TK_E_NOMEM;
            lit = pn;
            if (pn >= 2 && p[pn - 1] == '+') {
                run = 1;
                lit = pn - 1;
            } else if (pn >= 5 && p[pn - 1] == '}' && p[pn - 2] == ',') {
                size_t q = pn - 2, digits = 0;
                size_t v = 0;
                while (q > 0 && p[q - 1] >= '0' && p[q - 1] <= '9' && digits < 6) {
                    q--;
                    digits++;
                }
                for (k = q; k < pn - 2; k++)
                    v = v * 10 + (size_t)(p[k] - '0');
                if (digits && q > 0 && p[q - 1] == '{' && v >= 1) {
                    run = v;
                    lit = q - 1;
                }
            }
            for (k = 0; k < lit; k++)
                if (strchr("\\.^$|?*+()[]{}", (char)p[k]) != NULL)
                    return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported Replace regex (only literals, X+ and X{n,} of one literal character)", NULL);
            if (run) {
                size_t ci = 0;
                if (lit == 0)
                    return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported Replace regex (only literals, X+ and X{n,} of one literal character)", NULL);
                dyn_tk_utf8_next(p, lit, &ci);
                if (ci != lit)
                    return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported Replace regex (only literals, X+ and X{n,} of one literal character)", NULL);
            }
            pn = lit;
        } else {
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Replace pattern is neither String nor Regex", NULL);
        }
        if (pn == 0)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Replace with an empty pattern", NULL);
        if (pn > DYN_TK_MAX_TOKEN_LEN || cn > DYN_TK_MAX_TOKEN_LEN)
            return hf_what(e, DYN_TK_E_LIMIT, 0, "Replace pattern or content longer than 65535 bytes", NULL);
        h->nz[h->nnz].data = dyn_tk_malloc(pn + 1);
        h->nz[h->nnz].content = dyn_tk_malloc(cn + 1);
        if (!h->nz[h->nnz].data || !h->nz[h->nnz].content)
            return DYN_TK_E_NOMEM;
        memcpy(h->nz[h->nnz].data, p, pn);
        memcpy(h->nz[h->nnz].content, c, cn);
        h->nz[h->nnz].dlen = pn;
        h->nz[h->nnz].clen = cn;
        h->nz[h->nnz].run_min = run;
        h->nz[h->nnz].kind = NZ_REPLACE;
    } else {
        return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported normalizer ", ty);
    }
    h->nnz++;
    return 0;
}

static int hf_pretok(tkj_t* j, uint32_t o, dyn_tk_hf_t* h, unsigned depth, dyn_tk_hferr_t* e)
{
    char ty[64];
    uint32_t t;
    if (o == TK_NONE || tkj_kind(j, o) == TKJ_NULL)
        return 0;
    t = tkj_get(j, o, "type");
    if (tkj_kind(j, o) != TKJ_OBJ || !hf_str_copy(j, t, ty, sizeof ty))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "pre_tokenizer is not an object with a type", NULL);
    if (strcmp(ty, "Sequence") == 0) {
        uint32_t arr = tkj_get(j, o, "pretokenizers"), k;
        if (depth > 4 || tkj_kind(j, arr) != TKJ_ARR)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "pre_tokenizer Sequence needs a pretokenizers array", NULL);
        for (k = tkj_first(j, arr); k != TK_NONE; k = tkj_next(j, k)) {
            int rc = hf_pretok(j, k, h, depth + 1, e);
            if (rc)
                return rc;
        }
        return 0;
    }
    if (h->npt >= HF_MAX_OPS)
        return hf_what(e, DYN_TK_E_LIMIT, 0, "too many pre-tokenizers", NULL);
    memset(&h->pt[h->npt], 0, sizeof h->pt[0]);
    if (strcmp(ty, "BertPreTokenizer") == 0) {
        h->pt[h->npt].kind = PT_BERT;
    } else if (strcmp(ty, "WhitespaceSplit") == 0) {
        h->pt[h->npt].kind = PT_WS;
    } else if (strcmp(ty, "Punctuation") == 0) {
        uint32_t b = tkj_get(j, o, "behavior");
        if (b != TK_NONE && tkj_kind(j, b) == TKJ_STR && !tkj_str_eq(j, b, "Isolated"))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported Punctuation behavior", NULL);
        h->pt[h->npt].kind = PT_PUNCT;
    } else if (strcmp(ty, "Metaspace") == 0) {
        uint32_t r = tkj_get(j, o, "replacement"), ps = tkj_get(j, o, "prepend_scheme");
        const uint8_t* rp;
        size_t rn, ci = 0;
        int split;
        if (tkj_kind(j, r) != TKJ_STR || tkj_str(j, r, &rp, &rn) || rn == 0 || rn > 4)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Metaspace replacement must be one character", NULL);
        dyn_tk_utf8_next(rp, rn, &ci);
        if (ci != rn)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Metaspace replacement must be one character", NULL);
        memcpy(h->pt[h->npt].repl, rp, rn);
        h->pt[h->npt].rlen = (uint8_t)rn;
        h->pt[h->npt].scheme = SC_ALWAYS;
        if (ps != TK_NONE && tkj_kind(j, ps) == TKJ_STR) {
            if (tkj_str_eq(j, ps, "first"))
                h->pt[h->npt].scheme = SC_FIRST;
            else if (tkj_str_eq(j, ps, "never"))
                h->pt[h->npt].scheme = SC_NEVER;
            else if (!tkj_str_eq(j, ps, "always"))
                return hf_what(e, DYN_TK_E_FORMAT, 0, "unknown Metaspace prepend_scheme", NULL);
        }
        {
            uint32_t ap = tkj_get(j, o, "add_prefix_space");
            if (ap != TK_NONE && tkj_kind(j, ap) == TKJ_FALSE) {
                if (h->pt[h->npt].scheme != SC_NEVER && ps != TK_NONE && tkj_kind(j, ps) == TKJ_STR && !tkj_str_eq(j, ps, "never"))
                    return hf_what(e, DYN_TK_E_FORMAT, 0, "Metaspace add_prefix_space contradicts prepend_scheme", NULL);
                h->pt[h->npt].scheme = SC_NEVER;
            }
        }
        if (!hf_bool(j, o, "split", 1, &split))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Metaspace split is not a boolean", NULL);
        h->pt[h->npt].split = (uint8_t)split;
        h->pt[h->npt].kind = PT_META;
    } else if (strcmp(ty, "ByteLevel") == 0) {
        int ap, ur;
        if (!hf_bool(j, o, "add_prefix_space", 1, &ap) || !hf_bool(j, o, "use_regex", 1, &ur))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "ByteLevel option is not a boolean", NULL);
        h->pt[h->npt].prefix = (uint8_t)ap;
        h->pt[h->npt].regex = (uint8_t)ur;
        h->pt[h->npt].kind = PT_BL;
    } else if (strcmp(ty, "Digits") == 0) {
        int ind;
        if (!hf_bool(j, o, "individual_digits", 0, &ind))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Digits individual_digits is not a boolean", NULL);
        h->pt[h->npt].individual = (uint8_t)ind;
        h->pt[h->npt].kind = PT_DIGITS;
    } else if (strcmp(ty, "Split") == 0) {
        uint32_t pat = tkj_get(j, o, "pattern"), s = tkj_get(j, pat, "String"), rx = tkj_get(j, pat, "Regex"), bh = tkj_get(j, o, "behavior");
        const uint8_t* p;
        size_t pn;
        int inv;
        static const char* const BEH[] = { "Removed", "Isolated", "MergedWithPrevious", "MergedWithNext", "Contiguous" };
        size_t b;
        int found = -1;
        for (b = 0; b < sizeof BEH / sizeof BEH[0]; b++)
            if (tkj_str_eq(j, bh, BEH[b]))
                found = (int)b;
        if (found < 0)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Split behavior is not Removed, Isolated, MergedWithPrevious, MergedWithNext or Contiguous", NULL);
        if (!hf_bool(j, o, "invert", 0, &inv))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Split invert is not a boolean", NULL);
        h->pt[h->npt].behavior = (uint8_t)found;
        h->pt[h->npt].invert = (uint8_t)inv;
        if (tkj_kind(j, s) == TKJ_STR) {
            if (tkj_str(j, s, &p, &pn))
                return DYN_TK_E_NOMEM;
            h->pt[h->npt].spl = SP_STRING;
        } else if (tkj_kind(j, rx) == TKJ_STR) {
            static const struct {
                const char* re;
                int kind;
            } KNOWN[] = {
                { "'s|'t|'re|'ve|'m|'ll|'d| ?\\p{L}+| ?\\p{N}+| ?[^\\s\\p{L}\\p{N}]+|\\s+(?!\\S)|\\s+", SP_GPT2 },
                { "(?i:'s|'t|'re|'ve|'m|'ll|'d)|[^\\r\\n\\p{L}\\p{N}]?\\p{L}+|\\p{N}{1,3}| ?[^\\s\\p{L}\\p{N}]+[\\r\\n]*|\\s*[\\r\\n]+|\\s+(?!\\S)|\\s+", SP_CL100K },
                { "'(?i:[sdmt]|ll|ve|re)|[^\\r\\n\\p{L}\\p{N}]?+\\p{L}+|\\p{N}{1,3}| ?[^\\s\\p{L}\\p{N}]++[\\r\\n]*|\\s*[\\r\\n]|\\s+(?!\\S)|\\s+", SP_CL100K },
            };
            size_t k, lit = 1;
            int kind = -1;
            if (tkj_str(j, rx, &p, &pn))
                return DYN_TK_E_NOMEM;
            for (k = 0; k < sizeof KNOWN / sizeof KNOWN[0]; k++)
                if (strlen(KNOWN[k].re) == pn && memcmp(KNOWN[k].re, p, pn) == 0)
                    kind = KNOWN[k].kind;
            for (k = 0; k < pn; k++)
                if (strchr("\\.^$|?*+()[]{}", (char)p[k]) != NULL)
                    lit = 0;
            if (kind >= 0) {
                h->pt[h->npt].spl = (uint8_t)kind;
                pn = 0;
            } else if (lit && pn > 0) {
                h->pt[h->npt].spl = SP_STRING;
            } else {
                return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported Split regex (only the GPT-2 and cl100k patterns and plain literals)", NULL);
            }
        } else {
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Split pattern is neither String nor Regex", NULL);
        }
        if (h->pt[h->npt].spl == SP_STRING) {
            if (pn == 0)
                return hf_what(e, DYN_TK_E_FORMAT, 0, "Split with an empty pattern", NULL);
            if (pn > DYN_TK_MAX_TOKEN_LEN)
                return hf_what(e, DYN_TK_E_LIMIT, 0, "Split pattern longer than 65535 bytes", NULL);
            h->pt[h->npt].data = dyn_tk_malloc(pn + 1);
            if (!h->pt[h->npt].data)
                return DYN_TK_E_NOMEM;
            memcpy(h->pt[h->npt].data, p, pn);
            h->pt[h->npt].dlen = pn;
        }
        h->pt[h->npt].kind = PT_SPLIT;
    } else {
        return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported pre_tokenizer ", ty);
    }
    h->npt++;
    return 0;
}

static int hf_added(tkj_t* j, uint32_t arr, dyn_tk_hf_t* h, dyn_tk_hferr_t* e)
{
    uint32_t k;
    size_t n = 0, total = 0, i = 0;
    tk_key_t* keys;
    int rc;
    if (arr == TK_NONE || tkj_kind(j, arr) == TKJ_NULL)
        return 0;
    if (tkj_kind(j, arr) != TKJ_ARR)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "added_tokens is not an array", NULL);
    if (tkj_len(j, arr) > HF_MAX_ADDED)
        return hf_what(e, DYN_TK_E_LIMIT, 0, "too many added tokens", NULL);
    n = tkj_len(j, arr);
    h->added = dyn_tk_malloc((n + 1) * sizeof *h->added);
    keys = dyn_tk_malloc((n + 1) * sizeof *keys);
    if (!h->added || !keys) {
        dyn_tk_free(keys);
        return DYN_TK_E_NOMEM;
    }
    for (k = tkj_first(j, arr); k != TK_NONE; k = tkj_next(j, k)) {
        uint32_t c = tkj_get(j, k, "content");
        const uint8_t* p;
        size_t pn;
        if (tkj_kind(j, c) != TKJ_STR || tkj_str(j, c, &p, &pn) || pn == 0) {
            dyn_tk_free(keys);
            return hf_what(e, DYN_TK_E_FORMAT, 0, "added token without content", NULL);
        }
        total += pn;
    }
    h->ablob = dyn_tk_malloc(total + 1);
    if (!h->ablob) {
        dyn_tk_free(keys);
        return DYN_TK_E_NOMEM;
    }
    total = 0;
    for (k = tkj_first(j, arr); k != TK_NONE; k = tkj_next(j, k)) {
        uint32_t c = tkj_get(j, k, "content"), idv = tkj_get(j, k, "id");
        const uint8_t* p;
        size_t pn;
        int64_t id;
        int b;
        if (tkj_str(j, c, &p, &pn)) {
            dyn_tk_free(keys);
            return DYN_TK_E_NOMEM;
        }
        if (!tkj_int(j, idv, &id) || id < 0 || id > 0x7FFFFFFF) {
            dyn_tk_free(keys);
            return hf_what(e, DYN_TK_E_FORMAT, 0, "added token id is not an integer in [0, 2^31)", NULL);
        }
        memcpy(h->ablob + total, p, pn);
        h->added[i].off = (uint32_t)total;
        h->added[i].len = (uint32_t)pn;
        h->added[i].id = (uint32_t)id;
        if (!hf_bool(j, k, "special", 0, &b))
            goto bad_flag;
        h->added[i].special = (uint8_t)b;
        if (!hf_bool(j, k, "lstrip", 0, &b))
            goto bad_flag;
        h->added[i].lstrip = (uint8_t)b;
        if (!hf_bool(j, k, "rstrip", 0, &b))
            goto bad_flag;
        h->added[i].rstrip = (uint8_t)b;
        if (!hf_bool(j, k, "single_word", 0, &b))
            goto bad_flag;
        h->added[i].single = (uint8_t)b;
        if (!hf_bool(j, k, "normalized", 0, &b)) {
        bad_flag:
            dyn_tk_free(keys);
            return hf_what(e, DYN_TK_E_FORMAT, 0, "added token flag is not a boolean", NULL);
        }
        if (b && h->nnz) {
            dyn_tk_free(keys);
            return hf_what(e, DYN_TK_E_FORMAT, 0, "added token with normalized=true and a normalizer is not supported", (const char*)NULL);
        }
        keys[i].p = h->ablob + total;
        keys[i].n = pn;
        keys[i].root = 0;
        keys[i].tok = (uint32_t)i;
        h->afirst[p[0]] = 1;
        total += pn;
        if (id >= (int64_t)h->vocab_size)
            h->vocab_size = (uint32_t)id + 1;
        i++;
    }
    h->nadded = n;
    h->atrie = tk_trie_build(1, keys, n, HF_MAX_NODES, &rc);
    dyn_tk_free(keys);
    if (!h->atrie)
        return rc;
    h->aby_id = dyn_tk_malloc((n + 1) * 4);
    if (!h->aby_id)
        return DYN_TK_E_NOMEM;
    for (i = 0; i < n; i++)
        h->aby_id[i] = (uint32_t)i;
    for (i = 1; i < n; i++) {
        uint32_t v = h->aby_id[i];
        size_t m = i;
        while (m > 0 && h->added[h->aby_id[m - 1]].id > h->added[v].id) {
            h->aby_id[m] = h->aby_id[m - 1];
            m--;
        }
        h->aby_id[m] = v;
    }
    return 0;
}

static int hf_added_by_id(const dyn_tk_hf_t* h, uint32_t id)
{
    size_t lo = 0, hi = h->nadded;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (h->added[h->aby_id[mid]].id < id)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < h->nadded && h->added[h->aby_id[lo]].id == id)
        return (int)h->aby_id[lo];
    return -1;
}

static int hf_tp_type(tkj_t* j, uint32_t o, uint8_t* out, dyn_tk_hferr_t* e)
{
    uint32_t v = tkj_get(j, o, "type_id");
    int64_t x = 0;
    if (v != TK_NONE && (!tkj_int(j, v, &x) || x < 0 || x > 255))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "TemplateProcessing type_id is not an integer in [0, 255]", NULL);
    *out = (uint8_t)x;
    return 0;
}

static int hf_tp_list(tkj_t* j, uint32_t items, uint32_t specials, tp_item_t* out, size_t* cnt, int need_b, dyn_tk_hferr_t* e)
{
    uint32_t k;
    int na = 0, nb = 0, rc;
    *cnt = 0;
    if (tkj_kind(j, items) != TKJ_ARR)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "TemplateProcessing template is not an array", NULL);
    for (k = tkj_first(j, items); k != TK_NONE; k = tkj_next(j, k)) {
        uint32_t st = tkj_get(j, k, "SpecialToken"), sq = tkj_get(j, k, "Sequence");
        if (sq != TK_NONE) {
            uint32_t id = tkj_get(j, sq, "id");
            int isb = tkj_str_eq(j, id, "B");
            if (!tkj_str_eq(j, id, "A") && !isb)
                return hf_what(e, DYN_TK_E_FORMAT, 0, "TemplateProcessing Sequence id must be A or B", NULL);
            if (*cnt >= HF_MAX_TP)
                return hf_what(e, DYN_TK_E_LIMIT, 0, "TemplateProcessing template too long", NULL);
            out[*cnt].kind = isb ? TP_B : TP_A;
            out[*cnt].id = 0;
            if ((rc = hf_tp_type(j, sq, &out[*cnt].type, e)) != 0)
                return rc;
            (*cnt)++;
            if (isb)
                nb++;
            else
                na++;
        } else if (st != TK_NONE) {
            uint32_t id = tkj_get(j, st, "id"), ent, arr, q;
            char name[96];
            uint8_t ty = 0;
            if (!hf_str_copy(j, id, name, sizeof name))
                return hf_what(e, DYN_TK_E_FORMAT, 0, "TemplateProcessing special token id", NULL);
            if ((rc = hf_tp_type(j, st, &ty, e)) != 0)
                return rc;
            ent = tkj_get(j, specials, name);
            arr = tkj_get(j, ent, "ids");
            if (tkj_kind(j, arr) != TKJ_ARR)
                return hf_what(e, DYN_TK_E_FORMAT, 0, "TemplateProcessing special token without ids: ", name);
            for (q = tkj_first(j, arr); q != TK_NONE; q = tkj_next(j, q)) {
                int64_t v;
                if (!tkj_int(j, q, &v) || v < 0 || v > 0x7FFFFFFF || *cnt >= HF_MAX_TP)
                    return hf_what(e, DYN_TK_E_FORMAT, 0, "TemplateProcessing special token ids", NULL);
                out[*cnt].kind = TP_SPECIAL;
                out[*cnt].id = (uint32_t)v;
                out[*cnt].type = ty;
                (*cnt)++;
            }
        } else {
            return hf_what(e, DYN_TK_E_FORMAT, 0, "TemplateProcessing item is neither SpecialToken nor Sequence", NULL);
        }
    }
    if (na != 1)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "TemplateProcessing template must have exactly one Sequence A", NULL);
    if (need_b ? nb != 1 : nb != 0)
        return hf_what(e, DYN_TK_E_FORMAT, 0, need_b ? "TemplateProcessing pair must have exactly one Sequence B" : "TemplateProcessing single must not have a Sequence B", NULL);
    return 0;
}

static int hf_tp_add(tp_item_t* out, size_t* cnt, int kind, uint32_t id, int type)
{
    if (*cnt >= HF_MAX_TP)
        return DYN_TK_E_LIMIT;
    out[*cnt].kind = (uint8_t)kind;
    out[*cnt].id = id;
    out[*cnt].type = (uint8_t)type;
    (*cnt)++;
    return 0;
}

static int hf_post(tkj_t* j, uint32_t o, dyn_tk_hf_t* h, dyn_tk_hferr_t* e)
{
    char ty[64];
    uint32_t t;
    if (o == TK_NONE || tkj_kind(j, o) == TKJ_NULL)
        return 0;
    t = tkj_get(j, o, "type");
    if (tkj_kind(j, o) != TKJ_OBJ || !hf_str_copy(j, t, ty, sizeof ty))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "post_processor is not an object with a type", NULL);
    if (strcmp(ty, "TemplateProcessing") == 0) {
        uint32_t pair = tkj_get(j, o, "pair"), sp = tkj_get(j, o, "special_tokens");
        int rc = hf_tp_list(j, tkj_get(j, o, "single"), sp, h->tp1, &h->ntp1, 0, e);
        if (rc)
            return rc;
        if (pair != TK_NONE && tkj_kind(j, pair) == TKJ_ARR && tkj_len(j, pair) > 0) {
            size_t ia = 0, ib = 0, q;
            rc = hf_tp_list(j, pair, sp, h->tp2, &h->ntp2, 1, e);
            if (rc)
                return rc;
            for (q = 0; q < h->ntp2; q++) {
                if (h->tp2[q].kind == TP_A)
                    ia = q;
                if (h->tp2[q].kind == TP_B)
                    ib = q;
            }
            if (ib < ia)
                return hf_what(e, DYN_TK_E_FORMAT, 0, "TemplateProcessing pair must list Sequence A before Sequence B", NULL);
            h->has_pair = 1;
        }
        return 0;
    }
    if (strcmp(ty, "BertProcessing") == 0 || strcmp(ty, "RobertaProcessing") == 0) {
        uint32_t sep = tkj_get(j, o, "sep"), cls = tkj_get(j, o, "cls"), a, b;
        int64_t si, ci;
        int rob = ty[0] == 'R', ap, tr, rc = 0;
        a = tkj_kind(j, sep) == TKJ_ARR ? tkj_next(j, tkj_first(j, sep)) : TK_NONE;
        b = tkj_kind(j, cls) == TKJ_ARR ? tkj_next(j, tkj_first(j, cls)) : TK_NONE;
        if (a == TK_NONE || b == TK_NONE || !tkj_int(j, a, &si) || !tkj_int(j, b, &ci) || si < 0 || ci < 0 || si > 0x7FFFFFFF || ci > 0x7FFFFFFF)
            return hf_what(e, DYN_TK_E_FORMAT, 0, ty, " needs sep and cls as [token, id]");
        if (rob) {
            if (!hf_bool(j, o, "trim_offsets", 1, &tr) || !hf_bool(j, o, "add_prefix_space", 1, &ap))
                return hf_what(e, DYN_TK_E_FORMAT, 0, "RobertaProcessing option is not a boolean", NULL);
            h->bl_trim = tr;
            h->bl_prefix = ap;
            h->roberta = 1;
        }
        rc |= hf_tp_add(h->tp1, &h->ntp1, TP_SPECIAL, (uint32_t)ci, 0);
        rc |= hf_tp_add(h->tp1, &h->ntp1, TP_A, 0, 0);
        rc |= hf_tp_add(h->tp1, &h->ntp1, TP_SPECIAL, (uint32_t)si, 0);
        rc |= hf_tp_add(h->tp2, &h->ntp2, TP_SPECIAL, (uint32_t)ci, 0);
        rc |= hf_tp_add(h->tp2, &h->ntp2, TP_A, 0, 0);
        rc |= hf_tp_add(h->tp2, &h->ntp2, TP_SPECIAL, (uint32_t)si, 0);
        if (rob)
            rc |= hf_tp_add(h->tp2, &h->ntp2, TP_SPECIAL, (uint32_t)si, 0);
        rc |= hf_tp_add(h->tp2, &h->ntp2, TP_B, 0, rob ? 0 : 1);
        rc |= hf_tp_add(h->tp2, &h->ntp2, TP_SPECIAL, (uint32_t)si, rob ? 0 : 1);
        if (rc)
            return hf_what(e, DYN_TK_E_LIMIT, 0, "post_processor template too long", NULL);
        h->has_pair = 1;
        return 0;
    }
    if (strcmp(ty, "ByteLevel") == 0) {
        int tr, ap;
        if (!hf_bool(j, o, "trim_offsets", 1, &tr) || !hf_bool(j, o, "add_prefix_space", 1, &ap))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "ByteLevel option is not a boolean", NULL);
        h->bl_trim = tr;
        h->bl_prefix = ap;
        return 0;
    }
    return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported post_processor ", ty);
}

static int hf_decoder(tkj_t* j, uint32_t o, dyn_tk_hf_t* h, dyn_tk_hferr_t* e)
{
    char ty[64];
    uint32_t t;
    if (o == TK_NONE || tkj_kind(j, o) == TKJ_NULL)
        return 0;
    t = tkj_get(j, o, "type");
    if (tkj_kind(j, o) != TKJ_OBJ || !hf_str_copy(j, t, ty, sizeof ty))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "decoder is not an object with a type", NULL);
    if (strcmp(ty, "WordPiece") == 0) {
        uint32_t pr = tkj_get(j, o, "prefix");
        const uint8_t* p = (const uint8_t*)"##";
        size_t pn = 2;
        int cl;
        if (pr != TK_NONE && (tkj_kind(j, pr) != TKJ_STR || tkj_str(j, pr, &p, &pn) || pn > sizeof h->dprefix))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "WordPiece decoder prefix", NULL);
        if (!hf_bool(j, o, "cleanup", 1, &cl))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "WordPiece decoder cleanup", NULL);
        memcpy(h->dprefix, p, pn);
        h->dplen = pn;
        h->dcleanup = cl;
        h->dec = D_WP;
        return 0;
    }
    if (strcmp(ty, "Metaspace") == 0) {
        dyn_tk_hf_t tmp;
        int rc;
        memset(&tmp, 0, sizeof tmp);
        rc = hf_pretok(j, o, &tmp, 0, e);
        if (rc)
            return rc;
        h->dmeta = tmp.pt[0];
        h->dec = D_META;
        return 0;
    }
    if (strcmp(ty, "ByteLevel") == 0) {
        h->dec = D_BL;
        return 0;
    }
    return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported decoder ", ty);
}

typedef struct {
    uint8_t* blob;
    uint32_t* off;
    uint32_t* len;
    uint32_t* id;
    double* score;
    size_t n;
    uint32_t maxid;
} hf_vocab_t;

static void hf_vocab_free(hf_vocab_t* v)
{
    dyn_tk_free(v->blob);
    dyn_tk_free(v->off);
    dyn_tk_free(v->len);
    dyn_tk_free(v->id);
    dyn_tk_free(v->score);
    memset(v, 0, sizeof *v);
}

static int hf_vocab_load(tkj_t* j, uint32_t vocab, int pairs, const char* label, hf_vocab_t* v, dyn_tk_hferr_t* e)
{
    hf_blob_t blob;
    tkj_cur_t cur;
    size_t n = tkj_len(j, vocab), i = 0, off;
    int m, rc;
    memset(v, 0, sizeof *v);
    memset(&blob, 0, sizeof blob);
    v->off = dyn_tk_malloc((n + 1) * 4);
    v->len = dyn_tk_malloc((n + 1) * 4);
    v->id = pairs ? NULL : dyn_tk_malloc((n + 1) * 4);
    v->score = pairs ? dyn_tk_malloc((n + 1) * sizeof *v->score) : NULL;
    if (!v->off || !v->len || (pairs && !v->score) || (!pairs && !v->id)) {
        rc = DYN_TK_E_NOMEM;
        goto fail;
    }
    if ((rc = tkj_cur_open(&cur, j, vocab)) != 0)
        goto fail;
    while ((m = tkj_cur_more(&cur)) == 1) {
        const uint8_t* p;
        size_t pn;
        int64_t iv = 0;
        double dv = 0;
        int is_int = 0;
        rc = DYN_TK_E_FORMAT;
        if (i >= n)
            goto cfail;
        if (pairs) {
            if (tkj_cur_enter(&cur) != 0 || tkj_cur_more(&cur) != 1 || (rc = tkj_cur_str(&cur, &p, &pn)) != 0)
                goto cfail;
        } else if ((rc = tkj_cur_key(&cur, &p, &pn)) != 0) {
            goto cfail;
        }
        if ((rc = hf_blob_put(&blob, p, pn, &off)) != 0)
            goto cfail;
        rc = DYN_TK_E_FORMAT;
        if (pairs) {
            if (tkj_cur_more(&cur) != 1 || (rc = tkj_cur_num(&cur, &is_int, &iv, &dv)) != 0 || tkj_cur_more(&cur) != 0)
                goto cfail;
            v->score[i] = dv;
        } else {
            if ((rc = tkj_cur_num(&cur, &is_int, &iv, NULL)) != 0)
                goto cfail;
            if (!is_int || iv < 0 || iv > 0x7FFFFFFF) {
                tkj_cur_close(&cur);
                hf_vocab_free(v);
                dyn_tk_free(blob.p);
                return hf_what(e, DYN_TK_E_FORMAT, 0, label, " vocab id is not an integer in [0, 2^31)");
            }
            v->id[i] = (uint32_t)iv;
            if ((uint32_t)iv > v->maxid)
                v->maxid = (uint32_t)iv;
        }
        v->off[i] = (uint32_t)off;
        v->len[i] = (uint32_t)pn;
        i++;
    }
    tkj_cur_close(&cur);
    if (m < 0) {
        rc = DYN_TK_E_FORMAT;
        goto fail;
    }
    if (blob.p && blob.cap > blob.n + 1) {
        uint8_t* sp = dyn_tk_realloc(blob.p, blob.n + 1);
        if (sp)
            blob.p = sp;
    }
    v->blob = blob.p ? blob.p : dyn_tk_malloc(1);
    if (!v->blob) {
        rc = DYN_TK_E_NOMEM;
        goto fail;
    }
    v->n = i;
    return 0;
cfail:
    tkj_cur_close(&cur);
fail:
    dyn_tk_free(blob.p);
    hf_vocab_free(v);
    return hf_what(e, rc, 0, rc == DYN_TK_E_NOMEM ? "out of memory" : pairs ? "Unigram vocab entry is not [piece, score]" : label, pairs ? NULL : " vocab is not an object of token: id");
}

static int hf_model_wp(tkj_t* j, uint32_t o, uint32_t vocab, dyn_tk_hf_t* h, dyn_tk_hferr_t* e)
{
    uint32_t unk = 0, mc, pr, uk;
    char unk_name[128], prefix[64];
    size_t maxc = 100, i, ul;
    int has_unk = 0, err = 0, rc;
    hf_vocab_t v;
    if (tkj_kind(j, vocab) != TKJ_LOBJ)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "WordPiece vocab is not an object", NULL);
    memcpy(unk_name, "[UNK]", 6);
    uk = tkj_get(j, o, "unk_token");
    if (uk != TK_NONE && tkj_kind(j, uk) != TKJ_NULL && !hf_str_copy(j, uk, unk_name, sizeof unk_name))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "WordPiece unk_token", NULL);
    memcpy(prefix, "##", 3);
    pr = tkj_get(j, o, "continuing_subword_prefix");
    if (pr != TK_NONE && tkj_kind(j, pr) != TKJ_NULL && !hf_str_copy(j, pr, prefix, sizeof prefix))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "WordPiece continuing_subword_prefix", NULL);
    mc = tkj_get(j, o, "max_input_chars_per_word");
    if (mc != TK_NONE && tkj_kind(j, mc) != TKJ_NULL) {
        int64_t x;
        if (!tkj_int(j, mc, &x) || x < 0 || x > 0x7FFFFFFF)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "WordPiece max_input_chars_per_word", NULL);
        maxc = (size_t)x;
    }
    if ((rc = hf_vocab_load(j, vocab, 0, "WordPiece", &v, e)) != 0)
        return rc;
    ul = strlen(unk_name);
    for (i = 0; i < v.n; i++)
        if (v.len[i] == ul && memcmp(v.blob + v.off[i], unk_name, ul) == 0) {
            unk = v.id[i];
            has_unk = 1;
        }
    if (v.n)
        h->vocab_size = v.maxid + 1;
    h->nmodel = (uint32_t)v.n;
    h->wp = dyn_tk_wp_adopt(v.blob, v.off, v.len, v.id, v.n, (const uint8_t*)prefix, strlen(prefix), (uint32_t)maxc, has_unk, unk, HF_MAX_NODES, &err);
    memset(&v, 0, sizeof v);
    if (!h->wp)
        return hf_what(e, err, 0, err == DYN_TK_E_LIMIT ? "WordPiece vocabulary exceeds the node limit" : "WordPiece vocabulary", NULL);
    h->model = M_WP;
    return 0;
}

static int hf_model_uni(tkj_t* j, uint32_t o, uint32_t vocab, dyn_tk_hf_t* h, dyn_tk_hferr_t* e)
{
    uint32_t ui = tkj_get(j, o, "unk_id");
    int64_t uid = 0;
    int has_unk = 0, bf = 0, err = 0, rc;
    size_t n;
    hf_vocab_t v;
    if (tkj_kind(j, vocab) != TKJ_LARR)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "Unigram vocab is not an array", NULL);
    n = tkj_len(j, vocab);
    if (ui != TK_NONE && tkj_kind(j, ui) != TKJ_NULL) {
        if (!tkj_int(j, ui, &uid) || uid < 0 || uid >= (int64_t)n)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "Unigram unk_id is outside the vocabulary", NULL);
        has_unk = 1;
    }
    if (!hf_bool(j, o, "byte_fallback", 0, &bf))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "Unigram byte_fallback is not a boolean", NULL);
    if ((rc = hf_vocab_load(j, vocab, 1, "Unigram", &v, e)) != 0)
        return rc;
    h->uni = dyn_tk_uni_adopt(v.blob, v.off, v.len, v.score, v.n, has_unk, (uint32_t)uid, bf, HF_MAX_NODES, &err);
    h->nmodel = (uint32_t)v.n;
    if (v.n > h->vocab_size)
        h->vocab_size = (uint32_t)v.n;
    memset(&v, 0, sizeof v);
    if (!h->uni)
        return hf_what(e, err, 0, err == DYN_TK_E_LIMIT ? "Unigram vocabulary exceeds the node limit" : "Unigram vocabulary", NULL);
    h->model = M_UNI;
    return 0;
}

static int hf_opt_str(tkj_t* j, uint32_t o, const char* key, const uint8_t** p, size_t* n, int* has)
{
    uint32_t v = tkj_get(j, o, key);
    *p = (const uint8_t*)"";
    *n = 0;
    *has = 0;
    if (v == TK_NONE || tkj_kind(j, v) == TKJ_NULL)
        return 0;
    if (tkj_kind(j, v) != TKJ_STR)
        return DYN_TK_E_FORMAT;
    if (tkj_str(j, v, p, n))
        return DYN_TK_E_NOMEM;
    *has = 1;
    return 0;
}

static int hf_model_bpe(tkj_t* j, uint32_t o, uint32_t vocab, dyn_tk_hf_t* h, dyn_tk_hferr_t* e)
{
    uint32_t mg = tkj_get(j, o, "merges"), dp = tkj_get(j, o, "dropout");
    const uint8_t *unk, *pre, *suf;
    size_t un, pn, sn, i = 0;
    int has_unk, has_pre, has_suf, fuse, bf, ig, err = 0, rc, m;
    dyn_tk_hbpe_cfg_t cfg;
    hf_vocab_t v;
    tkj_cur_t cur;
    if (tkj_kind(j, vocab) != TKJ_LOBJ)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "BPE vocab is not an object", NULL);
    if (tkj_kind(j, mg) != TKJ_LARR)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "BPE merges is not an array", NULL);
    if (dp != TK_NONE && tkj_kind(j, dp) != TKJ_NULL) {
        double d;
        if (!tkj_num(j, dp, &d))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "BPE dropout is not a number", NULL);
        if (!(d >= 0.0 && d <= 1.0))
            return hf_what(e, DYN_TK_E_FORMAT, 0, "BPE dropout must be in [0, 1]", NULL);
        if (d != 0.0)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported BPE dropout (random merging is not deterministic)", NULL);
    }
    if (hf_opt_str(j, o, "unk_token", &unk, &un, &has_unk) || hf_opt_str(j, o, "continuing_subword_prefix", &pre, &pn, &has_pre) ||
        hf_opt_str(j, o, "end_of_word_suffix", &suf, &sn, &has_suf))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "BPE unk_token, continuing_subword_prefix or end_of_word_suffix is not a string", NULL);
    if (!hf_bool(j, o, "fuse_unk", 0, &fuse) || !hf_bool(j, o, "byte_fallback", 0, &bf) || !hf_bool(j, o, "ignore_merges", 0, &ig))
        return hf_what(e, DYN_TK_E_FORMAT, 0, "BPE option is not a boolean", NULL);
    if ((rc = hf_vocab_load(j, vocab, 0, "BPE", &v, e)) != 0)
        return rc;
    memset(&cfg, 0, sizeof cfg);
    cfg.prefix = pre;
    cfg.plen = pn;
    cfg.suffix = suf;
    cfg.slen = sn;
    cfg.unk = unk;
    cfg.ulen = un;
    cfg.has_unk = has_unk;
    cfg.fuse_unk = fuse;
    cfg.byte_fallback = bf;
    cfg.ignore_merges = ig;
    h->nmodel = (uint32_t)v.n;
    if (v.n)
        h->vocab_size = v.maxid + 1;
    h->bpe = dyn_tk_hbpe_adopt(v.blob, v.off, v.len, v.id, v.n, tkj_len(j, mg), &cfg, &err);
    memset(&v, 0, sizeof v);
    if (!h->bpe)
        return hf_what(e, err, 0, err == DYN_TK_E_LIMIT ? "BPE vocabulary exceeds a limit" : "BPE vocabulary", NULL);
    if ((rc = tkj_cur_open(&cur, j, mg)) != 0)
        return hf_what(e, rc, 0, "BPE merges", NULL);
    while ((m = tkj_cur_more(&cur)) == 1) {
        const uint8_t *a, *b;
        size_t an, bn;
        rc = DYN_TK_E_FORMAT;
        if (i >= tkj_len(j, mg))
            goto bad;
        if (tkj_cur_enter(&cur) == 0) {
            if (tkj_cur_more(&cur) != 1 || (rc = tkj_cur_str(&cur, &a, &an)) != 0)
                goto bad;
            if (tkj_cur_more(&cur) != 1) {
                rc = DYN_TK_E_FORMAT;
                goto bad;
            }
            {
                uint8_t* hold = dyn_tk_malloc(an + 1);
                if (!hold) {
                    rc = DYN_TK_E_NOMEM;
                    goto bad;
                }
                memcpy(hold, a, an);
                rc = tkj_cur_str(&cur, &b, &bn);
                if (rc == 0 && tkj_cur_more(&cur) == 0)
                    rc = dyn_tk_hbpe_add_merge(h->bpe, hold, an, b, bn);
                else if (rc == 0)
                    rc = DYN_TK_E_FORMAT;
                dyn_tk_free(hold);
            }
        } else {
            size_t k, sp = 0, nsp = 0;
            if ((rc = tkj_cur_str(&cur, &a, &an)) != 0)
                goto bad;
            for (k = 0; k < an; k++)
                if (a[k] == ' ') {
                    if (!nsp)
                        sp = k;
                    nsp++;
                }
            if (nsp != 1) {
                rc = DYN_TK_E_FORMAT;
                goto bad;
            }
            rc = dyn_tk_hbpe_add_merge(h->bpe, a, sp, a + sp + 1, an - sp - 1);
        }
        if (rc)
            goto bad;
        i++;
    }
    tkj_cur_close(&cur);
    if (m < 0)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "BPE merges", NULL);
    h->model = M_BPE;
    return 0;
bad:
    tkj_cur_close(&cur);
    if (rc == DYN_TK_E_NOMEM)
        return rc;
    if (rc == DYN_TK_E_ID)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "BPE merge token is not in the vocabulary", NULL);
    return hf_what(e, DYN_TK_E_FORMAT, 0, "BPE merge is malformed (expected \"a b\" or [a, b], with b starting with the continuing prefix)", NULL);
}

static int hf_model(tkj_t* j, uint32_t o, dyn_tk_hf_t* h, dyn_tk_hferr_t* e)
{
    char ty[64];
    uint32_t t = tkj_get(j, o, "type"), vocab = tkj_get(j, o, "vocab");
    if (tkj_kind(j, o) != TKJ_OBJ)
        return hf_what(e, DYN_TK_E_FORMAT, 0, "model is missing", NULL);
    if (t == TK_NONE || tkj_kind(j, t) == TKJ_NULL) {
        ty[0] = 0;
        if (tkj_kind(j, vocab) == TKJ_LOBJ && tkj_get(j, o, "merges") != TK_NONE)
            memcpy(ty, "BPE", 4);
        else if (tkj_kind(j, vocab) == TKJ_LOBJ)
            memcpy(ty, "WordPiece", 10);
        else if (tkj_kind(j, vocab) == TKJ_LARR)
            memcpy(ty, "Unigram", 8);
    } else if (!hf_str_copy(j, t, ty, sizeof ty)) {
        return hf_what(e, DYN_TK_E_FORMAT, 0, "model type", NULL);
    }
    if (strcmp(ty, "WordPiece") == 0)
        return hf_model_wp(j, o, vocab, h, e);
    if (strcmp(ty, "Unigram") == 0)
        return hf_model_uni(j, o, vocab, h, e);
    if (strcmp(ty, "BPE") == 0)
        return hf_model_bpe(j, o, vocab, h, e);
    return hf_what(e, DYN_TK_E_FORMAT, 0, "unsupported model ", ty[0] ? ty : "(none)");
}

static int hf_trunc_pad(tkj_t* j, uint32_t root, dyn_tk_hf_t* h, dyn_tk_hferr_t* e)
{
    uint32_t tr = tkj_get(j, root, "truncation"), pd = tkj_get(j, root, "padding");
    if (tr != TK_NONE && tkj_kind(j, tr) == TKJ_OBJ) {
        uint32_t ml = tkj_get(j, tr, "max_length"), st = tkj_get(j, tr, "stride"), dr = tkj_get(j, tr, "direction"), sg = tkj_get(j, tr, "strategy");
        int64_t v;
        if (sg != TK_NONE && tkj_kind(j, sg) == TKJ_STR) {
            if (tkj_str_eq(j, sg, "OnlyFirst"))
                h->trunc_strategy = TR_FIRST;
            else if (tkj_str_eq(j, sg, "OnlySecond"))
                h->trunc_strategy = TR_SECOND;
            else if (!tkj_str_eq(j, sg, "LongestFirst"))
                return hf_what(e, DYN_TK_E_FORMAT, 0, "truncation strategy is not LongestFirst, OnlyFirst or OnlySecond", NULL);
        }
        if (!tkj_int(j, ml, &v) || v < 1 || v > 0x7FFFFFFF)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "truncation max_length", NULL);
        if (st != TK_NONE && tkj_int(j, st, &v) && v != 0)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "truncation with a stride is not supported", NULL);
        tkj_int(j, ml, &v);
        h->trunc_max = (uint32_t)v;
        h->trunc_left = dr != TK_NONE && tkj_str_eq(j, dr, "Left");
    }
    if (pd != TK_NONE && tkj_kind(j, pd) == TKJ_OBJ) {
        uint32_t stg = tkj_get(j, pd, "strategy"), di = tkj_get(j, pd, "direction"), pi = tkj_get(j, pd, "pad_id"), mu = tkj_get(j, pd, "pad_to_multiple_of");
        int64_t v;
        if (mu != TK_NONE && tkj_int(j, mu, &v) && v > 0)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "padding pad_to_multiple_of is not supported", NULL);
        if (tkj_kind(j, stg) == TKJ_STR && tkj_str_eq(j, stg, "BatchLongest")) {
            h->pad_len = DYN_TK_HF_PAD_LONGEST;
        } else if (tkj_kind(j, stg) == TKJ_OBJ && tkj_get(j, stg, "Fixed") != TK_NONE && tkj_int(j, tkj_get(j, stg, "Fixed"), &v) && v >= 1 && v <= 0x1000000) {
            h->pad_len = (uint32_t)v;
        } else {
            return hf_what(e, DYN_TK_E_FORMAT, 0, "padding strategy", NULL);
        }
        if (!tkj_int(j, pi, &v) || v < 0 || v > 0x7FFFFFFF)
            return hf_what(e, DYN_TK_E_FORMAT, 0, "padding pad_id", NULL);
        h->pad_id = (uint32_t)v;
        h->has_pad = 1;
        h->pad_left = di != TK_NONE && tkj_str_eq(j, di, "Left");
        {
            uint32_t pt = tkj_get(j, pd, "pad_type_id");
            if (pt != TK_NONE && tkj_kind(j, pt) != TKJ_NULL && (!tkj_int(j, pt, &v) || v < 0 || v > 255))
                return hf_what(e, DYN_TK_E_FORMAT, 0, "padding pad_type_id is not an integer in [0, 255]", NULL);
            if (pt != TK_NONE && tkj_kind(j, pt) != TKJ_NULL)
                h->pad_type = (uint32_t)v;
        }
    }
    return 0;
}

dyn_tk_hf_t* dyn_tk_hf_load(const uint8_t* json, size_t n, dyn_tk_hferr_t* err)
{
    tkj_t j;
    dyn_tk_hf_t* h;
    size_t eo = 0;
    uint32_t root = 0;
    int rc;
    size_t bad;
    if (err)
        memset(err, 0, sizeof *err);
    if (!dyn_tk_utf8_valid(json, n, &bad)) {
        hf_what(err, DYN_TK_E_UTF8, bad, "tokenizer.json is not valid UTF-8", NULL);
        return NULL;
    }
    rc = tkj_parse_lazy(&j, json, n, HF_JSON_NODES, &eo);
    if (rc) {
        hf_what(err, rc, eo, rc == DYN_TK_E_LIMIT ? "tokenizer.json exceeds a parser limit" : rc == DYN_TK_E_NOMEM ? "out of memory" : "tokenizer.json is not valid JSON", NULL);
        return NULL;
    }
    h = dyn_tk_malloc(sizeof *h);
    if (!h) {
        tkj_free(&j);
        hf_what(err, DYN_TK_E_NOMEM, 0, "out of memory", NULL);
        return NULL;
    }
    memset(h, 0, sizeof *h);
    if (tkj_kind(&j, root) != TKJ_OBJ) {
        rc = hf_what(err, DYN_TK_E_FORMAT, 0, "tokenizer.json is not an object", NULL);
        goto fail;
    }
    if ((rc = hf_normalizer(&j, tkj_get(&j, root, "normalizer"), h, 0, err)) != 0)
        goto fail;
    if ((rc = hf_pretok(&j, tkj_get(&j, root, "pre_tokenizer"), h, 0, err)) != 0)
        goto fail;
    if ((rc = hf_model(&j, tkj_get(&j, root, "model"), h, err)) != 0)
        goto fail;
    if ((rc = hf_added(&j, tkj_get(&j, root, "added_tokens"), h, err)) != 0)
        goto fail;
    if ((rc = hf_post(&j, tkj_get(&j, root, "post_processor"), h, err)) != 0)
        goto fail;
    if ((rc = hf_decoder(&j, tkj_get(&j, root, "decoder"), h, err)) != 0)
        goto fail;
    if ((rc = hf_trunc_pad(&j, root, h, err)) != 0)
        goto fail;
    tkj_free(&j);
    hf_chunk_setup(h);
    return h;
fail:
    if (j.oom)
        hf_what(err, DYN_TK_E_NOMEM, 0, "out of memory", NULL);
    else if (err && err->code == 0)
        hf_what(err, rc, 0, "tokenizer.json", NULL);
    tkj_free(&j);
    dyn_tk_hf_free(h);
    return NULL;
}

size_t dyn_tk_hf_bytes(const dyn_tk_hf_t* h)
{
    return h->model == M_WP ? dyn_tk_wp_bytes(h->wp) : h->model == M_UNI ? dyn_tk_uni_bytes(h->uni) : dyn_tk_hbpe_bytes(h->bpe);
}

int dyn_tk_hf_model(const dyn_tk_hf_t* h)
{
    return h->model == M_WP ? 1 : h->model == M_UNI ? 2 : 3;
}

size_t dyn_tk_hf_nadded(const dyn_tk_hf_t* h)
{
    return h->nadded;
}

int dyn_tk_hf_added(const dyn_tk_hf_t* h, size_t i, const uint8_t** p, size_t* n, uint32_t* id)
{
    if (i >= h->nadded)
        return DYN_TK_E_ID;
    *p = h->ablob + h->added[i].off;
    *n = h->added[i].len;
    *id = h->added[i].id;
    return 0;
}

uint32_t dyn_tk_hf_vocab_size(const dyn_tk_hf_t* h)
{
    return h->vocab_size;
}

uint32_t dyn_tk_hf_trunc_max(const dyn_tk_hf_t* h)
{
    return h->trunc_max;
}

uint32_t dyn_tk_hf_pad_len(const dyn_tk_hf_t* h)
{
    return h->has_pad ? h->pad_len : 0;
}

int dyn_tk_hf_pad_left(const dyn_tk_hf_t* h)
{
    return h->pad_left;
}

int dyn_tk_hf_pad_id(const dyn_tk_hf_t* h, uint32_t* id)
{
    if (!h->has_pad)
        return 0;
    *id = h->pad_id;
    return 1;
}

int hf_token_text(const dyn_tk_hf_t* h, uint32_t id, const uint8_t** p, size_t* n, int* special)
{
    int ai = hf_added_by_id(h, id);
    *special = 0;
    if (ai >= 0) {
        *p = h->ablob + h->added[ai].off;
        *n = h->added[ai].len;
        *special = h->added[ai].special;
        return 0;
    }
    if (h->model == M_WP) {
        if (dyn_tk_wp_token(h->wp, id, p, n) == 0)
            return 0;
    } else if (h->model == M_BPE) {
        if (dyn_tk_hbpe_token(h->bpe, id, p, n) == 0)
            return 0;
    } else if (id < h->nmodel && dyn_tk_uni_piece(h->uni, id, p, n) == 0) {
        return 0;
    }
    return DYN_TK_E_ID;
}

int dyn_tk_hf_token_id(const dyn_tk_hf_t* h, const uint8_t* s, size_t n, uint32_t* id)
{
    size_t i;
    for (i = 0; i < h->nadded; i++)
        if (h->added[i].len == n && memcmp(h->ablob + h->added[i].off, s, n) == 0) {
            *id = h->added[i].id;
            return 0;
        }
    return h->model == M_WP ? dyn_tk_wp_lookup(h->wp, s, n, id) : h->model == M_BPE ? dyn_tk_hbpe_lookup(h->bpe, s, n, id) : dyn_tk_uni_lookup(h->uni, s, n, id);
}
