#include "le-int.h"

static size_t first_nonblank(const le_t* e, size_t ls)
{
    size_t len = le_len(e), p = ls, a, l;
    const uint8_t* s;
    while (p < len) {
        s = le_at(e, p, &a);
        l = le_next_len(e, s, a);
        if (*s == '\n' || !le_is_space(s, l))
            break;
        p += l;
    }
    return p;
}

static int vi_clamp(le_t* e)
{
    size_t g = e->gap;
    if (g > le_line_start(e, g) && g == le_line_end(e, g))
        return le_move_cursor(e, le_left_start(e, g));
    return 0;
}

static int find_char(const le_t* e, int type, const uint8_t* t, size_t nt, uint32_t count, size_t* dest)
{
    size_t g = e->gap, p, prev, a, l, ls, le_;
    const uint8_t* s;
    if (type == 'f' || type == 't') {
        le_ = le_line_end(e, g);
        prev = g;
        p = le_fwd_char(e, g);
        while (p < le_) {
            s = le_at(e, p, &a);
            l = le_next_len(e, s, a);
            if (l == nt && !memcmp(s, t, nt) && --count == 0) {
                *dest = type == 'f' ? p : prev;
                return 1;
            }
            prev = p;
            p += l;
        }
        return 0;
    }
    ls = le_line_start(e, g);
    p = g;
    while (p > ls) {
        size_t q = le_left_start(e, p);
        if (p - q == nt && !memcmp(e->b + q, t, nt) && --count == 0) {
            *dest = type == 'F' ? q : p;
            return 1;
        }
        p = q;
    }
    return 0;
}

static int apply_op(le_t* e, int op, size_t from, size_t to, unsigned* ev)
{
    int rc;
    if (to < from) {
        size_t t = from;
        from = to;
        to = t;
    }
    if (op == 'y') {
        uint8_t* t;
        size_t n;
        if (to == from)
            return 0;
        t = le_dup_range(e, from, to, &n);
        if (!t)
            return LE_E_NOMEM;
        rc = le_kill_push(e, t, n, 1, 0);
        le_free_buf(e, t, n ? n : 1, e->secure);
        if (rc)
            return rc;
        return le_move_cursor(e, from);
    }
    rc = le_kill_range(e, from, to, 1);
    if (rc < 0)
        return rc;
    if (rc > 0)
        *ev |= (unsigned)rc;
    if (op == 'c')
        e->vi_norm = 0;
    return 0;
}

static int line_op(le_t* e, int op, unsigned* ev)
{
    size_t g = e->gap, ls = le_line_start(e, g), le_ = le_line_end(e, g), len = le_len(e), from = ls, to = le_;
    if (op == 'd') {
        if (le_ < len)
            to = le_ + 1;
        else if (ls > 0)
            from = ls - 1;
    }
    return apply_op(e, op, from, to, ev);
}

static int put_text(le_t* e, int after, unsigned* ev)
{
    le_blob* k;
    size_t at;
    int rc;
    if (!e->kr_n) {
        *ev |= LE_EV_BELL;
        return 0;
    }
    k = &e->kr[e->kr_n - 1];
    if (after && e->gap < le_line_end(e, e->gap)) {
        rc = le_move_cursor(e, le_fwd_char(e, e->gap));
        if (rc)
            return rc;
    }
    at = e->gap;
    rc = le_insert_clean(e, k->p, k->n, e->c.max_bytes, 0);
    if (rc < 0)
        return rc;
    if (rc > 0)
        *ev |= (unsigned)rc;
    if (e->gap > at)
        return le_move_cursor(e, le_left_start(e, e->gap));
    return 0;
}

static int toggle_case(le_t* e, uint32_t count, unsigned* ev)
{
    size_t g = e->gap, le_ = le_line_end(e, g), p = g, a, l;
    uint8_t* u;
    size_t o = 0, cap;
    int rc;
    uint32_t i;
    const uint8_t* s;
    if (g >= le_) {
        *ev |= LE_EV_BELL;
        return 0;
    }
    for (i = 0; i < count && p < le_; i++)
        p = le_fwd_char(e, p);
    cap = (p - g) * 12 + 16;
    u = (uint8_t*)le_alloc(e, NULL, cap);
    if (!u)
        return LE_E_NOMEM;
    for (a = g; a < p;) {
        size_t av;
        s = le_at(e, a, &av);
        l = le_next_len(e, s, av);
        if (l == 1 && s[0] >= 'a' && s[0] <= 'z')
            u[o++] = (uint8_t)(s[0] - 32);
        else if (l == 1 && s[0] >= 'A' && s[0] <= 'Z')
            u[o++] = (uint8_t)(s[0] + 32);
        else {
            memcpy(u + o, s, l);
            o += l;
        }
        a += l;
    }
    rc = le_edit(e, g, p - g, u, o, 0, 1);
    le_free_buf(e, u, cap, e->secure);
    if (rc)
        return rc;
    *ev |= LE_EV_CHANGED;
    return vi_clamp(e);
}

