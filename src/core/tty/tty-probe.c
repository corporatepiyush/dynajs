#include "../dyn-tty.h"

#include <string.h>

static const char QUERY[] = "\x1b[?2026$p\x1b[?2004$p\x1b[?1004$p\x1b[?1006$p\x1b[?2048$p\x1b[?2031$p\x1b[?u\x1b[>0q\x1b]10;?\x1b\\\x1b]11;?\x1b\\\x1b[?996n\x1b[14t\x1b[c";

size_t dyn_tty_probe_begin(dyn_tty_probe_t* p, int64_t now_ms, int64_t timeout_ms, uint8_t* out, size_t cap)
{
    memset(p, 0, sizeof *p);
    p->deadline = now_ms + timeout_ms;
    if (cap < sizeof QUERY - 1)
        return 0;
    memcpy(out, QUERY, sizeof QUERY - 1);
    return sizeof QUERY - 1;
}

static void mode_reply(dyn_tty_caps_t* c, int mode, int state)
{
    uint8_t on = state >= 1 && state <= 3;
    switch (mode) {
    case 2026:
        c->sync = on;
        break;
    case 2004:
        c->paste = on;
        break;
    case 1004:
        c->focus = on;
        break;
    case 1006:
        c->sgr_mouse = on;
        break;
    case 2048:
        c->resize = on;
        break;
    case 2031:
        c->scheme_mode = on;
        break;
    default:
        break;
    }
}

static int known_mode(int mode)
{
    return mode == 2026 || mode == 2004 || mode == 1004 || mode == 1006 || mode == 2048 || mode == 2031;
}

static uint16_t clamp16(int32_t v)
{
    return v < 0 ? 0 : v > 65535 ? 65535 : (uint16_t)v;
}

int dyn_tty_probe_feed(dyn_tty_probe_t* p, const tk_event_t* e)
{
    dyn_tty_caps_t* c = &p->caps;
    int i;
    if (p->done || e->kind != TK_REPLY)
        return 0;
    switch (e->what) {
    case TK_R_DECRPM:
        if (!e->action || !known_mode(e->a))
            return 0;
        mode_reply(c, e->a, e->b);
        return 1;
    case TK_R_KITTY_FLAGS:
        c->kitty = 1;
        c->kitty_flags = (uint8_t)(e->a & 31);
        return 1;
    case TK_R_XTVERSION:
        c->version_len = (uint8_t)(e->len < DYN_TTY_VERSION_MAX ? e->len : DYN_TTY_VERSION_MAX);
        if (c->version_len)
            memcpy(c->version, e->data, c->version_len);
        return 1;
    case TK_R_COLOR:
        if (e->a != 10 && e->a != 11)
            return 0;
        for (i = 0; i < 3; i++) {
            if (e->a == 10)
                c->fg[i] = clamp16(e->p[i]);
            else
                c->bg[i] = clamp16(e->p[i]);
        }
        if (e->a == 10)
            c->has_fg = 1;
        else
            c->has_bg = 1;
        return 1;
    case TK_R_COLOR_SCHEME:
        c->scheme = e->a == 1 ? 1 : 2;
        return 1;
    case TK_R_PIXEL_SIZE:
        c->has_pixels = 1;
        c->pixel_h = e->a > 0 ? (uint32_t)e->a : 0;
        c->pixel_w = e->b > 0 ? (uint32_t)e->b : 0;
        return 1;
    case TK_R_DA1:
        c->nda1 = (uint8_t)(e->np < 8 ? e->np : 8);
        for (i = 0; i < c->nda1; i++)
            c->da1[i] = e->p[i];
        c->complete = 1;
        p->done = 1;
        return 1;
    default:
        return 0;
    }
}

int dyn_tty_probe_poll(dyn_tty_probe_t* p, int64_t now_ms)
{
    if (!p->done && now_ms >= p->deadline)
        p->done = 1;
    return p->done;
}
