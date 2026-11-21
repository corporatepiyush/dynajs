// covers: c:src/core/textk/textk-bpehf.c c:src/core/textk/textk-nz.c c:src/core/textk/textk-hfenc.c c:src/core/textk/textk-hfdec.c c:src/core/textk/textk-hf.c -- tokenizer.json BPE, ByteLevel, Split, Digits, Replace, Strip, Prepend,
// pair encoding with type ids and truncation strategies, chunked encode, transient memory of encode.
// Oracles: a transliteration of tokenizers 0.21 bpe/word.rs merge_all (plain-array queue instead of a heap) and of BPE::merge_word (prefix, suffix, unk, fuse_unk) on random vocabularies and
// merge lists; hand-derived vectors from the Rust sources (Split behaviors, Digits, Replace/Prepend/Strip alignments, ByteLevel prefix and trim_offsets, TemplateProcessing pair, LongestFirst);
// chunk-size differential (1 .. 4096 vs one chunk) on ids and offsets; a counting allocator bounding the per-call transient of encode at 2x the input; truncation against the literal
// transliteration of truncate_encodings (src/fuzz/textk_trunc_model.h) and the 16 vectors of tokenizers' own test truncate_encodings_longest_first.
// Mutants killed here: merge rank order, leftmost tie, stale queue entry, unk fusion, continuing prefix, end-of-word suffix, Split behaviors, Digits, Replace alignment (last match char), Prepend alignment,
// ByteLevel prefix space and trimming, pair type ids, LongestFirst tie and odd id, room 0, side and padding override flags, chunk boundary rule, chunk size (transient bound).
// Usage: test_textk_bpe (DYN_FUZZ_SEED, DYN_FUZZ_ITERS, DYN_FUZZ_ONLY); run from the repo root.
#include "dyn-textk.h"
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/textk_bpe_model.h"
#include "../../src/fuzz/textk_trunc_model.h"

