/* tests/nn/test_tensork_st.c -- tk_st_parse / tk_st_file_open against the independent model in src/fuzz/st_model.h.
 * ORACLES: generated valid images (random names with escapes and unicode, every dtype, rank 0..4, empty tensors, shuffled
 * listing order, metadata, header padding) must parse to exactly the generator's truth; hand-written hostile headers each hit
 * their own error code; random byte mutations and truncations of valid images must give the same accept/reject as the model
 * and, when accepted, tile the data section exactly; forced allocation failure at every allocation of a parse leaks nothing
 * (ASan) and returns TK_ENOMEM; files: mmap and copy modes, directories, short files, missing files, retain/release. */
#include "core/dyn-tensork.h"
#include "../../src/core/dyn-sat.h"
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/st_model.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>

static unsigned fk_u(void* ctx, unsigned n)
{
    return fk_below((fk_rng_t*)ctx, n);
}

static uint8_t* mk(const char* hdr, size_t hlen_override, const uint8_t* data, size_t dn, size_t* len)
{
    size_t hl = strlen(hdr), total = 8 + hl + dn, i;
    uint8_t* b = (uint8_t*)malloc(total + 1);
    if (!b)
        abort();
    uint64_t v = hlen_override ? hlen_override : hl;
    for (i = 0; i < 8; i++)
        b[i] = (uint8_t)(v >> (8 * i));
    memcpy(b + 8, hdr, hl);
    if (dn)
        memcpy(b + 8 + hl, data, dn);
    *len = total;
    return b;
}

static int parse_rc(const char* hdr, size_t dn)
{
    size_t len;
    uint8_t* d = (uint8_t*)calloc(dn + 1, 1);
    uint8_t* b = mk(hdr, 0, d, dn, &len);
    tk_st_t* st = NULL;
    int rc = tk_st_parse(b, len, &st);
    FK_CHECK((rc == TK_OK) == (st != NULL), "out pointer matches rc for %s", hdr);
    tk_st_free(st);
    free(b);
    free(d);
    return rc;
}

#define ONE(dt, shape, b, e) "{\"t\":{\"dtype\":\"" dt "\",\"shape\":" shape ",\"data_offsets\":[" b "," e "]}}"

