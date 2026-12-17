#include "../core/textk/textk.h"
#include "textk_trunc_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define TR_MAX 40u
#define TR_FIXED 7u
#define TR_FILE_MAX 11u

static const char* const tr_words[] = { "a", "b", "c", "d", "1", "2", "ab", "bc", "abc", "12", "bb" };
static const uint32_t tr_ids[] = { 0, 1, 2, 3, 5, 6, 8, 9, 10, 12, 13 };
#define TR_NWORDS (sizeof tr_words / sizeof *tr_words)

static void tr_die(const char* what)
{
    fprintf(stderr, "fuzz_textk_trunc: %s\n", what);
    abort();
}

static dyn_tk_hf_t* tr_cache[3][2][3];

static dyn_tk_hf_t* tr_handle(int strategy, int tleft, int pad)
{
    static const char* const strat[] = { "LongestFirst", "OnlyFirst", "OnlySecond" };
    char pj[200], j[2048];
    dyn_tk_hferr_t e;
    dyn_tk_hf_t* h = tr_cache[strategy][tleft][pad];
    if (h)
        return h;
    if (pad)
        snprintf(pj, sizeof pj, "{\"strategy\":{\"Fixed\":%u},\"direction\":\"%s\",\"pad_id\":4,\"pad_type_id\":0,\"pad_token\":\" \"}", TR_FIXED, pad == 2 ? "Left" : "Right");
    else
        snprintf(pj, sizeof pj, "null");
    snprintf(j, sizeof j,
        "{\"truncation\":{\"max_length\":%u,\"strategy\":\"%s\",\"stride\":0,\"direction\":\"%s\"},\"padding\":%s,\"pre_tokenizer\":{\"type\":\"WhitespaceSplit\"},"
        "\"post_processor\":{\"type\":\"TemplateProcessing\",\"single\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}}],"
        "\"pair\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"B\",\"type_id\":1}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":1}}],"
        "\"special_tokens\":{\"[CLS]\":{\"id\":\"[CLS]\",\"ids\":[20],\"tokens\":[\"[CLS]\"]},\"[SEP]\":{\"id\":\"[SEP]\",\"ids\":[21],\"tokens\":[\"[SEP]\"]}}},"
        "\"model\":{\"type\":\"BPE\",\"vocab\":{\"a\":0,\"b\":1,\"c\":2,\"d\":3,\" \":4,\"1\":5,\"2\":6,\"ab\":8,\"bc\":9,\"abc\":10,\"12\":12,\"bb\":13},\"merges\":[\"a b\",\"b c\",\"ab c\",\"1 2\",\"b b\"]}}",
        TR_FILE_MAX, strat[strategy], tleft ? "Left" : "Right", pj);
    h = dyn_tk_hf_load((const uint8_t*)j, strlen(j), &e);
    if (!h)
        tr_die(e.what);
    tr_cache[strategy][tleft][pad] = h;
    return h;
}

typedef struct {
    uint32_t id;
    uint32_t a;
    uint32_t b;
    uint8_t typ;
    uint8_t spec;
    uint8_t att;
} tr_tok_t;

static size_t tr_text(const uint8_t* d, size_t k, char* out, uint32_t* ids, uint32_t* off)
{
    size_t i, n = 0;
    for (i = 0; i < k; i++) {
        size_t w = d[i] % TR_NWORDS, l = strlen(tr_words[w]);
        if (i)
            out[n++] = ' ';
        ids[i] = tr_ids[w];
        off[2 * i] = (uint32_t)n;
        off[2 * i + 1] = (uint32_t)(n + l);
        memcpy(out + n, tr_words[w], l);
        n += l;
    }
    out[n] = 0;
    return n;
}

