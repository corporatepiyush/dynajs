#include "termkeys-int.h"

typedef struct {
    uint8_t* o;
    size_t cap, n;
} wr_t;

static void put(wr_t* w, uint8_t c)
{
    if (w->o && w->n < w->cap)
        w->o[w->n] = c;
    w->n++;
}

static void puts_(wr_t* w, const char* s)
{
    while (*s)
        put(w, (uint8_t)*s++);
}

static void putn(wr_t* w, uint32_t v)
{
    char b[12];
    int n = 0;
    do {
        b[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        put(w, (uint8_t)b[--n]);
}

static void putcp(wr_t* w, uint32_t cp)
{
    uint8_t b[4];
    size_t i, n = tk_u8_put(b, cp);
    for (i = 0; i < n; i++)
        put(w, b[i]);
}

static void csi(wr_t* w)
{
    put(w, 0x1b);
    put(w, '[');
}

static int is_text(uint32_t k)
{
    return k >= 0x20 && k < TK_KEY_BASE && k != 0x7f && !(k >= 0x80 && k <= 0x9f) && tk_valid_scalar(k);
}

static int is_lower(uint32_t k)
{
    return k >= 'a' && k <= 'z';
}

static int is_upper(uint32_t k)
{
    return k >= 'A' && k <= 'Z';
}

static ptrdiff_t fin(wr_t* w)
{
    return (ptrdiff_t)w->n;
}

static void modfield(wr_t* w, unsigned mods, int action, int with_event)
{
    putn(w, 1u + mods);
    if (with_event) {
        put(w, ':');
        putn(w, (uint32_t)action);
    }
}

static int text_cps(const tk_event_t* ev, uint32_t* cps, int max)
{
    tk_u8_t u;
    uint32_t out[2];
    size_t i;
    int n = 0, k, m;
    memset(&u, 0, sizeof u);
    for (i = 0; i < ev->len && n < max; i++) {
        m = tk_u8_step(&u, ev->data[i], out);
        for (k = 0; k < m && n < max; k++)
            if (out[k] != TK_FFFD && out[k] >= 0x20 && !(out[k] >= 0x7f && out[k] <= 0x9f))
                cps[n++] = out[k];
    }
    return n;
}

static void put_text(wr_t* w, const tk_event_t* ev, uint32_t key, unsigned mods)
{
    uint32_t cps[8];
    int n = 0, i;
    if (ev->len && ev->data)
        n = text_cps(ev, cps, 8);
    if (n) {
        for (i = 0; i < n; i++)
            putcp(w, cps[i]);
        return;
    }
    if ((mods & TK_MOD_SHIFT) && is_lower(key))
        key -= 32;
    putcp(w, key);
}

static uint32_t first_cp(const tk_event_t* ev, uint32_t key, unsigned mods)
{
    uint32_t cps[1];
    if (ev->len && ev->data && text_cps(ev, cps, 1) == 1)
        return cps[0];
    return (mods & TK_MOD_SHIFT) && is_lower(key) ? key - 32 : key;
}

static ptrdiff_t kitty_key(wr_t* w, const tk_event_t* ev, const tk_enc_t* enc, uint32_t key, unsigned mods, int action)
{
    unsigned fl = enc->kitty, real = mods & ~(unsigned)(TK_MOD_CAPS | TK_MOD_NUM);
    int all = (fl & TK_KITTY_ALL_KEYS) != 0, evf = (fl & TK_KITTY_EVENTS) != 0 && action != TK_PRESS;
    const tk_kdef_t* d = key >= TK_KEY_BASE && key < TK_K_COUNT_END ? &tk_kdefs[key - TK_KEY_BASE] : NULL;
    unsigned lmods = mods;
    uint32_t code = key, shifted = ev->shifted;
    if (action == TK_RELEASE && !(fl & TK_KITTY_EVENTS))
        return 0;
    if (!all && is_text(key) && (real & ~TK_MOD_SHIFT) == 0) {
        if (action == TK_RELEASE)
            return 0;
        put_text(w, ev, key, real);
        return fin(w);
    }
    if (!all && real == 0 && (key == TK_KEY_ENTER || key == TK_KEY_TAB || key == TK_KEY_BACKSPACE)) {
        if (action == TK_RELEASE)
            return 0;
        put(w, key == TK_KEY_ENTER ? 0x0d : key == TK_KEY_TAB ? 0x09 : 0x7f);
        return fin(w);
    }
    if (d && d->lk != LK_NONE && (d->pua == 0 || key == TK_K_KP_BEGIN || key == TK_K_MENU)) {
        int plain = mods == 0 && !evf;
        if (plain && d->lk == LK_F3) {
            put(w, 0x1b);
            put(w, 0x4f);
            put(w, 0x52);
            return fin(w);
        }
        if (d->lk == LK_TILDE || d->lk == LK_F3) {
            csi(w);
            putn(w, d->lv);
            if (!plain) {
                put(w, 0x3b);
                modfield(w, mods, action, evf);
            }
            put(w, 0x7e);
            return fin(w);
        }
        if (plain) {
            if (d->lk == LK_SS3 || (enc->app_cursor && (d->lv == 0x41 || d->lv == 0x42 || d->lv == 0x43 || d->lv == 0x44 || d->lv == 0x48 || d->lv == 0x46))) {
                put(w, 0x1b);
                put(w, 0x4f);
            } else {
                csi(w);
            }
            put(w, d->lv);
            return fin(w);
        }
        csi(w);
        puts_(w, "1;");
        modfield(w, mods, action, evf);
        put(w, d->lv);
        return fin(w);
    }
    if (d)
        code = d->pua;
    if (is_upper(code)) {
        code += 32;
        lmods |= TK_MOD_SHIFT;
        if (!shifted)
            shifted = key;
    }
    csi(w);
    putn(w, code);
    if ((fl & TK_KITTY_ALTERNATES) && ((shifted && (lmods & TK_MOD_SHIFT)) || ev->base)) {
        put(w, ':');
        if (shifted && (lmods & TK_MOD_SHIFT))
            putn(w, shifted);
        if (ev->base) {
            put(w, ':');
            putn(w, ev->base);
        }
    }
    {
        uint32_t cps[8];
        int nc = 0, i, need_mod = lmods != 0 || evf, need_text;
        if ((fl & TK_KITTY_TEXT) && all && ev->len && ev->data)
            nc = text_cps(ev, cps, 8);
        need_text = nc > 0;
        if (key == 0 && !need_text)
            return TK_E_UNREP;
        if (need_mod || need_text) {
            put(w, ';');
            if (need_mod)
                modfield(w, lmods, action, evf);
        }
        if (need_text) {
            put(w, ';');
            for (i = 0; i < nc; i++) {
                if (i)
                    put(w, ':');
                putn(w, cps[i]);
            }
        }
    }
    put(w, 'u');
    return fin(w);
}

static int ctrl_byte(uint32_t k, uint8_t* out)
{
    if (is_lower(k) || is_upper(k)) {
        *out = (uint8_t)((k | 32) - 96);
        return 1;
    }
    switch (k) {
    case '@':
    case ' ':
    case '2':
        *out = 0;
        return 1;
    case '[':
    case '3':
        *out = 0x1b;
        return 1;
    case '\\':
    case '4':
        *out = 0x1c;
        return 1;
    case ']':
    case '5':
        *out = 0x1d;
        return 1;
    case '^':
    case '6':
        *out = 0x1e;
        return 1;
    case '_':
    case '7':
    case '/':
        *out = 0x1f;
        return 1;
    case '8':
    case '?':
        *out = 0x7f;
        return 1;
    default:
        return 0;
    }
}

static int introducer(uint32_t k)
{
    return k == 'O' || k == '[' || k == 'P' || k == 'X' || k == ']' || k == '^' || k == '_' || k == 0x1b;
}

static int kp_char(uint32_t k)
{
    static const char dig[] = "0123456789";
    if (k >= TK_K_KP_0 && k <= TK_K_KP_9)
        return dig[k - TK_K_KP_0];
    switch (k) {
    case TK_K_KP_DECIMAL:
        return 0x2e;
    case TK_K_KP_DIVIDE:
        return 0x2f;
    case TK_K_KP_MULTIPLY:
        return 0x2a;
    case TK_K_KP_SUBTRACT:
        return 0x2d;
    case TK_K_KP_ADD:
        return 0x2b;
    case TK_K_KP_ENTER:
        return 0x0d;
    case TK_K_KP_EQUAL:
        return 0x3d;
    case TK_K_KP_SEPARATOR:
        return 0x2c;
    default:
        return 0;
    }
}

static int kp_ss3(uint32_t k)
{
    if (k >= TK_K_KP_0 && k <= TK_K_KP_9)
        return 0x70 + (int)(k - TK_K_KP_0);
    switch (k) {
    case TK_K_KP_ENTER:
        return 0x4d;
    case TK_K_KP_EQUAL:
        return 0x58;
    case TK_K_KP_MULTIPLY:
        return 0x6a;
    case TK_K_KP_ADD:
        return 0x6b;
    case TK_K_KP_SEPARATOR:
        return 0x6c;
    case TK_K_KP_SUBTRACT:
        return 0x6d;
    case TK_K_KP_DECIMAL:
        return 0x6e;
    default:
        return 0x6f;
    }
}

static ptrdiff_t legacy_key(wr_t* w, const tk_event_t* ev, const tk_enc_t* enc, uint32_t key, unsigned mods, int action)
{
    unsigned real = mods & ~(unsigned)(TK_MOD_CAPS | TK_MOD_NUM);
    const tk_kdef_t* d = key >= TK_KEY_BASE && key < TK_K_COUNT_END ? &tk_kdefs[key - TK_KEY_BASE] : NULL;
    int alt = (real & TK_MOD_ALT) != 0;
    uint8_t cb;
    if (action == TK_RELEASE)
        return 0;
    if (real & (TK_MOD_HYPER | TK_MOD_META))
        return TK_E_UNREP;
    if (d) {
        unsigned m = real;
        if (d->lk == LK_NONE) {
            int kc = kp_char(key);
            if (!kc || m)
                return TK_E_UNREP;
            if (enc->app_keypad) {
                put(w, 0x1b);
                put(w, 0x4f);
                put(w, (uint8_t)kp_ss3(key));
            } else {
                put(w, (uint8_t)kc);
            }
            return fin(w);
        }
        if (m == 0) {
            if (d->lk == LK_TILDE) {
                csi(w);
                putn(w, d->lv);
                put(w, '~');
            } else if (d->lk == LK_SS3 || d->lk == LK_F3) {
                put(w, 0x1b);
                put(w, 'O');
                put(w, d->lk == LK_F3 ? 'R' : d->lv);
            } else {
                if (enc->app_cursor && d->lv != 'E')
                    puts_(w, "\x1b" "O");
                else
                    csi(w);
                put(w, d->lv);
            }
            return fin(w);
        }
        csi(w);
        if (d->lk == LK_TILDE || d->lk == LK_F3) {
            putn(w, d->lv);
            put(w, ';');
            putn(w, 1u + m);
            put(w, '~');
        } else {
            puts_(w, "1;");
            putn(w, 1u + m);
            put(w, d->lv);
        }
        return fin(w);
    }
    if (key == TK_KEY_TAB && (real & TK_MOD_SHIFT)) {
        if (real & TK_MOD_SUPER)
            return TK_E_UNREP;
        if (alt)
            put(w, 0x1b);
        puts_(w, "\x1b[Z");
        return fin(w);
    }
    if (real & TK_MOD_SUPER)
        return TK_E_UNREP;
    if (key == TK_KEY_ESCAPE || key == TK_KEY_ENTER || key == TK_KEY_TAB || key == TK_KEY_BACKSPACE) {
        if (real & (TK_MOD_SHIFT | (key == TK_KEY_BACKSPACE ? 0u : TK_MOD_CTRL)))
            return TK_E_UNREP;
        if (alt)
            put(w, 0x1b);
        put(w, key == TK_KEY_ESCAPE ? 0x1b : key == TK_KEY_ENTER ? 0x0d : key == TK_KEY_TAB ? 0x09 : (real & TK_MOD_CTRL) ? 0x08 : 0x7f);
        return fin(w);
    }
    if (!is_text(key))
        return TK_E_UNREP;
    if (real & TK_MOD_CTRL) {
        if (!ctrl_byte(key, &cb) || ((real & TK_MOD_SHIFT) && !(is_lower(key) || is_upper(key))))
            return TK_E_UNREP;
        if (alt)
            put(w, 0x1b);
        put(w, cb);
        return fin(w);
    }
    if (alt && introducer(first_cp(ev, key, real)))
        return TK_E_UNREP;
    if (alt)
        put(w, 0x1b);
    put_text(w, ev, key, real);
    return fin(w);
}

static ptrdiff_t mok_key(wr_t* w, uint32_t key, unsigned mods)
{
    csi(w);
    puts_(w, "27;");
    putn(w, 1u + mods);
    put(w, ';');
    putn(w, key);
    put(w, '~');
    return fin(w);
}

ptrdiff_t tk_encode_key(uint8_t* out, size_t cap, const tk_event_t* ev, const tk_enc_t* enc)
{
    wr_t w;
    tk_enc_t none;
    uint32_t key;
    unsigned mods;
    int action;
    ptrdiff_t r;
    if (!ev || ev->kind != TK_KEY)
        return TK_E_INVAL;
    if (!enc) {
        memset(&none, 0, sizeof none);
        enc = &none;
    }
    key = ev->key;
    mods = ev->mods & 0xffu;
    action = ev->action ? ev->action : TK_PRESS;
    if (action < TK_PRESS || action > TK_RELEASE || enc->kitty > 31u || enc->mok > 2u || ev->mods > 0xffu)
        return TK_E_INVAL;
    if (key >= TK_K_COUNT_END || (key < TK_KEY_BASE && key != 0 && !tk_valid_scalar(key)))
        return TK_E_RANGE;
    if (key == 0 && !(enc->kitty && ev->len))
        return TK_E_RANGE;
    w.o = out;
    w.cap = cap;
    w.n = 0;
    if (enc->kitty)
        return kitty_key(&w, ev, enc, key, mods, action);
    if (enc->mok && key < TK_KEY_BASE && (mods & (TK_MOD_CTRL | TK_MOD_ALT | TK_MOD_SUPER)) && (is_text(key) || key == TK_KEY_ENTER || key == TK_KEY_TAB || key == TK_KEY_BACKSPACE || key == TK_KEY_ESCAPE)) {
        unsigned real = mods & ~(unsigned)(TK_MOD_CAPS | TK_MOD_NUM);
        if (action == TK_RELEASE)
            return 0;
        if (real & (TK_MOD_HYPER | TK_MOD_META))
            return TK_E_UNREP;
        if (enc->mok == 2)
            return mok_key(&w, key, real);
        {
            tk_event_t bare = *ev;
            bare.len = 0;
            bare.data = NULL;
            r = legacy_key(&w, &bare, enc, key, mods, action);
        }
        if (r != TK_E_UNREP)
            return r;
        w.n = 0;
        return mok_key(&w, key, real);
    }
    return legacy_key(&w, ev, enc, key, mods, action);
}

ptrdiff_t tk_encode_mouse(uint8_t* out, size_t cap, const tk_event_t* ev)
{
    wr_t w;
    int b, button;
    if (!ev || ev->kind != TK_MOUSE)
        return TK_E_INVAL;
    if (ev->a < 0 || ev->b < 0 || ev->a >= 65535 || ev->b >= 65535 || ev->action < TK_MOUSE_PRESS || ev->action > TK_MOUSE_WHEEL || ev->mods > 0xffu)
        return TK_E_RANGE;
    button = ev->button;
    if (ev->action == TK_MOUSE_WHEEL) {
        if (button < 4 || button > 7)
            return TK_E_RANGE;
        b = 64 + (button - 4);
    } else if (button >= 8 && button <= 11) {
        b = 128 + (button - 8);
    } else if (button >= 1 && button <= 3) {
        b = button - 1;
    } else if (button == 0 && (ev->action == TK_MOUSE_MOVE || ev->action == TK_MOUSE_RELEASE)) {
        b = 3;
    } else {
        return TK_E_RANGE;
    }
    if (ev->action == TK_MOUSE_MOVE && button != 0)
        return TK_E_RANGE;
    if (ev->action == TK_MOUSE_DRAG) {
        if (button == 0)
            return TK_E_RANGE;
        b |= 32;
    }
    if (ev->action == TK_MOUSE_MOVE)
        b |= 32;
    if (ev->mods & TK_MOD_SHIFT)
        b |= 4;
    if (ev->mods & TK_MOD_ALT)
        b |= 8;
    if (ev->mods & TK_MOD_CTRL)
        b |= 16;
    w.o = out;
    w.cap = cap;
    w.n = 0;
    csi(&w);
    put(&w, '<');
    putn(&w, (uint32_t)b);
    put(&w, ';');
    putn(&w, (uint32_t)ev->a + 1u);
    put(&w, ';');
    putn(&w, (uint32_t)ev->b + 1u);
    put(&w, ev->action == TK_MOUSE_RELEASE ? 'm' : 'M');
    return fin(&w);
}

ptrdiff_t tk_encode_focus(uint8_t* out, size_t cap, int in)
{
    wr_t w;
    w.o = out;
    w.cap = cap;
    w.n = 0;
    csi(&w);
    put(&w, in ? 'I' : 'O');
    return fin(&w);
}

ptrdiff_t tk_encode_resize(uint8_t* out, size_t cap, int rows, int cols, int xpix, int ypix)
{
    wr_t w;
    if (rows < 0 || cols < 0 || xpix < 0 || ypix < 0 || rows > 65535 || cols > 65535 || xpix > 0xffffff || ypix > 0xffffff)
        return TK_E_RANGE;
    w.o = out;
    w.cap = cap;
    w.n = 0;
    csi(&w);
    puts_(&w, "48;");
    putn(&w, (uint32_t)rows);
    put(&w, ';');
    putn(&w, (uint32_t)cols);
    put(&w, ';');
    putn(&w, (uint32_t)ypix);
    put(&w, ';');
    putn(&w, (uint32_t)xpix);
    put(&w, 't');
    return fin(&w);
}

ptrdiff_t tk_encode_paste(uint8_t* out, size_t cap, const uint8_t* data, size_t n)
{
    wr_t w;
    size_t i;
    if (n && !data)
        return TK_E_INVAL;
    if (n > (size_t)0x7fffffff)
        return TK_E_RANGE;
    w.o = out;
    w.cap = cap;
    w.n = 0;
    puts_(&w, "\x1b[200~");
    for (i = 0; i < n; i++) {
        uint8_t c = data[i];
        put(&w, (c < 0x20 && c != 0x09 && c != 0x0a && c != 0x0d) || c == 0x7f ? ' ' : c);
    }
    puts_(&w, "\x1b[201~");
    return fin(&w);
}
