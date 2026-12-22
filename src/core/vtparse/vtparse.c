#include "../dyn-vtparse.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum {
    S_GROUND,
    S_ESC,
    S_ESC_INT,
    S_CSI_ENTRY,
    S_CSI_PARAM,
    S_CSI_INT,
    S_CSI_IGN,
    S_DCS_ENTRY,
    S_DCS_PARAM,
    S_DCS_INT,
    S_DCS_PASS,
    S_DCS_IGN,
    S_OSC,
    S_STR,
    S_N
};

enum {
    A_NOP,
    A_EXEC,
    A_COLLECT,
    A_DIGIT,
    A_SEMI,
    A_COLON,
    A_PRIV,
    A_ESC_DISP,
    A_CSI_DISP,
    A_TO_ESC,
    A_TO_CSI,
    A_TO_DCS,
    A_TO_OSC,
    A_TO_STR,
    A_HOOK,
    A_PUT,
    A_OSC_PUT,
    A_STR_PUT,
    A_BEL,
    A_C1_ST,
    A_CANCEL,
    A_C1_EXEC,
    A_REPROC
};

#define BUF_KEEP 65536u

struct vtp {
    void* (*alloc)(void* ptr, size_t size);
    uint32_t max_osc, max_apc, max_dcs, c1;
    uint8_t state, strkind, after_st, bad, any, ucount, ubuf[4], dn, dbuf[3];
    int32_t cur;
    uint8_t* buf;
    size_t blen, bcap, dcs_n;
    vtp_event_t ev, sev;
    vtp_cb_t cb;
    void* ud;
    int nomem;
};

static uint16_t T[2][S_N][256];
static pthread_once_t tab_once = PTHREAD_ONCE_INIT;
static const uint8_t FFFD[3] = { 0xEF, 0xBF, 0xBD };

static void rule(int m, int st, int lo, int hi, int act, int nxt)
{
    int b;
    for (b = lo; b <= hi; b++)
        T[m][st][b] = (uint16_t)((act << 8) | nxt);
    if (m == 1 && st != S_GROUND && hi >= 0x20)
        for (b = lo < 0x20 ? 0x20 : lo; b <= hi; b++)
            T[m][st][b + 0x80] = (uint16_t)((act << 8) | nxt);
}

static void c0(int m, int st, int act, int nxt)
{
    rule(m, st, 0x00, 0x17, act, nxt);
    rule(m, st, 0x19, 0x19, act, nxt);
    rule(m, st, 0x1c, 0x1f, act, nxt);
}

