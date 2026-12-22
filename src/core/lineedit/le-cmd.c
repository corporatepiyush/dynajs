#include "le-int.h"

#define KB_CLUSTER 0x1FFFFFu

typedef struct {
    uint32_t mods, base;
    uint8_t cmd;
} defkey;

static const struct {
    const char* name;
    uint8_t cmd;
} cmd_names[] = {
    { "accept-line", C_ENTER },
    { "newline-or-accept", C_ENTER_ALT },
    { "cancel", C_CANCEL },
    { "delete-char-or-eof", C_EOF_OR_DELETE },
    { "beginning-of-line", C_BOL },
    { "end-of-line", C_EOL },
    { "forward-char", C_FWD_CHAR },
    { "backward-char", C_BACK_CHAR },
    { "forward-word", C_FWD_WORD },
    { "backward-word", C_BACK_WORD },
    { "up-line-or-history", C_PREV_LINE },
    { "down-line-or-history", C_NEXT_LINE },
    { "beginning-of-history", C_HIST_FIRST },
    { "end-of-history", C_HIST_LAST },
    { "history-search-backward", C_HSEARCH_BACK },
    { "history-search-forward", C_HSEARCH_FWD },
    { "reverse-search-history", C_ISEARCH_BACK },
    { "forward-search-history", C_ISEARCH_FWD },
    { "delete-char", C_DEL_CHAR },
    { "backward-delete-char", C_BACK_DEL_CHAR },
    { "kill-line", C_KILL_LINE },
    { "unix-line-discard", C_KILL_BACK_LINE },
    { "unix-word-rubout", C_WORD_RUBOUT },
    { "kill-word", C_KILL_WORD },
    { "backward-kill-word", C_BACK_KILL_WORD },
    { "yank", C_YANK },
    { "yank-pop", C_YANK_POP },
    { "transpose-chars", C_TRANSPOSE_CHARS },
    { "transpose-words", C_TRANSPOSE_WORDS },
    { "upcase-word", C_UPCASE },
    { "downcase-word", C_DOWNCASE },
    { "capitalize-word", C_CAPITALIZE },
    { "undo", C_UNDO },
    { "redo", C_REDO },
    { "insert-newline", C_NEWLINE },
    { "complete", C_COMPLETE },
    { "menu-complete", C_MENU },
    { "menu-complete-backward", C_MENU_BACK },
    { "clear-screen", C_CLEAR },
    { "abort", C_ABORT },
};

