#include "termkeys-int.h"

typedef struct {
    int ng;
    uint8_t gs[TK_NPARAMS + 1], gc[TK_NPARAMS + 1];
} grp_t;

static void groups(const tk_t* t, grp_t* g)
{
    int i;
    g->ng = 0;
    for (i = 0; i < t->nparams; i++) {
        if (i == 0 || !((t->colon >> i) & 1u)) {
            g->gs[g->ng] = (uint8_t)i;
            g->gc[g->ng] = 0;
            g->ng++;
        }
        g->gc[g->ng - 1]++;
    }
}

static int gv(const tk_t* t, const grp_t* g, int gi, int sub)
{
    if (gi >= g->ng || sub >= g->gc[gi])
        return -1;
    return t->params[g->gs[gi] + sub];
}

static void bad_seq(tk_t* t, unsigned flags)
{
    size_t n = t->rawn < TK_RAW_MAX ? t->rawn : TK_RAW_MAX;
    tk_emit_unknown(t, t->raw[1] ? t->raw[1] : '[', t->raw, n, flags | (t->rawn > TK_RAW_MAX ? TK_F_TRUNC : 0));
}

static uint32_t code_key(int code)
{
    uint32_t c;
    if (code < 0)
        return 0;
    c = (uint32_t)code;
    if (c >= 57344u && c <= 63743u) {
        uint32_t k = tk_key_from_pua(c);
        return k ? k : c;
    }
    if (c == 0 || !tk_valid_scalar(c))
        return 0;
    return c;
}

static int get_mods(const tk_t* t, const grp_t* g, unsigned* mods, int* action)
{
    int m = gv(t, g, 1, 0), e = gv(t, g, 1, 1);
    *mods = 0;
    *action = TK_PRESS;
    if (m > 256)
        return 0;
    if (m > 1)
        *mods = (unsigned)(m - 1);
    if (e >= 0) {
        if (e < 1 || e > 3)
            return 0;
        *action = e;
    }
    return 1;
}

static void reply(tk_t* t, int what)
{
    tk_ev_init(t, TK_REPLY);
    t->ev.what = (uint8_t)what;
}

static int vnz(int v)
{
    return v < 0 ? 0 : v;
}

static int csi_u(tk_t* t, const grp_t* g)
{
    int code, sh, bs, k;
    unsigned mods;
    int action;
    size_t tn = 0;
    uint32_t key;
    if (g->ng < 1 || g->ng > 3 || g->gc[0] > 3 || (g->ng >= 2 && g->gc[1] > 2))
        return 0;
    code = gv(t, g, 0, 0);
    sh = gv(t, g, 0, 1);
    bs = gv(t, g, 0, 2);
    if (!get_mods(t, g, &mods, &action))
        return 0;
    if (g->ng == 3)
        for (k = 0; k < g->gc[2] && k < 8; k++) {
            int cp = gv(t, g, 2, k);
            if (cp < 0x20 || (cp >= 0x7f && cp <= 0x9f) || !tk_valid_scalar((uint32_t)cp))
                continue;
            tn += tk_u8_put(t->text + tn, (uint32_t)cp);
        }
    if (code == 0 && !tn)
        return 0;
    key = code == 0 ? 0 : code_key(code);
    if (code != 0 && !key)
        return 0;
    tk_ev_init(t, TK_KEY);
    t->ev.key = key;
    t->ev.mods = (uint16_t)(mods | (t->alt ? TK_MOD_ALT : 0));
    t->ev.action = (uint8_t)action;
    t->ev.flags = TK_F_KITTY;
    t->ev.shifted = sh > 0 && tk_valid_scalar((uint32_t)sh) ? (uint32_t)sh : 0;
    t->ev.base = bs > 0 && tk_valid_scalar((uint32_t)bs) ? (uint32_t)bs : 0;
    if (tn) {
        t->ev.data = t->text;
        t->ev.len = tn;
    }
    t->alt = 0;
    tk_emit(t);
    return 1;
}