static void build(int m)
{
    int st;
    for (st = 0; st < S_N; st++) {
        rule(m, st, 0x00, 0x7f, A_NOP, st);
        if (m == 0)
            rule(m, st, 0x80, 0xff, A_NOP, st);
    }
    c0(m, S_GROUND, A_EXEC, S_GROUND);
    for (st = S_ESC; st <= S_CSI_IGN; st++) {
        c0(m, st, A_EXEC, st);
        if (m == 0)
            rule(m, st, 0x80, 0xff, A_REPROC, S_GROUND);
    }
    rule(m, S_ESC, 0x20, 0x2f, A_COLLECT, S_ESC_INT);
    rule(m, S_ESC, 0x30, 0x7e, A_ESC_DISP, S_GROUND);
    rule(m, S_ESC, 'X', 'X', A_TO_STR, S_STR);
    rule(m, S_ESC, '^', '_', A_TO_STR, S_STR);
    rule(m, S_ESC, 'P', 'P', A_TO_DCS, S_DCS_ENTRY);
    rule(m, S_ESC, '[', '[', A_TO_CSI, S_CSI_ENTRY);
    rule(m, S_ESC, ']', ']', A_TO_OSC, S_OSC);
    rule(m, S_ESC_INT, 0x20, 0x2f, A_COLLECT, S_ESC_INT);
    rule(m, S_ESC_INT, 0x30, 0x7e, A_ESC_DISP, S_GROUND);
    rule(m, S_CSI_ENTRY, 0x20, 0x2f, A_COLLECT, S_CSI_INT);
    rule(m, S_CSI_ENTRY, '0', '9', A_DIGIT, S_CSI_PARAM);
    rule(m, S_CSI_ENTRY, ';', ';', A_SEMI, S_CSI_PARAM);
    rule(m, S_CSI_ENTRY, ':', ':', A_NOP, S_CSI_IGN);
    rule(m, S_CSI_ENTRY, '<', '?', A_PRIV, S_CSI_PARAM);
    rule(m, S_CSI_ENTRY, 0x40, 0x7e, A_CSI_DISP, S_GROUND);
    rule(m, S_CSI_PARAM, '0', '9', A_DIGIT, S_CSI_PARAM);
    rule(m, S_CSI_PARAM, ';', ';', A_SEMI, S_CSI_PARAM);
    rule(m, S_CSI_PARAM, ':', ':', A_COLON, S_CSI_PARAM);
    rule(m, S_CSI_PARAM, '<', '?', A_NOP, S_CSI_IGN);
    rule(m, S_CSI_PARAM, 0x20, 0x2f, A_COLLECT, S_CSI_INT);
    rule(m, S_CSI_PARAM, 0x40, 0x7e, A_CSI_DISP, S_GROUND);
    rule(m, S_CSI_INT, 0x20, 0x2f, A_COLLECT, S_CSI_INT);
    rule(m, S_CSI_INT, 0x30, 0x3f, A_NOP, S_CSI_IGN);
    rule(m, S_CSI_INT, 0x40, 0x7e, A_CSI_DISP, S_GROUND);
    rule(m, S_CSI_IGN, 0x20, 0x3f, A_NOP, S_CSI_IGN);
    rule(m, S_CSI_IGN, 0x40, 0x7e, A_NOP, S_GROUND);
    rule(m, S_DCS_ENTRY, ':', ':', A_NOP, S_DCS_IGN);
    rule(m, S_DCS_ENTRY, 0x20, 0x2f, A_COLLECT, S_DCS_INT);
    rule(m, S_DCS_ENTRY, '0', '9', A_DIGIT, S_DCS_PARAM);
    rule(m, S_DCS_ENTRY, ';', ';', A_SEMI, S_DCS_PARAM);
    rule(m, S_DCS_ENTRY, '<', '?', A_PRIV, S_DCS_PARAM);
    rule(m, S_DCS_ENTRY, 0x40, 0x7e, A_HOOK, S_DCS_PASS);
    rule(m, S_DCS_PARAM, '0', '9', A_DIGIT, S_DCS_PARAM);
    rule(m, S_DCS_PARAM, ';', ';', A_SEMI, S_DCS_PARAM);
    rule(m, S_DCS_PARAM, ':', ':', A_NOP, S_DCS_IGN);
    rule(m, S_DCS_PARAM, '<', '?', A_NOP, S_DCS_IGN);
    rule(m, S_DCS_PARAM, 0x20, 0x2f, A_COLLECT, S_DCS_INT);
    rule(m, S_DCS_PARAM, 0x40, 0x7e, A_HOOK, S_DCS_PASS);
    rule(m, S_DCS_INT, 0x20, 0x2f, A_COLLECT, S_DCS_INT);
    rule(m, S_DCS_INT, 0x30, 0x3f, A_NOP, S_DCS_IGN);
    rule(m, S_DCS_INT, 0x40, 0x7e, A_HOOK, S_DCS_PASS);
    if (m == 0) {
        rule(m, S_DCS_ENTRY, 0x80, 0xff, A_NOP, S_DCS_IGN);
        rule(m, S_DCS_PARAM, 0x80, 0xff, A_NOP, S_DCS_IGN);
        rule(m, S_DCS_INT, 0x80, 0xff, A_NOP, S_DCS_IGN);
        rule(m, S_DCS_PASS, 0x80, 0xff, A_PUT, S_DCS_PASS);
        rule(m, S_OSC, 0x80, 0xff, A_OSC_PUT, S_OSC);
        rule(m, S_STR, 0x80, 0xff, A_STR_PUT, S_STR);
    }
    c0(m, S_DCS_PASS, A_PUT, S_DCS_PASS);
    rule(m, S_DCS_PASS, 0x20, 0x7e, A_PUT, S_DCS_PASS);
    rule(m, S_OSC, 0x20, 0x7e, A_OSC_PUT, S_OSC);
    rule(m, S_OSC, 0x07, 0x07, A_BEL, S_GROUND);
    rule(m, S_STR, 0x20, 0x7e, A_STR_PUT, S_STR);
    for (st = 0; st < S_N; st++) {
        rule(m, st, 0x18, 0x18, A_CANCEL, S_GROUND);
        rule(m, st, 0x1a, 0x1a, A_CANCEL, S_GROUND);
        rule(m, st, 0x1b, 0x1b, A_TO_ESC, S_ESC);
        if (m == 1) {
            T[m][st][0x90] = (uint16_t)((A_TO_DCS << 8) | S_DCS_ENTRY);
            T[m][st][0x98] = (uint16_t)((A_TO_STR << 8) | S_STR);
            T[m][st][0x9e] = (uint16_t)((A_TO_STR << 8) | S_STR);
            T[m][st][0x9f] = (uint16_t)((A_TO_STR << 8) | S_STR);
            T[m][st][0x9b] = (uint16_t)((A_TO_CSI << 8) | S_CSI_ENTRY);
            T[m][st][0x9d] = (uint16_t)((A_TO_OSC << 8) | S_OSC);
            T[m][st][0x9c] = (uint16_t)((A_C1_ST << 8) | S_GROUND);
            for (int b = 0x80; b <= 0x9a; b++)
                if (b != 0x90 && b != 0x98)
                    T[m][st][b] = (uint16_t)((A_C1_EXEC << 8) | S_GROUND);
        }
    }
}