static void test_hostile(void)
{
    static const struct {
        const char* hdr;
        size_t dn;
        int want;
        const char* why;
    } cases[] = {
        { ONE("F32", "[2,3]", "0", "24"), 24, TK_OK, "valid" },
        { ONE("F32", "[2,3]", "0", "24") "      ", 24, TK_OK, "trailing spaces" },
        { "{}", 0, TK_OK, "empty header" },
        { "{}", 4, TK_ST_E_LAYOUT, "empty header with data" },
        { "{\"__metadata__\":{}}", 0, TK_OK, "empty metadata" },
        { "{\"__metadata__\":{\"a\":\"b\"},\"__metadata__\":{}}", 0, TK_ST_E_DUPLICATE, "metadata twice" },
        { "{\"__metadata__\":{\"a\":1}}", 0, TK_ST_E_METADATA, "metadata number value" },
        { "{\"__metadata__\":{\"a\":{}}}", 0, TK_ST_E_METADATA, "metadata nested value" },
        { "{\"__metadata__\":[]}", 0, TK_ST_E_JSON, "metadata array" },
        { "{\"__metadata__\":{\"a\\u0000\":\"b\"}}", 0, TK_ST_E_METADATA, "NUL in a metadata key" },
        { ONE("F32", "[]", "0", "4"), 4, TK_OK, "rank 0 scalar" },
        { ONE("F32", "[0,5]", "0", "0"), 0, TK_OK, "empty tensor" },
        { ONE("F32", "[2,3]", "0", "24"), 23, TK_ST_E_LAYOUT, "data shorter" },
        { ONE("F32", "[2,3]", "0", "24"), 25, TK_ST_E_LAYOUT, "data longer" },
        { ONE("F32", "[2,3]", "4", "28"), 28, TK_ST_E_LAYOUT, "hole at the start" },
        { ONE("F32", "[2,3]", "0", "20"), 24, TK_ST_E_OFFSETS, "offsets do not match the shape" },
        { ONE("F32", "[2,3]", "24", "0"), 24, TK_ST_E_OFFSETS, "inverted offsets" },
        { ONE("F32", "[2,3]", "0", "24") , 24, TK_OK, "again valid" },
        { ONE("F33", "[2,3]", "0", "24"), 24, TK_ST_E_DTYPE, "unknown dtype" },
        { ONE("f32", "[2,3]", "0", "24"), 24, TK_ST_E_DTYPE, "lower case dtype" },
        { ONE("F32", "[1,1,1,1,1,1,1,1,1]", "0", "4"), 4, TK_ST_E_SHAPE, "rank 9" },
        { ONE("F32", "[1,1,1,1,1,1,1,1]", "0", "4"), 4, TK_OK, "rank 8" },
        { ONE("U8", "[4294967296,4294967296,4294967296]", "0", "0"), 0, TK_ST_E_SHAPE, "shape product overflows" },
        { ONE("F32", "[9223372036854775807,2]", "0", "0"), 0, TK_ST_E_SHAPE, "bytes of an F32 tensor overflow" },
        { ONE("U8", "[9223372036854775808]", "0", "0"), 0, TK_ST_E_JSON, "dimension above 2^63-1" },
        { ONE("F64", "[2305843009213693952]", "0", "0"), 0, TK_ST_E_SHAPE, "bytes overflow 64 bits" },
        { ONE("F32", "[-1]", "0", "0"), 0, TK_ST_E_JSON, "negative dimension" },
        { ONE("F32", "[1.0]", "0", "4"), 4, TK_ST_E_JSON, "float dimension" },
        { ONE("F32", "[1e0]", "0", "4"), 4, TK_ST_E_JSON, "exponent dimension" },
        { ONE("F32", "[01]", "0", "4"), 4, TK_ST_E_JSON, "leading zero" },
        { ONE("F32", "[\"1\"]", "0", "4"), 4, TK_ST_E_JSON, "string dimension" },
        { "{\"t\":{\"dtype\":\"F32\",\"shape\":[1]}}", 4, TK_ST_E_KEY, "missing data_offsets" },
        { "{\"t\":{\"dtype\":\"F32\",\"data_offsets\":[0,4]}}", 4, TK_ST_E_KEY, "missing shape" },
        { "{\"t\":{\"shape\":[1],\"data_offsets\":[0,4]}}", 4, TK_ST_E_KEY, "missing dtype" },
        { "{\"t\":{\"dtype\":\"F32\",\"shape\":[1],\"data_offsets\":[0,4],\"extra\":1}}", 4, TK_ST_E_KEY, "unknown key" },
        { "{\"t\":{\"dtype\":\"F32\",\"dtype\":\"F32\",\"shape\":[1],\"data_offsets\":[0,4]}}", 4, TK_ST_E_KEY, "repeated key" },
        { "{\"t\":{\"dtype\":\"F32\",\"shape\":[1],\"data_offsets\":[0,4,8]}}", 4, TK_ST_E_JSON, "three offsets" },
        { "{\"t\":{\"dtype\":\"F32\",\"shape\":[1],\"data_offsets\":[0]}}", 4, TK_ST_E_JSON, "one offset" },
        { "{\"t\":[]}", 0, TK_ST_E_JSON, "tensor is an array" },
        { "{\"t\":null}", 0, TK_ST_E_JSON, "tensor is null" },
        { "{\"a\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]},\"a\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[1,2]}}", 2, TK_ST_E_DUPLICATE, "duplicate tensor name" },
        { "{\"a\":{\"dtype\":\"U8\",\"shape\":[2],\"data_offsets\":[0,2]},\"b\":{\"dtype\":\"U8\",\"shape\":[2],\"data_offsets\":[1,3]}}", 3, TK_ST_E_LAYOUT, "overlap" },
        { "{\"a\":{\"dtype\":\"U8\",\"shape\":[2],\"data_offsets\":[0,2]},\"b\":{\"dtype\":\"U8\",\"shape\":[2],\"data_offsets\":[3,5]}}", 5, TK_ST_E_LAYOUT, "hole between tensors" },
        { "{\"b\":{\"dtype\":\"U8\",\"shape\":[2],\"data_offsets\":[2,4]},\"a\":{\"dtype\":\"U8\",\"shape\":[2],\"data_offsets\":[0,2]}}", 4, TK_OK, "listing order differs from offset order" },
        { "{\"a\":{\"dtype\":\"U8\",\"shape\":[2],\"data_offsets\":[0,2]},\"e\":{\"dtype\":\"U8\",\"shape\":[0],\"data_offsets\":[2,2]},\"e2\":{\"dtype\":\"U8\",\"shape\":[0],\"data_offsets\":[0,0]}}", 2, TK_OK, "empty tensors at both ends" },
        { "{\"a\\u0000\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}}", 1, TK_ST_E_NAME, "NUL in a name" },
        { "{\"\\ud800\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}}", 1, TK_ST_E_JSON, "lone high surrogate" },
        { "{\"\\udc00\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}}", 1, TK_ST_E_JSON, "lone low surrogate" },
        { "{\"\\ud83d\\ude00\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}}", 1, TK_OK, "surrogate pair" },
        { "{\"\\x\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}}", 1, TK_ST_E_JSON, "bad escape" },
        { "{\"a\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}} x", 1, TK_ST_E_TRAILING, "garbage after the object" },
        { "{\"a\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}}{", 1, TK_ST_E_TRAILING, "second object" },
        { "{\"a\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]},}", 1, TK_ST_E_JSON, "trailing comma" },
        { "{\"a\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}", 1, TK_ST_E_JSON, "unterminated" },
        { "{\"a\\", 0, TK_ST_E_JSON, "truncated escape" },
        { "{\"a\":\"b\"}", 0, TK_ST_E_JSON, "tensor is a string" }
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++)
        FK_CHECK(parse_rc(cases[i].hdr, cases[i].dn) == cases[i].want, "hostile case '%s': got %d (%s) want %d", cases[i].why, parse_rc(cases[i].hdr, cases[i].dn), tk_st_strerror(parse_rc(cases[i].hdr, cases[i].dn)), cases[i].want);
    {
        size_t len;
        uint8_t* b = mk(ONE("F32", "[1]", "0", "4"), 0, (const uint8_t*)"abcd", 4, &len);
        tk_st_t* st = NULL;
        uint8_t raw[40];
        FK_CHECK(tk_st_parse(b, 7, &st) == TK_ST_E_SHORT && st == NULL, "7 bytes");
        FK_CHECK(tk_st_parse(b, 0, &st) == TK_ST_E_SHORT, "0 bytes");
        FK_CHECK(tk_st_parse(NULL, 0, &st) == TK_ST_E_SHORT, "NULL, 0");
        FK_CHECK(tk_st_parse(NULL, 5, &st) == TK_EINVAL, "NULL, 5");
        FK_CHECK(tk_st_parse(b, len, NULL) == TK_EINVAL, "NULL out");
        FK_CHECK(tk_st_parse(b, len - 1, &st) == TK_ST_E_LAYOUT, "image one byte short");
        free(b);
        memset(raw, 0, sizeof raw);
        FK_CHECK(tk_st_parse(raw, 16, &st) == TK_ST_E_HEADER_SIZE, "header size 0");
        raw[0] = 100;
        FK_CHECK(tk_st_parse(raw, 16, &st) == TK_ST_E_SHORT, "header size above the file");
        {
            uint64_t v = TK_ST_MAX_HEADER;
            size_t k;
            for (k = 0; k < 8; k++)
                raw[k] = (uint8_t)(v >> (8 * k));
            FK_CHECK(tk_st_parse(raw, 40, &st) == TK_ST_E_SHORT, "header size at the cap but the file is short");
            v = (uint64_t)TK_ST_MAX_HEADER + 1;
            for (k = 0; k < 8; k++)
                raw[k] = (uint8_t)(v >> (8 * k));
            FK_CHECK(tk_st_parse(raw, 40, &st) == TK_ST_E_HEADER_SIZE, "header size above the cap");
            for (k = 0; k < 8; k++)
                raw[k] = 0xFF;
            FK_CHECK(tk_st_parse(raw, 40, &st) == TK_ST_E_HEADER_SIZE, "header size 2^64-1");
        }
        raw[0] = 2;
        memset(raw + 1, 0, 7);
        raw[8] = ' ';
        raw[9] = '{';
        FK_CHECK(tk_st_parse(raw, 10, &st) == TK_ST_E_JSON, "header must start with '{'");
        raw[0] = 3;
        raw[8] = ' ';
        raw[9] = '{';
        raw[10] = '}';
        FK_CHECK(tk_st_parse(raw, 11, &st) == TK_ST_E_JSON, "a leading space before the brace is refused");
        raw[0] = 2;
        raw[8] = '{';
        raw[9] = '}';
        FK_CHECK(tk_st_parse(raw, 10, &st) == TK_OK && tk_st_count(st) == 0, "minimal file");
        tk_st_free(st);
        tk_st_free(NULL);
    }
    {
        char* big = (char*)malloc(4200);
        if (!big)
            abort();
        size_t n = 0, len;
        uint8_t* b;
        tk_st_t* st = NULL;
        int rc;
        n = dyn_snp_adv(n, 4200, snprintf(big + n, 4200 - n, "{\""));
        memset(big + n, 'n', TK_ST_MAX_NAME);
        n += TK_ST_MAX_NAME;
        n = dyn_snp_adv(n, 4200, snprintf(big + n, 4200 - n, "\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}}"));
        b = mk(big, 0, (const uint8_t*)"x", 1, &len);
        rc = tk_st_parse(b, len, &st);
        FK_CHECK(rc == TK_OK && tk_st_find(st, big + 2, TK_ST_MAX_NAME) != NULL, "name of exactly 4096 bytes is accepted");
        tk_st_free(st);
        free(b);
        n = 0;
        n = dyn_snp_adv(n, 4200, snprintf(big + n, 4200 - n, "{\""));
        memset(big + n, 'n', TK_ST_MAX_NAME + 1);
        n += TK_ST_MAX_NAME + 1;
        n = dyn_snp_adv(n, 4200, snprintf(big + n, 4200 - n, "\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}}"));
        b = mk(big, 0, (const uint8_t*)"x", 1, &len);
        FK_CHECK(tk_st_parse(b, len, &st) == TK_ST_E_NAME, "name of 4097 bytes is refused");
        free(b);
        free(big);
    }
    {
        static const struct {
            uint8_t b[6];
            size_t n;
            const char* why;
        } names[] = {
            { { 0xC3, 0x28 }, 2, "bad continuation" }, { { 0xC0, 0x80 }, 2, "overlong 2-byte" }, { { 0xED, 0xA0, 0x80 }, 3, "encoded surrogate" }, { { 0x01 }, 1, "raw control byte" },
            { { 0xE0, 0x80, 0x80 }, 3, "overlong 3-byte" }, { { 0xF0, 0x80, 0x80, 0x80 }, 4, "overlong 4-byte" }, { { 0xF4, 0x90, 0x80, 0x80 }, 4, "above U+10FFFF" },
            { { 0xE2, 0x82 }, 2, "truncated sequence" }, { { 0x80 }, 1, "lone continuation" }, { { 0xF5, 0x80, 0x80, 0x80 }, 4, "lead byte F5" }, { { 0xC1, 0xBF }, 2, "overlong C1" }
        };
        static const uint8_t good[][4] = { { 0xC3, 0xA9 }, { 0xE2, 0x82, 0xAC }, { 0xF0, 0x9F, 0x98, 0x80 }, { 0xC2, 0x80 }, { 0xE0, 0xA0, 0x80 }, { 0xF4, 0x8F, 0xBF, 0xBF } };
        static const size_t goodn[] = { 2, 3, 4, 2, 3, 4 };
        const char* tail = "\":{\"dtype\":\"U8\",\"shape\":[1],\"data_offsets\":[0,1]}}";
        size_t k;
        for (k = 0; k < sizeof names / sizeof names[0] + sizeof good / sizeof good[0]; k++) {
            uint8_t img[160];
            tk_st_t* st = NULL;
            size_t j, hl, nn, isgood = k >= sizeof names / sizeof names[0];
            const uint8_t* nb = isgood ? good[k - sizeof names / sizeof names[0]] : names[k].b;
            nn = isgood ? goodn[k - sizeof names / sizeof names[0]] : names[k].n;
            memset(img, 0, sizeof img);
            hl = 0;
            img[8 + hl++] = '{';
            img[8 + hl++] = '"';
            memcpy(img + 8 + hl, nb, nn);
            hl += nn;
            memcpy(img + 8 + hl, tail, strlen(tail));
            hl += strlen(tail);
            for (j = 0; j < 8; j++)
                img[j] = (uint8_t)((uint64_t)hl >> (8 * j));
            FK_CHECK((tk_st_parse(img, 8 + hl + 1, &st) == TK_OK) == (isgood != 0), "raw UTF-8 name case %zu (%s)", k, isgood ? "valid" : names[k].why);
            tk_st_free(st);
        }
    }
}