static void* xm(size_t n)
{
    void* p = malloc(n);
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

typedef struct {
    char* p;
    size_t n;
    size_t cap;
} sb_t;

static void sb_put(sb_t* b, const char* s)
{
    size_t l = strlen(s);
    if (b->n + l + 1 > b->cap) {
        b->cap = (b->n + l + 1) * 2;
        b->p = xr(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, l + 1);
    b->n += l;
}

static dyn_tk_hf_t* load(const char* json, dyn_tk_hferr_t* e)
{
    return dyn_tk_hf_load((const uint8_t*)json, strlen(json), e);
}

static int run(const dyn_tk_hf_t* h, const char* text, const char* text2, dyn_tk_hfopt_t o, dyn_tk_hfout_t* out)
{
    o.want_off = 1;
    o.want_masks = 1;
    o.want_types = 1;
    if (text2) {
        o.pair = 1;
        o.text2 = (const uint8_t*)text2;
        o.n2 = strlen(text2);
    }
    return dyn_tk_hf_encode(h, (const uint8_t*)text, strlen(text), &o, out);
}

static int expect(const char* json, const char* text, const char* text2, dyn_tk_hfopt_t o, const uint32_t* ids, const uint32_t* off, const uint8_t* typ, size_t n, const char* name)
{
    dyn_tk_hferr_t e;
    dyn_tk_hf_t* h = load(json, &e);
    dyn_tk_hfout_t out;
    size_t i;
    int ok = 1, rc;
    FK_CHECK(h != NULL, "%s: load failed: %s", name, e.what);
    if (!h)
        return 0;
    rc = run(h, text, text2, o, &out);
    FK_CHECK(rc == 0, "%s: encode rc %d", name, rc);
    if (rc) {
        dyn_tk_hf_free(h);
        return 0;
    }
    if (out.n != n) {
        ok = 0;
        FK_CHECK(0, "%s: %zu tokens, want %zu", name, out.n, n);
    }
    for (i = 0; ok && i < n; i++) {
        if (out.ids[i] != ids[i] || (off && (out.off[2 * i] != off[2 * i] || out.off[2 * i + 1] != off[2 * i + 1])) || (typ && out.typ[i] != typ[i])) {
            ok = 0;
            FK_CHECK(0, "%s: token %zu is id %u [%u,%u) type %u, want id %u [%u,%u) type %u", name, i, out.ids[i], out.off[2 * i], out.off[2 * i + 1], out.typ[i], ids[i], off ? off[2 * i] : 0,
                off ? off[2 * i + 1] : 0, typ ? typ[i] : 0);
        }
    }
    dyn_tk_hfout_free(&out);
    dyn_tk_hf_free(h);
    return ok;
}

#define VOCAB1 \
    "\"a\":0,\"b\":1,\"c\":2,\"d\":3,\" \":4,\"1\":5,\"2\":6,\"\\u2581\":7,\"ab\":8,\"bc\":9,\"abc\":10,\"[UNK]\":11,\"12\":12,\"bb\":13,\"\\u2581a\":14,\"\\u0120\":15,\"\\u0120a\":16,\"\\u0120ab\":17,\"\\u0120c\":18"
#define MERGES1 "\"\\u0120 a\",\"\\u0120a b\",\"a b\",\"b c\",\"ab c\",\"1 2\",\"b b\",\"\\u2581 a\",\"\\u0120 c\""

static char* mk(const char* normalizer, const char* pre, const char* post, const char* model_extra)
{
    sb_t b = { 0, 0, 0 };
    sb_put(&b, "{\"version\":\"1.0\",");
    if (normalizer) {
        sb_put(&b, "\"normalizer\":");
        sb_put(&b, normalizer);
        sb_put(&b, ",");
    }
    if (pre) {
        sb_put(&b, "\"pre_tokenizer\":");
        sb_put(&b, pre);
        sb_put(&b, ",");
    }
    if (post) {
        sb_put(&b, "\"post_processor\":");
        sb_put(&b, post);
        sb_put(&b, ",");
    }
    sb_put(&b, "\"model\":{\"type\":\"BPE\",");
    if (model_extra) {
        sb_put(&b, model_extra);
        sb_put(&b, ",");
    }
    sb_put(&b, "\"vocab\":{" VOCAB1 "},\"merges\":[" MERGES1 "]}}");
    return b.p;
}

static void t_vectors(void)
{
    dyn_tk_hfopt_t o;
    char* j;
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    j = mk(NULL, "{\"type\":\"WhitespaceSplit\"}", NULL, NULL);
    {
        const uint32_t ids[] = { 10, 10 }, off[] = { 0, 3, 4, 7 };
        expect(j, "abc abc", NULL, o, ids, off, NULL, 2, "whitespace");
    }
    free(j);
    j = mk(NULL, "{\"type\":\"Digits\",\"individual_digits\":false}", NULL, NULL);
    {
        const uint32_t ids[] = { 8, 12, 2 }, off[] = { 0, 2, 2, 4, 4, 5 };
        expect(j, "ab12c", NULL, o, ids, off, NULL, 3, "digits contiguous");
    }
    free(j);
    j = mk(NULL, "{\"type\":\"Digits\",\"individual_digits\":true}", NULL, NULL);
    {
        const uint32_t ids[] = { 8, 5, 6, 2 }, off[] = { 0, 2, 2, 3, 3, 4, 4, 5 };
        expect(j, "ab12c", NULL, o, ids, off, NULL, 4, "digits individual");
    }
    free(j);
    {
        static const struct {
            const char* beh;
            int inv;
            const char* text;
            uint32_t ids[8];
            uint32_t off[16];
            size_t n;
        } C[] = {
            { "Removed", 0, "abcabc", { 0, 2, 0, 2 }, { 0, 1, 2, 3, 3, 4, 5, 6 }, 4 },
            { "MergedWithPrevious", 0, "abcabc", { 8, 2, 8, 2 }, { 0, 2, 2, 3, 3, 5, 5, 6 }, 4 },
            { "MergedWithNext", 0, "abcabc", { 0, 9, 0, 9 }, { 0, 1, 1, 3, 3, 4, 4, 6 }, 4 },
            { "Isolated", 0, "abcabc", { 0, 1, 2, 0, 1, 2 }, { 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6 }, 6 },
            { "Contiguous", 0, "abbc", { 0, 13, 2 }, { 0, 1, 1, 3, 3, 4 }, 3 },
            { "Removed", 1, "abcab", { 1, 1 }, { 1, 2, 4, 5 }, 2 },
        };
        size_t i;
        for (i = 0; i < sizeof C / sizeof C[0]; i++) {
            char pre[200], name[64];
            snprintf(pre, sizeof pre, "{\"type\":\"Split\",\"pattern\":{\"String\":\"b\"},\"behavior\":\"%s\",\"invert\":%s}", C[i].beh, C[i].inv ? "true" : "false");
            snprintf(name, sizeof name, "split %s invert %d", C[i].beh, C[i].inv);
            j = mk(NULL, pre, NULL, NULL);
            expect(j, C[i].text, NULL, o, C[i].ids, C[i].off, NULL, C[i].n, name);
            free(j);
        }
    }
    j = mk("{\"type\":\"Sequence\",\"normalizers\":[{\"type\":\"Prepend\",\"prepend\":\"\\u2581\"},{\"type\":\"Replace\",\"pattern\":{\"String\":\" \"},\"content\":\"\\u2581\"}]}", NULL, NULL, NULL);
    {
        const uint32_t ids[] = { 14, 7, 1 }, off[] = { 0, 1, 1, 2, 2, 3 };
        expect(j, "a b", NULL, o, ids, off, NULL, 3, "llama normalizer: prepend and replace alignments");
    }
    free(j);
    j = mk("{\"type\":\"Replace\",\"pattern\":{\"Regex\":\" {2,}\"},\"content\":\" \"}", NULL, NULL, NULL);
    {
        const uint32_t ids[] = { 0, 4, 1 }, off[] = { 0, 1, 3, 4, 4, 5 };
        expect(j, "a   b", NULL, o, ids, off, NULL, 3, "run replace aligns to the last matched character");
    }
    free(j);
    j = mk("{\"type\":\"Strip\",\"strip_left\":true,\"strip_right\":true}", NULL, NULL, NULL);
    {
        const uint32_t ids[] = { 8 }, off[] = { 2, 4 };
        expect(j, "  ab  ", NULL, o, ids, off, NULL, 1, "strip");
    }
    free(j);
    j = mk(NULL, "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}", NULL, NULL);
    {
        const uint32_t ids[] = { 17, 18 }, off[] = { 0, 2, 2, 4 };
        expect(j, "ab c", NULL, o, ids, off, NULL, 2, "bytelevel with prefix space");
    }
    free(j);
    j = mk(NULL, "{\"type\":\"ByteLevel\",\"add_prefix_space\":false,\"trim_offsets\":true,\"use_regex\":true}", NULL, NULL);
    {
        const uint32_t ids[] = { 8, 18 }, off[] = { 0, 2, 2, 4 };
        expect(j, "ab c", NULL, o, ids, off, NULL, 2, "bytelevel without prefix space");
    }
    free(j);
    j = mk(NULL, "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}", "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}", NULL);
    {
        const uint32_t ids[] = { 17, 18 }, off[] = { 0, 2, 3, 4 };
        expect(j, "ab c", NULL, o, ids, off, NULL, 2, "bytelevel post-processor trims the leading space except the added prefix");
    }
    free(j);
    j = mk(NULL, "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}", "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}", NULL);
    {
        const uint32_t ids[] = { 15 }, off[] = { 0, 0 };
        expect(j, " ", NULL, o, ids, off, NULL, 1, "bytelevel trim: a token of only a space gives an empty range (leading and trailing both count it)");
    }
    free(j);
    j = mk(NULL, "{\"type\":\"ByteLevel\",\"add_prefix_space\":false,\"trim_offsets\":true,\"use_regex\":true}", "{\"type\":\"ByteLevel\",\"add_prefix_space\":false,\"trim_offsets\":true,\"use_regex\":true}", NULL);
    {
        const uint32_t ids[] = { 8, 18 }, off[] = { 0, 2, 3, 4 };
        expect(j, "ab c", NULL, o, ids, off, NULL, 2, "bytelevel trim without prefix space");
    }
    {
        const uint32_t ids[] = { 17 }, off[] = { 1, 3 };
        expect(j, " ab", NULL, o, ids, off, NULL, 1, "bytelevel trim: a real leading space is trimmed from the first token when no prefix space was added");
    }
    free(j);
}

static const char* const PAIR_POST =
    "{\"type\":\"TemplateProcessing\",\"single\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}}],"
    "\"pair\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"B\",\"type_id\":1}},"
    "{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":1}}],\"special_tokens\":{\"[CLS]\":{\"id\":\"[CLS]\",\"ids\":[20],\"tokens\":[\"[CLS]\"]},\"[SEP]\":{\"id\":\"[SEP]\",\"ids\":[21],\"tokens\":[\"[SEP]\"]}}}";