static int replace_chars(le_t* e, const uint8_t* t, size_t nt, uint32_t count, unsigned* ev)
{
    size_t g = e->gap, le_ = le_line_end(e, g), p = g, total;
    uint8_t* u;
    uint32_t i;
    int rc;
    for (i = 0; i < count; i++) {
        if (p >= le_) {
            *ev |= LE_EV_BELL;
            return 0;
        }
        p = le_fwd_char(e, p);
    }
    total = nt * count;
    u = (uint8_t*)le_alloc(e, NULL, total ? total : 1);
    if (!u)
        return LE_E_NOMEM;
    for (i = 0; i < count; i++)
        memcpy(u + i * nt, t, nt);
    if (le_len(e) - (p - g) + total > e->c.max_bytes) {
        le_free_buf(e, u, total ? total : 1, e->secure);
        *ev |= LE_EV_BELL;
        return 0;
    }
    rc = le_edit(e, g, p - g, u, total, 0, 1);
    le_free_buf(e, u, total ? total : 1, e->secure);
    if (rc)
        return rc;
    *ev |= LE_EV_CHANGED;
    return le_move_cursor(e, le_left_start(e, e->gap));
}

static int motion(le_t* e, uint32_t b, uint32_t count, int op, size_t* dest, int* incl)
{
    size_t g = e->gap, p = g, ls = le_line_start(e, g), le_ = le_line_end(e, g), q;
    uint32_t i;
    *incl = 0;
    switch (b) {
    case 'h':
    case KB_LEFT:
    case KB_BACKSPACE:
        for (i = 0; i < count && p > ls; i++)
            p = le_left_start(e, p);
        break;
    case 'l':
    case KB_RIGHT:
    case ' ':
        for (i = 0; i < count; i++) {
            q = le_fwd_char(e, p);
            if (q > le_ || (!op && q >= le_))
                break;
            p = q;
        }
        break;
    case '0':
    case KB_HOME:
        p = ls;
        break;
    case '^':
        p = first_nonblank(e, ls);
        break;
    case '$':
    case KB_END:
        p = le_;
        *incl = 0;
        if (!op && p > ls)
            p = le_left_start(e, p);
        break;
    case 'w':
    case 'W':
        for (i = 0; i < count; i++)
            p = le_fwd_word(e, p, b == 'W' ? 1 : 2, 0);
        break;
    case 'e':
    case 'E':
        for (i = 0; i < count; i++)
            p = le_fwd_word(e, p, b == 'E' ? 1 : 2, 1);
        *incl = 1;
        break;
    case 'b':
    case 'B':
        for (i = 0; i < count; i++)
            p = le_back_word(e, p, b == 'B' ? 1 : 2);
        break;
    default:
        return 0;
    }
    *dest = p;
    return 1;
}

static int finish_motion(le_t* e, int op, size_t dest, int incl, unsigned* ev)
{
    size_t g = e->gap;
    if (!op) {
        if (dest == g)
            *ev |= LE_EV_BELL;
        else
            return le_move_cursor(e, dest);
        return 0;
    }
    if (dest >= g) {
        size_t to = dest;
        if (incl && dest < le_len(e))
            to = le_fwd_char(e, dest);
        return apply_op(e, op, g, to, ev);
    }
    return apply_op(e, op, dest, g, ev);
}