static void build_all(void)
{
    build(0);
    build(1);
}

static void* dflt_alloc(void* ptr, size_t size)
{
    if (!size) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, size);
}

vtp_t* vtp_new(const vtp_cfg_t* cfg)
{
    vtp_t* p;
    uint32_t mo = VTP_OSC_DEFAULT, ma = VTP_APC_DEFAULT, md = VTP_DCS_DEFAULT, fl = 0;
    void* (*al)(void*, size_t) = dflt_alloc;
    if (cfg) {
        if (cfg->max_osc)
            mo = cfg->max_osc;
        if (cfg->max_apc)
            ma = cfg->max_apc;
        if (cfg->max_dcs)
            md = cfg->max_dcs;
        fl = cfg->flags;
        if (cfg->alloc)
            al = cfg->alloc;
    }
    if (mo < VTP_LIMIT_MIN || mo > VTP_LIMIT_MAX || ma < VTP_LIMIT_MIN || ma > VTP_LIMIT_MAX || md < VTP_LIMIT_MIN || md > VTP_LIMIT_MAX || (fl & ~VTP_C1))
        return NULL;
    pthread_once(&tab_once, build_all);
    p = (vtp_t*)al(NULL, sizeof(*p));
    if (!p)
        return NULL;
    memset(p, 0, sizeof(*p));
    p->alloc = al;
    p->max_osc = mo;
    p->max_apc = ma;
    p->max_dcs = md;
    p->c1 = fl & VTP_C1;
    p->cur = -1;
    return p;
}

void vtp_free(vtp_t* p)
{
    void* (*al)(void*, size_t);
    if (!p)
        return;
    al = p->alloc;
    (void)al(p->buf, 0);
    (void)al(p, 0);
}