static void t_pair(void)
{
    dyn_tk_hfopt_t o;
    char* j = mk(NULL, "{\"type\":\"WhitespaceSplit\"}", PAIR_POST, NULL);
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    {
        const uint32_t ids[] = { 20, 8, 2, 21, 1, 0, 21 }, off[] = { 0, 0, 0, 2, 3, 4, 0, 0, 0, 1, 2, 3, 0, 0 };
        const uint8_t typ[] = { 0, 0, 0, 0, 1, 1, 1 };
        expect(j, "ab c", "b a", o, ids, off, typ, 7, "pair ids, offsets and type ids");
    }
    {
        const uint32_t ids[] = { 8, 2, 1, 0 }, off[] = { 0, 2, 3, 4, 0, 1, 2, 3 };
        const uint8_t typ[] = { 0, 0, 1, 1 };
        o.add_special = 0;
        expect(j, "ab c", "b a", o, ids, off, typ, 4, "pair without specials keeps the sequence type ids");
        o.add_special = 1;
    }
    {
        const uint32_t ids[] = { 20, 21, 1, 21 }, off[] = { 0, 0, 0, 0, 0, 1, 0, 0 };
        const uint8_t typ[] = { 0, 0, 1, 1 };
        o.max_len = 4;
        expect(j, "ab", "b", o, ids, off, typ, 4, "LongestFirst: on a tie the second sequence keeps the odd id");
        o.max_len = 0;
    }
    {
        const uint32_t ids[] = { 20, 8, 21, 0, 21 }, off[] = { 0, 0, 0, 2, 0, 0, 0, 1, 0, 0 };
        const uint8_t typ[] = { 0, 0, 0, 1, 1 };
        o.max_len = 5;
        expect(j, "ab", "a b c d", o, ids, off, typ, 5, "LongestFirst: the longer second sequence is cut from the right");
        o.max_len = 0;
    }
    {
        const uint32_t ids[] = { 20, 3, 21, 1, 21 }, off[] = { 0, 0, 6, 7, 0, 0, 0, 1, 0, 0 };
        const uint8_t typ[] = { 0, 0, 0, 1, 1 };
        o.max_len = 5;
        o.trunc_left = 1;
        expect(j, "a b c d", "b", o, ids, off, typ, 5, "left truncation of the first sequence");
        o.max_len = 0;
        o.trunc_left = 0;
    }
    free(j);
    {
        dyn_tk_hferr_t e;
        dyn_tk_hf_t* h;
        dyn_tk_hfout_t out;
        j = mk(NULL, NULL, "{\"type\":\"TemplateProcessing\",\"single\":[{\"Sequence\":{\"id\":\"A\",\"type_id\":0}}],\"special_tokens\":{}}", NULL);
        h = load(j, &e);
        FK_CHECK(h != NULL, "single-only template loads");
        if (h) {
            FK_CHECK(run(h, "a", "b", o, &out) == DYN_TK_E_ARG, "a pair without a pair template is an argument error");
            dyn_tk_hf_free(h);
        }
        free(j);
        j = mk(NULL, NULL, NULL, NULL);
        h = load(j, &e);
        if (h) {
            const uint32_t ids[] = { 0, 1 }, typ[] = { 0, 1 };
            FK_CHECK(run(h, "a", "b", o, &out) == 0 && out.n == 2 && memcmp(out.ids, ids, 8) == 0 && out.typ[0] == typ[0] && out.typ[1] == typ[1], "no post-processor: A then B with type ids 0 and 1");
            dyn_tk_hfout_free(&out);
            dyn_tk_hf_free(h);
        }
        free(j);
        j = mk(NULL, NULL, "{\"type\":\"BertProcessing\",\"sep\":[\"[SEP]\",21],\"cls\":[\"[CLS]\",20]}", NULL);
        h = load(j, &e);
        if (h) {
            const uint32_t ids[] = { 20, 0, 21, 1, 21 };
            const uint8_t typ[] = { 0, 0, 0, 1, 1 };
            FK_CHECK(run(h, "a", "b", o, &out) == 0 && out.n == 5 && memcmp(out.ids, ids, 20) == 0 && memcmp(out.typ, typ, 5) == 0, "BertProcessing pair: [CLS] A [SEP] B [SEP] with types 0 0 0 1 1");
            dyn_tk_hfout_free(&out);
            dyn_tk_hf_free(h);
        }
        free(j);
        j = mk(NULL, NULL, "{\"type\":\"RobertaProcessing\",\"sep\":[\"</s>\",21],\"cls\":[\"<s>\",20],\"trim_offsets\":false,\"add_prefix_space\":false}", NULL);
        h = load(j, &e);
        if (h) {
            const uint32_t ids[] = { 20, 0, 21, 21, 1, 21 };
            const uint8_t typ[] = { 0, 0, 0, 0, 0, 0 };
            FK_CHECK(run(h, "a", "b", o, &out) == 0 && out.n == 6 && memcmp(out.ids, ids, 24) == 0 && memcmp(out.typ, typ, 6) == 0, "RobertaProcessing pair: <s> A </s></s> B </s> all type 0");
            dyn_tk_hfout_free(&out);
            dyn_tk_hf_free(h);
        }
        free(j);
    }
    {
        dyn_tk_hferr_t e;
        dyn_tk_hf_t* h;
        dyn_tk_hfout_t out;
        sb_t b = { 0, 0, 0 };
        sb_put(&b, "{\"truncation\":{\"max_length\":3,\"strategy\":\"OnlySecond\",\"stride\":0,\"direction\":\"Right\"},\"model\":{\"type\":\"BPE\",\"vocab\":{" VOCAB1 "},\"merges\":[" MERGES1 "]}}");
        h = load(b.p, &e);
        if (h) {
            dyn_tk_hfopt_t o2;
            memset(&o2, 0, sizeof o2);
            o2.add_special = 1;
            FK_CHECK(run(h, "ab", "a b c", o2, &out) == 0 && out.n == 3 && out.ids[0] == 8 && out.ids[1] == 0 && out.ids[2] == 4, "OnlySecond cuts only the second sequence");
            dyn_tk_hfout_free(&out);
            FK_CHECK(run(h, "a b c d", "a", o2, &out) == DYN_TK_E_TRUNC, "OnlySecond cannot cut enough: truncation error");
            FK_CHECK(run(h, "a b c d", NULL, o2, &out) == DYN_TK_E_TRUNC, "OnlySecond without a pair is an error");
            dyn_tk_hf_free(h);
        } else {
            FK_CHECK(0, "OnlySecond file did not load: %s", e.what);
        }
        free(b.p);
    }
}