static void same_as_truth(const uint8_t* img, size_t len, const stm_t* tr, const char* why)
{
    tk_st_t* st = NULL;
    int rc = tk_st_parse(img, len, &st);
    size_t i, prev_end = 0;
    FK_CHECK(rc == TK_OK, "%s: valid image refused: %s", why, tk_st_strerror(rc));
    if (rc)
        return;
    FK_CHECK(tk_st_count(st) == tr->n, "%s: count %zu want %zu", why, tk_st_count(st), tr->n);
    FK_CHECK(tk_st_meta_count(st) == (tr->nmeta ? tr->nmeta - 1 : 0), "%s: metadata count", why);
    for (i = 0; i < tk_st_count(st); i++) {
        const tk_st_tensor_t* t = tk_st_at(st, i);
        FK_CHECK(t->begin == prev_end, "%s: tensors are in offset order and tile the data", why);
        prev_end = (size_t)t->end;
    }
    FK_CHECK(prev_end == tr->data_len, "%s: tiling ends at the data length", why);
    for (i = 0; i < tr->n; i++) {
        const tk_st_tensor_t* t = tk_st_find(st, tr->t[i].name, tr->t[i].nl);
        int d;
        FK_CHECK(t != NULL, "%s: find '%s'", why, tr->t[i].name);
        if (!t)
            continue;
        FK_CHECK(!strcmp(tk_st_dtype_name(t->dtype), stm_dt[tr->t[i].dtype - 1].n), "%s: dtype name %s vs %s", why, tk_st_dtype_name(t->dtype), stm_dt[tr->t[i].dtype - 1].n);
        FK_CHECK(t->ndim == tr->t[i].ndim && t->begin == tr->t[i].b && t->end == tr->t[i].e, "%s: fields of '%s'", why, tr->t[i].name);
        for (d = 0; d < t->ndim; d++)
            FK_CHECK(t->shape[d] == tr->t[i].shape[d], "%s: shape", why);
        FK_CHECK(t->name_len == tr->t[i].nl && t->name[t->name_len] == '\0', "%s: name is NUL terminated", why);
        FK_CHECK(tk_st_data(st, t) == img + (len - (size_t)tr->data_len) + (size_t)t->begin, "%s: data pointer of '%s'", why, tr->t[i].name);
    }
    FK_CHECK(tk_st_find(st, "no such tensor", 14) == NULL, "missing names");
    tk_st_free(st);
}