static const defkey defkeys[] = {
    { MOD_C, 'a', C_BOL },
    { 0, KB_HOME, C_BOL },
    { MOD_C, 'e', C_EOL },
    { 0, KB_END, C_EOL },
    { MOD_C, 'f', C_FWD_CHAR },
    { 0, KB_RIGHT, C_FWD_CHAR },
    { MOD_C, 'b', C_BACK_CHAR },
    { 0, KB_LEFT, C_BACK_CHAR },
    { MOD_M, 'f', C_FWD_WORD },
    { MOD_C, KB_RIGHT, C_FWD_WORD },
    { MOD_M, KB_RIGHT, C_FWD_WORD },
    { MOD_M, 'b', C_BACK_WORD },
    { MOD_C, KB_LEFT, C_BACK_WORD },
    { MOD_M, KB_LEFT, C_BACK_WORD },
    { MOD_C, 'p', C_PREV_LINE },
    { 0, KB_UP, C_PREV_LINE },
    { MOD_C, 'n', C_NEXT_LINE },
    { 0, KB_DOWN, C_NEXT_LINE },
    { MOD_M, '<', C_HIST_FIRST },
    { 0, KB_PAGEUP, C_HIST_FIRST },
    { MOD_M, '>', C_HIST_LAST },
    { 0, KB_PAGEDOWN, C_HIST_LAST },
    { MOD_M, 'p', C_HSEARCH_BACK },
    { MOD_M, 'n', C_HSEARCH_FWD },
    { MOD_C, 'r', C_ISEARCH_BACK },
    { MOD_C, 's', C_ISEARCH_FWD },
    { MOD_C, 'd', C_EOF_OR_DELETE },
    { 0, KB_DELETE, C_DEL_CHAR },
    { MOD_C, 'h', C_BACK_DEL_CHAR },
    { 0, KB_BACKSPACE, C_BACK_DEL_CHAR },
    { MOD_C, 'k', C_KILL_LINE },
    { MOD_C, 'u', C_KILL_BACK_LINE },
    { MOD_C, 'w', C_WORD_RUBOUT },
    { MOD_M, 'd', C_KILL_WORD },
    { MOD_C, KB_DELETE, C_KILL_WORD },
    { MOD_M, KB_DELETE, C_KILL_WORD },
    { MOD_M, KB_BACKSPACE, C_BACK_KILL_WORD },
    { MOD_C, KB_BACKSPACE, C_BACK_KILL_WORD },
    { MOD_M | MOD_C, 'h', C_BACK_KILL_WORD },
    { MOD_C, 'y', C_YANK },
    { MOD_M, 'y', C_YANK_POP },
    { MOD_C, 't', C_TRANSPOSE_CHARS },
    { MOD_M, 't', C_TRANSPOSE_WORDS },
    { MOD_M, 'u', C_UPCASE },
    { MOD_M, 'l', C_DOWNCASE },
    { MOD_M, 'c', C_CAPITALIZE },
    { MOD_C, '_', C_UNDO },
    { MOD_C, '/', C_UNDO },
    { MOD_M, '_', C_REDO },
    { 0, KB_ENTER, C_ENTER },
    { MOD_C, 'm', C_ENTER },
    { MOD_C, 'j', C_ENTER_ALT },
    { MOD_S, KB_ENTER, C_ENTER_ALT },
    { MOD_M, KB_ENTER, C_ENTER_ALT },
    { 0, KB_TAB, C_COMPLETE },
    { MOD_C, 'i', C_COMPLETE },
    { MOD_S, KB_TAB, C_MENU_BACK },
    { MOD_C, 'l', C_CLEAR },
    { MOD_C, 'c', C_CANCEL },
    { MOD_C, 'g', C_ABORT },
    { 0, KB_ESC, C_PREFIX_ESC },
    { MOD_C, 'x', C_PREFIX_CX },
};

static const char* const key_names[] = { "space", "enter", "tab", "backspace", "delete", "esc", "left", "right", "up", "down", "home", "end", "pageup", "pagedown", "insert" };

int le_cmd_by_name(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < sizeof cmd_names / sizeof cmd_names[0]; i++)
        if (strlen(cmd_names[i].name) == n && !memcmp(cmd_names[i].name, s, n))
            return cmd_names[i].cmd;
    return -1;
}

int le_parse_key(const char* s, size_t n, le_keyspec* k)
{
    size_t i = 0, l, rn;
    uint32_t cp, mods = 0, m;
    const uw_opts e0 = { .ambiguous = 1, .tab = 8, .multiline = 1 };
    const uint8_t* r;
    memset(k, 0, sizeof *k);
    if (!n || n > LE_KEY_NAME_MAX)
        return LE_E_ARG;
    while (n - i >= 3 && s[i + 1] == '-' && (s[i] == 'C' || s[i] == 'M' || s[i] == 'S')) {
        m = s[i] == 'C' ? MOD_C : s[i] == 'M' ? MOD_M : MOD_S;
        if (mods & m)
            return LE_E_ARG;
        mods |= m;
        i += 2;
    }
    r = (const uint8_t*)s + i;
    rn = n - i;
    for (l = 0; l < sizeof key_names / sizeof key_names[0]; l++)
        if (strlen(key_names[l]) == rn && !memcmp(key_names[l], r, rn)) {
            k->base = l == 0 ? ' ' : KB_SPACE + (uint32_t)l;
            k->mods = mods;
            if (l == 0) {
                k->text[0] = ' ';
                k->ntext = 1;
            }
            return 0;
        }
    if (rn >= 2 && r[0] == 'f' && r[1] >= '1' && r[1] <= '9' && (rn == 2 || (rn == 3 && r[1] == '1' && r[2] >= '0' && r[2] <= '2'))) {
        k->base = KB_FN;
        k->mods = mods;
        return 0;
    }
    cp = uw_decode(r, rn, &l);
    if (cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp <= 0x9f) || (cp == 0xFFFD && !(l == 3 && r[0] == 0xEF && r[1] == 0xBF && r[2] == 0xBD)))
        return LE_E_ARG;
    if (l != rn) {
        uint32_t w;
        size_t en = uw_next(&e0, r, rn, 0, &w);
        if (en != rn || mods)
            return LE_E_ARG;
        cp = KB_CLUSTER;
    }
    if ((mods & MOD_C) && cp >= 0x41 && cp <= 0x5a)
        cp += 32;
    k->mods = mods;
    k->base = cp;
    if (!mods) {
        memcpy(k->text, r, rn);
        k->ntext = rn;
    } else if (mods == MOD_S && cp >= 0x61 && cp <= 0x7a) {
        k->mods = 0;
        k->base = cp - 32;
        k->text[0] = (uint8_t)(cp - 32);
        k->ntext = 1;
    }
    return 0;
}

