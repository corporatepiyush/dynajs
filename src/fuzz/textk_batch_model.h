#ifndef TEXTK_BATCH_MODEL_H
#define TEXTK_BATCH_MODEL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/textk/textk.h"

enum { BM_PLAIN, BM_FIXED_LEFT, BM_ROBERTA, BM_NOPOST, BM_SINGLEONLY, BM_ONLYSECOND, BM_FIXED_RIGHT, BM_KINDS };

#define BM_CLS 20u
#define BM_SEP 21u
#define BM_SPECIAL 22u

static const char* const bm_words[] = { "a", "b", "c", "d", "1", "2", "ab", "bc", "abc", "12", "bb", "<s>", "\xc3\xa9" };
#define BM_NWORDS (sizeof bm_words / sizeof *bm_words)

static dyn_tk_hf_t* bm_load(int kind)
{
    const char* pre = "{\"added_tokens\":[{\"id\":22,\"content\":\"<s>\",\"special\":true}],\"pre_tokenizer\":{\"type\":\"WhitespaceSplit\"},";
    const char* model = "\"model\":{\"type\":\"BPE\",\"vocab\":{\"a\":0,\"b\":1,\"c\":2,\"d\":3,\" \":4,\"1\":5,\"2\":6,\"ab\":8,\"bc\":9,\"abc\":10,\"12\":12,\"bb\":13},"
                        "\"merges\":[\"a b\",\"b c\",\"ab c\",\"1 2\",\"b b\"]}}";
    const char* single = "\"single\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}}]";
    const char* pair = "\"pair\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}},"
                       "{\"Sequence\":{\"id\":\"B\",\"type_id\":1}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":1}}]";
    const char* toks = "\"special_tokens\":{\"[CLS]\":{\"id\":\"[CLS]\",\"ids\":[20],\"tokens\":[\"[CLS]\"]},\"[SEP]\":{\"id\":\"[SEP]\",\"ids\":[21],\"tokens\":[\"[SEP]\"]}}";
    char post[1024], extra[320], j[2400];
    dyn_tk_hferr_t e;
    dyn_tk_hf_t* h;
    if (kind == BM_NOPOST)
        post[0] = 0;
    else if (kind == BM_ROBERTA)
        snprintf(post, sizeof post, "\"post_processor\":{\"type\":\"RobertaProcessing\",\"sep\":[\"[SEP]\",21],\"cls\":[\"[CLS]\",20]},");
    else
        snprintf(post, sizeof post, "\"post_processor\":{\"type\":\"TemplateProcessing\",%s,%s%s},", single,
            kind == BM_SINGLEONLY ? "\"pair\":[]," : pair, kind == BM_SINGLEONLY ? toks : "");
    if (kind != BM_NOPOST && kind != BM_ROBERTA && kind != BM_SINGLEONLY)
        snprintf(post, sizeof post, "\"post_processor\":{\"type\":\"TemplateProcessing\",%s,%s,%s},", single, pair, toks);
    if (kind == BM_FIXED_LEFT)
        snprintf(extra, sizeof extra, "\"padding\":{\"strategy\":{\"Fixed\":7},\"direction\":\"Left\",\"pad_id\":4,\"pad_type_id\":3,\"pad_token\":\" \"},");
    else if (kind == BM_FIXED_RIGHT)
        snprintf(extra, sizeof extra, "\"padding\":{\"strategy\":{\"Fixed\":5},\"direction\":\"Right\",\"pad_id\":6,\"pad_type_id\":1,\"pad_token\":\"2\"},"
                                      "\"truncation\":{\"max_length\":9,\"strategy\":\"LongestFirst\",\"stride\":0,\"direction\":\"Left\"},");
    else if (kind == BM_ONLYSECOND)
        snprintf(extra, sizeof extra, "\"truncation\":{\"max_length\":6,\"strategy\":\"OnlySecond\",\"stride\":0,\"direction\":\"Right\"},");
    else
        extra[0] = 0;
    snprintf(j, sizeof j, "%s%s%s%s", pre, extra, post, model);
    h = dyn_tk_hf_load((const uint8_t*)j, strlen(j), &e);
    if (!h) {
        fprintf(stderr, "textk_batch_model: kind %d: %s\n", kind, e.what);
        abort();
    }
    return h;
}