int le_vi_key(le_t* e, const le_keyspec* k, unsigned* ev)
{
    uint32_t b = k->base, mods = k->mods, count;
    int rc = 0, op = (int)e->vi_op, ch = 0, incl = 0;
    size_t dest = 0, g = e->gap;
    e->this_cmd = C_NONE;
    if (mods == MOD_C) {
        if (b == 'h') {
            b = KB_BACKSPACE;
            mods = 0;
        } else if (b == 'm' || b == 'j') {
            b = KB_ENTER;
            mods = 0;
        }
    }
    if (mods == 0 && b < 0x80 && b >= 0x20)
        ch = (int)b;
    count = e->vi_count ? e->vi_count : 1;
    if (e->vi_opcount)
        count *= e->vi_opcount;
    if (count > 100000)
        count = 100000;
    if (e->vi_wait) {
        int w = e->vi_wait;
        e->vi_wait = 0;
        if (mods || !k->ntext) {
            e->vi_count = e->vi_op = e->vi_opcount = 0;
            *ev |= LE_EV_BELL;
            return 0;
        }
        e->vi_count = e->vi_op = e->vi_opcount = 0;
        if (w == 'r')
            return replace_chars(e, k->text, k->ntext, count, ev);
        e->vi_ft = (uint32_t)w;
        memcpy(&e->vi_fc, k->text, k->ntext < 4 ? k->ntext : 4);
        if (k->ntext > 4)
            e->vi_ft = 0;
        if (find_char(e, w, k->text, k->ntext, count, &dest))
            return finish_motion(e, op, dest, w == 'f' || w == 't', ev);
        *ev |= LE_EV_BELL;
        return 0;
    }
    if (mods == 0 && b >= '1' && b <= '9') {
        e->vi_count = e->vi_count * 10 + (b - '0');
        if (e->vi_count > 99999)
            e->vi_count = 99999;
        return 0;
    }
    if (mods == 0 && b == '0' && e->vi_count) {
        e->vi_count *= 10;
        return 0;
    }
    if (mods == 0 && b == KB_ESC) {
        e->vi_count = e->vi_op = e->vi_opcount = 0;
        return 0;
    }
    if (ch == 'd' || ch == 'c' || ch == 'y') {
        if (op == ch) {
            e->vi_count = e->vi_op = e->vi_opcount = 0;
            return line_op(e, op, ev);
        }
        if (op) {
            e->vi_count = e->vi_op = e->vi_opcount = 0;
            *ev |= LE_EV_BELL;
            return 0;
        }
        e->vi_op = (uint32_t)ch;
        e->vi_opcount = e->vi_count;
        e->vi_count = 0;
        return 0;
    }
    if (ch == 'f' || ch == 'F' || ch == 't' || ch == 'T') {
        e->vi_wait = (uint8_t)ch;
        return 0;
    }
    if ((ch == ';' || ch == ',') && e->vi_ft) {
        int t = (int)e->vi_ft;
        uint8_t tb[4];
        size_t nt = 0;
        memcpy(tb, &e->vi_fc, 4);
        while (nt < 4 && tb[nt])
            nt++;
        if (ch == ',')
            t = t == 'f' ? 'F' : t == 'F' ? 'f' : t == 't' ? 'T' : 't';
        e->vi_count = e->vi_op = e->vi_opcount = 0;
        if (nt && find_char(e, t, tb, nt, count, &dest))
            return finish_motion(e, op, dest, t == 'f' || t == 't', ev);
        *ev |= LE_EV_BELL;
        return 0;
    }
    if (op == 'c' && (ch == 'w' || ch == 'W') && g < le_line_end(e, g)) {
        size_t a;
        const uint8_t* s = le_at(e, g, &a);
        if (!le_is_space(s, le_next_len(e, s, a))) {
            size_t p = g;
            uint32_t i;
            for (i = 0; i < count; i++)
                p = le_fwd_word(e, p, ch == 'W' ? 1 : 2, 1);
            e->vi_count = e->vi_op = e->vi_opcount = 0;
            return finish_motion(e, op, p, 1, ev);
        }
    }
    if (motion(e, b, count, op, &dest, &incl)) {
        e->vi_count = e->vi_op = e->vi_opcount = 0;
        rc = finish_motion(e, op, dest, incl, ev);
        if (rc)
            return rc;
        return e->vi_norm ? vi_clamp(e) : 0;
    }
    e->vi_count = e->vi_op = e->vi_opcount = 0;
    if (op) {
        *ev |= LE_EV_BELL;
        return 0;
    }
    if (mods == MOD_C && b == 'r') {
        rc = le_redo(e);
        if (rc == 1)
            *ev |= LE_EV_BELL;
        else if (!rc)
            *ev |= LE_EV_CHANGED;
        return rc < 0 ? rc : vi_clamp(e);
    }
    if (mods == MOD_C && b == 'c') {
        *ev |= LE_EV_CANCEL;
        return 0;
    }
    if (mods == MOD_C && b == 'l') {
        *ev |= LE_EV_CLEAR;
        return 0;
    }
    if (mods == 0 && b == KB_ENTER) {
        *ev |= LE_EV_ACCEPT;
        return 0;
    }
    if (mods == 0 && (b == KB_UP || b == KB_DOWN)) {
        ch = b == KB_UP ? 'k' : 'j';
    }
    switch (ch) {
    case 'k':
    case 'j':
        rc = le_vmove(e, ch == 'j', ev);
        if (rc == 1)
            rc = ch == 'j' ? le_hist_next(e) : le_hist_prev(e);
        if (rc > 0)
            *ev |= (unsigned)rc;
        return rc < 0 ? rc : vi_clamp(e);
    case 'i':
        e->vi_norm = 0;
        return 0;
    case 'a':
        if (g < le_line_end(e, g))
            rc = le_move_cursor(e, le_fwd_char(e, g));
        e->vi_norm = 0;
        return rc;
    case 'I':
        e->vi_norm = 0;
        return le_move_cursor(e, first_nonblank(e, le_line_start(e, g)));
    case 'A':
        e->vi_norm = 0;
        return le_move_cursor(e, le_line_end(e, g));
    case 'o':
    case 'O':
        if (e->c.flags & LE_MULTILINE) {
            size_t at = ch == 'o' ? le_line_end(e, g) : le_line_start(e, g);
            rc = le_move_cursor(e, at);
            if (!rc)
                rc = le_insert_clean(e, (const uint8_t*)"\n", 1, e->c.max_bytes, 0);
            if (rc < 0)
                return rc;
            if (rc > 0)
                *ev |= (unsigned)rc;
            if (ch == 'O')
                rc = le_move_cursor(e, le_left_start(e, e->gap));
            e->vi_norm = 0;
            return rc < 0 ? rc : 0;
        }
        e->vi_norm = 0;
        return le_move_cursor(e, ch == 'o' ? le_line_end(e, g) : first_nonblank(e, le_line_start(e, g)));
    case 'x':
    case 's': {
        size_t to = g;
        uint32_t i;
        for (i = 0; i < count && to < le_line_end(e, g); i++)
            to = le_fwd_char(e, to);
        if (ch == 's')
            e->vi_norm = 0;
        if (to == g) {
            if (ch == 's')
                return 0;
            *ev |= LE_EV_BELL;
            return 0;
        }
        rc = le_kill_range(e, g, to, 1);
        if (rc > 0)
            *ev |= (unsigned)rc;
        return rc < 0 ? rc : e->vi_norm ? vi_clamp(e) : 0;
    }
    case 'X': {
        size_t from = g;
        uint32_t i;
        for (i = 0; i < count && from > le_line_start(e, g); i++)
            from = le_left_start(e, from);
        if (from == g) {
            *ev |= LE_EV_BELL;
            return 0;
        }
        rc = le_kill_range(e, from, g, 0);
        if (rc > 0)
            *ev |= (unsigned)rc;
        return rc < 0 ? rc : 0;
    }
    case 'D':
    case 'C':
        rc = le_kill_range(e, g, le_line_end(e, g), 1);
        if (ch == 'C')
            e->vi_norm = 0;
        if (rc > 0)
            *ev |= (unsigned)rc;
        return rc < 0 ? rc : ch == 'D' ? vi_clamp(e) : 0;
    case 'S':
        return line_op(e, 'c', ev);
    case 'r':
        e->vi_wait = 'r';
        e->vi_count = count > 1 ? count : 0;
        return 0;
    case '~':
        return toggle_case(e, count, ev);
    case 'p':
    case 'P':
        return put_text(e, ch == 'p', ev);
    case 'u':
        rc = le_undo(e);
        if (rc == 1)
            *ev |= LE_EV_BELL;
        else if (!rc)
            *ev |= LE_EV_CHANGED;
        return rc < 0 ? rc : vi_clamp(e);
    default:
        *ev |= LE_EV_UNBOUND;
        return 0;
    }
}