static void test_generated(void)
{
    fk_rng_t r = fk_stream("generated");
    stg_rng_t g;
    unsigned long it, n = fk_iters(1500);
    g.u = fk_u;
    g.ctx = &r;
    for (it = 0; it < n; it++) {
        size_t len;
        stm_t tr, md;
        uint8_t* img = stg_build(&g, &len, &tr);
        same_as_truth(img, len, &tr, "generated");
        stm_parse(img, len, &md);
        FK_CHECK(md.ok, "the model accepts the generated image");
        md.ok ? stm_free(&md) : (void)0;
        stm_free(&tr);
        free(img);
    }
}

static void test_mutated(void)
{
    fk_rng_t r = fk_stream("mutated");
    stg_rng_t g;
    unsigned long it, n = fk_iters(6000), accepted = 0, refused = 0;
    g.u = fk_u;
    g.ctx = &r;
    for (it = 0; it < n; it++) {
        size_t len, mlen;
        stm_t tr, md;
        uint8_t* img = stg_build(&g, &len, &tr);
        tk_st_t* st = NULL;
        int rc, k, edits = 1 + (int)fk_below(&r, 4);
        mlen = len;
        for (k = 0; k < edits; k++) {
            unsigned kind = fk_below(&r, 6);
            size_t at = mlen ? fk_below(&r, (uint32_t)(mlen > 400 ? 400 : mlen)) : 0;
            if (kind == 0 && mlen)
                img[at] ^= (uint8_t)(1u << fk_below(&r, 8));
            else if (kind == 1 && mlen)
                img[at] = (uint8_t)fk_next(&r);
            else if (kind == 2 && mlen)
                mlen = at;
            else if (kind == 3 && mlen > 9)
                img[at < 8 ? 8 : at] = "{}[]\",:0123456789 \\u"[fk_below(&r, 21)];
            else if (kind == 4 && mlen > 9 && at > 8)
                memmove(img + at, img + at + 1, mlen - at - 1), mlen--;
            else if (kind == 5 && mlen)
                img[0] = (uint8_t)(img[0] + 1 - 2 * fk_below(&r, 2));
        }
        stm_parse(img, mlen, &md);
        rc = tk_st_parse(img, mlen, &st);
        FK_CHECK((rc == TK_OK) == (md.ok != 0), "mutant: parser says %d (%s), model says %d", rc, tk_st_strerror(rc), md.ok);
        if (rc == TK_OK) {
            size_t i, cur = 0;
            accepted++;
            FK_CHECK(md.ok && tk_st_count(st) == md.n, "mutant: same tensor count");
            for (i = 0; i < tk_st_count(st); i++) {
                const tk_st_tensor_t* t = tk_st_at(st, i);
                FK_CHECK(t->begin == cur && t->end >= t->begin && t->end <= mlen, "mutant: accepted file tiles the data and stays inside it");
                cur = (size_t)t->end;
                FK_CHECK(tk_st_find(st, t->name, t->name_len) != NULL, "mutant: every accepted name is findable");
            }
            tk_st_free(st);
        } else {
            refused++;
            FK_CHECK(st == NULL, "refused parse leaves out NULL");
        }
        if (md.ok)
            stm_free(&md);
        stm_free(&tr);
        free(img);
    }
    FK_CHECK(accepted > n / 50 && refused > n / 20, "the mutation mix reaches both outcomes (%lu accepted, %lu refused)", accepted, refused);
}