static int lookup(const le_t* e, uint32_t mods, uint32_t base)
{
    size_t i;
    for (i = 0; i < e->bind_n; i++)
        if (e->bind[i].mods == mods && e->bind[i].base == base)
            return e->bind[i].cmd;
    for (i = 0; i < sizeof defkeys / sizeof defkeys[0]; i++)
        if (defkeys[i].mods == mods && defkeys[i].base == base)
            return defkeys[i].cmd;
    return C_NONE;
}

int le_bind(le_t* e, const char* key, size_t nkey, const char* cmd, size_t ncmd)
{
    le_keyspec k;
    int c, rc;
    size_t i;
    if (e->busy)
        return LE_E_ARG;
    rc = le_parse_key(key, nkey, &k);
    if (rc)
        return rc;
    c = ncmd ? le_cmd_by_name(cmd, ncmd) : C_NONE;
    if (c < 0)
        return LE_E_ARG;
    for (i = 0; i < e->bind_n; i++)
        if (e->bind[i].mods == k.mods && e->bind[i].base == k.base) {
            e->bind[i].cmd = (uint8_t)c;
            return 0;
        }
    if (e->bind_n >= 256)
        return LE_E_ARG;
    {
        le_bindent* nb = (le_bindent*)le_alloc(e, e->bind, (e->bind_n + 1) * sizeof *nb);
        if (!nb)
            return LE_E_NOMEM;
        e->bind = nb;
    }
    e->bind[e->bind_n].mods = k.mods;
    e->bind[e->bind_n].base = k.base;
    e->bind[e->bind_n].cmd = (uint8_t)c;
    e->bind_n++;
    return 0;
}

int le_kill_range(le_t* e, size_t from, size_t to, int forward)
{
    uint8_t* t;
    size_t n;
    int rc, app;
    if (to <= from)
        return (int)LE_EV_BELL;
    app = e->last_cmd == C_KILL_LINE || e->last_cmd == C_KILL_BACK_LINE || e->last_cmd == C_WORD_RUBOUT || e->last_cmd == C_KILL_WORD || e->last_cmd == C_BACK_KILL_WORD;
    if (!e->secure && e->c.kill_max) {
        t = le_dup_range(e, from, to, &n);
        if (!t)
            return LE_E_NOMEM;
        rc = le_kill_push(e, t, n, forward, app);
        le_free_buf(e, t, n ? n : 1, 1);
        if (rc)
            return rc;
    }
    rc = le_edit(e, from, to - from, NULL, 0, 0, 1);
    return rc ? rc : (int)LE_EV_CHANGED;
}

int le_transpose_chars(le_t* e)
{
    size_t len = le_len(e), p = e->gap, s1, p2;
    uint8_t* t;
    size_t n1, n2;
    int rc;
    if (len < 2 || !p)
        return (int)LE_EV_BELL;
    if (p == len)
        p = le_left_start(e, p);
    if (!p)
        return (int)LE_EV_BELL;
    s1 = le_left_start(e, p);
    p2 = le_fwd_char(e, p);
    if (p2 == p)
        return (int)LE_EV_BELL;
    n1 = p - s1;
    n2 = p2 - p;
    t = le_dup_range(e, s1, p2, &n1);
    if (!t)
        return LE_E_NOMEM;
    {
        uint8_t* u = (uint8_t*)le_alloc(e, NULL, n1);
        if (!u) {
            le_free_buf(e, t, n1, e->secure);
            return LE_E_NOMEM;
        }
        memcpy(u, t + (p - s1), n2);
        memcpy(u + n2, t, p - s1);
        rc = le_edit(e, s1, n1, u, n1, 0, 1);
        le_free_buf(e, u, n1, e->secure);
    }
    le_free_buf(e, t, n1, e->secure);
    return rc ? rc : (int)LE_EV_CHANGED;
}

