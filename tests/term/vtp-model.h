/*
 * vtp-model.h -- test helper shared by test_vtpk_core.c and src/fuzz/fuzz_vtparse.c: an independent byte-at-a-time model of the
 * vtparse contract (if-ladders on byte ranges, a WHATWG UTF-8 decoder that re-encodes code points), and the harness that runs
 * the real parser into the same canonical text (vtp-fmt.h) in one shot, in fixed chunks or at random split points.
 */
#ifndef VTP_MODEL_H
#define VTP_MODEL_H

#include "dyn-vtparse.h"

#include "../lib/dyn-fuzzkit.h"
#include "vtp-fmt.h"

typedef struct {
    int st;
    int c1;
    uint32_t mo, ma, md;
    int un, useen;
    uint32_t ucp;
    uint8_t ulo, uhi;
    int bad, any, np, ni, ast, skind;
    int32_t cur, par[64];
    uint32_t colon;
    uint8_t inter[16], priv;
    uint8_t* sb;
    size_t sn, scap, dn;
} model_t;

enum { G, E, EI, CE, CP, CI, CX, DE, DP, DI, DT, DX, OS, SS };

static void mclear(model_t* m)
{
    m->np = m->ni = 0;
    m->priv = 0;
    m->colon = 0;
    m->any = 0;
    m->bad = 0;
    m->cur = -1;
}