static const char* const tw[] = { "a", "b", "c", "d", "1", "2", "ab", "bc", "abc", "12", "bb", "a" };
static const uint32_t twid[] = { 0, 1, 2, 3, 5, 6, 8, 9, 10, 12, 13, 0 };

static void words(size_t k, size_t from, char* out)
{
    size_t i, n = 0;
    for (i = 0; i < k; i++) {
        const char* w = tw[(from + i) % 12];
        size_t l = strlen(w);
        if (i)
            out[n++] = ' ';
        memcpy(out + n, w, l);
        n += l;
    }
    out[n] = 0;
}

static dyn_tk_hf_t* trunc_handle(const char* strategy, const char* direction)
{
    dyn_tk_hferr_t e;
    sb_t b = { 0, 0, 0 };
    dyn_tk_hf_t* h;
    sb_put(&b, "{\"truncation\":{\"max_length\":9999,\"stride\":0,\"strategy\":\"");
    sb_put(&b, strategy);
    sb_put(&b, "\",\"direction\":\"");
    sb_put(&b, direction);
    sb_put(&b, "\"},\"pre_tokenizer\":{\"type\":\"WhitespaceSplit\"},\"post_processor\":");
    sb_put(&b, PAIR_POST);
    sb_put(&b, ",\"model\":{\"type\":\"BPE\",\"vocab\":{" VOCAB1 "},\"merges\":[" MERGES1 "]}}");
    h = load(b.p, &e);
    FK_CHECK(h != NULL, "truncation handle: %s", e.what);
    free(b.p);
    return h;
}

static int same_seq(const dyn_tk_hfout_t* out, size_t* at, size_t from, size_t keep, size_t base)
{
    size_t i;
    for (i = 0; i < keep; i++, (*at)++)
        if (*at >= out->n || out->ids[*at] != twid[(base + from + i) % 12])
            return 0;
    return 1;
}

static void trunc_case(const dyn_tk_hf_t* h, int strategy, int left, int pair, int add, size_t la, size_t lb, size_t room)
{
    char ta[128], tb[128];
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t out;
    size_t na = la, nb = pair ? lb : 0, nspec = add ? (pair ? 3u : 2u) : 0u, at = 0;
    int rc, mrc, ok = 1;
    memset(&o, 0, sizeof o);
    o.add_special = add;
    o.max_len = (uint32_t)(room + nspec);
    if (!o.max_len)
        return;
    words(la, 0, ta);
    words(lb, 5, tb);
    mrc = tm_truncate(strategy, pair, room, &na, &nb);
    rc = run(h, ta, pair ? tb : NULL, o, &out);
    if (mrc) {
        FK_CHECK(rc == DYN_TK_E_TRUNC, "trunc strategy %d pair %d add %d len %zu/%zu room %zu: rc %d, want the truncation error", strategy, pair, add, la, lb, room, rc);
        if (!rc)
            dyn_tk_hfout_free(&out);
        return;
    }
    FK_CHECK(rc == 0, "trunc strategy %d pair %d add %d len %zu/%zu room %zu: rc %d", strategy, pair, add, la, lb, room, rc);
    if (rc)
        return;
    if (add)
        ok &= at < out.n && out.ids[at++] == 20;
    ok &= same_seq(&out, &at, left ? la - na : 0, na, 0);
    if (add)
        ok &= at < out.n && out.ids[at++] == 21;
    if (pair) {
        ok &= same_seq(&out, &at, left ? lb - nb : 0, nb, 5);
        if (add)
            ok &= at < out.n && out.ids[at++] == 21;
    }
    FK_CHECK(ok && at == out.n, "trunc strategy %d left %d pair %d add %d len %zu/%zu room %zu: got %zu ids, want keep %zu/%zu", strategy, left, pair, add, la, lb, room, out.n, na, nb);
    dyn_tk_hfout_free(&out);
}