static int oom_count, oom_fail_at;
static void* (*saved_alloc)(size_t, size_t);
static void (*saved_free)(void*);

static void* oom_alloc(size_t a, size_t n)
{
    if (++oom_count == oom_fail_at)
        return NULL;
    return saved_alloc(a, n);
}

static void test_oom(void)
{
    fk_rng_t r = fk_stream("oom");
    stg_rng_t g;
    size_t len, total = 0, k;
    stm_t tr;
    uint8_t* img;
    tk_st_t* st = NULL;
    g.u = fk_u;
    g.ctx = &r;
    do {
        img = stg_build(&g, &len, &tr);
        if (tr.n < 3 || !tr.nmeta) {
            stm_free(&tr);
            free(img);
            img = NULL;
        }
    } while (!img);
    saved_alloc = tk_alloc_hook;
    saved_free = tk_free_hook;
    tk_alloc_hook = oom_alloc;
    oom_count = 0;
    oom_fail_at = 0;
    FK_CHECK(tk_st_parse(img, len, &st) == TK_OK, "parse without failure");
    tk_st_free(st);
    total = (size_t)oom_count;
    FK_CHECK(total >= 6, "a parse allocates at least 6 times (%zu)", total);
    for (k = 1; k <= total; k++) {
        int rc;
        oom_count = 0;
        oom_fail_at = (int)k;
        st = NULL;
        rc = tk_st_parse(img, len, &st);
        FK_CHECK(rc == TK_ENOMEM && st == NULL, "allocation %zu of %zu refused: rc %d", k, total, rc);
    }
    oom_fail_at = 0;
    tk_alloc_hook = saved_alloc;
    tk_free_hook = saved_free;
    stm_free(&tr);
    free(img);
}

