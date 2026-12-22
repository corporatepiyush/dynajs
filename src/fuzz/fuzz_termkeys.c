#include "../../tests/term/tk-model.h"

#include <sanitizer/allocator_interface.h>

#define MAXN 8192

static void die(const char* m)
{
    fprintf(stderr, "oracle: %s\n", m);
    abort();
}

static void same(const char* what, const char* a, const char* b)
{
    if (strcmp(a, b)) {
        fprintf(stderr, "oracle: %s\n  got : %.400s\n  want: %.400s\n", what, a, b);
        abort();
    }
}

static const uint32_t PASTES[] = { 0, 16, 17, 64, 300 };
static const uint32_t STRS[] = { 0, 16, 33, 200 };

static void inv(void* ud, const tk_event_t* e)
{
    int* bad = (int*)ud;
    if ((e->len && !e->data) || e->np > TK_PARAMS_MAX || e->kind < TK_KEY || e->kind > TK_OVERFLOW)
        (*bad)++;
    if (e->kind == TK_KEY && (e->mods > 0xff || e->action < TK_PRESS || e->action > TK_RELEASE || e->len > TK_TEXT_MAX || e->key >= TK_K_COUNT_END))
        (*bad)++;
    if (e->kind == TK_MOUSE && (e->a < 0 || e->b < 0 || e->button > 11))
        (*bad)++;
}

static void decode_mode(const uint8_t* s, size_t n, uint8_t sel, fk_rng_t* r)
{
    tkd_t d;
    char *a, *b, *c, *e;
    tk_t* t;
    tkb_t again;
    int bad = 0;
    size_t k;
    memset(&d, 0, sizeof d);
    d.cfg.max_paste = PASTES[sel % 5];
    d.cfg.max_str = STRS[(sel >> 3) % 4];
    d.cfg.flags = (sel >> 5) & 1 ? TK_PASTE_RAW : 0;
    d.expect = (sel >> 6) & 1 ? TK_EXPECT_CPR : 0;
    a = tk_run(s, n, &d, 0, NULL);
    k = 1 + (sel % 31);
    b = tk_run(s, n, &d, k, NULL);
    c = tk_run(s, n, &d, 0, r);
    e = tk_run(s, n, &d, 1, NULL);
    same("fixed chunks differ from one-shot", b, a);
    same("random chunks differ from one-shot", c, a);
    same("byte-wise feeding differs from one-shot", e, a);
    free(b);
    free(c);
    free(e);
    t = tkd_new(&d, NULL);
    memset(&again, 0, sizeof again);
    (void)tk_feed(t, s, n, inv, &bad);
    tk_finish(t, inv, &bad);
    if (bad)
        die("event invariant broken");
    (void)tk_feed(t, s, n, tk_collect, &again);
    tk_finish(t, tk_collect, &again);
    same("a decoder reused after finish differs from a fresh one", again.b ? again.b : "", a);
    tkb_free(&again);
    (void)tk_feed(t, s, n / 2, inv, &bad);
    tk_reset(t);
    (void)tk_feed(t, s, n, tk_collect, &again);
    tk_finish(t, tk_collect, &again);
    same("a decoder reused after reset differs from a fresh one", again.b ? again.b : "", a);
    tkb_free(&again);
    tk_free(t);
    free(a);
}

static void token_mode(const uint8_t* s, size_t n, fk_rng_t* r)
{
    uint8_t in[MAXN * 2];
    size_t used = 0, i = 0, ntok = sizeof TOKS / sizeof TOKS[0];
    tkb_t want;
    char* got;
    memset(&want, 0, sizeof want);
    while (i < n && used + 400 < sizeof in) {
        uint8_t pick = s[i++];
        if (pick % (ntok + 2) < ntok) {
            const tok_t* tk = &TOKS[pick % (ntok + 2)];
            memcpy(in + used, tk->in, tk->n);
            used += tk->n;
            if (*tk->want) {
                if (want.nev++)
                    tkb_cat(&want, "|", 1);
                tkb_cat(&want, tk->want, strlen(tk->want));
            }
        } else {
            uint8_t body[64], san[256];
            size_t bn = i < n ? s[i++] % 60 : 0, j, sn;
            for (j = 0; j < bn; j++)
                body[j] = i < n ? s[i++] : 0;
            if (has_marker(body, bn))
                continue;
            sn = ref_sanitize(body, bn, san);
            memcpy(in + used, "\x1b[200~", 6);
            memcpy(in + used + 6, body, bn);
            memcpy(in + used + 6 + bn, "\x1b[201~", 6);
            used += 12 + bn;
            if (want.nev++)
                tkb_cat(&want, "|", 1);
            tkb_cat(&want, "paste:", 6);
            tkb_esc(&want, san, sn);
        }
    }
    if (!want.b)
        tkb_cat(&want, "", 0);
    got = tk_run(in, used, NULL, 0, NULL);
    same("token stream differs from the token model", got, want.b);
    free(got);
    got = tk_run(in, used, NULL, 0, r);
    same("token stream in random chunks differs from the token model", got, want.b);
    free(got);
    tkb_free(&want);
}