static void enc_cp(col_t* c, uint32_t cp)
{
    uint8_t t[4];
    size_t n;
    if (cp < 0x80) {
        t[0] = (uint8_t)cp;
        n = 1;
    } else if (cp < 0x800) {
        t[0] = (uint8_t)(0xc0 | (cp >> 6));
        t[1] = (uint8_t)(0x80 | (cp & 0x3f));
        n = 2;
    } else if (cp < 0x10000) {
        t[0] = (uint8_t)(0xe0 | (cp >> 12));
        t[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
        t[2] = (uint8_t)(0x80 | (cp & 0x3f));
        n = 3;
    } else {
        t[0] = (uint8_t)(0xf0 | (cp >> 18));
        t[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3f));
        t[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
        t[3] = (uint8_t)(0x80 | (cp & 0x3f));
        n = 4;
    }
    m_text(c, t, n);
}

static int mleave(model_t* m, col_t* c, int term)
{
    if (m->st == OS || m->st == SS) {
        if (!m->bad)
            m_str(c, m->st == OS ? 'O' : m->skind == VTP_APC ? 'A' : m->skind == VTP_PM ? 'P' : 'S', m->sb, m->sn, term);
        m->sn = 0;
        return 1;
    }
    if (m->st == DT) {
        m_dcsend(c, term);
        return 1;
    }
    return m->st == DX;
}

static void mabort(model_t* m, col_t* c)
{
    if (m->st == DT)
        m_dcsend(c, VTP_TERM_ABORT);
    m->sn = 0;
}

static void msapp(model_t* m, col_t* c, uint8_t b)
{
    size_t lim = m->st == OS ? m->mo : m->ma;
    if (m->bad)
        return;
    if (m->sn + 1 > lim) {
        m->bad = 1;
        m_ovf(c, m->st == OS ? VTP_OSC : m->skind);
        m->sn = 0;
        return;
    }
    if (m->sn + 1 > m->scap) {
        m->scap = (m->sn + 1) * 2;
        m->sb = (uint8_t*)realloc(m->sb, m->scap);
        if (!m->sb)
            abort();
    }
    m->sb[m->sn++] = b;
}

static int mpush(model_t* m)
{
    if (m->np >= VTP_PARAMS_MAX)
        return 0;
    m->par[m->np++] = m->cur;
    return 1;
}

static void movf(model_t* m, col_t* c, int what, int* st)
{
    if (!m->bad) {
        m->bad = 1;
        m_ovf(c, what);
    }
    if (*st >= CE && *st <= CX)
        *st = CX;
    if (*st >= DE && *st <= DP)
        *st = DX;
    if (*st == DI)
        *st = DX;
}

static void mbyte(model_t* m, col_t* c, uint8_t b);

static void mground_text(model_t* m, col_t* c, uint8_t b, int* handled)
{
    *handled = 1;
    if (m->un) {
        if (b >= m->ulo && b <= m->uhi) {
            m->ucp = (m->ucp << 6) | (b & 0x3f);
            m->ulo = 0x80;
            m->uhi = 0xbf;
            if (--m->un == 0)
                enc_cp(c, m->ucp);
            return;
        }
        enc_cp(c, 0xfffd);
        m->un = 0;
        mbyte(m, c, b);
        return;
    }
    if (b >= 0x20 && b < 0x7f) {
        enc_cp(c, b);
        return;
    }
    if (m->c1) {
        if (b >= 0xa0)
            enc_cp(c, b);
        else
            *handled = 0;
        return;
    }
    if (b < 0x80) {
        *handled = 0;
        return;
    }
    if (b >= 0xc2 && b <= 0xdf) {
        m->un = 1;
        m->ucp = b & 0x1f;
        m->ulo = 0x80;
        m->uhi = 0xbf;
    } else if (b >= 0xe0 && b <= 0xef) {
        m->un = 2;
        m->ucp = b & 0x0f;
        m->ulo = b == 0xe0 ? 0xa0 : 0x80;
        m->uhi = b == 0xed ? 0x9f : 0xbf;
    } else if (b >= 0xf0 && b <= 0xf4) {
        m->un = 3;
        m->ucp = b & 0x07;
        m->ulo = b == 0xf0 ? 0x90 : 0x80;
        m->uhi = b == 0xf4 ? 0x8f : 0xbf;
    } else
        enc_cp(c, 0xfffd);
}

static void mtostr(model_t* m, int kind)
{
    m->skind = kind;
    m->sn = 0;
    m->bad = 0;
}

static void mbyte(model_t* m, col_t* c, uint8_t b)
{
    int g = b, st = m->st, handled, was, ast;
    if (st == G) {
        mground_text(m, c, b, &handled);
        if (handled)
            return;
    }
    ast = m->ast;
    m->ast = 0;
    if (b == 0x18 || b == 0x1a) {
        mabort(m, c);
        m_exec(c, b);
        m->st = G;
        return;
    }
    if (b == 0x1b) {
        was = mleave(m, c, VTP_TERM_ST);
        mclear(m);
        m->st = E;
        m->ast = was;
        return;
    }
    if (m->c1 && b >= 0x80 && b <= 0x9f) {
        switch (b) {
        case 0x90:
            mleave(m, c, VTP_TERM_C1);
            mclear(m);
            m->dn = 0;
            m->st = DE;
            return;
        case 0x98:
        case 0x9e:
        case 0x9f:
            mleave(m, c, VTP_TERM_C1);
            mclear(m);
            mtostr(m, b == 0x98 ? VTP_SOS : b == 0x9e ? VTP_PM : VTP_APC);
            m->st = SS;
            return;
        case 0x9b:
            mleave(m, c, VTP_TERM_C1);
            mclear(m);
            m->st = CE;
            return;
        case 0x9d:
            mleave(m, c, VTP_TERM_C1);
            mclear(m);
            mtostr(m, VTP_OSC);
            m->st = OS;
            return;
        case 0x9c:
            mleave(m, c, VTP_TERM_C1);
            m->st = G;
            return;
        default:
            mabort(m, c);
            m_exec(c, b);
            m->st = G;
            return;
        }
    }
    if (m->c1 && b >= 0xa0 && st != OS && st != SS && st != DT)
        g = b - 0x80;
    if (m->c1 && b >= 0xa0)
        g = (st == OS || st == SS || st == DT) ? (int)b : b - 0x80;
    {
        int c0 = b < 0x18 || b == 0x19 || (b >= 0x1c && b <= 0x1f);
        int high = !m->c1 && b >= 0x80;
        switch (st) {
        case G:
            if (c0)
                m_exec(c, b);
            return;
        case E:
        case EI:
        case CE:
        case CP:
        case CI:
        case CX:
            if (c0) {
                m_exec(c, b);
                return;
            }
            if (high) {
                m->st = G;
                mbyte(m, c, b);
                return;
            }
            if (g == 0x7f)
                return;
            break;
        case DE:
        case DP:
        case DI:
            if (c0 || g == 0x7f)
                return;
            if (high) {
                m->st = DX;
                return;
            }
            break;
        case DT:
            if (high || (g >= 0x20 && g < 0x7f) || c0 || (m->c1 && b >= 0xa0 && b < 0xff)) {
                if (m->dn + 1 > m->md) {
                    m_ovf(c, VTP_DCS_START);
                    m_dcsend(c, VTP_TERM_LIMIT);
                    m->dn = m->md;
                    m->st = DX;
                } else {
                    m->dn++;
                    m_dcsdata(c, &b, 1);
                }
            }
            return;
        case DX:
            return;
        case OS:
            if (b == 0x07) {
                mleave(m, c, VTP_TERM_BEL);
                m->st = G;
                return;
            }
            if (high || (b >= 0x20 && b < 0x7f) || (m->c1 && b >= 0xa0 && b < 0xff))
                msapp(m, c, b);
            return;
        case SS:
            if (high || (b >= 0x20 && b < 0x7f) || (m->c1 && b >= 0xa0 && b < 0xff))
                msapp(m, c, b);
            return;
        default:
            return;
        }
    }
    switch (st) {
    case E:
        if (g >= 0x20 && g <= 0x2f) {
            m->inter[m->ni++] = (uint8_t)g;
            m->st = EI;
        } else if (g == 'P') {
            mclear(m);
            m->dn = 0;
            m->st = DE;
        } else if (g == '[') {
            mclear(m);
            m->st = CE;
        } else if (g == ']') {
            mclear(m);
            mtostr(m, VTP_OSC);
            m->st = OS;
        } else if (g == 'X' || g == '^' || g == '_') {
            mclear(m);
            mtostr(m, g == 'X' ? VTP_SOS : g == '^' ? VTP_PM : VTP_APC);
            m->st = SS;
        } else {
            if (!(ast && g == '\\') && !m->bad)
                m_esc(c, (uint8_t)g, m->inter, m->ni);
            m->st = G;
        }
        return;
    case EI:
        if (g >= 0x20 && g <= 0x2f) {
            if (m->ni < VTP_INTER_MAX)
                m->inter[m->ni++] = (uint8_t)g;
            else
                movf(m, c, VTP_ESC, &m->st);
        } else {
            if (!m->bad)
                m_esc(c, (uint8_t)g, m->inter, m->ni);
            m->st = G;
        }
        return;
    case CE:
    case CP:
    case CI:
    case CX: {
        int ns = st;
        if (st == CX) {
            if (g >= 0x40 && g <= 0x7e)
                m->st = G;
            return;
        }
        if (g >= 0x20 && g <= 0x2f) {
            if (m->ni < VTP_INTER_MAX)
                m->inter[m->ni++] = (uint8_t)g;
            else
                movf(m, c, VTP_CSI, &ns);
            m->st = ns == CX ? CX : CI;
            return;
        }
        if (st == CI) {
            if (g >= 0x30 && g <= 0x3f)
                m->st = CX;
            else
                goto csi_final;
            return;
        }
        if (g >= '0' && g <= '9') {
            int64_t v = m->cur < 0 ? 0 : m->cur;
            v = v * 10 + (g - '0');
            m->cur = v > VTP_PARAM_SAT ? VTP_PARAM_SAT : (int32_t)v;
            m->any = 1;
            m->st = CP;
            return;
        }
        if (g == ';' || (g == ':' && st == CP)) {
            if (!mpush(m)) {
                int s2 = CP;
                movf(m, c, VTP_CSI, &s2);
                m->st = CX;
                return;
            }
            if (g == ':' && m->np < VTP_PARAMS_MAX)
                m->colon |= 1u << m->np;
            m->cur = -1;
            m->any = 1;
            m->st = CP;
            return;
        }
        if (g == ':') {
            m->st = CX;
            return;
        }
        if (g >= '<' && g <= '?') {
            if (st == CE) {
                m->priv = (uint8_t)g;
                m->st = CP;
            } else
                m->st = CX;
            return;
        }
    csi_final:
        if (g >= 0x40 && g <= 0x7e) {
            if (!m->bad) {
                if (m->any && !mpush(m)) {
                    m->bad = 1;
                    m_ovf(c, VTP_CSI);
                } else
                    m_csi(c, 'C', (uint8_t)g, m->priv, m->par, m->np, m->colon, m->inter, m->ni);
            }
            m->st = G;
        }
        return;
    }
    case DE:
    case DP:
    case DI: {
        if (g >= 0x20 && g <= 0x2f) {
            if (m->ni < VTP_INTER_MAX) {
                m->inter[m->ni++] = (uint8_t)g;
                m->st = DI;
            } else {
                int s2 = DI;
                movf(m, c, VTP_DCS_START, &s2);
                m->st = DX;
            }
            return;
        }
        if (g >= 0x30 && g <= 0x3f && st == DI) {
            m->st = DX;
            return;
        }
        if (g >= '0' && g <= '9' && st != DI) {
            int64_t v = m->cur < 0 ? 0 : m->cur;
            v = v * 10 + (g - '0');
            m->cur = v > VTP_PARAM_SAT ? VTP_PARAM_SAT : (int32_t)v;
            m->any = 1;
            m->st = DP;
            return;
        }
        if (g == ';' && st != DI) {
            if (!mpush(m)) {
                int s2 = DP;
                movf(m, c, VTP_DCS_START, &s2);
                m->st = DX;
                return;
            }
            m->cur = -1;
            m->any = 1;
            m->st = DP;
            return;
        }
        if (g == ':' || (g >= '<' && g <= '?' && (st == DP || st == DI))) {
            m->st = DX;
            return;
        }
        if (g >= '<' && g <= '?' && st == DE) {
            m->priv = (uint8_t)g;
            m->st = DP;
            return;
        }
        if (g >= 0x40 && g <= 0x7e) {
            if (m->any && !mpush(m)) {
                int s2 = DP;
                movf(m, c, VTP_DCS_START, &s2);
                m->st = DX;
                return;
            }
            m->dn = 0;
            m_csi(c, 'D', (uint8_t)g, m->priv, m->par, m->np, m->colon, m->inter, m->ni);
            m->st = DT;
        }
        return;
    }
    default:
        return;
    }
}

static void model_run(const uint8_t* s, size_t n, int c1, uint32_t mo, uint32_t ma, uint32_t md, col_t* c)
{
    model_t m;
    size_t i;
    memset(&m, 0, sizeof m);
    m.c1 = c1;
    m.mo = mo;
    m.ma = ma;
    m.md = md;
    m.cur = -1;
    for (i = 0; i < n; i++)
        mbyte(&m, c, s[i]);
    if (m.un && m.st == G)
        enc_cp(c, 0xfffd);
    flush(c);
    free(m.sb);
}

typedef struct {
    int c1;
    uint32_t mo, ma, md;
} lim_t;

static vtp_t* mk(lim_t l)
{
    vtp_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.max_osc = l.mo;
    cfg.max_apc = l.ma;
    cfg.max_dcs = l.md;
    cfg.flags = l.c1 ? VTP_C1 : 0;
    return vtp_new(&cfg);
}

static char* parse_chunks(const uint8_t* s, size_t n, lim_t l, size_t fixed, fk_rng_t* r, col_t* c)
{
    vtp_t* p = mk(l);
    size_t i = 0;
    memset(c, 0, sizeof *c);
    if (!p) {
        c->inv_fail += 100;
        return NULL;
    }
    while (i < n) {
        size_t k = fixed ? fixed : (r ? fk_split(r, n - i) : n - i);
        if (k > n - i)
            k = n - i;
        (void)vtp_feed(p, s + i, k, on_event, c);
        i += k;
    }
    vtp_finish(p, on_event, c);
    flush(c);
    vtp_free(p);
    return c->b ? c->b : (char*)"";
}

static void col_free(col_t* c)
{
    free(c->b);
    free(c->tx);
    memset(c, 0, sizeof *c);
}

#endif