static void test_files(void)
{
    const char* tmp = getenv("TMPDIR");
    char path[512], dir[512];
    FILE* f;
    uint8_t* b;
    size_t len;
    tk_st_file_t *a = NULL, *c = NULL, *z = NULL;
    int err = 0, rc, fd;
    const uint8_t* bytes;
    size_t blen, i;
    if (!tmp || !*tmp)
        tmp = "/tmp";
    snprintf(dir, sizeof dir, "%s/test_st_XXXXXX", tmp);
    if (!mkdtemp(dir)) {
        FK_CHECK(0, "mkdtemp");
        return;
    }
    snprintf(path, sizeof path, "%s/m.safetensors", dir);
    b = mk(ONE("F32", "[2]", "0", "8"), 0, (const uint8_t*)"\x00\x00\x80\x3f\x00\x00\x00\x40", 8, &len);
    f = fopen(path, "wb");
    if (!f)
        abort();
    fwrite(b, 1, len, f);
    fclose(f);
    free(b);
    rc = tk_st_file_open(path, 0, &a, &err);
    FK_CHECK(rc == TK_OK && a, "mmap open: %d", rc);
    rc = tk_st_file_open(path, 1, &c, &err);
    FK_CHECK(rc == TK_OK && c, "copy open: %d", rc);
    if (a && c) {
        const tk_st_t* sa = tk_st_file_st(a);
        const tk_st_tensor_t* t = tk_st_find(sa, "t", 1);
        float v[2];
        FK_CHECK(t != NULL && t->end - t->begin == 8, "tensor in the mapped file");
        memcpy(v, tk_st_data(sa, t), 8);
        FK_CHECK(v[0] == 1.0f && v[1] == 2.0f, "mapped data");
        memcpy(v, tk_st_data(tk_st_file_st(c), tk_st_find(tk_st_file_st(c), "t", 1)), 8);
        FK_CHECK(v[0] == 1.0f && v[1] == 2.0f, "copied data");
        FK_CHECK(((uintptr_t)tk_st_file_bytes(c, &blen) & 63u) == 0 && blen == len, "copied bytes are 64-byte aligned");
        bytes = tk_st_file_bytes(a, &blen);
        FK_CHECK(bytes && blen == len, "mapped bytes");
        z = tk_st_file_retain(a);
        tk_st_file_release(a);
        a = NULL;
        memcpy(v, tk_st_data(tk_st_file_st(z), tk_st_find(tk_st_file_st(z), "t", 1)), 8);
        FK_CHECK(v[1] == 2.0f, "mapping survives the first release while retained");
        tk_st_file_release(z);
        tk_st_file_release(c);
    }
    tk_st_file_release(NULL);
    FK_CHECK(tk_st_file_retain(NULL) == NULL, "retain NULL");
    {
        tk_st_file_t* x = NULL;
        char p2[640];
        snprintf(p2, sizeof p2, "%s/missing", dir);
        err = 0;
        FK_CHECK(tk_st_file_open(p2, 0, &x, &err) == TK_EINVAL && err == ENOENT && !x, "missing file: errno %d", err);
        err = 0;
        FK_CHECK(tk_st_file_open(dir, 0, &x, &err) == TK_EINVAL && err != 0 && !x, "a directory is refused (errno %d)", err);
        FK_CHECK(tk_st_file_open(NULL, 0, &x, &err) == TK_EINVAL && tk_st_file_open(path, 0, NULL, &err) == TK_EINVAL, "null arguments");
        {
            char fp[640];
            tk_st_file_t* fx = NULL;
            snprintf(fp, sizeof fp, "%s/fifo", dir);
            if (mkfifo(fp, 0600) == 0) {
                err = 0;
                FK_CHECK(tk_st_file_open(fp, 0, &fx, &err) == TK_EINVAL && !fx, "a FIFO is refused without blocking");
            }
        }
        snprintf(p2, sizeof p2, "%s/short", dir);
        fd = open(p2, O_WRONLY | O_CREAT, 0600);
        if (write(fd, "abc", 3) != 3)
            FK_CHECK(0, "write");
        close(fd);
        FK_CHECK(tk_st_file_open(p2, 0, &x, &err) == TK_ST_E_SHORT && !x, "3-byte file");
        snprintf(p2, sizeof p2, "%s/empty", dir);
        fd = open(p2, O_WRONLY | O_CREAT, 0600);
        close(fd);
        FK_CHECK(tk_st_file_open(p2, 0, &x, &err) == TK_ST_E_SHORT && !x, "empty file");
        snprintf(p2, sizeof p2, "%s/bad", dir);
        fd = open(p2, O_WRONLY | O_CREAT, 0600);
        for (i = 0; i < 32; i++)
            if (write(fd, "\x08\x00\x00\x00\x00\x00\x00\x00{garbage", 8) < 0)
                break;
        close(fd);
        FK_CHECK(tk_st_file_open(p2, 0, &x, &err) < 0 && !x, "bad JSON file");
        FK_CHECK(tk_st_file_open(p2, 1, &x, &err) < 0 && !x, "bad JSON file, copy mode");
        snprintf(p2, sizeof p2, "%s/ln", dir);
        if (symlink("m.safetensors", p2) == 0) {
            FK_CHECK(tk_st_file_open(p2, 0, &x, &err) == TK_OK && x, "a symlink to a regular file is followed");
            tk_st_file_release(x);
        }
    }
    {
        char cmd[640];
        snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
        if (system(cmd) != 0)
            FK_CHECK(0, "cleanup");
    }
}