static void paste_mode(const uint8_t* s, size_t n, uint8_t sel, fk_rng_t* r)
{
    uint8_t san[MAXN * 4 + 8], in[MAXN + 16];
    size_t sn, dl = 0, k, cap = PASTES[sel % 5];
    tkd_t d;
    tkb_t want;
    char* got;
    if (!cap)
        cap = TK_PASTE_DEFAULT;
    if (n > MAXN || has_marker(s, n))
        return;
    memset(&d, 0, sizeof d);
    d.cfg.max_paste = (uint32_t)cap;
    sn = ref_sanitize(s, n, san);
    for (k = 0; k < sn;) {
        size_t cl = san[k] < 0x80 ? 1 : san[k] < 0xe0 ? 2 : san[k] < 0xf0 ? 3 : 4;
        if (dl + cl > cap)
            break;
        dl += cl;
        k += cl;
    }
    memset(&want, 0, sizeof want);
    tkb_cat(&want, "paste:", 6);
    tkb_esc(&want, san, dl);
    if (dl < sn)
        tkb_f(&want, " drop=%zu trunc", sn - dl);
    memcpy(in, "\x1b[200~", 6);
    memcpy(in + 6, s, n);
    memcpy(in + 6 + n, "\x1b[201~", 6);
    got = tk_run(in, n + 12, &d, 0, NULL);
    same("paste differs from the sanitising model", got, want.b);
    free(got);
    got = tk_run(in, n + 12, &d, 0, r);
    same("paste in random chunks differs from the model", got, want.b);
    free(got);
    tkb_free(&want);
}

static void round_mode(const uint8_t* s, size_t n, fk_rng_t* r)
{
    int it;
    (void)s;
    (void)n;
    for (it = 0; it < 8; it++) {
        tk_event_t e;
        uint8_t tb[16], b[256];
        tk_enc_t enc;
        ptrdiff_t k;
        re_t re;
        tk_t* t;
        gen_event(r, &e, tb);
        memset(&enc, 0, sizeof enc);
        enc.kitty = fk_chance(r, 50) ? fk_below(r, 32) : 0;
        enc.mok = fk_below(r, 3);
        enc.app_cursor = (int)fk_below(r, 2);
        enc.app_keypad = (int)fk_below(r, 2);
        k = tk_encode_key(b, sizeof b, &e, &enc);
        if (k <= 0)
            continue;
        if (tk_encode_key(NULL, 0, &e, &enc) != k || tk_encode_key(b, (size_t)k - 1, &e, &enc) != k)
            die("size query differs");
        memset(&re, 0, sizeof re);
        re.enc = enc;
        re.ok = 1;
        t = tk_new(NULL);
        (void)tk_feed(t, b, (size_t)k, on_re, &re);
        tk_finish(t, on_re, &re);
        tk_free(t);
        if (!re.ok || re.n != (size_t)k || memcmp(re.buf, b, re.n))
            die("encode(decode(encode(e))) differs from encode(e)");
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    size_t before;
    fk_rng_t r;
    const uint8_t* s;
    size_t n;
    if (size < 4)
        return 0;
    before = __sanitizer_get_current_allocated_bytes();
    r.s = ((uint64_t)data[1] << 8 | data[2]) * 0x9e3779b97f4a7c15ull + 1;
    s = data + 4;
    n = size - 4 > MAXN ? MAXN : size - 4;
    switch (data[0] & 3) {
    case 0:
        decode_mode(s, n, data[3], &r);
        break;
    case 1:
        token_mode(s, n, &r);
        break;
    case 2:
        paste_mode(s, n, data[3], &r);
        break;
    default:
        round_mode(s, n, &r);
        break;
    }
    if (__sanitizer_get_current_allocated_bytes() != before)
        die("decoder leaked");
    return 0;
}