static int plain_key(tk_t* t, uint32_t key, unsigned mods, int action, unsigned flags)
{
    tk_ev_init(t, TK_KEY);
    t->ev.key = key;
    t->ev.mods = (uint16_t)(mods | (t->alt ? TK_MOD_ALT : 0));
    t->ev.action = (uint8_t)action;
    t->ev.flags = (uint8_t)flags;
    t->alt = 0;
    tk_emit(t);
    return 1;
}

void tk_mouse_decode(tk_t* t, int b, int x, int y, int fin)
{
    unsigned mods = 0;
    int low = b & 3, hi = b & 128, motion = b & 32, button, action;
    if (b & 4)
        mods |= TK_MOD_SHIFT;
    if (b & 8)
        mods |= TK_MOD_ALT;
    if (b & 16)
        mods |= TK_MOD_CTRL;
    if (b & 64) {
        button = 4 + low;
        action = TK_MOUSE_WHEEL;
    } else {
        button = hi ? 8 + low : (low == 3 ? 0 : 1 + low);
        if (motion)
            action = button ? TK_MOUSE_DRAG : TK_MOUSE_MOVE;
        else if (fin == 1 || (fin == 2 && !hi && low == 3))
            action = TK_MOUSE_RELEASE;
        else if (button == 0) {
            bad_seq(t, TK_F_BAD);
            return;
        } else
            action = TK_MOUSE_PRESS;
    }
    tk_ev_init(t, TK_MOUSE);
    t->ev.action = (uint8_t)action;
    t->ev.button = (uint8_t)button;
    t->ev.mods = (uint16_t)mods;
    t->ev.a = x - 1;
    t->ev.b = y - 1;
    tk_emit(t);
}

void tk_x10_dispatch(tk_t* t)
{
    if (t->xb[0] < 32 || t->xb[1] < 33 || t->xb[2] < 33) {
        t->raw[2] = t->xb[0];
        bad_seq(t, TK_F_BAD);
        return;
    }
    tk_mouse_decode(t, t->xb[0] - 32, t->xb[1] - 32, t->xb[2] - 32, 2);
}

static int csi_plain(tk_t* t, const grp_t* g, uint8_t f)
{
    unsigned mods;
    int action, n;
    uint32_t key;
    if (f == 'u')
        return csi_u(t, g);
    if (f == '~') {
        n = gv(t, g, 0, 0);
        if (n == 200) {
            tk_paste_begin(t);
            return 1;
        }
        if (n == 201)
            return 1;
        if (n == 27) {
            int code = gv(t, g, 2, 0);
            int m = gv(t, g, 1, 0);
            if (g->ng != 3 || m < 0 || m > 256 || code < 0)
                return 0;
            key = code_key(code);
            if (!key || key >= TK_KEY_BASE)
                return 0;
            return plain_key(t, key, m > 1 ? (unsigned)(m - 1) : 0, TK_PRESS, 0);
        }
        if (g->ng < 1 || g->ng > 2 || g->gc[0] != 1 || !get_mods(t, g, &mods, &action))
            return 0;
        key = n >= 57344 ? code_key(n) : tk_key_from_tilde(n);
        return key ? plain_key(t, key, mods, action, 0) : 0;
    }
    if (f == 'I' || f == 'O') {
        if (t->nparams)
            return 0;
        tk_ev_init(t, TK_FOCUS);
        t->ev.action = f == 'I' ? TK_FOCUS_IN : TK_FOCUS_OUT;
        tk_emit(t);
        return 1;
    }
    if (f == 't') {
        int p0 = gv(t, g, 0, 0);
        if (p0 == 48 && g->ng == 5) {
            tk_ev_init(t, TK_RESIZE);
            t->ev.a = vnz(gv(t, g, 1, 0));
            t->ev.b = vnz(gv(t, g, 2, 0));
            t->ev.d = vnz(gv(t, g, 3, 0));
            t->ev.c = vnz(gv(t, g, 4, 0));
            tk_emit(t);
            return 1;
        }
        if ((p0 == 8 || p0 == 4) && g->ng == 3) {
            reply(t, p0 == 8 ? TK_R_TEXT_SIZE : TK_R_PIXEL_SIZE);
            t->ev.a = vnz(gv(t, g, 1, 0));
            t->ev.b = vnz(gv(t, g, 2, 0));
            tk_emit(t);
            return 1;
        }
        return 0;
    }
    if (f == 'R' && (t->expect & TK_EXPECT_CPR) && g->ng == 2 && g->gc[0] == 1 && g->gc[1] == 1) {
        reply(t, TK_R_CPR);
        t->ev.a = vnz(gv(t, g, 0, 0));
        t->ev.b = vnz(gv(t, g, 1, 0));
        tk_emit(t);
        return 1;
    }
    if (f == 'Z' || f == 'A' || f == 'B' || f == 'C' || f == 'D' || f == 'E' || f == 'F' || f == 'H' || f == 'P' || f == 'Q' || f == 'R' || f == 'S') {
        int p0 = gv(t, g, 0, 0);
        if (g->ng > 2 || (g->ng >= 1 && g->gc[0] != 1) || (p0 != -1 && p0 != 1) || !get_mods(t, g, &mods, &action))
            return 0;
        if (f == 'Z')
            return plain_key(t, TK_KEY_TAB, mods | TK_MOD_SHIFT, action, 0);
        return plain_key(t, tk_key_from_letter(f), mods, action, 0);
    }
    return 0;
}

