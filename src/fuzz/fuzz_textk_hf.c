#include "../cutils.h"
#include "../libunicode.h"
#include "../core/textk/textk.h"
#include "../core/textk/textk-json.h"
#include "unicode-width/unicode-width.h"
#include "textk_hf_model.h"
#include "textk_bpe_model.h"
#include "textk_pre_model.h"
#include "core/dyn-sat.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_MAXTEXT 400

static long fz_calls, fz_fail_at;

static void fz_die(const char* what)
{
    fprintf(stderr, "fuzz_textk_hf oracle: %s\n", what);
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

static void* fz_lre_realloc(void* opaque, void* p, size_t n)
{
    (void)opaque;
    if (n == 0) {
        free(p);
        return NULL;
    }
    return realloc(p, n);
}

static size_t fz_put(uint32_t c, uint8_t* o)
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

static const uint32_t FZ_POOL[] = {
    'a', 'e', 'o', 'A', 'E', ' ', '\n', 0xC0, 0xC5, 0xE9, 0x1E9B, 0x1EA0, 0x212B, 0x2126, 0x340, 0x341, 0x344, 0x387, 0x958, 0xFB1D,
    0x300, 0x301, 0x302, 0x303, 0x308, 0x30A, 0x316, 0x323, 0x327, 0x328, 0x345, 0x5B0, 0x5B4, 0x64B, 0x64C, 0x3099, 0x309A, 0x1D165, 0x1D16D, 0x1D16E,
    0xB47, 0xB3E, 0xB56, 0x9C7, 0x9BE, 0x9D7, 0xBC6, 0xBBE, 0xBD7, 0x1100, 0x1161, 0x11A8, 0x1112, 0x1175, 0x11C2, 0xAC00, 0xAC01, 0xD7A3, 0xD788,
    0x3131, 0xFF71, 0xFF9E, 0xFB01, 0x2460, 0x2122, 0x3392, 0x1D400, 0x2F800, 0xF900, 0x1F600, 0x10400, 0xFFFD, 0xA0, 0x1E0A, 0x1E0B, 0x1E0C, 0x1E69, 0x1E63,
    0x307, 0x1B05, 0x1B35, 0x1B3B, 0x1B3A, 0xF73, 0xF71, 0xF72, 0xF75, 0xF81, 0xF80,
};

static size_t fz_cps(const uint8_t* d, size_t n, uint32_t* cps, size_t cap)
{
    size_t i = 0, k = 0;
    while (i < n && k < cap) {
        uint8_t b = d[i++];
        if (b < 0x60) {
            cps[k++] = b;
        } else if (b < 0xD0 || i >= n) {
            cps[k++] = FZ_POOL[b % (sizeof FZ_POOL / sizeof FZ_POOL[0])];
        } else {
            uint32_t c = 0x300 + (((uint32_t)b << 8 | d[i++]) % 0x1F000);
            if (c >= 0xD800 && c < 0xE000)
                c = 0x41;
            cps[k++] = c;
        }
    }
    return k;
}

static void fz_normalize(const uint8_t* d, size_t n)
{
    uint32_t cps[FZ_MAXTEXT];
    uint8_t in[FZ_MAXTEXT * 4 + 8], *o = NULL, *o2 = NULL, *oa = NULL;
    uint32_t *os = NULL, *oe = NULL, *dst = NULL;
    size_t k = fz_cps(d + 1, n - 1, cps, FZ_MAXTEXT), i, bl = 0, on = 0, on2 = 0, oan = 0, rn = 0;
    int f = d[0] % 4, rc, rca;
    for (i = 0; i < k; i++)
        bl += fz_put(cps[i], in + bl);
    rc = dyn_tk_normalize(f, in, bl, &o, &on);
    if (rc < 0)
        fz_die("normalize failed");
    rca = dyn_tk_normalize_aligned(f, in, bl, &oa, &oan, &os, &oe);
    if (rca != rc || (rc == 0 && (oan != on || memcmp(o, oa, on))))
        fz_die("aligned differs from plain");
    {
        int rn_i = unicode_normalize(&dst, cps, (int)k, (UnicodeNormalizationEnum)f, NULL, fz_lre_realloc);
        uint8_t* ref = malloc(dyn_sat_mla(rn_i < 0 ? 0 : (size_t)rn_i, 4, 4));
        if (rn_i < 0 || !ref)
            fz_die("reference failed");
        for (i = 0; i < (size_t)rn_i; i++)
            rn += fz_put(dst[i], ref + rn);
        if (rc == 1 ? (rn != bl || memcmp(ref, in, bl)) : (rn != on || memcmp(ref, o, on)))
            fz_die("differs from libunicode");
        free(ref);
        free(dst);
    }
    if (rc == 0) {
        size_t j;
        for (j = 0; j < on; j++) {
            if (os[j] >= oe[j] || oe[j] > bl)
                fz_die("alignment range outside the input");
            if ((in[os[j]] & 0xC0u) == 0x80u || (oe[j] < bl && (in[oe[j]] & 0xC0u) == 0x80u))
                fz_die("alignment range is not one character");
            if (j && (os[j] < os[j - 1] || oe[j] < oe[j - 1]))
                fz_die("alignment goes backwards");
        }
        if (dyn_tk_normalize(f, o, on, &o2, &on2) != 1 || o2)
            fz_die("the output is not a fixed point");
        if (!dyn_tk_is_normalized(f, o, on))
            fz_die("is_normalized false on the output");
    }
    dyn_tk_free_buf(o);
    dyn_tk_free_buf(oa);
    dyn_tk_free_buf(os);
    dyn_tk_free_buf(oe);
}

static const char* const FZ_ALPHA[] = { "a", "b", "c", "#", "\xC3\xA9", "\xE4\xB8\xAD", "ab", "\xF0\x9F\x98\x80" };

static size_t fz_str(const uint8_t* d, size_t n, uint8_t* o, size_t cap, size_t maxc)
{
    size_t i, len = 0;
    for (i = 0; i < n && i < maxc; i++) {
        const char* s = FZ_ALPHA[d[i] & 7];
        size_t l = strlen(s);
        if (len + l > cap)
            break;
        memcpy(o + len, s, l);
        len += l;
    }
    return len;
}

static void fz_wp(const uint8_t* d, size_t n)
{
    wpm_t m;
    dyn_tk_tok_t toks[64];
    uint8_t words[64];
    size_t ntok = 1 + d[0] % 48, pos = 1, i, w;
    int rc;
    dyn_tk_wp_t* wp;
    memset(&m, 0, sizeof m);
    m.t = calloc(ntok + 2, sizeof *m.t);
    if (!m.t)
        return;
    memcpy(m.prefix, "##", 2);
    m.plen = d[1] & 1 ? 2 : 0;
    m.max_chars = 1 + (d[1] >> 1) % 12;
    pos = 2;
    for (i = 0; i < ntok && pos < n; i++) {
        size_t l = 1 + d[pos++] % 5, take = l < n - pos ? l : n - pos;
        size_t sl = fz_str(d + pos, take, m.t[m.n].text, 24, take);
        pos += take;
        if (sl == 0)
            continue;
        if ((d[pos - 1] & 0x80) && m.plen) {
            memmove(m.t[m.n].text + m.plen, m.t[m.n].text, sl);
            memcpy(m.t[m.n].text, m.prefix, m.plen);
            sl += m.plen;
        }
        m.t[m.n].n = sl;
        m.t[m.n].id = (uint32_t)(m.n * 5 + 3);
        m.n++;
    }
    memcpy(m.t[m.n].text, "[U", 2);
    m.t[m.n].n = 2;
    m.t[m.n].id = 9999;
    m.has_unk = pos < n && (d[pos] & 1);
    m.unk_id = 9999;
    m.n++;
    for (i = 0; i < m.n && i < 64; i++) {
        toks[i].p = m.t[i].text;
        toks[i].n = m.t[i].n;
        toks[i].id = m.t[i].id;
    }
    wp = dyn_tk_wp_new(toks, m.n < 64 ? m.n : 64, m.prefix, m.plen, m.max_chars, m.has_unk, m.unk_id, 1u << 20, &rc);
    if (!wp) {
        if (m.n <= 64)
            fz_die("wordpiece build failed");
        free(m.t);
        return;
    }
    if (m.n > 64)
        m.n = 64;
    for (w = 0; pos + 1 < n && w < 12; w++) {
        size_t l = 1 + d[pos++] % 10, take = l < n - pos ? l : n - pos, wl;
        uint32_t mids[40], moff[80];
        size_t mc = 0, k;
        dyn_tk_ebuf_t b1, b2;
        int mrc, r1, r2;
        wl = fz_str(d + pos, take, words, sizeof words, take);
        pos += take;
        if (wl == 0)
            continue;
        mrc = wpm_word(&m, words, wl, mids, moff, &mc);
        memset(&b1, 0, sizeof b1);
        memset(&b2, 0, sizeof b2);
        b1.want_off = b2.want_off = 1;
        r1 = dyn_tk_wp_word(wp, words, wl, 7, &b1);
        r2 = dyn_tk_wp_word_naive(wp, words, wl, 7, &b2);
        if (r1 != mrc || r2 != mrc)
            fz_die("wordpiece rc differs from the model");
        if (mrc == 0) {
            if (b1.n != mc || b2.n != mc)
                fz_die("wordpiece token count differs from the model");
            for (k = 0; k < mc; k++)
                if (b1.ids[k] != mids[k] || b2.ids[k] != mids[k] || b1.off[2 * k] != moff[2 * k] + 7 || b1.off[2 * k + 1] != moff[2 * k + 1] + 7)
                    fz_die("wordpiece token differs from the model");
        }
        dyn_tk_ebuf_free(&b1);
        dyn_tk_ebuf_free(&b2);
    }
    dyn_tk_wp_free(wp);
    free(m.t);
}

static void fz_uni(const uint8_t* d, size_t n)
{
    unm_t m;
    dyn_tk_piece_t pcs[160];
    uint8_t text[128];
    size_t np = 2 + d[0] % 40, pos = 2, i, tl;
    dyn_tk_uni_t* u;
    dyn_tk_ebuf_t b;
    uint32_t mids[400], moff[800];
    size_t mc = 0, k;
    int rc, mrc, urc;
    memset(&m, 0, sizeof m);
    m.p = calloc(np + 300, sizeof *m.p);
    if (!m.p)
        return;
    m.has_unk = d[1] & 1;
    m.bf = (d[1] >> 1) & 1;
    memcpy(m.p[0].text, "<u>", 3);
    m.p[0].n = 3;
    m.n = 1;
    for (i = 1; i < np && pos + 1 < n; i++) {
        size_t l = 1 + d[pos++] % 4, take = l < n - pos ? l : n - pos;
        size_t sl = fz_str(d + pos, take, m.p[m.n].text, 15, take);
        pos += take;
        if (sl == 0)
            continue;
        m.p[m.n].n = sl;
        m.p[m.n].score = -(double)(d[pos - 1] % 9) / ((d[pos - 1] & 0x40) ? 2 : 1);
        m.n++;
    }
    if (m.bf)
        for (i = 0; i < 8 && pos < n; i++) {
            uint8_t byte = FZ_ALPHA[d[pos++] & 7][0];
            snprintf((char*)m.p[m.n].text, sizeof m.p[m.n].text, "<0x%02X>", byte);
            m.p[m.n].n = 6;
            m.p[m.n].score = -1;
            m.n++;
        }
    m.min_score = m.p[0].score;
    for (i = 1; i < m.n; i++)
        if (m.p[i].score < m.min_score)
            m.min_score = m.p[i].score;
    if (m.n > 160)
        m.n = 160;
    for (i = 0; i < m.n; i++) {
        pcs[i].p = m.p[i].text;
        pcs[i].n = m.p[i].n;
        pcs[i].score = m.p[i].score;
    }
    u = dyn_tk_uni_new(pcs, m.n, m.has_unk, m.unk_id, m.bf, 1u << 20, &rc);
    if (!u)
        fz_die("unigram build failed");
    tl = pos < n ? fz_str(d + pos, n - pos, text, sizeof text, 24) : 0;
    mrc = unm_text(&m, text, tl, mids, moff, &mc);
    memset(&b, 0, sizeof b);
    b.want_off = 1;
    urc = dyn_tk_uni_text(u, text, tl, 5, &b);
    if (urc != mrc)
        fz_die("unigram rc differs from the model");
    if (urc == 0) {
        if (b.n != mc)
            fz_die("unigram token count differs from the model");
        for (k = 0; k < mc; k++)
            if (b.ids[k] != mids[k] || b.off[2 * k] != moff[2 * k] + 5 || b.off[2 * k + 1] != moff[2 * k + 1] + 5)
                fz_die("unigram token differs from the model");
    }
    dyn_tk_ebuf_free(&b);
    dyn_tk_uni_free(u);
    free(m.p);
}

static const char* const FZ_BERT =
    "{\"added_tokens\":[{\"id\":0,\"content\":\"[PAD]\",\"special\":true},{\"id\":1,\"content\":\"[UNK]\",\"special\":true},{\"id\":2,\"content\":\"[CLS]\",\"special\":true,\"lstrip\":true},"
    "{\"id\":3,\"content\":\"[SEP]\",\"special\":true,\"rstrip\":true},{\"id\":9,\"content\":\"ab\",\"single_word\":true}],"
    "\"normalizer\":{\"type\":\"BertNormalizer\",\"clean_text\":true,\"handle_chinese_chars\":true,\"strip_accents\":null,\"lowercase\":true},\"pre_tokenizer\":{\"type\":\"BertPreTokenizer\"},"
    "\"post_processor\":{\"type\":\"TemplateProcessing\",\"single\":[{\"SpecialToken\":{\"id\":\"[CLS]\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"[SEP]\",\"type_id\":0}}],"
    "\"pair\":[],\"special_tokens\":{\"[CLS]\":{\"id\":\"[CLS]\",\"ids\":[2],\"tokens\":[\"[CLS]\"]},\"[SEP]\":{\"id\":\"[SEP]\",\"ids\":[3],\"tokens\":[\"[SEP]\"]}}},"
    "\"decoder\":{\"type\":\"WordPiece\",\"prefix\":\"##\",\"cleanup\":true},\"truncation\":{\"max_length\":12,\"stride\":0,\"strategy\":\"LongestFirst\",\"direction\":\"Right\"},"
    "\"padding\":{\"strategy\":{\"Fixed\":8},\"direction\":\"Left\",\"pad_id\":0,\"pad_type_id\":0,\"pad_token\":\"[PAD]\"},"
    "\"model\":{\"type\":\"WordPiece\",\"unk_token\":\"[UNK]\",\"continuing_subword_prefix\":\"##\",\"max_input_chars_per_word\":10,\"vocab\":{\"[PAD]\":0,\"[UNK]\":1,\"[CLS]\":2,\"[SEP]\":3,\"a\":4,\"b\":5,\"##b\":6,\"ab\":7,\"##a\":8,\"c\":10,\"\\u00e9\":11,\",\":12}}}";

static const char* const FZ_UNI =
    "{\"added_tokens\":[{\"id\":0,\"content\":\"<s>\",\"special\":true},{\"id\":1,\"content\":\"<pad>\",\"special\":true},{\"id\":2,\"content\":\"</s>\",\"special\":true},{\"id\":3,\"content\":\"<unk>\",\"special\":true}],"
    "\"normalizer\":{\"type\":\"Sequence\",\"normalizers\":[{\"type\":\"NFKC\"},{\"type\":\"Lowercase\"}]},"
    "\"pre_tokenizer\":{\"type\":\"Sequence\",\"pretokenizers\":[{\"type\":\"WhitespaceSplit\"},{\"type\":\"Metaspace\",\"replacement\":\"\\u2581\",\"str_rep\":\"\\u2581\",\"add_prefix_space\":true}]},"
    "\"post_processor\":{\"type\":\"TemplateProcessing\",\"single\":[{\"SpecialToken\":{\"id\":\"<s>\",\"type_id\":0}},{\"Sequence\":{\"id\":\"A\",\"type_id\":0}},{\"SpecialToken\":{\"id\":\"</s>\",\"type_id\":0}}],"
    "\"pair\":[],\"special_tokens\":{\"<s>\":{\"id\":\"<s>\",\"ids\":[0],\"tokens\":[\"<s>\"]},\"</s>\":{\"id\":\"</s>\",\"ids\":[2],\"tokens\":[\"</s>\"]}}},"
    "\"decoder\":{\"type\":\"Metaspace\",\"replacement\":\"\\u2581\",\"str_rep\":\"\\u2581\",\"add_prefix_space\":true},"
    "\"model\":{\"type\":\"Unigram\",\"unk_id\":3,\"byte_fallback\":true,\"vocab\":[[\"<s>\",0.0],[\"<pad>\",0.0],[\"</s>\",0.0],[\"<unk>\",0.0],[\"\\u2581\",-2.0],[\"a\",-3.5],[\"b\",-3.25],[\"ab\",-5.0],"
    "[\"\\u2581a\",-3.0],[\"<0x41>\",-9.0],[\"<0xC3>\",-9.0],[\"<0xA9>\",-9.0],[\"fi\",-4.0]]}}";

#define FZ_BPE_VOCAB \
    "\"a\":0,\"b\":1,\"c\":2,\"d\":3,\" \":4,\"1\":5,\"2\":6,\"ab\":8,\"bc\":9,\"abc\":10,\"[UNK]\":11,\"12\":12,\"bb\":13,\"\\u0120\":15,\"\\u0120a\":16,\"\\u0120ab\":17,\"\\u0120c\":18,\"\\u2581\":19,\"\\u2581a\":20"
#define FZ_BPE_MERGES "\"\\u0120 a\",\"\\u0120a b\",\"a b\",\"b c\",\"ab c\",\"1 2\",\"b b\",\"\\u0120 c\",\"\\u2581 a\""

static const char* const FZ_PIPES[][3] = {
    { "{\"type\":\"NFKC\"}", "{\"type\":\"WhitespaceSplit\"}", NULL },
    { NULL, "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}", "{\"type\":\"ByteLevel\",\"add_prefix_space\":true,\"trim_offsets\":true,\"use_regex\":true}" },
    { "{\"type\":\"Replace\",\"pattern\":{\"Regex\":\" {2,}\"},\"content\":\" \"}", "{\"type\":\"Metaspace\",\"replacement\":\"\\u2581\",\"prepend_scheme\":\"always\",\"split\":true}", NULL },
    { "{\"type\":\"Sequence\",\"normalizers\":[{\"type\":\"Strip\",\"strip_left\":true,\"strip_right\":true},{\"type\":\"Prepend\",\"prepend\":\"\\u2581\"},{\"type\":\"Replace\",\"pattern\":{\"String\":\" \"},\"content\":\"\\u2581\"}]}", NULL, NULL },
    { NULL, "{\"type\":\"Sequence\",\"pretokenizers\":[{\"type\":\"Digits\",\"individual_digits\":false},{\"type\":\"Split\",\"pattern\":{\"String\":\" \"},\"behavior\":\"MergedWithNext\",\"invert\":false}]}", NULL },
};

static char* fz_pipe_json(size_t k, const char* extra)
{
    const char* const* p = FZ_PIPES[k % (sizeof FZ_PIPES / sizeof FZ_PIPES[0])];
    size_t cap = 1400 + (extra ? strlen(extra) : 0);
    char* j = malloc(cap);
    if (!j)
        return NULL;
    snprintf(j, cap,
        "{\"normalizer\":%s,\"pre_tokenizer\":%s,\"post_processor\":%s,\"model\":{\"type\":\"BPE\",%s\"vocab\":{" FZ_BPE_VOCAB "},\"merges\":[" FZ_BPE_MERGES "]}}", p[0] ? p[0] : "null", p[1] ? p[1] : "null",
        p[2] ? p[2] : "null", extra ? extra : "");
    return j;
}

static void fz_encode_checks(const dyn_tk_hf_t* h, const uint8_t* text, size_t tn, const uint8_t* ob)
{
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t out, out2;
    int rc, rc2, bad = 0;
    size_t i;
    memset(&o, 0, sizeof o);
    o.add_special = ob[0] & 1;
    o.want_off = ob[0] & 2;
    o.want_masks = 1;
    o.max_len = (ob[0] & 4) ? 1 + ob[1] % 20 : 0;
    o.trunc_left = ob[0] & 8;
    o.pad_to = (ob[0] & 16) ? 1 + ob[2] % 24 : 0;
    o.pad_left = ob[0] & 32;
    rc = dyn_tk_hf_encode(h, text, tn, &o, &out);
    rc2 = dyn_tk_hf_encode(h, text, tn, &o, &out2);
    if (rc != rc2)
        fz_die("encode is not deterministic");
    if (rc != 0) {
        if (rc != DYN_TK_E_UNK && rc != DYN_TK_E_NOMEM)
            fz_die("unexpected encode error");
        return;
    }
    if (out.n != out2.n || memcmp(out.ids, out2.ids, out.n * 4))
        fz_die("encode is not deterministic");
    for (i = 0; i < out.n; i++) {
        if (o.want_off && (out.off[2 * i] > out.off[2 * i + 1] || out.off[2 * i + 1] > tn))
            bad = 1;
        if (!out.att[i] && !out.spec[i])
            bad = 1;
    }
    if (bad)
        fz_die("offsets outside the text or a padding id that is not special");
    if (o.max_len && o.pad_to == 0 && !dyn_tk_hf_pad_len(h)) {
        size_t nspec = 0;
        for (i = 0; i < out.n; i++)
            nspec += out.spec[i];
        if (out.n > o.max_len + nspec)
            fz_die("truncation did not hold");
    }
    {
        uint8_t* dec = NULL;
        size_t dn = 0;
        int drc = dyn_tk_hf_decode(h, out.ids, out.n, ob[3] & 1, &dec, &dn);
        if (drc != 0 && drc != DYN_TK_E_ID && drc != DYN_TK_E_NOMEM)
            fz_die("unexpected decode error");
        if (drc == 0 && !dyn_tk_utf8_valid(dec, dn, NULL))
            fz_die("decode produced invalid UTF-8");
        dyn_tk_free_buf(dec);
    }
    dyn_tk_hfout_free(&out);
    dyn_tk_hfout_free(&out2);
}

static void fz_json_load(const uint8_t* d, size_t n)
{
    size_t jl, i;
    char* j;
    dyn_tk_hf_t* h;
    dyn_tk_hferr_t e;
    uint8_t text[200];
    size_t tl = 0, ed = 4 + (size_t)(d[1] % 12);
    const char* base = (d[0] & 1) ? FZ_UNI : FZ_BERT;
    if (d[0] & 2)
        j = fz_pipe_json(d[1], (d[0] & 4) ? "\"unk_token\":\"[UNK]\",\"byte_fallback\":true," : "");
    else {
        jl = strlen(base);
        j = malloc(jl + 1);
        if (j)
            memcpy(j, base, jl + 1);
    }
    if (!j)
        return;
    jl = strlen(j);
    for (i = 0; i < ed && 4 + 3 * i + 2 < n; i++) {
        size_t at = ((size_t)d[4 + 3 * i] << 8 | d[5 + 3 * i]) % jl;
        j[at] = (char)d[6 + 3 * i];
    }
    tl = n > 4 + 3 * ed ? n - (4 + 3 * ed) : 0;
    if (tl > sizeof text)
        tl = sizeof text;
    memcpy(text, d + n - tl, tl);
    h = dyn_tk_hf_load((const uint8_t*)j, jl, &e);
    if (h) {
        if (dyn_tk_utf8_valid(text, tl, NULL))
            fz_encode_checks(h, text, tl, d + 2);
        else {
            uint8_t sc[sizeof text * 3 + 1];
            size_t sn = dyn_tk_utf8_scrub(text, tl, sc);
            fz_encode_checks(h, sc, sn, d + 2);
        }
        dyn_tk_hf_free(h);
    } else if (e.code != DYN_TK_E_FORMAT && e.code != DYN_TK_E_UTF8 && e.code != DYN_TK_E_LIMIT && e.code != DYN_TK_E_NOMEM && e.code != DYN_TK_E_ID) {
        fz_die("unexpected load error code");
    }
    free(j);
}

static void fz_json_oom(const uint8_t* d, size_t n)
{
    const char* base = (d[0] & 1) ? FZ_UNI : FZ_BERT;
    size_t jl = strlen(base);
    dyn_tk_hf_t* h;
    dyn_tk_hferr_t e;
    uint8_t text[] = "ab, caf\xC3\xA9 [CLS] \xE4\xB8\xAD a\xCC\x81 b";
    fz_calls = 0;
    fz_fail_at = 1 + (long)(n > 1 ? d[1] : 0);
    dyn_tk_set_allocator(fz_malloc, fz_realloc, free);
    h = dyn_tk_hf_load((const uint8_t*)base, jl, &e);
    if (h) {
        dyn_tk_hfopt_t o;
        dyn_tk_hfout_t out;
        int rc;
        memset(&o, 0, sizeof o);
        o.add_special = 1;
        o.want_off = 1;
        fz_calls = 0;
        fz_fail_at = 1 + (long)(n > 2 ? d[2] % 60 : 0);
        rc = dyn_tk_hf_encode(h, text, sizeof text - 1, &o, &out);
        if (rc == 0)
            dyn_tk_hfout_free(&out);
        else if (rc != DYN_TK_E_NOMEM)
            fz_die("encode failed with something other than out of memory");
        fz_fail_at = 0;
        dyn_tk_hf_free(h);
    } else if (e.code != DYN_TK_E_NOMEM) {
        { fprintf(stderr, "code %d what %s\n", e.code, e.what); fz_die("load failed with something other than out of memory"); }
    }
    fz_fail_at = 0;
    dyn_tk_set_allocator(NULL, NULL, NULL);
}

static void fz_ser(const tkj_t* j, tkj_t* jm, uint32_t v, char** out, size_t* on, size_t* cap)
{
    const tkj_node_t* nd = &j->nodes[v];
    char tmp[64];
    size_t need;
    (void)jm;
    need = 64 + (nd->kind == TKJ_STR || nd->kind == TKJ_NUM ? (size_t)nd->b * 6 : 0);
    if (*on + need > *cap) {
        *cap = (*on + need) * 2;
        *out = realloc(*out, *cap);
        if (!*out)
            abort();
    }
    switch (nd->kind) {
    case TKJ_NULL:
        memcpy(*out + *on, "null", 4);
        *on += 4;
        break;
    case TKJ_TRUE:
        memcpy(*out + *on, "true", 4);
        *on += 4;
        break;
    case TKJ_FALSE:
        memcpy(*out + *on, "false", 5);
        *on += 5;
        break;
    case TKJ_NUM:
        memcpy(*out + *on, j->src + nd->a, nd->b);
        *on += nd->b;
        break;
    case TKJ_STR: {
        const uint8_t* p;
        size_t pn, k;
        if (tkj_str((tkj_t*)(uintptr_t)j, v, &p, &pn))
            abort();
        (*out)[(*on)++] = '"';
        for (k = 0; k < pn; k++) {
            if (p[k] < 0x20 || p[k] == '"' || p[k] == '\\') {
                snprintf(tmp, sizeof tmp, "\\u%04x", p[k]);
                memcpy(*out + *on, tmp, 6);
                *on += 6;
            } else {
                (*out)[(*on)++] = (char)p[k];
            }
        }
        (*out)[(*on)++] = '"';
        break;
    }
    default: {
        uint32_t c = nd->a, cnt = nd->b, q;
        int obj = nd->kind == TKJ_OBJ;
        (*out)[(*on)++] = obj ? '{' : '[';
        for (q = 0; q < cnt; q++) {
            if (q)
                (*out)[(*on)++] = ',';
            if (obj) {
                fz_ser(j, jm, c, out, on, cap);
                if (*on + 2 > *cap) {
                    *cap = (*on + 2) * 2;
                    *out = realloc(*out, *cap);
                    if (!*out)
                        abort();
                }
                (*out)[(*on)++] = ':';
                c = j->nodes[c].next;
            }
            fz_ser(j, jm, c, out, on, cap);
            c = j->nodes[c].next;
        }
        if (*on + 2 > *cap) {
            *cap = (*on + 2) * 2;
            *out = realloc(*out, *cap);
            if (!*out)
                abort();
        }
        (*out)[(*on)++] = obj ? '}' : ']';
        break;
    }
    }
}

static int fz_same(tkj_t* a, uint32_t x, tkj_t* b, uint32_t y)
{
    const tkj_node_t *p = &a->nodes[x], *q = &b->nodes[y];
    if (p->kind != q->kind)
        return 0;
    if (p->kind == TKJ_STR) {
        const uint8_t *s1, *s2;
        size_t n1, n2;
        if (tkj_str(a, x, &s1, &n1) || tkj_str(b, y, &s2, &n2))
            abort();
        return n1 == n2 && !memcmp(s1, s2, n1);
    }
    if (p->kind == TKJ_NUM) {
        double d1, d2;
        tkj_num(a, x, &d1);
        tkj_num(b, y, &d2);
        return d1 == d2;
    }
    if (p->kind == TKJ_ARR || p->kind == TKJ_OBJ) {
        uint32_t c1 = p->a, c2 = q->a, k;
        size_t per = p->kind == TKJ_OBJ ? 2 : 1, z;
        if (p->b != q->b)
            return 0;
        for (k = 0; k < p->b; k++)
            for (z = 0; z < per; z++) {
                if (!fz_same(a, c1, b, c2))
                    return 0;
                c1 = a->nodes[c1].next;
                c2 = b->nodes[c2].next;
            }
    }
    return 1;
}

static void fz_json_round(const uint8_t* d, size_t n)
{
    tkj_t j1, j2;
    char* out = NULL;
    size_t on = 0, cap = 0, eo = 0;
    if (!dyn_tk_utf8_valid(d, n, NULL))
        return;
    if (tkj_parse(&j1, d, n, 1u << 16, &eo) != 0)
        return;
    fz_ser(&j1, NULL, 0, &out, &on, &cap);
    if (tkj_parse(&j2, (const uint8_t*)out, on, 1u << 16, &eo) != 0)
        fz_die("the canonical form of a parsed document does not parse");
    if (j1.nn != j2.nn || !fz_same(&j1, 0, &j2, 0))
        fz_die("round trip changed the document");
    tkj_free(&j2);
    tkj_free(&j1);
    free(out);
}

static void fz_bpe_model(const uint8_t* d, size_t n)
{
    rmodel_t m;
    char js[8192], tmp[96];
    size_t i, k, jn = 0, at = 1;
    int mode = d[0] % 3;
    dyn_tk_hf_t* h;
    dyn_tk_hferr_t e;
    memset(&m, 0, sizeof m);
    m.has_unk = d[0] & 4;
    m.fuse = d[0] & 8;
    if (mode == 1)
        snprintf(m.prefix, sizeof m.prefix, "%s", "##");
    if (mode == 2)
        snprintf(m.suffix, sizeof m.suffix, "%s", "</w>");
    for (i = 0; i < 4; i++) {
        char nm[16];
        if (mode == 1) {
            snprintf(nm, sizeof nm, "##%c", 'a' + (int)i);
            snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "%s", nm);
            m.tok[m.ntok].id = (uint32_t)m.ntok;
            m.ntok++;
        }
        snprintf(nm, sizeof nm, "%c", 'a' + (int)i);
        snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "%s", nm);
        m.tok[m.ntok].id = (uint32_t)m.ntok;
        m.ntok++;
        if (mode == 2) {
            snprintf(nm, sizeof nm, "%c</w>", 'a' + (int)i);
            snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "%s", nm);
            m.tok[m.ntok].id = (uint32_t)m.ntok;
            m.ntok++;
        }
    }
    if (m.has_unk) {
        snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "%s", "[UNK]");
        m.tok[m.ntok].id = (uint32_t)m.ntok;
        m.ntok++;
    }
    m.byte_fb = d[0] & 16;
    if (m.byte_fb) {
        static const char BYTES[] = "abcde#</w>";
        for (i = 0; BYTES[i]; i++) {
            if (n > 2 && !((d[1] | (uint32_t)d[2] << 8) >> i & 1))
                continue;
            snprintf(m.tok[m.ntok].name, sizeof m.tok[m.ntok].name, "<0x%02X>", (unsigned)(uint8_t)BYTES[i]);
            m.tok[m.ntok].id = (uint32_t)m.ntok;
            m.ntok++;
        }
    }
    for (k = 0; k < 30 && at + 1 < n; k++) {
        size_t a = d[at++] % m.ntok, b = d[at++] % m.ntok, pl = strlen(m.prefix);
        char join[48];
        uint32_t ia, ib, in;
        if (m.tok[a].name[0] == '<' || m.tok[b].name[0] == '<' || !strcmp(m.tok[a].name, "[UNK]") || !strcmp(m.tok[b].name, "[UNK]") || (pl && strncmp(m.tok[b].name, m.prefix, pl) != 0) || strstr(m.tok[a].name, "</w>"))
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
    jn = dyn_snp_adv(jn, sizeof js, snprintf(js + jn, sizeof js - jn, "{\"model\":{\"type\":\"BPE\",%s\"byte_fallback\":%s,\"fuse_unk\":%s,\"continuing_subword_prefix\":%s,\"end_of_word_suffix\":%s,\"vocab\":{", m.has_unk ? "\"unk_token\":\"[UNK]\"," : "",
        m.byte_fb ? "true" : "false", m.fuse ? "true" : "false", mode == 1 ? "\"##\"" : "null", mode == 2 ? "\"</w>\"" : "null"));
    for (i = 0; i < m.ntok; i++)
        jn = dyn_snp_adv(jn, sizeof js, snprintf(js + jn, sizeof js - jn, "%s\"%s\":%u", i ? "," : "", m.tok[i].name, m.tok[i].id));
    jn = dyn_snp_adv(jn, sizeof js, snprintf(js + jn, sizeof js - jn, "},\"merges\":["));
    for (i = 0; i < m.nmg; i++) {
        const char *na = "", *nb = "";
        size_t q;
        for (q = 0; q < m.ntok; q++) {
            if (m.tok[q].id == m.mg[i].a)
                na = m.tok[q].name;
            if (m.tok[q].id == m.mg[i].b)
                nb = m.tok[q].name;
        }
        jn = dyn_snp_adv(jn, sizeof js, snprintf(js + jn, sizeof js - jn, "%s\"%s %s\"", i ? "," : "", na, nb));
    }
    snprintf(js + jn, sizeof js - jn, "]},\"pre_tokenizer\":{\"type\":\"WhitespaceSplit\"}}");
    h = dyn_tk_hf_load((const uint8_t*)js, strlen(js), &e);
    if (!h)
        fz_die("a generated BPE file does not load");
    for (k = 0; k < 6 && at < n; k++) {
        char w[24];
        size_t wl = 1 + d[at++] % 14, q;
        uint32_t rid[128];
        size_t rlen[128], rn, pos = 0;
        dyn_tk_hfopt_t o;
        dyn_tk_hfout_t out;
        for (q = 0; q < wl; q++)
            w[q] = (char)('a' + (at + q < n ? d[at + q] : 0) % 5);
        w[wl] = 0;
        rn = r_word(&m, w, rid, rlen);
        memset(&o, 0, sizeof o);
        o.want_off = 1;
        if (dyn_tk_hf_encode(h, (const uint8_t*)w, wl, &o, &out) != 0)
            fz_die("BPE encode failed");
        if (out.n != rn)
            fz_die("BPE token count differs from the model");
        for (q = 0; q < rn; q++) {
            if (out.ids[q] != rid[q] || out.off[2 * q] != (pos < wl ? pos : wl - 1) || out.off[2 * q + 1] != (pos + rlen[q] < wl ? pos + rlen[q] : wl))
                fz_die("BPE token differs from the model");
            pos += rlen[q];
        }
        dyn_tk_hfout_free(&out);
    }
    (void)tmp;
    dyn_tk_hf_free(h);
}