static void test_count_limit(void)
{
    size_t pass, i, cap = ((size_t)TK_ST_MAX_TENSORS + 2) * 96 + 64;
    char* h = (char*)malloc(cap);
    if (!h)
        abort();
    for (pass = 0; pass < 2; pass++) {
        size_t n = (size_t)TK_ST_MAX_TENSORS + pass, len = 0, il;
        uint8_t* img;
        tk_st_t* st = NULL;
        int rc;
        h[len++] = '{';
        for (i = 0; i < n; i++)
            len = dyn_snp_adv(len, cap, snprintf(h + len, cap - len, "%s\"a%zu\":{\"dtype\":\"U8\",\"shape\":[0],\"data_offsets\":[0,0]}", i ? "," : "", i));
        h[len++] = '}';
        h[len] = 0;
        img = mk(h, 0, NULL, 0, &il);
        rc = tk_st_parse(img, il, &st);
        if (pass == 0)
            FK_CHECK(rc == TK_OK && tk_st_count(st) == TK_ST_MAX_TENSORS, "exactly %u tensors are accepted (%d)", TK_ST_MAX_TENSORS, rc);
        else
            FK_CHECK(rc == TK_ST_E_COUNT && !st, "%u tensors are refused (%d)", TK_ST_MAX_TENSORS + 1, rc);
        tk_st_free(st);
        free(img);
    }
    free(h);
}

int main(void)
{
    fk_init("test_tensork_st");
    test_hostile();
    test_generated();
    test_mutated();
    test_oom();
    test_files();
    test_count_limit();
    return fk_done("test_tensork_st");
}