static int csi_priv(tk_t* t, const grp_t* g, uint8_t f)
{
    int i;
    if (t->priv == '<') {
        int b, x, y;
        if (t->ninter || (f != 'M' && f != 'm') || g->ng != 3 || g->gc[0] != 1 || g->gc[1] != 1 || g->gc[2] != 1)
            return 0;
        b = gv(t, g, 0, 0);
        x = gv(t, g, 1, 0);
        y = gv(t, g, 2, 0);
        if (b < 0 || b > 255 || x < 1 || y < 1)
            return 0;
        tk_mouse_decode(t, b, x, y, f == 'm');
        return 1;
    }
    if (t->priv == '?' && t->ninter == 1 && t->inter[0] == '$' && f == 'y') {
        if (g->ng != 2)
            return 0;
        reply(t, TK_R_DECRPM);
        t->ev.action = 1;
        t->ev.a = vnz(gv(t, g, 0, 0));
        t->ev.b = vnz(gv(t, g, 1, 0));
        tk_emit(t);
        return 1;
    }
    if (t->ninter)
        return 0;
    if (t->priv == '?' && f == 'c') {
        reply(t, TK_R_DA1);
        for (i = 0; i < g->ng && i < TK_PARAMS_MAX; i++)
            t->ev.p[t->ev.np++] = vnz(gv(t, g, i, 0));
        t->ev.a = t->ev.np ? t->ev.p[0] : 0;
        tk_emit(t);
        return 1;
    }
    if (t->priv == '>' && f == 'c') {
        reply(t, TK_R_DA2);
        for (i = 0; i < g->ng && i < TK_PARAMS_MAX; i++)
            t->ev.p[t->ev.np++] = vnz(gv(t, g, i, 0));
        t->ev.a = t->ev.np > 0 ? t->ev.p[0] : 0;
        t->ev.b = t->ev.np > 1 ? t->ev.p[1] : 0;
        t->ev.c = t->ev.np > 2 ? t->ev.p[2] : 0;
        tk_emit(t);
        return 1;
    }
    if (t->priv == '?' && f == 'u' && g->ng <= 1) {
        reply(t, TK_R_KITTY_FLAGS);
        t->ev.a = vnz(gv(t, g, 0, 0));
        tk_emit(t);
        return 1;
    }
    if (t->priv == '?' && f == 'n' && g->ng == 2 && gv(t, g, 0, 0) == 997) {
        int v = gv(t, g, 1, 0);
        if (v != 1 && v != 2)
            return 0;
        reply(t, TK_R_COLOR_SCHEME);
        t->ev.a = v;
        tk_emit(t);
        return 1;
    }
    if (t->priv == '?' && f == 'R' && g->ng >= 2 && g->ng <= 3) {
        reply(t, TK_R_DECXCPR);
        t->ev.a = vnz(gv(t, g, 0, 0));
        t->ev.b = vnz(gv(t, g, 1, 0));
        t->ev.c = vnz(gv(t, g, 2, 0));
        tk_emit(t);
        return 1;
    }
    return 0;
}