static void drop_buf(vtp_t* p)
{
    if (p->bcap > BUF_KEEP) {
        (void)p->alloc(p->buf, 0);
        p->buf = NULL;
        p->bcap = 0;
    }
    p->blen = 0;
}

static void clear(vtp_t* p)
{
    p->ev.nparams = 0;
    p->ev.ninter = 0;
    p->ev.priv = 0;
    p->ev.colon = 0;
    p->any = 0;
    p->bad = 0;
    p->cur = -1;
}

void vtp_reset(vtp_t* p)
{
    p->state = S_GROUND;
    p->ucount = 0;
    p->after_st = 0;
    clear(p);
    drop_buf(p);
    p->dcs_n = 0;
    p->dn = 0;
}

static void emit_simple(vtp_t* p, vtp_kind_t k, uint8_t fin, uint8_t term, uint8_t what, const uint8_t* d, size_t n)
{
    vtp_event_t* e = &p->sev;
    e->kind = k;
    e->final = fin;
    e->term = term;
    e->what = what;
    e->data = d;
    e->len = n;
    if (p->cb)
        p->cb(p->ud, e);
    e->data = NULL;
    e->len = 0;
}

static void dcs_flush(vtp_t* p)
{
    if (p->dn) {
        uint8_t n = p->dn;
        p->dn = 0;
        emit_simple(p, VTP_DCS_DATA, 0, 0, 0, p->dbuf, n);
    }
}

static void emit_text(vtp_t* p, const uint8_t* d, size_t n)
{
    emit_simple(p, VTP_TEXT, 0, 0, 0, d, n);
}

static void emit_overflow(vtp_t* p, vtp_kind_t what)
{
    emit_simple(p, VTP_OVERFLOW, 0, 0, (uint8_t)what, NULL, 0);
}

static void emit_seq(vtp_t* p, vtp_kind_t k, uint8_t fin)
{
    vtp_event_t* e = &p->ev;
    e->kind = k;
    e->final = fin;
    e->term = 0;
    e->what = 0;
    e->data = NULL;
    e->len = 0;
    if (p->cb)
        p->cb(p->ud, e);
}

static int push_param(vtp_t* p)
{
    if (p->ev.nparams >= VTP_PARAMS_MAX)
        return 0;
    p->ev.params[p->ev.nparams++] = p->cur;
    return 1;
}

static int finish_params(vtp_t* p)
{
    if (p->any && !push_param(p))
        return 0;
    return 1;
}

static vtp_kind_t str_kind(uint8_t b)
{
    switch (b) {
    case 'X':
    case 0x98:
        return VTP_SOS;
    case '^':
    case 0x9e:
        return VTP_PM;
    default:
        return VTP_APC;
    }
}

static void finish_str(vtp_t* p, uint8_t term)
{
    if (!p->bad)
        emit_simple(p, p->state == S_OSC ? VTP_OSC : (vtp_kind_t)p->strkind, 0, term, 0, p->buf ? p->buf : (const uint8_t*)"", p->blen);
    drop_buf(p);
}

static int leave_string(vtp_t* p, uint8_t term)
{
    switch (p->state) {
    case S_OSC:
    case S_STR:
        finish_str(p, term);
        return 1;
    case S_DCS_PASS:
        dcs_flush(p);
        emit_simple(p, VTP_DCS_END, 0, term, 0, NULL, 0);
        return 1;
    case S_DCS_IGN:
        return 1;
    case S_GROUND:
    case S_ESC:
    case S_ESC_INT:
    case S_CSI_ENTRY:
    case S_CSI_PARAM:
    case S_CSI_INT:
    case S_CSI_IGN:
    case S_DCS_ENTRY:
    case S_DCS_PARAM:
    case S_DCS_INT:
    case S_N:
    default:
        return 0;
    }
}

