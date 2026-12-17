#include "../dyn-tty.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    uint8_t* o;
    size_t cap, n;
    int bad;
} wr_t;

static void put(wr_t* w, const char* s)
{
    size_t k = strlen(s);
    if (w->n + k > w->cap) {
        w->bad = 1;
        return;
    }
    memcpy(w->o + w->n, s, k);
    w->n += k;
}

typedef struct {
    unsigned bit;
    const char* on;
    const char* off;
} bitdef_t;

static const bitdef_t BITS[] = {
    { DYN_TTY_ALT, "\x1b[?1049h", "\x1b[?1049l" },
    { DYN_TTY_HIDE_CURSOR, "\x1b[?25l", "\x1b[?25h" },
    { DYN_TTY_PASTE, "\x1b[?2004h", "\x1b[?2004l" },
    { DYN_TTY_FOCUS, "\x1b[?1004h", "\x1b[?1004l" },
    { DYN_TTY_RESIZE, "\x1b[?2048h", "\x1b[?2048l" },
    { DYN_TTY_SCHEME, "\x1b[?2031h", "\x1b[?2031l" },
    { DYN_TTY_MOK, "\x1b[>4;2m", "\x1b[>4;0m" },
};

static const char* const MOUSE_ON[] = { "", "\x1b[?1000h", "\x1b[?1002h", "\x1b[?1003h" };
static const char* const MOUSE_OFF[] = { "", "\x1b[?1000l", "\x1b[?1002l", "\x1b[?1003l" };

static void mouse_off(wr_t* w, unsigned from, unsigned to)
{
    if (from == to || !from)
        return;
    put(w, MOUSE_OFF[from]);
    if (!to)
        put(w, "\x1b[?1006l");
}

static void mouse_on(wr_t* w, unsigned from, unsigned to)
{
    if (from == to || !to)
        return;
    if (!from)
        put(w, "\x1b[?1006h");
    put(w, MOUSE_ON[to]);
}

static void put_kitty_on(wr_t* w, unsigned flags)
{
    char b[16];
    (void)snprintf(b, sizeof b, "\x1b[>%uu", flags);
    put(w, b);
}

ptrdiff_t dyn_tty_modes_apply(dyn_tty_modes_t* cur, const dyn_tty_modes_t* want, uint8_t* out, size_t cap)
{
    wr_t w;
    size_t i;
    unsigned sw;
    if ((want->bits & ~DYN_TTY_BITS_ALL) || want->mouse > DYN_TTY_MOUSE_ANY || want->kitty > 31)
        return -1;
    w.o = out;
    w.cap = cap;
    w.n = 0;
    w.bad = 0;
    sw = (cur->bits ^ want->bits) & DYN_TTY_ALT;
    if (cur->kitty && (want->kitty != cur->kitty || sw))
        put(&w, "\x1b[<u");
    mouse_off(&w, cur->mouse, want->mouse);
    for (i = sizeof BITS / sizeof BITS[0]; i-- > 0;)
        if (BITS[i].bit != DYN_TTY_ALT && (cur->bits & BITS[i].bit) && !(want->bits & BITS[i].bit))
            put(&w, BITS[i].off);
    if ((want->bits & DYN_TTY_ALT) && !(cur->bits & DYN_TTY_ALT))
        put(&w, BITS[0].on);
    else if (!(want->bits & DYN_TTY_ALT) && (cur->bits & DYN_TTY_ALT))
        put(&w, BITS[0].off);
    for (i = 0; i < sizeof BITS / sizeof BITS[0]; i++)
        if (BITS[i].bit != DYN_TTY_ALT && (want->bits & BITS[i].bit) && !(cur->bits & BITS[i].bit))
            put(&w, BITS[i].on);
    mouse_on(&w, cur->mouse, want->mouse);
    if (want->kitty && (want->kitty != cur->kitty || sw))
        put_kitty_on(&w, want->kitty);
    if (w.bad)
        return -1;
    *cur = *want;
    return (ptrdiff_t)w.n;
}

size_t dyn_tty_modes_undo(const dyn_tty_modes_t* cur, uint8_t* out, size_t cap)
{
    dyn_tty_modes_t off, c = *cur;
    ptrdiff_t n;
    memset(&off, 0, sizeof off);
    n = dyn_tty_modes_apply(&c, &off, out, cap);
    return n < 0 ? 0 : (size_t)n;
}
