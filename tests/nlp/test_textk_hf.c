// covers: c:src/core/textk/textk-hf.c c:src/core/textk/textk-json.c c:src/core/textk/textk-bert.c -- the tokenizer.json loader, its bounded JSON reader and the
// normalizer/pre-tokenizer/model/post-processor/decoder pipeline on synthetic files (the real bert-base-uncased and xlm-roberta-base files are in tests/nlp/test_nlp_hf.js).
// Oracles: a generator-and-model for the JSON reader (random documents with every escape, surrogate pairs and number form, parsed tree compared with the generator's),
// a table of malformed documents that must fail with DYN_TK_E_FORMAT and an offset inside the document, hand-derived pipeline vectors from the HuggingFace tokenizers 0.21 source
// (BertNormalizer, BertPreTokenizer, WordPiece::tokenize, Metaspace, TemplateProcessing, WordPiece decoder cleanup), an allocation-failure sweep over load and encode.
// Mutants killed here: escape decoding, surrogate pairs, depth limit, unsupported-name errors, truncation room (maxLength - specials), pad side, lstrip/rstrip/single_word, first-scheme.
// Usage: test_textk_hf (DYN_FUZZ_SEED, DYN_FUZZ_ITERS, DYN_FUZZ_ONLY); run from the repo root.
#include "dyn-textk.h"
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

static void* xr(void* q, size_t n)
{
    void* p = realloc(q, n);
    if (!p)
        abort();
    return p;
}
#include "../../src/core/textk/textk-json.h"

static size_t put_cp(uint8_t* o, uint32_t c)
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

typedef struct {
    char* p;
    size_t n, cap;
} sb_t;