int le_transpose_words(le_t* e)
{
    size_t g = e->gap, e2 = le_fwd_word(e, g, 0, 0), s2, e1, s1, tmp, n, a;
    uint8_t *t, *u;
    int rc;
    const uint8_t* s;
    size_t l;
    if (e2 == g)
        e2 = g;
    le_gap_to(e, e2);
    s2 = le_back_word(e, e2, 0);
    tmp = s2;
    while (tmp > 0) {
        size_t st = le_prev_start(e, e->b, tmp);
        s = le_at(e, st, &a);
        l = le_next_len(e, s, a);
        if (le_class(e, s, l, 0) == 2)
            break;
        tmp = st;
    }
    e1 = tmp;
    if (!e1 || s2 == e2) {
        le_gap_to(e, g);
        le_fix_junction(e);
        return (int)LE_EV_BELL;
    }
    s1 = le_back_word(e, e1, 0);
    t = le_dup_range(e, s1, e2, &n);
    if (!t) {
        le_gap_to(e, g);
        return LE_E_NOMEM;
    }
    u = (uint8_t*)le_alloc(e, NULL, n);
    if (!u) {
        le_free_buf(e, t, n, e->secure);
        le_gap_to(e, g);
        return LE_E_NOMEM;
    }
    memcpy(u, t + (s2 - s1), e2 - s2);
    memcpy(u + (e2 - s2), t + (e1 - s1), s2 - e1);
    memcpy(u + (e2 - s2) + (s2 - e1), t, e1 - s1);
    le_gap_to(e, g);
    rc = le_edit(e, s1, n, u, n, 0, 1);
    le_free_buf(e, u, n, e->secure);
    le_free_buf(e, t, n, e->secure);
    return rc ? rc : (int)LE_EV_CHANGED;
}

static size_t case_cp(le_t* e, uint32_t cp, int up, uint32_t out[3])
{
    if (cp < 0x80) {
        out[0] = up ? (cp >= 'a' && cp <= 'z' ? cp - 32 : cp) : (cp >= 'A' && cp <= 'Z' ? cp + 32 : cp);
        return 1;
    }
    if (e->c.casefn) {
        size_t c = e->c.casefn(e->c.case_ud, cp, up ? 0 : 1, out);
        if (c >= 1 && c <= 3)
            return c;
    }
    out[0] = cp;
    return 1;
}