static void abort_string(vtp_t* p)
{
    switch (p->state) {
    case S_OSC:
    case S_STR:
        drop_buf(p);
        break;
    case S_DCS_PASS:
        dcs_flush(p);
        emit_simple(p, VTP_DCS_END, 0, VTP_TERM_ABORT, 0, NULL, 0);
        break;
    case S_GROUND:
    case S_ESC:
    case S_ESC_INT:
    case S_CSI_ENTRY:
    case S_CSI_PARAM:
    case S_CSI_INT:
    case S_CSI_IGN:
    case S_DCS_ENTRY:
    case S_DCS_PARAM:
    case S_DCS_INT:
    case S_DCS_IGN:
    case S_N:
    default:
        break;
    }
}

static void str_append(vtp_t* p, const uint8_t* s, size_t n)
{
    size_t limit = p->state == S_OSC ? p->max_osc : p->max_apc, need;
    vtp_kind_t what = p->state == S_OSC ? VTP_OSC : (vtp_kind_t)p->strkind;
    if (p->bad || !n)
        return;
    if (n > limit - p->blen) {
        p->bad = 1;
        emit_overflow(p, what);
        drop_buf(p);
        return;
    }
    need = p->blen + n;
    if (need > p->bcap) {
        size_t nc = p->bcap ? p->bcap : 256;
        uint8_t* nb;
        while (nc < need)
            nc *= 2;
        if (nc > limit)
            nc = limit;
        nb = (uint8_t*)p->alloc(p->buf, nc);
        if (!nb) {
            p->bad = 1;
            p->nomem = 1;
            emit_overflow(p, what);
            drop_buf(p);
            return;
        }
        p->buf = nb;
        p->bcap = nc;
    }
    memcpy(p->buf + p->blen, s, n);
    p->blen = need;
}

static int u8check(const uint8_t* s, size_t avail, size_t* len);

static size_t u8tail(const uint8_t* s, size_t n)
{
    size_t k, len;
    for (k = 1; k <= 3 && k <= n; k++) {
        uint8_t b = s[n - k];
        if (b >= 0xc2 && b <= 0xf4)
            return u8check(s + n - k, k, &len) < 0 ? k : 0;
        if (b < 0x80 || b > 0xbf)
            return 0;
    }
    return 0;
}

static void dcs_data(vtp_t* p, const uint8_t* s, size_t n)
{
    size_t room = p->max_dcs - p->dcs_n, i = 0, keep;
    if (!n)
        return;
    if (n > room) {
        dcs_flush(p);
        if (room)
            emit_simple(p, VTP_DCS_DATA, 0, 0, 0, s, room);
        emit_overflow(p, VTP_DCS_START);
        emit_simple(p, VTP_DCS_END, 0, VTP_TERM_LIMIT, 0, NULL, 0);
        p->dcs_n = p->max_dcs;
        p->state = S_DCS_IGN;
        return;
    }
    p->dcs_n += n;
    if (p->dn) {
        uint8_t tmp[8];
        size_t take = n < 3 ? n : 3, len;
        int r;
        memcpy(tmp, p->dbuf, p->dn);
        memcpy(tmp + p->dn, s, take);
        r = u8check(tmp, p->dn + take, &len);
        if (r < 0) {
            memcpy(p->dbuf, tmp, len);
            p->dn = (uint8_t)len;
            return;
        }
        if (r > 0) {
            i = len - p->dn;
            p->dn = 0;
            emit_simple(p, VTP_DCS_DATA, 0, 0, 0, tmp, len);
        } else {
            dcs_flush(p);
        }
    }
    keep = u8tail(s + i, n - i);
    if (keep) {
        memcpy(p->dbuf, s + n - keep, keep);
        p->dn = (uint8_t)keep;
    }
    if (n - i > keep)
        emit_simple(p, VTP_DCS_DATA, 0, 0, 0, s + i, n - i - keep);
}

static int is_payload(int act)
{
    return act == A_OSC_PUT || act == A_STR_PUT || act == A_PUT;
}