static void fz_chunks(const uint8_t* d, size_t n)
{
    static const char* const WORDS[] = { "ab", "abc", "bc", " ", "  ", "\n", "d", "1", "12", "\xC3\xA9", "\xE6\x97\xA5", "\xE2\x96\x81", "\xC2\xA0", "a", "b", "\xCC\x81", "\xF0\x9F\x98\x80", "\t", "\xE2\x80\x8B", "\xEF\xAC\x81" };
    char* j = fz_pipe_json(d[0], (d[1] & 1) ? "\"unk_token\":\"[UNK]\"," : "");
    dyn_tk_hf_t* h;
    dyn_tk_hferr_t e;
    uint8_t text[600];
    size_t tl = 0, i;
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t ref, got;
    static const size_t CUTS[] = { 1, 2, 5, 16, 100 };
    if (!j)
        return;
    for (i = 3; i < n && tl < 560; i++) {
        const char* w = WORDS[d[i] % (sizeof WORDS / sizeof WORDS[0])];
        size_t l = strlen(w);
        memcpy(text + tl, w, l);
        tl += l;
    }
    h = dyn_tk_hf_load((const uint8_t*)j, strlen(j), &e);
    free(j);
    if (!h)
        fz_die("a pipeline file does not load");
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    o.want_off = 1;
    o.want_masks = 1;
    o.max_len = (d[2] & 1) ? 3 + d[2] % 30 : 0;
    dyn_tk_hf_set_chunk(h, (size_t)1 << 40);
    if (dyn_tk_hf_encode(h, text, tl, &o, &ref) != 0)
        fz_die("reference encode failed");
    for (i = 0; i < sizeof CUTS / sizeof CUTS[0]; i++) {
        dyn_tk_hf_set_chunk(h, CUTS[i]);
        if (dyn_tk_hf_encode(h, text, tl, &o, &got) != 0)
            fz_die("chunked encode failed");
        if (got.n != ref.n || memcmp(got.ids, ref.ids, ref.n * 4) || memcmp(got.off, ref.off, ref.n * 8))
            fz_die("a chunked encode differs from one chunk");
        dyn_tk_hfout_free(&got);
    }
    {
        size_t q;
        for (q = 0; q < ref.n; q++)
            if (ref.off[2 * q] > ref.off[2 * q + 1] || ref.off[2 * q + 1] > tl)
                fz_die("offsets outside the text");
    }
    dyn_tk_hfout_free(&ref);
    dyn_tk_hf_free(h);
}

