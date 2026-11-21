#include "textk-hfint.h"

typedef struct {
    uint8_t* p;
    size_t n;
    size_t cap;
    int err;
} hf_ob_t;

static void hf_ob_put(hf_ob_t* o, const uint8_t* b, size_t l)
{
    if (o->err)
        return;
    if (l > DYN_TK_DECODE_MAX - o->n) {
        o->err = DYN_TK_E_LIMIT;
        return;
    }
    if (o->n + l > o->cap) {
        size_t nc = o->cap * 2 + l + 64;
        uint8_t* np;
        if (nc > DYN_TK_DECODE_MAX)
            nc = DYN_TK_DECODE_MAX;
        np = dyn_tk_realloc(o->p, nc);
        if (!np) {
            o->err = DYN_TK_E_NOMEM;
            return;
        }
        o->p = np;
        o->cap = nc;
    }
    memcpy(o->p + o->n, b, l);
    o->n += l;
}

static size_t hf_replace_all(const uint8_t* s, size_t n, const char* from, const char* to, uint8_t* out)
{
    size_t fl = strlen(from), tl = strlen(to), i = 0, o = 0;
    while (i < n) {
        if (i + fl <= n && memcmp(s + i, from, fl) == 0) {
            memcpy(out + o, to, tl);
            o += tl;
            i += fl;
        } else {
            out[o++] = s[i++];
        }
    }
    return o;
}

static uint8_t* hf_cleanup(const uint8_t* s, size_t n, size_t* on)
{
    static const char* const R[][2] = { { " .", "." }, { " ?", "?" }, { " !", "!" }, { " ,", "," }, { " ' ", "'" }, { " n't", "n't" }, { " 'm", "'m" },
        { " do not", " don't" }, { " 's", "'s" }, { " 've", "'ve" }, { " 're", "'re" } };
    uint8_t* a = dyn_tk_malloc(n * 2 + 16);
    uint8_t* b = dyn_tk_malloc(n * 2 + 16);
    size_t i, len = n;
    if (!a || !b) {
        dyn_tk_free(a);
        dyn_tk_free(b);
        return NULL;
    }
    memcpy(a, s, n);
    for (i = 0; i < sizeof R / sizeof R[0]; i++) {
        len = hf_replace_all(a, len, R[i][0], R[i][1], b);
        {
            uint8_t* t = a;
            a = b;
            b = t;
        }
    }
    dyn_tk_free(b);
    *on = len;
    return a;
}

int dyn_tk_hf_decode(const dyn_tk_hf_t* h, const uint32_t* ids, size_t n, int skip_special, uint8_t** out, size_t* outn)
{
    hf_ob_t ob;
    size_t i, first = 1;
    memset(&ob, 0, sizeof ob);
    *out = NULL;
    *outn = 0;
    for (i = 0; i < n; i++) {
        const uint8_t* p;
        size_t pn;
        int sp;
        int rc = hf_token_text(h, ids[i], &p, &pn, &sp);
        if (rc) {
            dyn_tk_free(ob.p);
            return rc;
        }
        if (sp && skip_special)
            continue;
        if (h->dec == D_WP) {
            uint8_t* tmp = NULL;
            size_t tn = pn;
            const uint8_t* tp = p;
            if (!first) {
                if (pn >= h->dplen && memcmp(p, h->dprefix, h->dplen) == 0) {
                    tp = p + h->dplen;
                    tn = pn - h->dplen;
                } else {
                    tmp = dyn_tk_malloc(pn + 1);
                    if (!tmp) {
                        dyn_tk_free(ob.p);
                        return DYN_TK_E_NOMEM;
                    }
                    tmp[0] = ' ';
                    memcpy(tmp + 1, p, pn);
                    tp = tmp;
                    tn = pn + 1;
                }
            }
            if (h->dcleanup) {
                size_t cn;
                uint8_t* cl = hf_cleanup(tp, tn, &cn);
                dyn_tk_free(tmp);
                if (!cl) {
                    dyn_tk_free(ob.p);
                    return DYN_TK_E_NOMEM;
                }
                hf_ob_put(&ob, cl, cn);
                dyn_tk_free(cl);
            } else {
                hf_ob_put(&ob, tp, tn);
                dyn_tk_free(tmp);
            }
        } else if (h->dec == D_META) {
            size_t k = 0;
            while (k < pn) {
                if (k + h->dmeta.rlen <= pn && memcmp(p + k, h->dmeta.repl, h->dmeta.rlen) == 0) {
                    if (!(first && h->dmeta.scheme != SC_NEVER))
                        hf_ob_put(&ob, (const uint8_t*)" ", 1);
                    k += h->dmeta.rlen;
                } else {
                    hf_ob_put(&ob, p + k, 1);
                    k++;
                }
            }
        } else if (h->dec == D_BL) {
            size_t k = 0, start = ob.n;
            int ok = 1;
            while (k < pn) {
                uint32_t c = dyn_tk_utf8_next(p, pn, &k);
                int b = hf_bl_byte(c);
                if (b < 0) {
                    ok = 0;
                    break;
                }
                {
                    uint8_t by = (uint8_t)b;
                    hf_ob_put(&ob, &by, 1);
                }
            }
            if (!ok) {
                ob.n = start;
                hf_ob_put(&ob, p, pn);
            }
        } else {
            if (!first)
                hf_ob_put(&ob, (const uint8_t*)" ", 1);
            hf_ob_put(&ob, p, pn);
        }
        first = 0;
    }
    if (ob.err) {
        dyn_tk_free(ob.p);
        return ob.err;
    }
    if (!ob.p) {
        ob.p = dyn_tk_malloc(1);
        if (!ob.p)
            return DYN_TK_E_NOMEM;
    }
    if (h->dec == D_BL) {
        uint8_t* sc = dyn_tk_malloc(ob.n * 3 + 1);
        if (!sc) {
            dyn_tk_free(ob.p);
            return DYN_TK_E_NOMEM;
        }
        ob.n = dyn_tk_utf8_scrub(ob.p, ob.n, sc);
        dyn_tk_free(ob.p);
        ob.p = sc;
        if (ob.n > DYN_TK_DECODE_MAX) {
            dyn_tk_free(ob.p);
            return DYN_TK_E_LIMIT;
        }
    }
    *out = ob.p;
    *outn = ob.n;
    return 0;
}