static size_t payload_run(vtp_t* p, const uint8_t* s, size_t n, size_t i)
{
    const uint16_t* row = T[p->c1][p->state];
    int act = row[s[i]] >> 8;
    size_t j = i;
    if (!is_payload(act))
        return i;
    while (j < n && is_payload(row[s[j]] >> 8))
        j++;
    if (p->state == S_DCS_PASS)
        dcs_data(p, s + i, j - i);
    else
        str_append(p, s + i, j - i);
    return j;
}

static inline uint64_t ld64(const uint8_t* s)
{
    uint64_t w;
    memcpy(&w, s, 8);
    return w;
}

static inline size_t ascii_run(const uint8_t* s, size_t n, size_t i)
{
    const uint64_t ones = 0x0101010101010101ull;
    while (i + 8 <= n) {
        uint64_t w = ld64(s + i);
        uint64_t lt20 = (w - ones * 0x20) & ~w & (ones * 0x80);
        uint64_t x = w ^ (ones * 0x7f);
        uint64_t is7f = (x - ones) & ~x & (ones * 0x80);
        if ((w & (ones * 0x80)) | lt20 | is7f)
            break;
        i += 8;
    }
    while (i < n && s[i] >= 0x20 && s[i] < 0x7f)
        i++;
    return i;
}

static int u8check(const uint8_t* s, size_t avail, size_t* len)
{
    uint8_t b = s[0], lo = 0x80, hi = 0xbf;
    size_t need, k;
    if (b < 0xc2 || b > 0xf4) {
        *len = 1;
        return 0;
    }
    need = b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4;
    if (b == 0xe0)
        lo = 0xa0;
    else if (b == 0xed)
        hi = 0x9f;
    else if (b == 0xf0)
        lo = 0x90;
    else if (b == 0xf4)
        hi = 0x8f;
    for (k = 1; k < need; k++) {
        if (k >= avail) {
            *len = avail;
            return -1;
        }
        if (s[k] < (k == 1 ? lo : 0x80) || s[k] > (k == 1 ? hi : 0xbf)) {
            *len = k;
            return 0;
        }
    }
    *len = need;
    return 1;
}

static size_t carry_step(vtp_t* p, const uint8_t* s, size_t n, size_t i)
{
    uint8_t tmp[8];
    size_t have = p->ucount, take = n - i, len;
    int r;
    if (take > 3)
        take = 3;
    memcpy(tmp, p->ubuf, have);
    memcpy(tmp + have, s + i, take);
    r = u8check(tmp, have + take, &len);
    if (r > 0) {
        emit_text(p, tmp, len);
        p->ucount = 0;
        return i + (len - have);
    }
    if (r < 0) {
        memcpy(p->ubuf, tmp, len);
        p->ucount = (uint8_t)len;
        return n;
    }
    emit_text(p, FFFD, 3);
    p->ucount = 0;
    return i + (len - have);
}

static size_t ground_utf8(vtp_t* p, const uint8_t* s, size_t n, size_t i)
{
    size_t st, len;
    if (p->ucount) {
        i = carry_step(p, s, n, i);
        if (p->ucount || i >= n)
            return i;
    }
    st = i;
    for (;;) {
        int r;
        i = ascii_run(s, n, i);
        if (i >= n || s[i] < 0x80)
            break;
        if (s[i] >= 0xc2 && s[i] <= 0xdf && i + 2 <= n && (s[i + 1] & 0xc0) == 0x80) {
            i += 2;
            continue;
        }
        if (s[i] >= 0xe1 && s[i] <= 0xef && s[i] != 0xed && i + 3 <= n && (s[i + 1] & 0xc0) == 0x80 && (s[i + 2] & 0xc0) == 0x80) {
            i += 3;
            continue;
        }
        r = u8check(s + i, n - i, &len);
        if (r > 0) {
            i += len;
            continue;
        }
        if (i > st)
            emit_text(p, s + st, i - st);
        if (r < 0) {
            memcpy(p->ubuf, s + i, len);
            p->ucount = (uint8_t)len;
            return n;
        }
        emit_text(p, FFFD, 3);
        i += len;
        st = i;
    }
    if (i > st)
        emit_text(p, s + st, i - st);
    return i;
}