static uint32_t bm_file_pad(int kind) { return kind == BM_FIXED_LEFT ? 7u : kind == BM_FIXED_RIGHT ? 5u : 0u; }
static uint32_t bm_pad_id(int kind) { return kind == BM_FIXED_LEFT ? 4u : kind == BM_FIXED_RIGHT ? 6u : 0u; }
static uint8_t bm_pad_type(int kind) { return kind == BM_FIXED_LEFT ? 3u : kind == BM_FIXED_RIGHT ? 1u : 0u; }

static const char* bm_check(const dyn_tk_hf_t* h, int kind, const dyn_tk_hfrow_t* rows, size_t n, const dyn_tk_hfopt_t* o, size_t max_slots, const dyn_tk_hfrun_t* run)
{
    dyn_tk_hfopt_t one = *o;
    dyn_tk_hfbatch_t b;
    dyn_tk_hfout_t ref[8];
    size_t bad = 0, i, k, have = 0, longest = 0, length, want_bad = SIZE_MAX, padto;
    int rc, want_rc = 0, left;
    const char* err = NULL;
    padto = o->pad_to ? o->pad_to : (o->no_pad ? 0 : bm_file_pad(kind));
    left = (o->pad_side_set || o->pad_left) ? o->pad_left : kind == BM_FIXED_LEFT;
    one.pad_to = 0;
    one.no_pad = 1;
    one.want_masks = 1;
    one.want_types = 1;
    if (n && padto > max_slots / n)
        want_rc = DYN_TK_E_LIMIT;
    for (i = 0; !want_rc && i < n; i++) {
        one.pair = rows[i].pair;
        one.text2 = rows[i].b;
        one.n2 = rows[i].bn;
        want_rc = dyn_tk_hf_encode(h, rows[i].a, rows[i].an, &one, &ref[i]);
        if (want_rc) {
            want_bad = i;
            break;
        }
        have++;
        if (ref[i].n > longest)
            longest = ref[i].n;
        if (longest > max_slots / n)
            want_rc = DYN_TK_E_LIMIT;
    }
    rc = run ? dyn_tk_hf_encode_batch_run(h, rows, n, o, max_slots, run, &b, &bad) : dyn_tk_hf_encode_batch(h, rows, n, o, max_slots, &b, &bad);
    length = longest > padto ? longest : padto;
    if (rc != want_rc) {
        err = "return code differs from the row-by-row model";
    } else if (rc) {
        if (bad != want_bad)
            err = "bad_row differs";
        else if (b.ids || b.att || b.typ || b.lengths || b.off || b.spec || b.seq || b.rows || b.length)
            err = "a failed batch is not empty";
    } else if (b.rows != n || b.length != length) {
        err = "shape differs";
    } else if (!b.ids || !b.att || !b.typ || !b.lengths || (o->want_off ? !b.off || !b.spec || !b.seq : b.off || b.spec || b.seq)) {
        err = "arrays present do not match want_off";
    }
    for (i = 0; !err && !rc && i < n; i++) {
        size_t len = ref[i].n, lead = left ? length - len : 0;
        if (b.lengths[i] != len)
            err = "lengths differs";
        for (k = 0; !err && k < length; k++) {
            size_t at = i * length + k, r = k - lead;
            int in = k >= lead && r < len;
            if (b.ids[at] != (in ? ref[i].ids[r] : bm_pad_id(kind)))
                err = "id differs";
            else if (b.att[at] != (in ? 1 : 0))
                err = "attention mask differs";
            else if (b.typ[at] != (in ? ref[i].typ[r] : bm_pad_type(kind)))
                err = "type id differs";
            else if (o->want_off && (b.off[2 * at] != (in ? ref[i].off[2 * r] : 0) || b.off[2 * at + 1] != (in ? ref[i].off[2 * r + 1] : 0)))
                err = "offset differs";
            else if (o->want_off && b.spec[at] != (in ? ref[i].spec[r] : 1))
                err = "special mask differs";
            else if (o->want_off && b.seq[at] != (in ? ref[i].seq[r] : 2))
                err = "sequence index differs";
        }
    }
    for (i = 0; i < have; i++)
        dyn_tk_hfout_free(&ref[i]);
    dyn_tk_hfbatch_free(&b);
    return err;
}

#endif