static int csi_ansi_decrpm(tk_t* t, const grp_t* g, uint8_t f)
{
    if (t->ninter != 1 || t->inter[0] != '$' || f != 'y' || g->ng != 2)
        return 0;
    reply(t, TK_R_DECRPM);
    t->ev.a = vnz(gv(t, g, 0, 0));
    t->ev.b = vnz(gv(t, g, 1, 0));
    tk_emit(t);
    return 1;
}

void tk_csi_dispatch(tk_t* t, uint8_t fin)
{
    grp_t g;
    int ok;
    if (t->any) {
        t->params[t->nparams++] = t->cur;
        t->any = 0;
    }
    if (t->bad) {
        bad_seq(t, TK_F_BAD);
        return;
    }
    groups(t, &g);
    if (t->priv)
        ok = csi_priv(t, &g, fin);
    else if (t->ninter)
        ok = csi_ansi_decrpm(t, &g, fin);
    else
        ok = csi_plain(t, &g, fin);
    if (!ok)
        bad_seq(t, 0);
}

void tk_ss3_dispatch(tk_t* t, uint8_t c)
{
    uint32_t key = tk_key_from_ss3(c);
    if (!key) {
        tk_emit_unknown(t, 'O', t->raw, t->rawn < TK_RAW_MAX ? t->rawn : TK_RAW_MAX, 0);
        return;
    }
    plain_key(t, key, 0, TK_PRESS, 0);
}