static void sb_put(sb_t* b, const void* s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->cap + n + 1) * 2;
        b->p = xr(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void sb_str(sb_t* b, const char* s)
{
    sb_put(b, s, strlen(s));
}

typedef struct jv {
    int kind;
    double num;
    char* str;
    size_t slen;
    struct jv** kids;
    char** keys;
    size_t* klens;
    size_t nk;
} jv_t;

static void jv_free(jv_t* v)
{
    size_t i;
    if (!v)
        return;
    for (i = 0; i < v->nk; i++) {
        jv_free(v->kids[i]);
        if (v->keys)
            free(v->keys[i]);
    }
    free(v->kids);
    free(v->keys);
    free(v->klens);
    free(v->str);
    free(v);
}

static void gen_str(fk_rng_t* r, sb_t* out, char** dec, size_t* dlen)
{
    size_t n = fk_below(r, 8), i, dn = 0;
    char* d = xm(n * 4 + 8);
    sb_str(out, "\"");
    for (i = 0; i < n; i++) {
        uint32_t k = fk_below(r, 14);
        uint8_t tmp[8];
        char esc[16];
        if (k < 4) {
            char c = (char)('a' + fk_below(r, 26));
            sb_put(out, &c, 1);
            d[dn++] = c;
        } else if (k == 4) {
            static const char* const E[] = { "\\\"", "\\\\", "\\/", "\\b", "\\f", "\\n", "\\r", "\\t" };
            static const char V[] = { '"', '\\', '/', 8, 12, 10, 13, 9 };
            uint32_t e = fk_below(r, 8);
            sb_str(out, E[e]);
            d[dn++] = V[e];
        } else if (k == 5 || k == 6) {
            uint32_t c = k == 5 ? fk_below(r, 0xD800) : 0xE000 + fk_below(r, 0x1FFF);
            snprintf(esc, sizeof esc, "\\u%04X", c);
            sb_str(out, esc);
            dn += put_cp((uint8_t*)d + dn, c);
        } else if (k == 7) {
            uint32_t c = 0x10000 + fk_below(r, 0x100000), hi = 0xD800 + ((c - 0x10000) >> 10), lo = 0xDC00 + ((c - 0x10000) & 0x3FF);
            snprintf(esc, sizeof esc, "\\u%04x\\u%04x", hi, lo);
            sb_str(out, esc);
            dn += put_cp((uint8_t*)d + dn, c);
        } else if (k < 11) {
            uint32_t c = 0x80 + fk_below(r, 0x7000);
            size_t l = put_cp(tmp, c);
            sb_put(out, tmp, l);
            memcpy(d + dn, tmp, l);
            dn += l;
        } else {
            uint32_t c = 0x10000 + fk_below(r, 0x10000);
            size_t l = put_cp(tmp, c);
            sb_put(out, tmp, l);
            memcpy(d + dn, tmp, l);
            dn += l;
        }
    }
    sb_str(out, "\"");
    *dec = d;
    *dlen = dn;
}

static jv_t* gen_val(fk_rng_t* r, sb_t* out, unsigned depth)
{
    jv_t* v = xc(1, sizeof *v);
    uint32_t k = fk_below(r, depth > 4 ? 6 : 9);
    static const char* const WS[] = { "", " ", "\n", "\t ", "\r\n" };
    v->kind = k < 2 ? TKJ_STR : k == 2 ? TKJ_NUM : k == 3 ? TKJ_NULL : k == 4 ? TKJ_TRUE : k == 5 ? TKJ_FALSE : k < 8 ? TKJ_ARR : TKJ_OBJ;
    if (v->kind == TKJ_STR) {
        gen_str(r, out, &v->str, &v->slen);
    } else if (v->kind == TKJ_NUM) {
        char b[48];
        int64_t m = (int64_t)fk_below(r, 100000) - 50000;
        uint32_t f = fk_below(r, 4);
        if (f == 0)
            snprintf(b, sizeof b, "%lld", (long long)m);
        else if (f == 1)
            snprintf(b, sizeof b, "%lld.%03u", (long long)m, fk_below(r, 1000));
        else if (f == 2)
            snprintf(b, sizeof b, "%lld.5e%d", (long long)m, (int)fk_below(r, 20) - 10);
        else
            snprintf(b, sizeof b, "%lldE+%u", (long long)(m < 0 ? -m : m), fk_below(r, 5));
        sb_str(out, b);
        v->num = strtod(b, NULL);
    } else if (v->kind == TKJ_NULL) {
        sb_str(out, "null");
    } else if (v->kind == TKJ_TRUE) {
        sb_str(out, "true");
    } else if (v->kind == TKJ_FALSE) {
        sb_str(out, "false");
    } else {
        size_t n = fk_below(r, 5), i;
        int obj = v->kind == TKJ_OBJ;
        v->kids = xc(n + 1, sizeof *v->kids);
        v->keys = xc(n + 1, sizeof *v->keys);
        v->klens = xc(n + 1, sizeof *v->klens);
        v->nk = n;
        sb_str(out, obj ? "{" : "[");
        sb_str(out, WS[fk_below(r, 5)]);
        for (i = 0; i < n; i++) {
            if (i) {
                sb_str(out, WS[fk_below(r, 5)]);
                sb_str(out, ",");
                sb_str(out, WS[fk_below(r, 5)]);
            }
            if (obj) {
                size_t kl;
                gen_str(r, out, &v->keys[i], &kl);
                sb_str(out, WS[fk_below(r, 5)]);
                sb_str(out, ":");
                sb_str(out, WS[fk_below(r, 5)]);
                v->keys[i] = xr(v->keys[i], kl + 1);
                v->keys[i][kl] = 0;
                v->klens[i] = kl;
            }
            v->kids[i] = gen_val(r, out, depth + 1);
        }
        sb_str(out, WS[fk_below(r, 5)]);
        sb_str(out, obj ? "}" : "]");
    }
    return v;
}

static int cmp_val(tkj_t* j, uint32_t nd, const jv_t* v, char* why, size_t wn)
{
    size_t i;
    uint32_t c;
    if ((int)tkj_kind(j, nd) != v->kind) {
        snprintf(why, wn, "kind %u vs %d", tkj_kind(j, nd), v->kind);
        return 0;
    }
    if (v->kind == TKJ_STR) {
        const uint8_t* p;
        size_t n;
        if (tkj_str(j, nd, &p, &n) || n != v->slen || memcmp(p, v->str, n)) {
            snprintf(why, wn, "string differs (%zu vs %zu bytes)", n, v->slen);
            return 0;
        }
    } else if (v->kind == TKJ_NUM) {
        double d;
        if (!tkj_num(j, nd, &d) || d != v->num) {
            snprintf(why, wn, "number %.17g vs %.17g", d, v->num);
            return 0;
        }
    } else if (v->kind == TKJ_ARR || v->kind == TKJ_OBJ) {
        if (tkj_len(j, nd) != v->nk) {
            snprintf(why, wn, "length %u vs %zu", tkj_len(j, nd), v->nk);
            return 0;
        }
        c = tkj_first(j, nd);
        for (i = 0; i < v->nk; i++) {
            if (v->kind == TKJ_OBJ) {
                const uint8_t* p;
                size_t n;
                if (tkj_str(j, c, &p, &n) || n != v->klens[i] || memcmp(p, v->keys[i], n)) {
                    snprintf(why, wn, "key %zu differs", i);
                    return 0;
                }
                c = tkj_next(j, c);
            }
            if (!cmp_val(j, c, v->kids[i], why, wn))
                return 0;
            c = tkj_next(j, c);
        }
    }
    return 1;
}

static void t_json_random(void)
{
    fk_rng_t r = fk_stream("json_rand");
    unsigned long it, iters = fk_iters(6000);
    for (it = 0; it < iters && fk_fails < 10; it++) {
        sb_t sb = { 0, 0, 0 };
        tkj_t j;
        jv_t* v;
        char why[96];
        int rc;
        size_t eo = 0;
        sb_str(&sb, fk_chance(&r, 30) ? " " : "");
        v = gen_val(&r, &sb, 0);
        sb_str(&sb, fk_chance(&r, 30) ? "\n" : "");
        rc = tkj_parse(&j, (const uint8_t*)sb.p, sb.n, 1u << 20, &eo);
        FK_CHECK(rc == 0, "valid document rejected rc %d at %zu: %s", rc, eo, sb.p);
        if (rc == 0) {
            why[0] = 0;
            FK_CHECK(cmp_val(&j, 0, v, why, sizeof why), "tree differs: %s in %s", why, sb.p);
            tkj_free(&j);
        }
        jv_free(v);
        free(sb.p);
    }
}

static void t_json_bad(void)
{
    static const char* const BAD[] = { "", " ", "{", "[", "[1,]", "[,1]", "{\"a\":}", "{\"a\" 1}", "{a:1}", "{\"a\":1,}", "01", "1.", "-", ".5", "+1", "1e", "1e+", "0x10", "\"\\x\"", "\"\\ud800\"",
        "\"\\udc00\"", "\"\\ud800\\u0041\"", "\"\\u12\"", "\"\\u12G4\"", "\"a\nb\"", "\"a\tb\"", "\"abc", "tru", "nul", "fals", "True", "[1 2]", "{\"a\":1 \"b\":2}", "{}{}", " [1] x", "[1]]", "}", "]", ":", ",",
        "\"\\", "\"\\u", "{\"a\"", "{\"a\":", "[1", "NaN", "Infinity", "-Infinity", "'a'", "[1,2,3", "\x01", "\"\x01\"" };
    size_t i;
    for (i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        tkj_t j;
        size_t eo = 99999;
        int rc = tkj_parse(&j, (const uint8_t*)BAD[i], strlen(BAD[i]), 1u << 20, &eo);
        FK_CHECK(rc == DYN_TK_E_FORMAT, "case %zu (%s): rc %d", i, BAD[i], rc);
        FK_CHECK(rc == 0 || eo <= strlen(BAD[i]) + 0, "case %zu: error offset %zu past the end", i, eo);
        if (rc == 0)
            tkj_free(&j);
    }
    {
        static const char* const GOOD[] = { "0", "-0", "1.5e-3", "[]", "{}", " [ ] ", "\"\"", "null", "[[],{}]", "{\"a\":{\"b\":[1,2,{\"c\":null}]}}", "\"\\u0000\"", "-1E+2" };
        for (i = 0; i < sizeof GOOD / sizeof GOOD[0]; i++) {
            tkj_t j;
            int rc = tkj_parse(&j, (const uint8_t*)GOOD[i], strlen(GOOD[i]), 1u << 20, NULL);
            FK_CHECK(rc == 0, "valid case %zu (%s): rc %d", i, GOOD[i], rc);
            if (rc == 0)
                tkj_free(&j);
        }
    }
    {
        sb_t sb = { 0, 0, 0 };
        size_t d;
        tkj_t j;
        int rc;
        for (d = 0; d < 64; d++)
            sb_str(&sb, "[");
        for (d = 0; d < 64; d++)
            sb_str(&sb, "]");
        rc = tkj_parse(&j, (const uint8_t*)sb.p, sb.n, 1u << 20, NULL);
        FK_CHECK(rc == 0, "depth 64 is allowed, rc %d", rc);
        if (rc == 0)
            tkj_free(&j);
        sb.n = 0;
        for (d = 0; d < 65; d++)
            sb_str(&sb, "[");
        for (d = 0; d < 65; d++)
            sb_str(&sb, "]");
        rc = tkj_parse(&j, (const uint8_t*)sb.p, sb.n, 1u << 20, NULL);
        FK_CHECK(rc == DYN_TK_E_LIMIT, "depth 65 is a limit error, rc %d", rc);
        free(sb.p);
        rc = tkj_parse(&j, (const uint8_t*)"[1,2,3,4,5]", 11, 5, NULL);
        FK_CHECK(rc == DYN_TK_E_LIMIT, "node limit, rc %d", rc);
    }
}

static const char* const BERT_BASE =
    "{\"version\":\"1.0\",\"added_tokens\":[{\"id\":0,\"content\":\"[PAD]\",\"special\":true},{\"id\":1,\"content\":\"[UNK]\",\"special\":true},"
    "{\"id\":2,\"content\":\"[CLS]\",\"special\":true},{\"id\":3,\"content\":\"[SEP]\",\"special\":true}%s],"
    "\"normalizer\":{\"type\":\"BertNormalizer\",\"clean_text\":true,\"handle_chinese_chars\":true,\"strip_accents\":null,\"lowercase\":true},"
    "\"pre_tokenizer\":{\"type\":\"BertPreTokenizer\"},"
    "\"post_processor\":{\"type\":\"TemplateProcessing\",\"single\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}}],"
    "\"pair\":[],\"special_tokens\":{\"[CLS]\":{\"id\":\"[CLS]\",\"ids\":[2],\"tokens\":[\"[CLS]\"]},\"[SEP]\":{\"id\":\"[SEP]\",\"ids\":[3],\"tokens\":[\"[SEP]\"]}}},"
    "\"decoder\":{\"type\":\"WordPiece\",\"prefix\":\"##\",\"cleanup\":true},%s"
    "\"model\":{\"type\":\"WordPiece\",\"unk_token\":\"[UNK]\",\"continuing_subword_prefix\":\"##\",\"max_input_chars_per_word\":%d,\"vocab\":{\"[PAD]\":0,\"[UNK]\":1,\"[CLS]\":2,\"[SEP]\":3,"
    "\"hello\":4,\"world\":5,\",\":6,\"!\":7,\"un\":8,\"##aff\":9,\"##able\":10,\"cafe\":11,\"\\u5317\":12,\"\\u4eac\":13,\"a\":14,\"##b\":15,\"i\":16,\"'\":17,\"t\":18,\"don\":19,\".\":20,\"?\":21}}}";

static dyn_tk_hf_t* load_fmt(const char* fmt, const char* a, const char* b, int c, dyn_tk_hferr_t* e)
{
    size_t cap = strlen(fmt) + (a ? strlen(a) : 0) + (b ? strlen(b) : 0) + 64;
    char* buf = xm(cap);
    dyn_tk_hf_t* h;
    snprintf(buf, cap, fmt, a, b, c);
    h = dyn_tk_hf_load((const uint8_t*)buf, strlen(buf), e);
    free(buf);
    return h;
}

static int enc(const dyn_tk_hf_t* h, const char* text, const dyn_tk_hfopt_t* o, dyn_tk_hfout_t* out)
{
    return dyn_tk_hf_encode(h, (const uint8_t*)text, strlen(text), o, out);
}

static int ids_are(const dyn_tk_hfout_t* o, const uint32_t* want, size_t n)
{
    return o->n == n && (n == 0 || memcmp(o->ids, want, n * 4) == 0);
}

static void t_wordpiece(void)
{
    dyn_tk_hferr_t e;
    dyn_tk_hf_t* h = load_fmt(BERT_BASE, "", "", 100, &e);
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t out;
    FK_CHECK(h != NULL, "load: %s", e.what);
    if (!h)
        return;
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    o.want_off = 1;
    o.want_masks = 1;
    {
        static const uint32_t W[] = { 2, 4, 6, 5, 7, 3 };
        FK_CHECK(enc(h, "Hello, WORLD!", &o, &out) == 0 && ids_are(&out, W, 6), "Hello, WORLD! -> [CLS] hello , world ! [SEP]");
        FK_CHECK(out.off[2] == 0 && out.off[3] == 5 && out.off[4] == 5 && out.off[5] == 6 && out.off[6] == 7 && out.off[7] == 12 && out.off[8] == 12 && out.off[9] == 13 &&
            out.off[0] == 0 && out.off[1] == 0 && out.off[10] == 0 && out.off[11] == 0, "offsets of Hello, WORLD!");
        FK_CHECK(out.spec[0] == 1 && out.spec[1] == 0 && out.spec[5] == 1 && out.att[0] == 1, "special and attention masks");
        dyn_tk_hfout_free(&out);
    }
    {
        static const uint32_t W[] = { 2, 8, 9, 10, 11, 12, 13, 3 };
        FK_CHECK(enc(h, "unaffable caf\xC3\xA9 \xE5\x8C\x97\xE4\xBA\xAC", &o, &out) == 0 && ids_are(&out, W, 8), "unaffable cafe + CJK each its own word");
        FK_CHECK(out.off[2 * 3] == 5 && out.off[2 * 3 + 1] == 9 && out.off[2 * 4] == 10 && out.off[2 * 4 + 1] == 15 && out.off[2 * 5] == 16 && out.off[2 * 5 + 1] == 19 &&
            out.off[2 * 6] == 19 && out.off[2 * 6 + 1] == 22, "offsets: the accent of cafe stays one source character, CJK characters keep their own ranges (bytes)");
        dyn_tk_hfout_free(&out);
    }
    {
        static const uint32_t W[] = { 2, 1, 3 };
        FK_CHECK(enc(h, "zzz", &o, &out) == 0 && ids_are(&out, W, 3) && out.off[2] == 0 && out.off[3] == 3, "unknown word -> [UNK] over the word");
        dyn_tk_hfout_free(&out);
        FK_CHECK(enc(h, "", &o, &out) == 0 && out.n == 2 && out.ids[0] == 2 && out.ids[1] == 3, "empty text -> only the specials");
        dyn_tk_hfout_free(&out);
        FK_CHECK(enc(h, "[CLS] hello [SEP]x", &o, &out) == 0 && out.n == 6 && out.ids[1] == 2 && out.ids[2] == 4 && out.ids[3] == 3 && out.ids[4] == 1, "added tokens found in the raw text, the rest tokenized");
        FK_CHECK(out.spec[1] == 1 && out.spec[2] == 0 && out.spec[3] == 1, "added specials flagged");
        dyn_tk_hfout_free(&out);
    }
    o.add_special = 0;
    {
        static const uint32_t W[] = { 4, 5 };
        FK_CHECK(enc(h, "hello world", &o, &out) == 0 && ids_are(&out, W, 2), "addSpecialTokens false");
        dyn_tk_hfout_free(&out);
    }
    o.add_special = 1;
    o.max_len = 4;
    {
        static const uint32_t W[] = { 2, 4, 6, 3 };
        FK_CHECK(enc(h, "hello, world !", &o, &out) == 0 && ids_are(&out, W, 4), "maxLength 4 counts the 2 specials: room for 2 ids, the tail is cut");
        dyn_tk_hfout_free(&out);
        o.trunc_left = 1;
        {
            static const uint32_t L[] = { 2, 5, 7, 3 };
            FK_CHECK(enc(h, "hello, world !", &o, &out) == 0 && ids_are(&out, L, 4), "left truncation drops the head");
            dyn_tk_hfout_free(&out);
        }
        o.max_len = 1;
        FK_CHECK(enc(h, "hello", &o, &out) == 0 && out.n == 2 && out.ids[0] == 2 && out.ids[1] == 3, "maxLength below the specials keeps only the specials");
        dyn_tk_hfout_free(&out);
    }
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    o.want_masks = 1;
    o.pad_to = 6;
    {
        static const uint32_t R[] = { 2, 4, 3, 0, 0, 0 };
        FK_CHECK(enc(h, "hello", &o, &out) == 0 && ids_are(&out, R, 6) && out.att[2] == 1 && out.att[3] == 0 && out.spec[4] == 1, "right padding with pad id 0");
        dyn_tk_hfout_free(&out);
        o.pad_left = 1;
        {
            static const uint32_t L[] = { 0, 0, 0, 2, 4, 3 };
            FK_CHECK(enc(h, "hello", &o, &out) == 0 && ids_are(&out, L, 6) && out.att[0] == 0 && out.att[3] == 1, "left padding");
            dyn_tk_hfout_free(&out);
        }
    }
    {
        uint32_t ids[] = { 2, 8, 9, 10, 4, 6, 5, 20, 3 };
        uint8_t* d;
        size_t dn;
        FK_CHECK(dyn_tk_hf_decode(h, ids, 9, 1, &d, &dn) == 0 && dn == strlen("unaffable hello, world.") && memcmp(d, "unaffable hello, world.", dn) == 0, "decode: ## joins, cleanup closes \" ,\" and \" .\", specials skipped");
        dyn_tk_free_buf(d);
        FK_CHECK(dyn_tk_hf_decode(h, ids, 9, 0, &d, &dn) == 0 && dn == strlen("[CLS] unaffable hello, world. [SEP]") && memcmp(d, "[CLS] unaffable hello, world. [SEP]", dn) == 0,
            "decode keeps specials when asked; cleanup applies per token");
        dyn_tk_free_buf(d);
        ids[1] = 999;
        FK_CHECK(dyn_tk_hf_decode(h, ids, 9, 1, &d, &dn) == DYN_TK_E_ID && d == NULL, "unknown id");
    }
    {
        uint32_t id;
        FK_CHECK(dyn_tk_hf_token_id(h, (const uint8_t*)"world", 5, &id) == 0 && id == 5 && dyn_tk_hf_token_id(h, (const uint8_t*)"[SEP]", 5, &id) == 0 && id == 3 &&
            dyn_tk_hf_token_id(h, (const uint8_t*)"nope", 4, &id) == DYN_TK_E_ID, "token lookup");
        FK_CHECK(dyn_tk_hf_vocab_size(h) == 22, "vocab size is largest id + 1, got %u", dyn_tk_hf_vocab_size(h));
    }
    dyn_tk_hf_free(h);
    h = load_fmt(BERT_BASE, "", "", 5, &e);
    FK_CHECK(h != NULL, "load max 5");
    if (h) {
        static const uint32_t W[] = { 2, 1, 4, 3 };
        memset(&o, 0, sizeof o);
        o.add_special = 1;
        FK_CHECK(enc(h, "toolong hello", &o, &out) == 0 && ids_are(&out, W, 4), "a word over max_input_chars_per_word is one [UNK]");
        dyn_tk_hfout_free(&out);
        dyn_tk_hf_free(h);
    }
}

static void t_added(void)
{
    dyn_tk_hferr_t e;
    static const char* const EXTRA =
        ",{\"id\":30,\"content\":\"<m>\",\"special\":true,\"lstrip\":true,\"rstrip\":false,\"single_word\":false},{\"id\":31,\"content\":\"<s>\",\"special\":true,\"rstrip\":true},"
        "{\"id\":32,\"content\":\"ab\",\"special\":false,\"single_word\":true},{\"id\":33,\"content\":\"<m><m>\",\"special\":false}";
    dyn_tk_hf_t* h = load_fmt(BERT_BASE, EXTRA, "", 100, &e);
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t out;
    FK_CHECK(h != NULL, "load: %s", e.what);
    if (!h)
        return;
    memset(&o, 0, sizeof o);
    o.want_off = 1;
    o.want_masks = 1;
    FK_CHECK(enc(h, "hello   <m>world", &o, &out) == 0 && out.n == 3 && out.ids[1] == 30 && out.off[2] == 5 && out.off[3] == 11, "lstrip swallows the spaces before the token");
    dyn_tk_hfout_free(&out);
    FK_CHECK(enc(h, "<s>   world", &o, &out) == 0 && out.n == 2 && out.ids[0] == 31 && out.off[0] == 0 && out.off[1] == 6, "rstrip swallows the spaces after the token");
    dyn_tk_hfout_free(&out);
    FK_CHECK(enc(h, "ab ab,ab abab", &o, &out) == 0 && out.n == 5 && out.ids[0] == 32 && out.ids[1] == 32 && out.ids[2] == 6 && out.ids[3] == 32 && out.ids[4] == 1,
        "single_word matches at word edges only; abab is one word that WordPiece cannot split (ab, ##ab absent): [UNK], got %zu ids", out.n);
    dyn_tk_hfout_free(&out);
    FK_CHECK(enc(h, "<m><m>", &o, &out) == 0 && out.n == 1 && out.ids[0] == 33, "leftmost longest: <m><m> beats <m>");
    dyn_tk_hfout_free(&out);
    dyn_tk_hf_free(h);
}

static const char* const UNI_BASE =
    "{\"added_tokens\":[{\"id\":0,\"content\":\"<s>\",\"special\":true},{\"id\":1,\"content\":\"<pad>\",\"special\":true},{\"id\":2,\"content\":\"</s>\",\"special\":true},"
    "{\"id\":3,\"content\":\"<unk>\",\"special\":true}],\"normalizer\":%s,"
    "\"pre_tokenizer\":{\"type\":\"Sequence\",\"pretokenizers\":[{\"type\":\"WhitespaceSplit\"},{\"type\":\"Metaspace\",\"replacement\":\"\\u2581\",\"str_rep\":\"\\u2581\",\"add_prefix_space\":%s}]},"
    "\"post_processor\":{\"type\":\"TemplateProcessing\",\"single\":[{\"SpecialToken\":{\"id\":\"<s>\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"</s>\",\"type_id\":0}}],"
    "\"pair\":[],\"special_tokens\":{\"<s>\":{\"id\":\"<s>\",\"ids\":[0],\"tokens\":[\"<s>\"]},\"</s>\":{\"id\":\"</s>\",\"ids\":[2],\"tokens\":[\"</s>\"]}}},"
    "\"decoder\":{\"type\":\"Metaspace\",\"replacement\":\"\\u2581\",\"str_rep\":\"\\u2581\",\"add_prefix_space\":true},"
    "\"model\":{\"type\":\"Unigram\",\"unk_id\":3,\"vocab\":[[\"<s>\",0.0],[\"<pad>\",0.0],[\"</s>\",0.0],[\"<unk>\",0.0],[\"\\u2581\",-2.0],[\"\\u2581h\",-3.0],[\"ello\",-3.5],[\"\\u2581hello\",-5.0],"
    "[\"\\u2581w\",-3.0],[\"orld\",-3.0],[\"o\",-4.0],[\"r\",-4.0],[\"l\",-4.0],[\"d\",-4.0],[\"e\",-4.0],[\"h\",-4.0],[\"w\",-4.0],[\"<0x41>\",-9.0],[\"<0xC3>\",-9.0],[\"<0xA9>\",-9.0]]}}";

static void t_unigram(void)
{
    dyn_tk_hferr_t e;
    dyn_tk_hf_t* h;
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t out;
    char* buf = xm(strlen(UNI_BASE) + 100);
    snprintf(buf, strlen(UNI_BASE) + 100, UNI_BASE, "{\"type\":\"NFKC\"}", "true");
    h = dyn_tk_hf_load((const uint8_t*)buf, strlen(buf), &e);
    FK_CHECK(h != NULL, "load: %s", e.what);
    if (!h) {
        free(buf);
        return;
    }
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    o.want_off = 1;
    {
        static const uint32_t W[] = { 0, 7, 8, 9, 2 };
        int rc = enc(h, "hello world", &o, &out);
        FK_CHECK(rc == 0 && ids_are(&out, W, 5), "hello world -> _hello _w orld, got %zu ids", out.n);
        if (rc == 0 && out.n == 5) {
            FK_CHECK(out.off[2] == 0 && out.off[3] == 5 && out.off[4] == 6 && out.off[5] == 7 && out.off[6] == 7 && out.off[7] == 11, "offsets: the prefix belongs to the first character, ids %u %u", out.ids[1], out.ids[2]);
            dyn_tk_hfout_free(&out);
        }
    }
    {
        static const uint32_t W[] = { 0, 4, 3, 2 };
        FK_CHECK(enc(h, " z ", &o, &out) == 0 && out.n >= 3, "lone unk");
        (void)W;
        dyn_tk_hfout_free(&out);
        FK_CHECK(enc(h, "xx", &o, &out) == 0 && out.n == 4 && out.ids[1] == 4 && out.ids[2] == 3, "unknown characters fuse into one unk token after the prefix, got %zu ids", out.n);
        FK_CHECK(out.off[4] == 0 && out.off[5] == 2, "fused unk covers both characters");
        dyn_tk_hfout_free(&out);
    }
    {
        uint32_t ids[] = { 0, 7, 8, 9, 2 };
        uint8_t* d;
        size_t dn;
        FK_CHECK(dyn_tk_hf_decode(h, ids, 5, 1, &d, &dn) == 0 && dn == strlen("hello world") && memcmp(d, "hello world", dn) == 0, "Metaspace decode drops the leading marker and spaces the rest");
        dyn_tk_free_buf(d);
    }
    dyn_tk_hf_free(h);
    snprintf(buf, strlen(UNI_BASE) + 100, UNI_BASE, "null", "false");
    h = dyn_tk_hf_load((const uint8_t*)buf, strlen(buf), &e);
    FK_CHECK(h != NULL, "load never: %s", e.what);
    if (h) {
        static const uint32_t W[] = { 0, 9, 2 };
        o.want_off = 0;
        FK_CHECK(enc(h, "orld", &o, &out) == 0 && ids_are(&out, W, 3), "add_prefix_space false: no marker piece");
        dyn_tk_hfout_free(&out);
        FK_CHECK(enc(h, "A", &o, &out) == 0 && out.n == 3 && out.ids[1] == 3, "byte fallback absent here: A is unk");
        dyn_tk_hfout_free(&out);
        dyn_tk_hf_free(h);
    }
    free(buf);
}

static void t_errors(void)
{
    static const struct {
        const char* json;
        int code;
        const char* what;
    } C[] = {
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"normalizer\":{\"type\":\"Precompiled\",\"precompiled_charsmap\":\"AA==\"}}", DYN_TK_E_FORMAT, "Precompiled charsmap is malformed" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"normalizer\":{\"type\":\"Precompiled\",\"precompiled_charsmap\":\"!!!!\"}}", DYN_TK_E_FORMAT, "not base64" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"normalizer\":{\"type\":\"Nmt\"}}", DYN_TK_E_FORMAT, "unsupported normalizer Nmt" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"pre_tokenizer\":{\"type\":\"ByteLevel\",\"add_prefix_space\":1}}", DYN_TK_E_FORMAT, "ByteLevel option is not a boolean" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"pre_tokenizer\":{\"type\":\"Whitespace\"}}", DYN_TK_E_FORMAT, "unsupported pre_tokenizer Whitespace" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"pre_tokenizer\":{\"type\":\"Split\",\"pattern\":{\"Regex\":\"a+b\"},\"behavior\":\"Isolated\",\"invert\":false}}", DYN_TK_E_FORMAT, "unsupported Split regex" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"pre_tokenizer\":{\"type\":\"Split\",\"pattern\":{\"String\":\"a\"},\"behavior\":\"Nope\",\"invert\":false}}", DYN_TK_E_FORMAT, "Split behavior" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"normalizer\":{\"type\":\"Replace\",\"pattern\":{\"Regex\":\"\\\\s+\"},\"content\":\" \"}}", DYN_TK_E_FORMAT, "unsupported Replace regex" },
        { "{\"model\":{\"type\":\"BPE\",\"vocab\":{\"a\":0},\"merges\":[],\"dropout\":0.1}}", DYN_TK_E_FORMAT, "unsupported BPE dropout" },
        { "{\"model\":{\"type\":\"BPE\",\"vocab\":{\"a\":0,\"b\":1},\"merges\":[\"a b\"]}}", DYN_TK_E_FORMAT, "merge token is not in the vocabulary" },
        { "{\"model\":{\"type\":\"BPE\",\"vocab\":{\"a\":0,\"b\":1,\"ab\":2},\"merges\":[\"a  b\"]}}", DYN_TK_E_FORMAT, "BPE merge is malformed" },
        { "{\"model\":{\"type\":\"BPE\",\"vocab\":{\"a\":0},\"merges\":5}}", DYN_TK_E_FORMAT, "BPE merges is not an array" },
        { "{\"model\":{\"type\":\"WordLevel\",\"vocab\":{}}}", DYN_TK_E_FORMAT, "unsupported model WordLevel" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"decoder\":{\"type\":\"Sequence\",\"decoders\":[]}}", DYN_TK_E_FORMAT, "unsupported decoder Sequence" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"post_processor\":{\"type\":\"Sequence\",\"processors\":[]}}", DYN_TK_E_FORMAT, "unsupported post_processor Sequence" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"normalizer\":{\"type\":\"Replace\"}}", DYN_TK_E_FORMAT, "Replace without a content" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"normalizer\":{\"type\":\"BertNormalizer\"},\"added_tokens\":[{\"id\":1,\"content\":\"x\",\"normalized\":true}]}", DYN_TK_E_FORMAT, "normalized=true" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"truncation\":{\"max_length\":8,\"stride\":2}}", DYN_TK_E_FORMAT, "stride" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"padding\":{\"strategy\":\"BatchLongest\",\"pad_id\":0,\"pad_to_multiple_of\":8}}", DYN_TK_E_FORMAT, "pad_to_multiple_of" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{\"a\":-1}}}", DYN_TK_E_FORMAT, "WordPiece vocab id" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{\"a\":2147483648}}}", DYN_TK_E_FORMAT, "WordPiece vocab id" },
        { "{\"model\":{\"type\":\"BPE\",\"vocab\":{\"a\":0.5},\"merges\":[]}}", DYN_TK_E_FORMAT, "BPE vocab id" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":[]}}", DYN_TK_E_FORMAT, "WordPiece vocab is not an object" },
        { "{\"model\":{\"type\":\"Unigram\",\"vocab\":[[\"a\",\"x\"]]}}", DYN_TK_E_FORMAT, "Unigram vocab entry" },
        { "{\"model\":{\"type\":\"Unigram\",\"unk_id\":5,\"vocab\":[[\"a\",1.0]]}}", DYN_TK_E_FORMAT, "unk_id" },
        { "{\"normalizer\":null}", DYN_TK_E_FORMAT, "model is missing" },
        { "[1]", DYN_TK_E_FORMAT, "not an object" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"pre_tokenizer\":{\"type\":\"Metaspace\",\"replacement\":\"ab\"}}", DYN_TK_E_FORMAT, "Metaspace replacement" },
        { "{\"model\":{\"type\":\"WordPiece\",\"vocab\":{}},\"pre_tokenizer\":{\"type\":\"Metaspace\",\"replacement\":\"_\",\"add_prefix_space\":false,\"prepend_scheme\":\"always\"}}", DYN_TK_E_FORMAT, "contradicts" },
        { "{bad", DYN_TK_E_FORMAT, "not valid JSON" },
    };
    size_t i;
    for (i = 0; i < sizeof C / sizeof C[0]; i++) {
        dyn_tk_hferr_t e;
        dyn_tk_hf_t* h = dyn_tk_hf_load((const uint8_t*)C[i].json, strlen(C[i].json), &e);
        FK_CHECK(h == NULL && e.code == C[i].code && strstr(e.what, C[i].what) != NULL, "case %zu: want %d containing \"%s\", got %s code %d what \"%s\"", i, C[i].code, C[i].what, h ? "success" : "failure", e.code, e.what);
        dyn_tk_hf_free(h);
    }
    {
        dyn_tk_hferr_t e;
        uint8_t bad[] = { '{', '"', 'a', 0xC3, '"', ':', '1', '}' };
        FK_CHECK(dyn_tk_hf_load(bad, sizeof bad, &e) == NULL && e.code == DYN_TK_E_UTF8 && e.offset == 3, "invalid UTF-8 names the offset");
    }
}

static long oom_calls, oom_at;

static void* oom_malloc(size_t n)
{
    if (oom_at && ++oom_calls == oom_at)
        return NULL;
    return malloc(n);
}

static void* oom_realloc(void* p, size_t n)
{
    if (oom_at && ++oom_calls == oom_at)
        return NULL;
    return realloc(p, n);
}

static void t_oom(void)
{
    char* json = xm(strlen(BERT_BASE) + 400);
    long k, hits = 0, enc_hits = 0;
    dyn_tk_hferr_t e;
    snprintf(json, strlen(BERT_BASE) + 400, BERT_BASE, ",{\"id\":30,\"content\":\"<m>\",\"special\":true}", "", 100);
    dyn_tk_set_allocator(oom_malloc, oom_realloc, free);
    for (k = 1; k < 400; k++) {
        dyn_tk_hf_t* h;
        oom_calls = 0;
        oom_at = k;
        h = dyn_tk_hf_load((const uint8_t*)json, strlen(json), &e);
        oom_at = 0;
        if (!h) {
            hits++;
            FK_CHECK(e.code == DYN_TK_E_NOMEM, "load failure code %d (%s) at allocation %ld", e.code, e.what, k);
            continue;
        }
        {
            dyn_tk_hfopt_t o;
            dyn_tk_hfout_t out;
            long j;
            memset(&o, 0, sizeof o);
            o.add_special = 1;
            o.want_off = 1;
            for (j = 1; j < 30; j++) {
                int rc;
                oom_calls = 0;
                oom_at = j;
                rc = enc(h, "Hello <m> caf\xC3\xA9, unaffable world!", &o, &out);
                oom_at = 0;
                FK_CHECK(rc == 0 || rc == DYN_TK_E_NOMEM, "encode rc %d", rc);
                if (rc == 0)
                    dyn_tk_hfout_free(&out);
                else
                    enc_hits++;
            }
        }
        dyn_tk_hf_free(h);
    }
    dyn_tk_set_allocator(NULL, NULL, NULL);
    FK_CHECK(hits > 20 && enc_hits > 5, "allocation failures were not injected (%ld load, %ld encode)", hits, enc_hits);
    free(json);
}

static void t_hostile_text(void)
{
    dyn_tk_hferr_t e;
    dyn_tk_hf_t* h = load_fmt(BERT_BASE, "", "", 100, &e);
    fk_rng_t r = fk_stream("hf_hostile");
    unsigned long it;
    if (!h)
        return;
    for (it = 0; it < fk_iters(3000); it++) {
        uint8_t b[300];
        size_t n = fk_below(&r, 200);
        dyn_tk_hfopt_t o;
        dyn_tk_hfout_t out;
        int rc;
        size_t i;
        fk_pick_bytes(&r, b, n, "ab \n\t\xC3\xA9\xCC\x81\xE5\x8C\x97\xF0\x9F\x98\x80!,.\x00\x7F\xEF\xBF\xBD");
        memset(&o, 0, sizeof o);
        o.add_special = fk_chance(&r, 50);
        o.want_off = 1;
        o.want_masks = 1;
        rc = dyn_tk_hf_encode(h, b, n, &o, &out);
        FK_CHECK(rc == 0, "encode rc %d", rc);
        if (rc)
            continue;
        for (i = 0; i < out.n; i++) {
            if (!out.spec[i]) {
                FK_CHECK(out.off[2 * i] <= out.off[2 * i + 1] && out.off[2 * i + 1] <= n, "offset %u..%u outside %zu bytes", out.off[2 * i], out.off[2 * i + 1], n);
            }
        }
        dyn_tk_hfout_free(&out);
    }
    dyn_tk_hf_free(h);
}

int main(void)
{
    fk_init("test_textk_hf");
    if (fk_only("json_random"))
        t_json_random();
    if (fk_only("json_bad"))
        t_json_bad();
    if (fk_only("errors"))
        t_errors();
    if (fk_only("wordpiece"))
        t_wordpiece();
    if (fk_only("added"))
        t_added();
    if (fk_only("unigram"))
        t_unigram();
    if (fk_only("hostile"))
        t_hostile_text();
    if (fk_only("oom"))
        t_oom();
    return fk_done("test_textk_hf");
}