static void tr_push(tr_tok_t* t, size_t* n, uint32_t id, uint32_t a, uint32_t b, int typ, int spec, int att)
{
    t[*n].id = id;
    t[*n].a = a;
    t[*n].b = b;
    t[*n].typ = (uint8_t)typ;
    t[*n].spec = (uint8_t)spec;
    t[*n].att = (uint8_t)att;
    (*n)++;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    char ta[4 * TR_MAX + 1], tb[4 * TR_MAX + 1];
    uint32_t ia[TR_MAX], ib[TR_MAX], oa[2 * TR_MAX], ob[2 * TR_MAX];
    tr_tok_t want[2 * TR_MAX + 64], core[2 * TR_MAX + 8];
    size_t na, nb, la, lb, ka, kb, i, nc = 0, nw = 0, nspec, room, maxl, padto, padn = 0, from_a, from_b;
    int strategy, tleft, pad, pair, add, left, pleft, rc, mrc = 0;
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t out;
    dyn_tk_hf_t* h;
    if (size < 8)
        return 0;
    strategy = data[0] % 3;
    tleft = (data[0] >> 2) & 1;
    pair = (data[0] >> 3) & 1;
    add = (data[0] >> 4) & 1;
    pad = data[1] % 3;
    memset(&o, 0, sizeof o);
    o.add_special = add;
    o.want_off = 1;
    o.want_masks = 1;
    o.want_types = 1;
    o.max_len = (data[2] & 1) ? 1 + data[3] % 24 : 0;
    o.pad_to = (data[2] & 2) ? 1 + data[4] % 24 : 0;
    o.no_trunc = (data[2] >> 2) & 1 && !o.max_len;
    o.no_pad = (data[2] >> 3) & 1;
    o.trunc_left = (data[2] >> 4) & 1;
    o.trunc_side_set = (data[2] >> 5) & 1;
    o.pad_left = (data[2] >> 6) & 1;
    o.pad_side_set = (data[2] >> 7) & 1;
    ka = data[5] % (TR_MAX / 2 + 1);
    kb = pair ? data[6] % (TR_MAX / 2 + 1) : 0;
    if (size - 7 < ka + kb)
        return 0;
    la = tr_text(data + 7, ka, ta, ia, oa);
    lb = tr_text(data + 7 + ka, kb, tb, ib, ob);
    h = tr_handle(strategy, tleft, pad);
    if (pair) {
        o.pair = 1;
        o.text2 = (const uint8_t*)tb;
        o.n2 = lb;
    }
    nspec = add ? (pair ? 3u : 2u) : 0u;
    na = ka;
    nb = kb;
    maxl = o.no_trunc ? 0 : o.max_len ? o.max_len : TR_FILE_MAX;
    left = (o.trunc_side_set || o.trunc_left) ? o.trunc_left : tleft;
    if (maxl) {
        room = maxl > nspec ? maxl - nspec : 0;
        mrc = tm_truncate(strategy, pair, room, &na, &nb);
    }
    rc = dyn_tk_hf_encode(h, (const uint8_t*)ta, la, &o, &out);
    if (rc == DYN_TK_E_NOMEM)
        return 0;
    if (mrc) {
        if (rc != DYN_TK_E_TRUNC)
            tr_die("the model refuses this truncation, the encoder does not");
        return 0;
    }
    if (rc)
        tr_die("unexpected encode error");
    from_a = left ? ka - na : 0;
    from_b = left ? kb - nb : 0;
    if (add)
        tr_push(core, &nc, 20, 0, 0, 0, 1, 1);
    for (i = 0; i < na; i++)
        tr_push(core, &nc, ia[from_a + i], oa[2 * (from_a + i)], oa[2 * (from_a + i) + 1], 0, 0, 1);
    if (add)
        tr_push(core, &nc, 21, 0, 0, 0, 1, 1);
    if (pair) {
        for (i = 0; i < nb; i++)
            tr_push(core, &nc, ib[from_b + i], ob[2 * (from_b + i)], ob[2 * (from_b + i) + 1], 1, 0, 1);
        if (add)
            tr_push(core, &nc, 21, 0, 0, 1, 1, 1);
    }
    padto = o.pad_to ? o.pad_to : (!o.no_pad && pad ? TR_FIXED : 0);
    pleft = (o.pad_side_set || o.pad_left) ? o.pad_left : pad == 2;
    if (padto > nc)
        padn = padto - nc;
    for (i = 0; pleft && i < padn; i++)
        tr_push(want, &nw, pad ? 4 : 0, 0, 0, 0, 1, 0);
    for (i = 0; i < nc; i++)
        want[nw++] = core[i];
    for (i = 0; !pleft && i < padn; i++)
        tr_push(want, &nw, pad ? 4 : 0, 0, 0, 0, 1, 0);
    if (out.n != nw)
        tr_die("token count differs from the model");
    for (i = 0; i < nw; i++) {
        if (out.ids[i] != want[i].id)
            tr_die("id differs from the model");
        if (out.off[2 * i] != want[i].a || out.off[2 * i + 1] != want[i].b)
            tr_die("offset differs from the model");
        if (out.typ[i] != want[i].typ || out.spec[i] != want[i].spec || out.att[i] != want[i].att)
            tr_die("mask or type id differs from the model");
    }
    dyn_tk_hfout_free(&out);
    return 0;
}
