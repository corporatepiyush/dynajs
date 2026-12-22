#ifndef TTY_MODEL_H
#define TTY_MODEL_H

#include "dyn-tty.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    int on[8192];
    int alt;
    int kdepth[2];
    int kval[2][8];
    int mok;
    int bad;
} term_t;

static void tm_mode(term_t* t, int n, int set)
{
    if (n == 1049) {
        t->alt = set;
        t->on[n] = set;
        return;
    }
    t->on[n] = set;
}

static void tm_run(term_t* t, const uint8_t* s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        int v = 0, any = 0;
        char priv = 0;
        if (s[i] != 0x1b || i + 1 >= n || s[i + 1] != '[') {
            t->bad = 1;
            return;
        }
        i += 2;
        if (i < n && (s[i] == '?' || s[i] == '>' || s[i] == '<')) {
            priv = (char)s[i];
            i++;
        }
        {
            int p[4] = { 0, 0, 0, 0 }, np = 0;
            while (i < n && ((s[i] >= '0' && s[i] <= '9') || s[i] == ';')) {
                if (s[i] == ';') {
                    if (np < 4)
                        p[np++] = v;
                    v = 0;
                    any = 0;
                } else {
                    v = v * 10 + (s[i] - '0');
                    any = 1;
                }
                i++;
            }
            if (any || np)
                p[np < 4 ? np++ : np] = v;
            if (i >= n) {
                t->bad = 1;
                return;
            }
            {
                char fin = (char)s[i++];
                int scr = t->alt ? 1 : 0;
                if (priv == '?' && (fin == 'h' || fin == 'l') && np == 1) {
                    if (p[0] == 25)
                        t->on[25] = fin == 'l';
                    else
                        tm_mode(t, p[0], fin == 'h');
                } else if (priv == '>' && fin == 'u' && np == 1) {
                    if (t->kdepth[scr] < 8)
                        t->kval[scr][t->kdepth[scr]++] = p[0];
                    else
                        t->bad = 1;
                } else if (priv == '<' && fin == 'u' && np == 0) {
                    if (t->kdepth[scr] > 0)
                        t->kdepth[scr]--;
                    else
                        t->bad = 1;
                } else if (priv == '>' && fin == 'm' && np == 2 && p[0] == 4) {
                    t->mok = p[1] == 2;
                } else {
                    t->bad = 1;
                    return;
                }
            }
        }
    }
}

static int tm_eq(const term_t* t, const dyn_tty_modes_t* w, char* why, size_t cap)
{
    int scr = w->bits & DYN_TTY_ALT ? 1 : 0, o = !scr, k;
    if (t->bad) {
        (void)snprintf(why, cap, "terminal saw an unknown sequence");
        return 0;
    }
    if (t->alt != scr || t->on[1049] != scr) {
        (void)snprintf(why, cap, "alt screen %d want %d", t->alt, scr);
        return 0;
    }
    if (t->on[25] != !!(w->bits & DYN_TTY_HIDE_CURSOR)) {
        (void)snprintf(why, cap, "cursor hidden %d want %d", t->on[25], !!(w->bits & DYN_TTY_HIDE_CURSOR));
        return 0;
    }
    if (t->on[2004] != !!(w->bits & DYN_TTY_PASTE) || t->on[1004] != !!(w->bits & DYN_TTY_FOCUS) || t->on[2048] != !!(w->bits & DYN_TTY_RESIZE) || t->on[2031] != !!(w->bits & DYN_TTY_SCHEME)) {
        (void)snprintf(why, cap, "paste/focus/resize/scheme %d%d%d%d want %u", t->on[2004], t->on[1004], t->on[2048], t->on[2031], w->bits);
        return 0;
    }
    if (t->mok != !!(w->bits & DYN_TTY_MOK)) {
        (void)snprintf(why, cap, "mok %d", t->mok);
        return 0;
    }
    if (t->on[1006] != (w->mouse > 0) || t->on[1000] != (w->mouse == 1) || t->on[1002] != (w->mouse == 2) || t->on[1003] != (w->mouse == 3)) {
        (void)snprintf(why, cap, "mouse %d%d%d%d level %u", t->on[1006], t->on[1000], t->on[1002], t->on[1003], w->mouse);
        return 0;
    }
    if (t->kdepth[o] != 0) {
        (void)snprintf(why, cap, "kitty entry left on the other screen (%d)", t->kdepth[o]);
        return 0;
    }
    k = t->kdepth[scr];
    if (w->kitty ? (k != 1 || t->kval[scr][0] != (int)w->kitty) : k != 0) {
        (void)snprintf(why, cap, "kitty stack depth %d top %d want %u", k, k ? t->kval[scr][k - 1] : -1, w->kitty);
        return 0;
    }
    return 1;
}

#endif