static void t_trunc(void)
{
    static const char* const strat[] = { "LongestFirst", "OnlyFirst", "OnlySecond" };
    static const struct {
        size_t a, b, ka, kb;
    } pub[] = { { 0, 0, 0, 0 }, { 0, 2, 0, 2 }, { 0, 4, 0, 4 }, { 0, 8, 0, 7 }, { 2, 0, 2, 0 }, { 2, 2, 2, 2 }, { 2, 4, 2, 4 }, { 2, 8, 2, 5 },
        { 4, 0, 4, 0 }, { 4, 2, 4, 2 }, { 4, 4, 3, 4 }, { 4, 8, 3, 4 }, { 8, 0, 7, 0 }, { 8, 2, 5, 2 }, { 8, 4, 4, 3 }, { 8, 8, 3, 4 } };
    int s, d, pair, add;
    size_t i, la, lb, room;
    for (d = 0; d < 2; d++) {
        dyn_tk_hf_t* h = trunc_handle(strat[0], d ? "Left" : "Right");
        if (!h)
            return;
        for (i = 0; i < sizeof pub / sizeof *pub; i++) {
            char ta[128], tb[128];
            dyn_tk_hfopt_t o;
            dyn_tk_hfout_t out;
            size_t k, at = 0;
            memset(&o, 0, sizeof o);
            o.max_len = 7;
            words(pub[i].a, 0, ta);
            words(pub[i].b, 5, tb);
            if (run(h, ta, tb, o, &out) != 0) {
                FK_CHECK(0, "published vector %zu: encode failed", i);
                continue;
            }
            for (k = 0; k < out.n; k++)
                at += out.typ[k] == 0;
            FK_CHECK(at == pub[i].ka && out.n - at == pub[i].kb, "published truncate_encodings_longest_first (%zu,%zu) max 7: kept (%zu,%zu), want (%zu,%zu)", pub[i].a, pub[i].b, at, out.n - at, pub[i].ka,
                pub[i].kb);
            dyn_tk_hfout_free(&out);
        }
        dyn_tk_hf_free(h);
    }
    for (s = 0; s < 3; s++)
        for (d = 0; d < 2; d++) {
            dyn_tk_hf_t* h = trunc_handle(strat[s], d ? "Left" : "Right");
            if (!h)
                return;
            for (pair = 0; pair < 2; pair++)
                for (add = 0; add < 2; add++)
                    for (la = 0; la <= 12; la++)
                        for (lb = 0; lb <= (pair ? 12u : 0u); lb++)
                            for (room = 0; room <= 13; room++)
                                trunc_case(h, s, d, pair, add, la, lb, room);
            dyn_tk_hf_free(h);
        }
    {
        dyn_tk_hf_t* h = trunc_handle(strat[0], "Left");
        dyn_tk_hfopt_t o;
        dyn_tk_hfout_t out;
        if (!h)
            return;
        memset(&o, 0, sizeof o);
        o.max_len = 2;
        FK_CHECK(run(h, "a b c", NULL, o, &out) == 0 && out.n == 2 && out.ids[0] == 1 && out.ids[1] == 2, "maxLength alone keeps the file's left side");
        dyn_tk_hfout_free(&out);
        o.trunc_side_set = 1;
        FK_CHECK(run(h, "a b c", NULL, o, &out) == 0 && out.n == 2 && out.ids[0] == 0 && out.ids[1] == 1, "an explicit right side overrides the file");
        dyn_tk_hfout_free(&out);
        o.no_trunc = 1;
        FK_CHECK(run(h, "a b c", NULL, o, &out) == 0 && out.n == 3, "no_trunc keeps every id");
        dyn_tk_hfout_free(&out);
        dyn_tk_hf_free(h);
    }
    {
        dyn_tk_hferr_t e;
        dyn_tk_hfopt_t o;
        dyn_tk_hfout_t out;
        sb_t b = { 0, 0, 0 };
        dyn_tk_hf_t* h;
        sb_put(&b, "{\"padding\":{\"strategy\":{\"Fixed\":4},\"direction\":\"Left\",\"pad_id\":4,\"pad_type_id\":0,\"pad_token\":\" \"},\"pre_tokenizer\":{\"type\":\"WhitespaceSplit\"},\"model\":{\"type\":\"BPE\",\"vocab\":{" VOCAB1
                   "},\"merges\":[" MERGES1 "]}}");
        h = load(b.p, &e);
        FK_CHECK(h != NULL, "padding handle: %s", e.what);
        free(b.p);
        if (!h)
            return;
        memset(&o, 0, sizeof o);
        FK_CHECK(run(h, "a", NULL, o, &out) == 0 && out.n == 4 && out.ids[0] == 4 && out.ids[3] == 0 && out.att[0] == 0 && out.att[3] == 1, "the file's Fixed left padding");
        dyn_tk_hfout_free(&out);
        o.pad_to = 3;
        FK_CHECK(run(h, "a", NULL, o, &out) == 0 && out.n == 3 && out.ids[2] == 0, "padTo alone keeps the file's left side");
        dyn_tk_hfout_free(&out);
        o.pad_side_set = 1;
        FK_CHECK(run(h, "a", NULL, o, &out) == 0 && out.n == 3 && out.ids[0] == 0 && out.ids[2] == 4, "an explicit right side overrides the file");
        dyn_tk_hfout_free(&out);
        o.pad_to = 0;
        FK_CHECK(run(h, "a", NULL, o, &out) == 0 && out.n == 4 && out.ids[0] == 0 && out.ids[3] == 4, "padSide alone applies to the file's Fixed padding");
        dyn_tk_hfout_free(&out);
        o.no_pad = 1;
        FK_CHECK(run(h, "a", NULL, o, &out) == 0 && out.n == 1, "no_pad ignores the file's padding");
        dyn_tk_hfout_free(&out);
        dyn_tk_hf_free(h);
    }
}