static int hexv(uint8_t c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int b64v(uint8_t c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

static int b64dec(const uint8_t* s, size_t n, uint8_t* out, size_t cap, size_t* on)
{
    size_t i, o = 0;
    if (n % 4)
        return -1;
    for (i = 0; i < n; i += 4) {
        int a = b64v(s[i]), b = b64v(s[i + 1]), c, d, pad = 0;
        if (a < 0 || b < 0)
            return -1;
        if (s[i + 2] == '=') {
            if (s[i + 3] != '=' || i + 4 != n)
                return -1;
            pad = 2;
            c = d = 0;
        } else {
            c = b64v(s[i + 2]);
            if (s[i + 3] == '=') {
                if (i + 4 != n)
                    return -1;
                pad = 1;
                d = 0;
            } else {
                d = b64v(s[i + 3]);
            }
            if (c < 0 || d < 0)
                return -1;
        }
        if (o + (size_t)(3 - pad) > cap)
            return -1;
        out[o++] = (uint8_t)((a << 2) | (b >> 4));
        if (pad < 2)
            out[o++] = (uint8_t)((b << 4) | (c >> 2));
        if (pad < 1)
            out[o++] = (uint8_t)((c << 6) | d);
    }
    *on = o;
    return 0;
}

static int hexdec(const uint8_t* s, size_t n, uint8_t* out, size_t cap, size_t* on)
{
    size_t i;
    if (n % 2 || n / 2 > cap)
        return -1;
    for (i = 0; i < n; i += 2) {
        int h = hexv(s[i]), l = hexv(s[i + 1]);
        if (h < 0 || l < 0)
            return -1;
        out[i / 2] = (uint8_t)(h * 16 + l);
    }
    *on = n / 2;
    return 0;
}

static int rgb16(const uint8_t* s, size_t n, int32_t out[3])
{
    size_t i = 4;
    int c;
    if (n < 4 || memcmp(s, "rgb:", 4))
        return -1;
    for (c = 0; c < 3; c++) {
        uint32_t v = 0, max = 1;
        int digits = 0;
        while (i < n && hexv(s[i]) >= 0 && digits < 4) {
            v = v * 16 + (uint32_t)hexv(s[i]);
            max *= 16;
            digits++;
            i++;
        }
        if (!digits)
            return -1;
        out[c] = (int32_t)(((uint64_t)v * 65535u + (max - 1) / 2) / (max - 1));
        if (c < 2) {
            if (i >= n || s[i] != '/')
                return -1;
            i++;
        }
    }
    return i == n ? 0 : -1;
}

static void printable(uint8_t* b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (b[i] < 0x20 || b[i] >= 0x7f)
            b[i] = '?';
}

static int osc_color(tk_t* t, int code, const uint8_t* rest, size_t n)
{
    int32_t v[3];
    int idx = 0;
    size_t i = 0;
    if (code == 4) {
        int digits = 0;
        while (i < n && rest[i] >= '0' && rest[i] <= '9' && digits < 4) {
            idx = idx * 10 + (rest[i] - '0');
            i++;
            digits++;
        }
        if (!digits || idx > 255 || i >= n || rest[i] != ';')
            return 0;
        i++;
    }
    if (rgb16(rest + i, n - i, v))
        return 0;
    reply(t, TK_R_COLOR);
    t->ev.a = code;
    t->ev.b = idx;
    t->ev.np = 3;
    t->ev.p[0] = v[0];
    t->ev.p[1] = v[1];
    t->ev.p[2] = v[2];
    tk_emit(t);
    return 1;
}

static int word(const uint8_t* s, size_t n, const char* w)
{
    return strlen(w) == n && !memcmp(s, w, n);
}

static int osc_clip(tk_t* t, const uint8_t* rest, size_t n)
{
    size_t i = 0, ml = 0, pl = 0, dstart, mend;
    unsigned flags = 0;
    int type = TK_CLIP_OTHER, status = TK_CLIP_ST_NONE;
    const uint8_t* semi = (const uint8_t*)memchr(rest, ';', n);
    mend = semi ? (size_t)(semi - rest) : n;
    dstart = semi ? mend + 1 : n;
    ml = pl = 0;
    t->mime[0] = t->pw[0] = 0;
    while (i <= mend) {
        size_t j = i, eq;
        while (j < mend && rest[j] != ':')
            j++;
        eq = i;
        while (eq < j && rest[eq] != '=')
            eq++;
        if (eq < j) {
            const uint8_t *k = rest + i, *v = rest + eq + 1;
            size_t kn = eq - i, vn = j - eq - 1;
            if (word(k, kn, "type")) {
                type = word(v, vn, "read") ? TK_CLIP_READ : word(v, vn, "write") ? TK_CLIP_WRITE : word(v, vn, "wdata") ? TK_CLIP_WDATA : word(v, vn, "walias") ? TK_CLIP_WALIAS : TK_CLIP_OTHER;
            } else if (word(k, kn, "status")) {
                status = word(v, vn, "OK") ? TK_CLIP_ST_OK : word(v, vn, "DATA") ? TK_CLIP_ST_DATA : word(v, vn, "DONE") ? TK_CLIP_ST_DONE : word(v, vn, "ENOSYS") ? TK_CLIP_ST_ENOSYS : word(v, vn, "EPERM") ? TK_CLIP_ST_EPERM : word(v, vn, "EBUSY") ? TK_CLIP_ST_EBUSY : word(v, vn, "EIO") ? TK_CLIP_ST_EIO : word(v, vn, "EINVAL") ? TK_CLIP_ST_EINVAL : word(v, vn, "EFBIG") ? TK_CLIP_ST_EFBIG : TK_CLIP_ST_OTHER;
            } else if (word(k, kn, "mime")) {
                if (b64dec(v, vn, t->mime, sizeof t->mime - 1, &ml)) {
                    flags |= TK_F_BAD;
                    ml = 0;
                } else {
                    printable(t->mime, ml);
                }
            } else if (word(k, kn, "pw")) {
                if (b64dec(v, vn, t->pw, sizeof t->pw - 1, &pl)) {
                    flags |= TK_F_BAD;
                    pl = 0;
                }
            }
        }
        i = j + 1;
    }
    for (i = dstart; i < n; i++)
        if (b64v(rest[i]) < 0 && rest[i] != '=')
            flags |= TK_F_BAD;
    tk_ev_init(t, TK_CLIP);
    t->ev.what = (uint8_t)type;
    t->ev.action = (uint8_t)status;
    t->ev.flags = (uint8_t)flags;
    t->ev.data = rest + dstart;
    t->ev.len = n - dstart;
    t->ev.aux = t->mime;
    t->ev.auxlen = ml;
    t->ev.aux2 = t->pw;
    t->ev.aux2len = pl;
    tk_emit(t);
    return 1;
}

static void osc_dispatch(tk_t* t)
{
    const uint8_t* s = t->sbuf;
    size_t n = t->slen, i = 0;
    int code = 0, digits = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9' && digits < 6) {
        code = code * 10 + (s[i] - '0');
        i++;
        digits++;
    }
    if (digits && i < n && s[i] == ';') {
        i++;
        if ((code == 4 || code == 10 || code == 11 || code == 12) && osc_color(t, code, s + i, n - i))
            return;
        if (code == 5522 && osc_clip(t, s + i, n - i))
            return;
    }
    tk_emit_unknown(t, ']', s, n, 0);
}

static void dcs_dispatch(tk_t* t)
{
    const uint8_t* s = t->sbuf;
    size_t n = t->slen, on = 0, nn = 0, vn = 0;
    if (n >= 2 && s[0] == '>' && s[1] == '|') {
        size_t m = n - 2 < 255 ? n - 2 : 255;
        memcpy(t->tcap, s + 2, m);
        printable(t->tcap, m);
        reply(t, TK_R_XTVERSION);
        t->ev.data = t->tcap;
        t->ev.len = m;
        t->ev.flags = n - 2 > 255 ? TK_F_TRUNC : 0;
        tk_emit(t);
        return;
    }
    if (n >= 3 && (s[0] == '0' || s[0] == '1') && s[1] == '+' && s[2] == 'r') {
        const uint8_t* body = s + 3;
        size_t bn = n - 3, eq = 0;
        uint8_t nb[128], vb[128];
        int ok = 1;
        while (eq < bn && body[eq] != '=')
            eq++;
        if (s[0] == '1') {
            if (hexdec(body, eq, nb, sizeof nb, &nn) || (eq < bn && hexdec(body + eq + 1, bn - eq - 1, vb, sizeof vb, &vn)))
                ok = 0;
        } else if (hexdec(body, bn, nb, sizeof nb, &nn)) {
            ok = 0;
            nn = 0;
        }
        if (s[0] == '0' && ok) {
            vn = 0;
            eq = bn;
        }
        if (ok) {
            memcpy(t->tcap, nb, nn);
            on = nn;
            if (eq < bn) {
                t->tcap[on++] = '=';
                memcpy(t->tcap + on, vb, vn);
                on += vn;
            }
            printable(t->tcap, on);
        }
        reply(t, TK_R_XTGETTCAP);
        t->ev.a = s[0] == '1' && ok;
        t->ev.flags = ok ? 0 : TK_F_BAD;
        t->ev.data = t->tcap;
        t->ev.len = on;
        tk_emit(t);
        return;
    }
    tk_emit_unknown(t, 'P', s, n, 0);
}

void tk_str_dispatch(tk_t* t)
{
    if (t->strkind == TSK_OSC)
        osc_dispatch(t);
    else if (t->strkind == TSK_DCS)
        dcs_dispatch(t);
    else
        tk_emit_unknown(t, '_', t->sbuf, t->slen, 0);
}