static size_t enc_cp(uint32_t cp, uint8_t* o)
{
    if (cp < 0x80) {
        o[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (uint8_t)(0xC0 | (cp >> 6));
        o[1] = (uint8_t)(0x80 | (cp & 63));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (uint8_t)(0xE0 | (cp >> 12));
        o[1] = (uint8_t)(0x80 | ((cp >> 6) & 63));
        o[2] = (uint8_t)(0x80 | (cp & 63));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | (cp >> 18));
    o[1] = (uint8_t)(0x80 | ((cp >> 12) & 63));
    o[2] = (uint8_t)(0x80 | ((cp >> 6) & 63));
    o[3] = (uint8_t)(0x80 | (cp & 63));
    return 4;
}

int le_case_word(le_t* e, int mode)
{
    size_t g = e->gap, to = le_fwd_word(e, g, 0, 0), n, i = 0, o = 0, l, k;
    uint8_t* t;
    uint8_t* u;
    int first = 1, rc;
    uint32_t cp, out[3];
    if (to == g)
        return (int)LE_EV_BELL;
    t = le_dup_range(e, g, to, &n);
    if (!t)
        return LE_E_NOMEM;
    u = (uint8_t*)le_alloc(e, NULL, n * 12 + 16);
    if (!u) {
        le_free_buf(e, t, n, e->secure);
        return LE_E_NOMEM;
    }
    while (i < n) {
        cp = uw_decode(t + i, n - i, &l);
        if (mode == 2) {
            int word = le_class(e, t + i, n - i, 0) == 2;
            if (word && first) {
                k = case_cp(e, cp, 1, out);
                first = 0;
            } else if (word) {
                k = case_cp(e, cp, 0, out);
            } else {
                out[0] = cp;
                k = 1;
            }
        } else
            k = case_cp(e, cp, mode == 0, out);
        {
            size_t j;
            for (j = 0; j < k; j++)
                o += enc_cp(out[j], u + o);
        }
        i += l;
    }
    rc = o == n && !memcmp(t, u, n) ? 0 : le_edit(e, g, n, u, o, 0, 1);
    if (!rc && o == n)
        le_move_cursor(e, to);
    le_free_buf(e, u, n * 12 + 16, e->secure);
    le_free_buf(e, t, n, e->secure);
    return rc ? rc : (int)LE_EV_CHANGED;
}

static int do_enter(le_t* e, int alt, unsigned* ev)
{
    int nl = (e->c.flags & LE_MULTILINE) != 0 && (((e->c.flags & LE_ENTER_NEWLINE) != 0) != (alt != 0));
    int rc;
    if (!nl) {
        *ev |= LE_EV_ACCEPT;
        return 0;
    }
    rc = le_insert_raw(e, (const uint8_t*)"\n", 1, e->c.max_bytes, 0);
    if (rc > 0)
        *ev |= (unsigned)rc;
    return rc < 0 ? rc : 0;
}

static int do_move(le_t* e, size_t to, unsigned* ev, int edge)
{
    if (edge) {
        *ev |= LE_EV_BELL;
        return 0;
    }
    return le_move_cursor(e, to);
}

int le_cmd_run(le_t* e, int cmd, unsigned* ev)
{
    size_t len = le_len(e), g = e->gap, to;
    int rc = 0;
    if (cmd != C_PREV_LINE && cmd != C_NEXT_LINE)
        e->goal_ok = 0;
    e->this_cmd = (uint8_t)cmd;
    switch (cmd) {
    case C_ENTER:
        return do_enter(e, 0, ev);
    case C_ENTER_ALT:
        return do_enter(e, 1, ev);
    case C_CANCEL:
        *ev |= LE_EV_CANCEL;
        return 0;
    case C_EOF_OR_DELETE:
        if (!len) {
            *ev |= LE_EV_EOF;
            return 0;
        }
        return le_cmd_run(e, C_DEL_CHAR, ev);
    case C_BOL:
        return do_move(e, le_line_start(e, g), ev, 0);
    case C_EOL:
        return do_move(e, le_line_end(e, g), ev, 0);
    case C_FWD_CHAR:
        return do_move(e, le_fwd_char(e, g), ev, g >= len);
    case C_BACK_CHAR:
        return do_move(e, g ? le_left_start(e, g) : 0, ev, !g);
    case C_FWD_WORD:
        return do_move(e, le_fwd_word(e, g, 0, 0), ev, g >= len);
    case C_BACK_WORD:
        return do_move(e, le_back_word(e, g, 0), ev, !g);
    case C_PREV_LINE:
    case C_NEXT_LINE:
        rc = le_vmove(e, cmd == C_NEXT_LINE, ev);
        if (rc == 1)
            rc = cmd == C_NEXT_LINE ? le_hist_next(e) : le_hist_prev(e);
        break;
    case C_HIST_FIRST:
        rc = le_hist_edge(e, 0);
        break;
    case C_HIST_LAST:
        rc = le_hist_edge(e, 1);
        break;
    case C_HSEARCH_BACK:
        rc = le_hist_prefix(e, 1);
        break;
    case C_HSEARCH_FWD:
        rc = le_hist_prefix(e, 0);
        break;
    case C_ISEARCH_BACK:
    case C_ISEARCH_FWD:
        rc = le_search_start(e, cmd == C_ISEARCH_BACK);
        if (rc > 0)
            *ev |= (unsigned)rc;
        return rc < 0 ? rc : 0;
    case C_DEL_CHAR:
        if (g >= len) {
            *ev |= LE_EV_BELL;
            return 0;
        }
        rc = le_edit(e, g, le_fwd_char(e, g) - g, NULL, 0, LE_KIND_DEL, 1);
        if (!rc)
            *ev |= LE_EV_CHANGED;
        return rc;
    case C_BACK_DEL_CHAR:
        if (!g) {
            *ev |= LE_EV_BELL;
            return 0;
        }
        to = le_left_start(e, g);
        rc = le_edit(e, to, g - to, NULL, 0, LE_KIND_BS, 1);
        if (!rc)
            *ev |= LE_EV_CHANGED;
        return rc;
    case C_KILL_LINE:
        to = le_line_end(e, g);
        if (to == g && to < len)
            to = le_fwd_char(e, g);
        rc = le_kill_range(e, g, to, 1);
        break;
    case C_KILL_BACK_LINE:
        to = le_line_start(e, g);
        if (to == g && g > 0)
            to = le_left_start(e, g);
        rc = le_kill_range(e, to, g, 0);
        break;
    case C_WORD_RUBOUT:
        rc = le_kill_range(e, le_back_word(e, g, 1), g, 0);
        break;
    case C_KILL_WORD:
        rc = le_kill_range(e, g, le_fwd_word(e, g, 0, 0), 1);
        break;
    case C_BACK_KILL_WORD:
        rc = le_kill_range(e, le_back_word(e, g, 0), g, 0);
        break;
    case C_YANK:
        rc = le_yank(e);
        if (rc == (int)LE_EV_BELL)
            e->this_cmd = C_NONE;
        break;
    case C_YANK_POP:
        rc = le_yank_pop(e);
        if (rc == (int)LE_EV_BELL)
            e->this_cmd = C_NONE;
        break;
    case C_TRANSPOSE_CHARS:
        rc = le_transpose_chars(e);
        break;
    case C_TRANSPOSE_WORDS:
        rc = le_transpose_words(e);
        break;
    case C_UPCASE:
        rc = le_case_word(e, 0);
        break;
    case C_DOWNCASE:
        rc = le_case_word(e, 1);
        break;
    case C_CAPITALIZE:
        rc = le_case_word(e, 2);
        break;
    case C_UNDO:
        rc = le_undo(e);
        rc = rc == 1 ? (int)LE_EV_BELL : rc ? rc : (int)LE_EV_CHANGED;
        break;
    case C_REDO:
        rc = le_redo(e);
        rc = rc == 1 ? (int)LE_EV_BELL : rc ? rc : (int)LE_EV_CHANGED;
        break;
    case C_NEWLINE:
        if (!(e->c.flags & LE_MULTILINE)) {
            *ev |= LE_EV_BELL;
            return 0;
        }
        rc = le_insert_raw(e, (const uint8_t*)"\n", 1, e->c.max_bytes, 0);
        break;
    case C_COMPLETE:
    case C_MENU:
    case C_MENU_BACK:
        return le_comp_run(e, cmd, ev);
    case C_CLEAR:
        *ev |= LE_EV_CLEAR;
        return 0;
    case C_ABORT:
        if (e->c_shown || e->c_menu) {
            le_comp_reset(e);
            return 0;
        }
        *ev |= LE_EV_BELL;
        return 0;
    case C_PREFIX_ESC:
        if (e->c.flags & LE_VI) {
            e->vi_norm = 1;
            e->vi_count = e->vi_op = 0;
            e->vi_wait = 0;
            if (g)
                return le_move_cursor(e, le_left_start(e, g));
            return 0;
        }
        e->pend = 1;
        return 0;
    case C_PREFIX_CX:
        e->pend = 2;
        return 0;
    case C_NONE:
    case C_SELF:
    case C_VI_NORMAL:
    case C_COUNT:
    default:
        *ev |= LE_EV_UNBOUND;
        return 0;
    }
    if (rc > 0)
        *ev |= (unsigned)rc;
    return rc < 0 ? rc : 0;
}

int le_do_key(le_t* e, const le_keyspec* k, unsigned* ev)
{
    int cmd;
    uint32_t mods = k->mods;
    if (e->pend == 1) {
        e->pend = 0;
        if (k->base == KB_ESC) {
            *ev |= LE_EV_BELL;
            return 0;
        }
        mods |= MOD_M;
        cmd = lookup(e, mods, k->base);
        if (cmd == C_NONE || cmd == C_PREFIX_ESC) {
            *ev |= LE_EV_UNBOUND;
            return 0;
        }
        return le_cmd_run(e, cmd, ev);
    }
    if (e->pend == 2) {
        e->pend = 0;
        if (k->base == 'u' && (mods == 0 || mods == MOD_C))
            return le_cmd_run(e, C_UNDO, ev);
        *ev |= LE_EV_BELL;
        return 0;
    }
    cmd = lookup(e, mods, k->base);
    if (cmd == C_NONE && k->ntext && !(mods & ~MOD_S)) {
        cmd = C_SELF;
    }
    if (e->s_on) {
        int r = le_search_key(e, k, cmd, ev);
        if (r < 0)
            return r;
        if (r == 1)
            return 0;
    }
    if (e->c_shown || e->c_menu) {
        if (cmd != C_COMPLETE && cmd != C_MENU && cmd != C_MENU_BACK)
            le_comp_reset(e);
    }
    if ((e->c.flags & LE_VI) && e->vi_norm)
        return le_vi_key(e, k, ev);
    if (cmd == C_COMPLETE && (e->c.flags & LE_MENU))
        cmd = C_MENU;
    if (cmd == C_SELF) {
        int rc;
        e->this_cmd = C_SELF;
        e->goal_ok = 0;
        rc = le_insert_raw(e, k->text, k->ntext, e->c.max_bytes, LE_KIND_TYPE);
        if (rc > 0)
            *ev |= (unsigned)rc;
        return rc < 0 ? rc : 0;
    }
    return le_cmd_run(e, cmd, ev);
}

int le_key(le_t* e, const char* name, size_t n)
{
    le_keyspec k;
    unsigned ev = 0;
    int rc = le_parse_key(name, n, &k);
    if (rc)
        return rc;
    if (e->busy)
        return LE_E_ARG;
    le_begin(e);
    e->busy = 1;
    rc = le_do_key(e, &k, &ev);
    e->busy = 0;
    return rc < 0 ? rc : (int)ev;
}

void le_comp_reset(le_t* e)
{
    e->c_shown = 0;
    e->c_menu = 0;
    e->cl_n = 0;
    e->cb_n = 0;
    e->c_idx = 0;
    if (e->c_orig) {
        le_free_buf(e, e->c_orig, e->c_orig_n, 1);
        e->c_orig = NULL;
        e->c_orig_n = 0;
    }
}

int le_comp_add(le_comp_t* c, const uint8_t* s, size_t n)
{
    le_t* e = c->e;
    size_t cap, m;
    if (!n || e->cl_n >= LE_CAND_MAX || n > LE_CAND_BYTES_MAX)
        return 1;
    cap = n * 3 + 8;
    if (le_grow(e, (void**)&e->cb, &e->cb_cap, e->cb_n + cap, 1) || le_grow(e, (void**)&e->cl, &e->cl_cap, e->cl_n + 1, sizeof(size_t))) {
        c->nomem = 1;
        return LE_E_NOMEM;
    }
    m = le_sanitize(s, n, 0, e->cb + e->cb_n, cap);
    if (e->cb_n + m > LE_CAND_BYTES_MAX)
        return 1;
    e->cb_n += m;
    e->cl[e->cl_n++] = e->cb_n;
    return 0;
}

void le_comp_replace(le_comp_t* c, size_t nbytes)
{
    c->replace = nbytes;
}

static const uint8_t* cand_at(const le_t* e, size_t i, size_t* n)
{
    size_t from = i ? e->cl[i - 1] : 0;
    *n = e->cl[i] - from;
    return e->cb + from;
}

static int comp_swap(le_t* e, const uint8_t* s, size_t n)
{
    int rc;
    size_t start = e->gap - e->c_ins_n;
    rc = le_edit(e, start, e->c_ins_n, s, n, 0, 1);
    if (rc)
        return rc;
    e->c_ins_n = n;
    return 0;
}

int le_comp_run(le_t* e, int cmd, unsigned* ev)
{
    le_comp_t c;
    size_t nb, na, g = e->gap, start, typed, i, common, n0, cn;
    const uint8_t *pa, *pb, *c0;
    int rc, menu = cmd != C_COMPLETE;
    e->this_cmd = (uint8_t)cmd;
    if (!e->c.complete || e->secure) {
        *ev |= LE_EV_BELL;
        return 0;
    }
    if (menu && e->c_menu && (e->last_cmd == C_MENU || e->last_cmd == C_MENU_BACK) && e->cl_n) {
        size_t total = e->cl_n + 1;
        e->c_idx = cmd == C_MENU_BACK ? (e->c_idx + total - 1) % total : (e->c_idx + 1) % total;
        if (e->c_idx == e->cl_n)
            rc = comp_swap(e, e->c_orig, e->c_orig_n);
        else {
            const uint8_t* p = cand_at(e, e->c_idx, &cn);
            rc = comp_swap(e, p, cn);
        }
        if (!rc)
            *ev |= LE_EV_CHANGED;
        return rc;
    }
    if (!menu && e->last_cmd == C_COMPLETE && e->cl_n > 1 && !e->c_shown) {
        e->c_shown = 1;
        return 0;
    }
    le_comp_reset(e);
    le_parts(e, &pa, &na, &pb, &nb);
    memset(&c, 0, sizeof c);
    c.e = e;
    c.replace = SIZE_MAX;
    e->busy = 2;
    rc = e->c.complete(e->c.complete_ud, pa, na, pb, nb, &c);
    e->busy = 1;
    if (c.nomem) {
        le_comp_reset(e);
        return LE_E_NOMEM;
    }
    if (rc) {
        le_comp_reset(e);
        return LE_E_HOOK;
    }
    if (!e->cl_n) {
        *ev |= LE_EV_BELL;
        return 0;
    }
    if (c.replace == SIZE_MAX) {
        size_t r = g;
        while (r > 0 && e->b[r - 1] != ' ' && e->b[r - 1] != '\t' && e->b[r - 1] != '\n')
            r--;
        c.replace = g - r;
    }
    if (c.replace > g)
        c.replace = g;
    start = g - c.replace;
    while (start < g && (e->b[start] & 0xC0) == 0x80)
        start++;
    typed = g - start;
    c0 = cand_at(e, 0, &n0);
    common = n0;
    for (i = 1; i < e->cl_n; i++) {
        size_t ni, k = 0;
        const uint8_t* ci = cand_at(e, i, &ni);
        while (k < common && k < ni && c0[k] == ci[k])
            k++;
        common = k;
    }
    {
        size_t k = 0;
        while (k < common) {
            size_t l = le_next_len(e, c0 + k, n0 - k);
            if (k + l > common)
                break;
            k += l;
        }
        common = k;
    }
    e->c_orig = (uint8_t*)le_alloc(e, NULL, typed ? typed : 1);
    if (!e->c_orig) {
        le_comp_reset(e);
        return LE_E_NOMEM;
    }
    memcpy(e->c_orig, e->b + start, typed);
    e->c_orig_n = typed;
    e->c_ins_n = typed;
    if (e->cl_n == 1 || menu) {
        if (!(n0 == typed && !memcmp(c0, e->b + start, typed))) {
            le_gap_to(e, g);
            rc = le_edit(e, start, typed, c0, n0, 0, 1);
            if (rc) {
                le_comp_reset(e);
                return rc;
            }
            e->c_ins_n = n0;
            *ev |= LE_EV_CHANGED;
        }
        if (menu && e->cl_n > 1) {
            e->c_menu = 1;
            e->c_shown = 1;
            e->c_idx = 0;
        } else
            le_comp_reset(e);
        return 0;
    }
    if (common > typed) {
        rc = le_edit(e, start, typed, c0, common, 0, 1);
        if (rc) {
            le_comp_reset(e);
            return rc;
        }
        e->c_ins_n = common;
        *ev |= LE_EV_CHANGED;
    } else
        *ev |= LE_EV_BELL;
    return 0;
}