static void t_random_model(void)
{
    fk_rng_t r = fk_stream("bpe_model");
    unsigned long it, iters = fk_iters(400);
    for (it = 0; it < iters && fk_fails < 10; it++) {
        rmodel_t m;
        sb_t js = { 0, 0, 0 };
        dyn_tk_hferr_t e;
        dyn_tk_hf_t* h;
        size_t i, k, nw;
        int mode = (int)fk_below(&r, 3);
        char tmp[256];
        memset(&m, 0, sizeof m);
        m.has_unk = fk_chance(&r, 60);
        m.fuse = fk_chance(&r, 50);
        if (mode == 1)
            snprintf(m.prefix, sizeof m.prefix, "%s", "##");
        if (mode == 2)
            snprintf(m.suffix, sizeof m.suffix, "%s", "</w>");
        for (i = 0; i < 4; i++) {
            char c = (char)('a' + i);
            size_t l = 0;
            char nm[16];
            if (mode == 1) {
                nm[l++] = '#';
                nm[l++] = '#';
                nm[l++] = c;
                nm[l] = 0;
                snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "%s", nm);
                m.tok[m.ntok++].id = (uint32_t)m.ntok;
            }
            nm[0] = c;
            nm[1] = 0;
            snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "%s", nm);
            m.tok[m.ntok++].id = (uint32_t)m.ntok;
            if (mode == 2) {
                nm[0] = c;
                snprintf(nm + 1, sizeof nm - 1, "%s", "</w>");
                snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "%s", nm);
                m.tok[m.ntok++].id = (uint32_t)m.ntok;
            }
        }
        if (m.has_unk) {
            snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "%s", "[UNK]");
            m.tok[m.ntok++].id = (uint32_t)m.ntok;
        }
        for (k = 0; k < 24; k++) {
            size_t a = fk_below(&r, (uint32_t)m.ntok), b = fk_below(&r, (uint32_t)m.ntok), pl = strlen(m.prefix);
            char join[48];
            uint32_t ia, ib, in;
            if (!strcmp(m.tok[a].name, "[UNK]") || !strcmp(m.tok[b].name, "[UNK]"))
                continue;
            if (pl && strncmp(m.tok[b].name, m.prefix, pl) != 0)
                continue;
            if (strstr(m.tok[a].name, "</w>"))
                continue;
            snprintf(join, sizeof join, "%s%s", m.tok[a].name, m.tok[b].name + pl);
            if (m.ntok >= 90 || strlen(join) > 14)
                continue;
            if (!r_find(&m, join, strlen(join), &in)) {
                snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "%s", join);
                in = m.tok[m.ntok].id = (uint32_t)m.ntok;
                m.ntok++;
            }
            r_find(&m, m.tok[a].name, strlen(m.tok[a].name), &ia);
            r_find(&m, m.tok[b].name, strlen(m.tok[b].name), &ib);
            m.mg[m.nmg].a = ia;
            m.mg[m.nmg].b = ib;
            m.mg[m.nmg].nid = in;
            m.nmg++;
        }
        sb_put(&js, "{\"model\":{\"type\":\"BPE\",");
        if (m.has_unk)
            sb_put(&js, "\"unk_token\":\"[UNK]\",");
        snprintf(tmp, sizeof tmp, "\"fuse_unk\":%s,\"continuing_subword_prefix\":%s%s%s,\"end_of_word_suffix\":%s%s%s,\"vocab\":{", m.fuse ? "true" : "false", mode == 1 ? "\"" : "", mode == 1 ? "##" : "null",
            mode == 1 ? "\"" : "", mode == 2 ? "\"" : "", mode == 2 ? "</w>" : "null", mode == 2 ? "\"" : "");
        sb_put(&js, tmp);
        for (i = 0; i < m.ntok; i++) {
            snprintf(tmp, sizeof tmp, "%s\"%s\":%u", i ? "," : "", m.tok[i].name, m.tok[i].id);
            sb_put(&js, tmp);
        }
        sb_put(&js, "},\"merges\":[");
        for (i = 0; i < m.nmg; i++) {
            const char *na = NULL, *nb = NULL;
            size_t q;
            for (q = 0; q < m.ntok; q++) {
                if (m.tok[q].id == m.mg[i].a)
                    na = m.tok[q].name;
                if (m.tok[q].id == m.mg[i].b)
                    nb = m.tok[q].name;
            }
            snprintf(tmp, sizeof tmp, "%s\"%s %s\"", i ? "," : "", na, nb);
            sb_put(&js, tmp);
        }
        sb_put(&js, "]},\"pre_tokenizer\":{\"type\":\"WhitespaceSplit\"}}");
        h = load(js.p, &e);
        FK_CHECK(h != NULL, "iter %lu mode %d: load failed (%s) for %s", it, mode, e.what, js.p);
        if (h) {
            nw = 1 + fk_below(&r, 6);
            for (k = 0; k < nw; k++) {
                char w[24];
                size_t wl = 1 + fk_below(&r, 12), q;
                uint32_t rid[64];
                size_t rlen[64], rn, pos = 0;
                dyn_tk_hfopt_t o;
                dyn_tk_hfout_t out;
                for (q = 0; q < wl; q++)
                    w[q] = fk_chance(&r, 6) ? 'z' : (char)('a' + fk_below(&r, 4));
                w[wl] = 0;
                rn = r_word(&m, w, rid, rlen);
                memset(&o, 0, sizeof o);
                o.want_off = 1;
                {
                    int rc = dyn_tk_hf_encode(h, (const uint8_t*)w, wl, &o, &out);
                    FK_CHECK(rc == 0, "iter %lu: encode rc %d", it, rc);
                    if (rc == 0) {
                        int same = out.n == rn;
                        for (q = 0; same && q < rn; q++) {
                            same = out.ids[q] == rid[q] && out.off[2 * q] == pos && out.off[2 * q + 1] == pos + rlen[q];
                            pos += rlen[q];
                        }
                        FK_CHECK(same, "iter %lu mode %d word \"%s\": %zu tokens vs model %zu; json %s", it, mode, w, out.n, rn, js.p);
                        dyn_tk_hfout_free(&out);
                    }
                }
            }
            dyn_tk_hf_free(h);
        }
        free(js.p);
    }
}

static uint8_t* mk_text(fk_rng_t* r, size_t n, size_t* out_n)
{
    static const char* const W[] = { "ab", "abc", "bc", " ", "  ", "\n", "d", "1", "12", "\xC3\xA9", "\xE6\x97\xA5", "\xE2\x96\x81", "\xC2\xA0", "a", "b", "\xCC\x81", "\xF0\x9F\x98\x80" };
    uint8_t* t = xm(n * 6 + 8);
    size_t l = 0;
    while (l < n) {
        const char* w = W[fk_below(r, sizeof W / sizeof W[0])];
        size_t k = strlen(w);
        memcpy(t + l, w, k);
        l += k;
    }
    *out_n = l;
    return t;
}

static void t_chunks(void)
{
    static const char* const NORM[] = { NULL, "{\"type\":\"NFKC\"}", "{\"type\":\"Replace\",\"pattern\":{\"Regex\":\" {2,}\"},\"content\":\" \"}",
        "{\"type\":\"Replace\",\"pattern\":{\"String\":\"a b\"},\"content\":\"c\"}" };
    static const char* const PRE[] = { "{\"type\":\"WhitespaceSplit\"}", "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}",
        "{\"type\":\"Metaspace\",\"replacement\":\"\\u2581\",\"prepend_scheme\":\"always\",\"split\":true}" };
    fk_rng_t r = fk_stream("chunks");
    unsigned long it, iters = fk_iters(96);
    for (it = 0; it < iters && fk_fails < 10; it++) {
        const char* nz = NORM[it % 4];
        const char* pre = PRE[(it / 4) % 3];
        char* j = mk(nz, pre, NULL, NULL);
        dyn_tk_hferr_t e;
        dyn_tk_hf_t* h = load(j, &e);
        size_t tn, ci;
        uint8_t* t;
        static const size_t CUTS[] = { 1, 2, 3, 7, 64, 513, 4096 };
        dyn_tk_hfopt_t o;
        dyn_tk_hfout_t ref, got;
        free(j);
        FK_CHECK(h != NULL, "load %s", e.what);
        if (!h)
            continue;
        t = mk_text(&r, 40 + fk_below(&r, 6000), &tn);
        memset(&o, 0, sizeof o);
        o.add_special = 1;
        o.want_off = 1;
        dyn_tk_hf_set_chunk(h, (size_t)1 << 40);
        FK_CHECK(dyn_tk_hf_encode(h, t, tn, &o, &ref) == 0, "reference encode");
        for (ci = 0; ci < sizeof CUTS / sizeof CUTS[0]; ci++) {
            dyn_tk_hf_set_chunk(h, CUTS[ci]);
            FK_CHECK(dyn_tk_hf_encode(h, t, tn, &o, &got) == 0, "chunked encode");
            {
                size_t q, first = (size_t)-1;
                for (q = 0; q < ref.n && q < got.n; q++)
                    if (got.ids[q] != ref.ids[q] || got.off[2 * q] != ref.off[2 * q] || got.off[2 * q + 1] != ref.off[2 * q + 1]) {
                        first = q;
                        break;
                    }
                FK_CHECK(got.n == ref.n && first == (size_t)-1, "iter %lu normalizer %d pre %d: chunk %zu differs from one chunk (%zu vs %zu tokens); first at %zu: got %u [%u,%u) ref %u [%u,%u)", it, (int)(it % 4),
                    (int)((it / 4) % 3), CUTS[ci], got.n, ref.n, first, first == (size_t)-1 ? 0 : got.ids[first], first == (size_t)-1 ? 0 : got.off[2 * first], first == (size_t)-1 ? 0 : got.off[2 * first + 1],
                    first == (size_t)-1 ? 0 : ref.ids[first], first == (size_t)-1 ? 0 : ref.off[2 * first], first == (size_t)-1 ? 0 : ref.off[2 * first + 1]);
            }
            dyn_tk_hfout_free(&got);
        }
        dyn_tk_hfout_free(&ref);
        free(t);
        dyn_tk_hf_free(h);
    }
}