static const char* const FZ_PATOMS[] = { "a", "b", "c", "x", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80", "z" };

static void fz_charsmap_model(const uint8_t* d, size_t n)
{
    fzk_t keys[12];
    uint8_t norm[256], text[96], *blob;
    size_t nk = 0, nn = 0, i = 1, tl = 0, bn = 0;
    dyn_tk_pre_t* p;
    int err = 0, modified = 0;
    uint8_t mo[1024];
    uint32_t mos[1024], moe[1024];
    size_t mn, k;
    dyn_tk_nstr_t o;
    int rc;
    while (nk < 10 && i + 3 < n) {
        fzk_t key;
        size_t na = 1 + d[i++] % 2, a, dup = 0, rn = d[i++] % 4, q;
        memset(&key, 0, sizeof key);
        for (a = 0; a < na; a++) {
            const char* s = FZ_PATOMS[d[i++ % n] & 7];
            if (key.kn + strlen(s) <= sizeof key.key) {
                memcpy(key.key + key.kn, s, strlen(s));
                key.kn += strlen(s);
            }
        }
        for (q = 0; q < nk; q++)
            if (keys[q].kn == key.kn && memcmp(keys[q].key, key.key, key.kn) == 0)
                dup = 1;
        if (dup || !key.kn || nn + 64 > sizeof norm)
            continue;
        key.val = (uint32_t)nn;
        for (q = 0; q < rn; q++) {
            const char* s = FZ_PATOMS[d[i++ % n] & 7];
            memcpy(norm + nn, s, strlen(s));
            nn += strlen(s);
        }
        norm[nn++] = 0;
        keys[nk++] = key;
    }
    if (!nk)
        return;
    blob = fzp_build(keys, nk, norm, nn, &bn);
    if (!blob)
        return;
    p = dyn_tk_pre_new(blob, bn, &err);
    free(blob);
    if (!p)
        fz_die("a generated charsmap does not parse");
    for (; i < n && tl < 60; i++) {
        const char* s = FZ_PATOMS[d[i] & 7];
        memcpy(text + tl, s, strlen(s));
        tl += strlen(s);
    }
    for (k = 0; k < tl;) {
        size_t l = text[k] < 0x80u ? 1 : text[k] < 0xE0u ? 2 : text[k] < 0xF0u ? 3 : 4, which = 0, v;
        for (v = 0; v < 2; v++) {
            size_t len = v ? tl - k : l, rn;
            const uint8_t* r;
            int hit = dyn_tk_pre_transform(p, text + k, len, &r, &rn);
            int mh = fzp_shortest(keys, nk, text + k, len, &which);
            if (hit != mh)
                fz_die("charsmap transform differs from the shortest-key model");
            if (hit && (rn != strlen((const char*)norm + keys[which].val) || memcmp(r, norm + keys[which].val, rn)))
                fz_die("charsmap replacement differs from the model");
        }
        k += l;
    }
    mn = fzp_model_normalize(keys, nk, norm, text, tl, mo, mos, moe, &modified);
    rc = dyn_tk_pre_normalize(p, text, tl, 1, &o);
    if (!modified) {
        if (rc != 1)
            fz_die("charsmap normalize changed a text the model leaves alone");
    } else {
        if (rc != 0)
            fz_die("charsmap normalize did not change a text the model changes");
        if (o.n != mn || memcmp(o.p, mo, mn))
            fz_die("charsmap normalize output differs from the model");
        for (k = 0; k < mn; k++)
            if (o.ost[k] != mos[k] || o.oen[k] != moe[k])
                fz_die("charsmap normalize alignment differs from the positional model");
        dyn_tk_nstr_free(&o);
    }
    dyn_tk_pre_free(p);
}

static const uw_opts gro = { 1, 0, 0, NULL, NULL };

static void fz_charsmap(const uint8_t* d, size_t n)
{
    if (n > 3 && !(d[0] & 0x80)) {
        fz_charsmap_model(d, n);
        return;
    }
    dyn_tk_pre_t* p;
    int err = 0;
    uint8_t text[160];
    size_t tl, pos = 0, i;
    dyn_tk_nstr_t o;
    int rc;
    p = dyn_tk_pre_new(d, n > 600 ? 600 : n, &err);
    if (!p)
        return;
    tl = n > 200 ? 160 : n / 2;
    memcpy(text, d, tl);
    {
        uint8_t sc[sizeof text * 3 + 1];
        size_t sn = dyn_tk_utf8_scrub(text, tl, sc);
        const uint8_t* r;
        size_t rn;
        while (pos < sn) {
            uint32_t gw;
            size_t e = uw_next(&gro, sc, sn, pos, &gw);
            if (e <= pos || e > sn)
                fz_die("a grapheme does not advance");
            if (e < sn && (sc[e] & 0xC0u) == 0x80u)
                fz_die("a grapheme ends inside a character");
            if (dyn_tk_pre_transform(p, sc + pos, e - pos, &r, &rn) && rn > n)
                fz_die("a replacement longer than the charsmap");
            pos = e;
        }
        rc = dyn_tk_pre_normalize(p, sc, sn, 1, &o);
        if (rc == 0) {
            if (!dyn_tk_utf8_valid(o.p, o.n, NULL))
                fz_die("the charsmap output is not UTF-8");
            for (i = 0; i < o.n; i++)
                if (o.ost[i] > o.oen[i] || o.oen[i] > sn)
                    fz_die("charsmap alignment outside the input");
            dyn_tk_nstr_free(&o);
        } else if (rc != 1 && rc != DYN_TK_E_NOMEM) {
            fz_die("unexpected charsmap error");
        }
    }
    dyn_tk_pre_free(p);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size < 3)
        return 0;
    switch (data[0] % 9) {
    case 6:
        if (size > 8)
            fz_bpe_model(data + 1, size - 1);
        break;
    case 7:
        if (size > 6)
            fz_chunks(data + 1, size - 1);
        break;
    case 8:
        fz_charsmap(data + 1, size - 1);
        break;
    case 0:
        fz_normalize(data + 1, size - 1);
        break;
    case 1:
        if (size > 6)
            fz_wp(data + 1, size - 1);
        break;
    case 2:
        if (size > 6)
            fz_uni(data + 1, size - 1);
        break;
    case 3:
        if (size > 12)
            fz_json_load(data + 1, size - 1);
        break;
    case 4:
        fz_json_oom(data + 1, size - 1);
        break;
    default:
        fz_json_round(data + 1, size - 1);
        break;
    }
    return 0;
}