static size_t ground_c1(vtp_t* p, const uint8_t* s, size_t n, size_t i)
{
    while (i < n) {
        size_t st = i;
        i = ascii_run(s, n, i);
        if (i > st)
            emit_text(p, s + st, i - st);
        if (i >= n || s[i] < 0xa0)
            return i;
        {
            uint8_t t[2];
            t[0] = s[i] < 0xc0 ? 0xc2 : 0xc3;
            t[1] = s[i] < 0xc0 ? s[i] : (uint8_t)(s[i] - 0x40);
            emit_text(p, t, 2);
        }
        i++;
    }
    return i;
}

static void inter_overflow(vtp_t* p, uint8_t* nxt)
{
    vtp_kind_t what = VTP_CSI;
    switch (p->state) {
    case S_ESC:
    case S_ESC_INT:
        what = VTP_ESC;
        break;
    case S_DCS_ENTRY:
    case S_DCS_PARAM:
    case S_DCS_INT:
        what = VTP_DCS_START;
        *nxt = S_DCS_IGN;
        break;
    case S_CSI_ENTRY:
    case S_CSI_PARAM:
    case S_CSI_INT:
    case S_CSI_IGN:
        *nxt = S_CSI_IGN;
        break;
    case S_GROUND:
    case S_DCS_PASS:
    case S_DCS_IGN:
    case S_OSC:
    case S_STR:
    case S_N:
    default:
        break;
    }
    if (!p->bad) {
        p->bad = 1;
        emit_overflow(p, what);
    }
}