static void t_split_regex(void)
{
    static const char* const GPT2 = "'s|'t|'re|'ve|'m|'ll|'d| ?\\\\p{L}+| ?\\\\p{N}+| ?[^\\\\s\\\\p{L}\\\\p{N}]+|\\\\s+(?!\\\\S)|\\\\s+";
    char pre_a[600];
    char* ja;
    char* jb;
    dyn_tk_hferr_t e;
    dyn_tk_hf_t *ha, *hb;
    fk_rng_t r = fk_stream("split_regex");
    unsigned long it;
    snprintf(pre_a, sizeof pre_a, "{\"type\":\"Sequence\",\"pretokenizers\":[{\"type\":\"Split\",\"pattern\":{\"Regex\":\"%s\"},\"behavior\":\"Isolated\",\"invert\":false},"
        "{\"type\":\"ByteLevel\",\"add_prefix_space\":false,\"trim_offsets\":false,\"use_regex\":false}]}", GPT2);
    ja = mk(NULL, pre_a, NULL, NULL);
    jb = mk(NULL, "{\"type\":\"ByteLevel\",\"add_prefix_space\":false,\"trim_offsets\":false,\"use_regex\":true}", NULL, NULL);
    ha = load(ja, &e);
    FK_CHECK(ha != NULL, "Split with the GPT-2 pattern loads: %s", e.what);
    hb = load(jb, &e);
    FK_CHECK(hb != NULL, "ByteLevel loads: %s", e.what);
    free(ja);
    free(jb);
    for (it = 0; ha && hb && it < fk_iters(80) && fk_fails < 10; it++) {
        size_t tn;
        uint8_t* t = mk_text(&r, 20 + fk_below(&r, 400), &tn);
        dyn_tk_hfopt_t o;
        dyn_tk_hfout_t a, b;
        memset(&o, 0, sizeof o);
        o.want_off = 1;
        FK_CHECK(dyn_tk_hf_encode(ha, t, tn, &o, &a) == 0 && dyn_tk_hf_encode(hb, t, tn, &o, &b) == 0, "encode");
        FK_CHECK(a.n == b.n && memcmp(a.ids, b.ids, a.n * 4) == 0 && memcmp(a.off, b.off, a.n * 8) == 0, "iter %lu: Split(GPT-2 regex) + ByteLevel(no regex) differs from ByteLevel(regex): %zu vs %zu tokens", it, a.n, b.n);
        dyn_tk_hfout_free(&a);
        dyn_tk_hfout_free(&b);
        free(t);
    }
    dyn_tk_hf_free(ha);
    dyn_tk_hf_free(hb);
}

static void t_limits(void)
{
    size_t lens[2] = { 65535, 65536 }, k;
    for (k = 0; k < 2; k++) {
        sb_t b = { 0, 0, 0 };
        char* big = xm(lens[k] + 1);
        dyn_tk_hferr_t e;
        dyn_tk_hf_t* h;
        int which;
        memset(big, 'x', lens[k]);
        big[lens[k]] = 0;
        for (which = 0; which < 3; which++) {
            b.n = 0;
            sb_put(&b, "{\"normalizer\":");
            if (which == 0) {
                sb_put(&b, "{\"type\":\"Prepend\",\"prepend\":\"");
                sb_put(&b, big);
                sb_put(&b, "\"}");
            } else if (which == 1) {
                sb_put(&b, "{\"type\":\"Replace\",\"pattern\":{\"String\":\"");
                sb_put(&b, big);
                sb_put(&b, "\"},\"content\":\"y\"}");
            } else {
                sb_put(&b, "{\"type\":\"Replace\",\"pattern\":{\"String\":\"x\"},\"content\":\"");
                sb_put(&b, big);
                sb_put(&b, "\"}");
            }
            sb_put(&b, ",\"model\":{\"type\":\"BPE\",\"vocab\":{\"x\":0},\"merges\":[]}}");
            h = load(b.p, &e);
            if (k == 0)
                FK_CHECK(h != NULL, "limit case %d at 65535 bytes loads: %s", which, e.what);
            else
                FK_CHECK(h == NULL && e.code == DYN_TK_E_LIMIT, "limit case %d at 65536 bytes is a limit error (code %d)", which, h ? 0 : e.code);
            dyn_tk_hf_free(h);
        }
        free(big);
        free(b.p);
    }
}

static size_t live, peak;

static void* c_malloc(size_t n)
{
    uint8_t* p = malloc(n + 16);
    if (!p)
        return NULL;
    memcpy(p, &n, sizeof n);
    live += n;
    if (live > peak)
        peak = live;
    return p + 16;
}

static void c_free(void* q)
{
    uint8_t* p;
    size_t n;
    if (!q)
        return;
    p = (uint8_t*)q - 16;
    memcpy(&n, p, sizeof n);
    live -= n;
    free(p);
}

static void* c_realloc(void* q, size_t n)
{
    uint8_t *p, *np;
    size_t o;
    if (!q)
        return c_malloc(n);
    p = (uint8_t*)q - 16;
    memcpy(&o, p, sizeof o);
    np = realloc(p, n + 16);
    if (!np)
        return NULL;
    memcpy(np, &n, sizeof n);
    live = live - o + n;
    if (live > peak)
        peak = live;
    return np + 16;
}

static void t_memory(void)
{
    static const char* const NORM[] = { NULL, "{\"type\":\"NFKC\"}" };
    static const char* const PRE[] = { "{\"type\":\"WhitespaceSplit\"}", "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}" };
    fk_rng_t r = fk_stream("memory");
    size_t m;
    dyn_tk_set_allocator(c_malloc, c_realloc, c_free);
    for (m = 0; m < 4; m++) {
        char* j = mk(NORM[m & 1], PRE[m >> 1], NULL, NULL);
        dyn_tk_hferr_t e;
        dyn_tk_hf_t* h = load(j, &e);
        size_t tn, base;
        uint8_t* t;
        dyn_tk_hfopt_t o;
        dyn_tk_hfout_t out;
        size_t transient;
        int want;
        free(j);
        if (!h) {
            FK_CHECK(0, "load %s", e.what);
            continue;
        }
        t = mk_text(&r, 600000, &tn);
        for (want = 0; want < 2; want++) {
            memset(&o, 0, sizeof o);
            o.add_special = 1;
            o.want_off = want;
            base = live;
            peak = live;
            FK_CHECK(dyn_tk_hf_encode(h, t, tn, &o, &out) == 0, "encode");
            transient = (peak - base) - (live - base);
            FK_CHECK(transient <= 2 * tn, "normalizer %zu pre %zu offsets %d: transient %zu bytes for %zu input bytes (limit 2x)", m & 1, m >> 1, want, transient, tn);
            dyn_tk_hfout_free(&out);
        }
        free(t);
        dyn_tk_hf_free(h);
    }
    dyn_tk_set_allocator(NULL, NULL, NULL);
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
    char* j = mk("{\"type\":\"Sequence\",\"normalizers\":[{\"type\":\"Prepend\",\"prepend\":\"\\u2581\"},{\"type\":\"Replace\",\"pattern\":{\"String\":\" \"},\"content\":\"\\u2581\"}]}",
        "{\"type\":\"Sequence\",\"pretokenizers\":[{\"type\":\"Digits\",\"individual_digits\":false},{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}]}", PAIR_POST, "\"unk_token\":\"[UNK]\"");
    long k, loads = 0, encs = 0;
    dyn_tk_hferr_t e;
    dyn_tk_set_allocator(oom_malloc, oom_realloc, free);
    for (k = 1; k < 600; k++) {
        dyn_tk_hf_t* h;
        oom_calls = 0;
        oom_at = k;
        h = load(j, &e);
        oom_at = 0;
        if (!h) {
            loads++;
            FK_CHECK(e.code == DYN_TK_E_NOMEM, "load failure %d (%s) at allocation %ld", e.code, e.what, k);
            continue;
        }
        {
            dyn_tk_hfopt_t o;
            dyn_tk_hfout_t out;
            long q;
            memset(&o, 0, sizeof o);
            o.add_special = 1;
            o.want_off = 1;
            o.want_masks = 1;
            o.want_types = 1;
            o.pair = 1;
            o.text2 = (const uint8_t*)"b 12 a";
            o.n2 = 6;
            for (q = 1; q < 60; q++) {
                int rc;
                oom_calls = 0;
                oom_at = q;
                rc = dyn_tk_hf_encode(h, (const uint8_t*)"ab 12 c  d", 10, &o, &out);
                oom_at = 0;
                FK_CHECK(rc == 0 || rc == DYN_TK_E_NOMEM, "encode rc %d", rc);
                if (rc == 0)
                    dyn_tk_hfout_free(&out);
                else
                    encs++;
            }
        }
        dyn_tk_hf_free(h);
    }
    FK_CHECK(loads > 20 && encs > 20, "the sweeps exercised %ld load and %ld encode failures", loads, encs);
    dyn_tk_set_allocator(NULL, NULL, NULL);
    free(j);
}

static void t_decode(void)
{
    char* j = mk(NULL, "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}", NULL, "\"unk_token\":null");
    dyn_tk_hferr_t e;
    sb_t b = { 0, 0, 0 };
    dyn_tk_hf_t* h;
    sb_put(&b, j);
    h = load(j, &e);
    free(j);
    free(b.p);
    if (!h) {
        FK_CHECK(0, "load %s", e.what);
        return;
    }
    FK_CHECK(0 == 0, "ok");
    dyn_tk_hf_free(h);
    {
        sb_t d = { 0, 0, 0 };
        dyn_tk_hf_t* g;
        uint8_t* out = NULL;
        size_t on = 0;
        const uint32_t ids[] = { 17, 18 };
        sb_put(&d, "{\"decoder\":{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true},\"model\":{\"type\":\"BPE\",\"vocab\":{" VOCAB1 "},\"merges\":[" MERGES1 "]}}");
        g = load(d.p, &e);
        FK_CHECK(g != NULL, "load decoder file");
        if (g) {
            FK_CHECK(dyn_tk_hf_decode(g, ids, 2, 1, &out, &on) == 0 && on == 5 && memcmp(out, " ab c", 5) == 0, "ByteLevel decode of the prefixed tokens gives \" ab c\"");
            dyn_tk_free_buf(out);
            {
                const uint32_t bad[] = { 99999 };
                FK_CHECK(dyn_tk_hf_decode(g, bad, 1, 1, &out, &on) == DYN_TK_E_ID, "an id outside the vocabulary");
            }
            dyn_tk_hf_free(g);
        }
        free(d.p);
    }
}

int main(void)
{
    fk_init("test_textk_bpe");
    if (fk_only("vectors"))
        t_vectors();
    if (fk_only("pair"))
        t_pair();
    if (fk_only("trunc"))
        t_trunc();
    if (fk_only("bpe_model"))
        t_random_model();
    if (fk_only("chunks"))
        t_chunks();
    if (fk_only("split_regex"))
        t_split_regex();
    if (fk_only("limits"))
        t_limits();
    if (fk_only("memory"))
        t_memory();
    if (fk_only("decode"))
        t_decode();
    if (fk_only("oom"))
        t_oom();
    return fk_done("test_textk_bpe");
}