int vtp_feed(vtp_t* p, const uint8_t* s, size_t n, vtp_cb_t cb, void* ud)
{
    size_t i = 0;
    p->cb = cb;
    p->ud = ud;
    p->nomem = 0;
    while (i < n) {
        uint16_t e;
        uint8_t b, nxt, from, ast;
        int act;
        if (p->state == S_GROUND) {
            i = p->c1 ? ground_c1(p, s, n, i) : ground_utf8(p, s, n, i);
            if (i >= n)
                break;
        } else if (p->state == S_OSC || p->state == S_STR || p->state == S_DCS_PASS) {
            i = payload_run(p, s, n, i);
            if (i >= n)
                break;
        }
        if (p->state == S_CSI_PARAM) {
            int64_t v = p->cur;
            size_t j = i;
            for (;;) {
                uint8_t c = s[j];
                if (c >= 0x30 && c <= 0x39) {
                    v = (v < 0 ? 0 : v) * 10 + (c - 0x30);
                    if (v > VTP_PARAM_SAT)
                        v = VTP_PARAM_SAT;
                } else if (c == 0x3b) {
                    p->cur = (int32_t)v;
                    if (!push_param(p))
                        break;
                    v = -1;
                } else {
                    break;
                }
                if (++j >= n)
                    break;
            }
            if (j > i) {
                p->cur = (int32_t)v;
                p->any = 1;
                i = j;
            }
            if (i >= n)
                break;
        }
        b = s[i++];
        from = p->state;
        e = T[p->c1][from][b];
        act = e >> 8;
        nxt = (uint8_t)(e & 0xff);
        ast = p->after_st;
        p->after_st = 0;
        if (p->c1 && b >= 0xa0 && act != A_PUT && act != A_OSC_PUT && act != A_STR_PUT)
            b &= 0x7f;
        switch (act) {
        case A_EXEC:
            emit_simple(p, VTP_EXEC, b, 0, 0, NULL, 0);
            break;
        case A_COLLECT:
            if (p->ev.ninter < VTP_INTER_MAX)
                p->ev.inter[p->ev.ninter++] = b;
            else
                inter_overflow(p, &nxt);
            break;
        case A_DIGIT: {
            int64_t v = p->cur < 0 ? 0 : p->cur;
            v = v * 10 + (b - '0');
            p->cur = v > VTP_PARAM_SAT ? VTP_PARAM_SAT : (int32_t)v;
            p->any = 1;
            break;
        }
        case A_SEMI:
        case A_COLON:
            if (!push_param(p))
                inter_overflow(p, &nxt);
            else {
                if (act == A_COLON && p->ev.nparams < VTP_PARAMS_MAX)
                    p->ev.colon |= 1u << p->ev.nparams;
                p->cur = -1;
                p->any = 1;
            }
            break;
        case A_PRIV:
            p->ev.priv = b;
            break;
        case A_ESC_DISP:
            if (!(ast && b == '\\') && !p->bad)
                emit_seq(p, VTP_ESC, b);
            break;
        case A_CSI_DISP:
            if (!p->bad) {
                if (finish_params(p)) {
                    emit_seq(p, VTP_CSI, b);
                } else {
                    p->bad = 1;
                    emit_overflow(p, VTP_CSI);
                }
            }
            break;
        case A_TO_ESC:
            p->after_st = (uint8_t)leave_string(p, VTP_TERM_ST);
            clear(p);
            break;
        case A_TO_CSI:
            (void)leave_string(p, VTP_TERM_C1);
            clear(p);
            break;
        case A_TO_DCS:
            (void)leave_string(p, VTP_TERM_C1);
            clear(p);
            p->dcs_n = 0;
            break;
        case A_TO_OSC:
            (void)leave_string(p, VTP_TERM_C1);
            clear(p);
            p->blen = 0;
            break;
        case A_TO_STR:
            (void)leave_string(p, VTP_TERM_C1);
            clear(p);
            p->blen = 0;
            p->strkind = (uint8_t)str_kind(b);
            break;
        case A_HOOK:
            if (finish_params(p)) {
                p->dcs_n = 0;
                emit_seq(p, VTP_DCS_START, b);
            } else {
                inter_overflow(p, &nxt);
            }
            break;
        case A_PUT:
            dcs_data(p, &b, 1);
            if (p->state == S_DCS_IGN)
                nxt = S_DCS_IGN;
            break;
        case A_OSC_PUT:
        case A_STR_PUT:
            str_append(p, &b, 1);
            break;
        case A_BEL:
            finish_str(p, VTP_TERM_BEL);
            break;
        case A_C1_ST:
            (void)leave_string(p, VTP_TERM_C1);
            break;
        case A_CANCEL:
        case A_C1_EXEC:
            abort_string(p);
            emit_simple(p, VTP_EXEC, b, 0, 0, NULL, 0);
            break;
        case A_REPROC:
            i--;
            break;
        case A_NOP:
        default:
            break;
        }
        p->state = nxt;
    }
    return p->nomem ? -1 : 0;
}

void vtp_finish(vtp_t* p, vtp_cb_t cb, void* ud)
{
    p->cb = cb;
    p->ud = ud;
    if (p->ucount)
        emit_text(p, FFFD, 3);
    dcs_flush(p);
    vtp_reset(p);
}

int32_t vtp_osc_split(const uint8_t* data, size_t len, size_t* rest)
{
    int64_t v = 0;
    size_t i = 0;
    while (i < len && data[i] >= '0' && data[i] <= '9' && v <= VTP_PARAM_SAT) {
        v = v * 10 + (data[i] - '0');
        i++;
    }
    if (i == 0 || v > VTP_PARAM_SAT || (i < len && data[i] != ';')) {
        *rest = 0;
        return -1;
    }
    *rest = i < len ? i + 1 : len;
    return (int32_t)v;
}
