#include "le-int.h"

static size_t cell(const le_t* e, const uint8_t* s, size_t a, size_t col, size_t cols, size_t* k)
{
    uint32_t w;
    if (s[0] >= 0x20 && s[0] < 0x7f && (a == 1 || s[1] < 0x80)) {
        *k = 1;
        w = 1;
    } else {
        *k = uw_next(&e->uo, s, a, 0, &w);
    }
    if (e->secure)
        return e->mask_w;
    if (w == UW_W_TAB) {
        size_t t = e->c.tab_width - col % e->c.tab_width;
        return col + t > cols && cols > col ? cols - col : t;
    }
    return w;
}

static int push_row(le_t* e, size_t boff, size_t blen, size_t doff, size_t dlen, size_t width)
{
    le_row_t* r;
    if (le_grow(e, (void**)&e->rows, &e->rows_cap, e->rows_n + 1, sizeof *e->rows))
        return LE_E_NOMEM;
    r = &e->rows[e->rows_n++];
    r->boff = boff;
    r->blen = blen;
    r->doff = doff;
    r->dlen = dlen;
    r->width = width;
    return 0;
}

static int put_disp(le_t* e, const uint8_t* p, size_t n, size_t reps)
{
    size_t need;
    if (!n || !reps)
        return 0;
    need = e->disp_n + n * reps;
    if (le_grow(e, (void**)&e->disp, &e->disp_cap, need, 1))
        return LE_E_NOMEM;
    while (reps--) {
        memcpy(e->disp + e->disp_n, p, n);
        e->disp_n += n;
    }
    return 0;
}

int le_layout(le_t* e, size_t cols, size_t prompt_w, int text)
{
    size_t len = le_len(e), b = 0, col = prompt_w, rb = 0, rd = 0, rc0 = prompt_w, acc = 0, cur_b = e->gap;
    size_t brk_b = 0, brk_d = 0, brk_col = 0, k, w, a, cr = 0, cc = 0;
    int brk_ok = 0, cur_set = 0, word = (e->c.flags & LE_WORD_WRAP) != 0, rc;
    const uint8_t* s;
    e->rows_n = 0;
    e->disp_n = 0;
    while (b < len) {
        s = le_at(e, b, &a);
        if (s[0] == '\n') {
            if (b == cur_b) {
                if (col >= cols) {
                    rc = push_row(e, rb, b - rb, rd, e->disp_n - rd, col - rc0);
                    if (rc)
                        return rc;
                    rb = b;
                    rd = e->disp_n;
                    col = rc0 = 0;
                }
                cr = e->rows_n;
                cc = col;
                cur_set = 1;
            }
            rc = push_row(e, rb, b - rb, rd, e->disp_n - rd, col - rc0);
            if (rc)
                return rc;
            b++;
            rb = b;
            rd = e->disp_n;
            col = rc0 = 0;
            brk_ok = 0;
            continue;
        }
        w = cell(e, s, a, col, cols, &k);
        if (le_poll(e, &acc, k + 1))
            return LE_E_INTR;
        while (w && col + w > cols && (b > rb || col > 0)) {
            if (word && brk_ok && brk_b > rb) {
                rc = push_row(e, rb, brk_b - rb, rd, brk_d - rd, brk_col - rc0);
                if (rc)
                    return rc;
                if (cur_set && cr == e->rows_n - 1 && cur_b >= brk_b) {
                    cr = e->rows_n;
                    cc -= brk_col;
                }
                rb = brk_b;
                rd = brk_d;
                col -= brk_col;
                rc0 = 0;
                brk_ok = 0;
            } else {
                rc = push_row(e, rb, b - rb, rd, e->disp_n - rd, col - rc0);
                if (rc)
                    return rc;
                rb = b;
                rd = e->disp_n;
                col = rc0 = 0;
                brk_ok = 0;
            }
            w = cell(e, s, a, col, cols, &k);
        }
        if (b == cur_b) {
            if (col >= cols) {
                rc = push_row(e, rb, b - rb, rd, e->disp_n - rd, col - rc0);
                if (rc)
                    return rc;
                rb = b;
                rd = e->disp_n;
                col = rc0 = 0;
                brk_ok = 0;
                w = cell(e, s, a, col, cols, &k);
            }
            cr = e->rows_n;
            cc = col;
            cur_set = 1;
        }
        if (text) {
            if (e->secure)
                rc = put_disp(e, e->mask, e->mask_len, 1);
            else if (s[0] == '\t')
                rc = put_disp(e, (const uint8_t*)"        ", 1, w);
            else
                rc = put_disp(e, s, k, 1);
            if (rc)
                return rc;
        }
        col += w;
        b += k;
        if (word && le_is_space(s, k)) {
            brk_b = b;
            brk_d = e->disp_n;
            brk_col = col;
            brk_ok = 1;
        }
    }
    rc = push_row(e, rb, len - rb, rd, e->disp_n - rd, col - rc0);
    if (rc)
        return rc;
    if (!cur_set) {
        cr = e->rows_n - 1;
        cc = col;
        if (col >= cols) {
            rc = push_row(e, len, 0, e->disp_n, 0, 0);
            if (rc)
                return rc;
            cr = e->rows_n - 1;
            cc = 0;
        }
    }
    e->cur_row = cr;
    e->cur_col = cc;
    return 0;
}

int le_vmove(le_t* e, int down, unsigned* ev)
{
    size_t cols = e->cols ? e->cols : SIZE_MAX / 4, t, off, end, col, k, w, a, last, len = le_len(e);
    const le_row_t* r;
    const uint8_t* s;
    int rc = le_layout(e, cols, e->prompt_w, 0);
    if (rc)
        return rc;
    if (!e->goal_ok) {
        e->goal = e->cur_col;
        e->goal_ok = 1;
    }
    if (down ? e->cur_row + 1 >= e->rows_n : e->cur_row == 0)
        return 1;
    t = down ? e->cur_row + 1 : e->cur_row - 1;
    r = &e->rows[t];
    off = r->boff;
    end = r->boff + r->blen;
    col = t == 0 ? e->prompt_w : 0;
    last = off;
    while (off < end) {
        s = le_at(e, off, &a);
        w = cell(e, s, a, col, cols, &k);
        if (col + w > e->goal)
            break;
        col += w;
        last = off;
        off += k;
    }
    if (off >= end && end < len && end > r->boff && t + 1 < e->rows_n && e->rows[t + 1].boff == end)
        off = last;
    (void)ev;
    return le_move_cursor(e, off);
}

int le_render(le_t* e, size_t cols, size_t prompt_w, le_view_t* v)
{
    int rc;
    if (e->busy || cols < 1 || cols > ((size_t)1 << 24))
        return LE_E_ARG;
    if (prompt_w >= cols)
        prompt_w = cols - 1;
    e->cols = cols;
    e->prompt_w = prompt_w;
    rc = le_layout(e, cols, prompt_w, 1);
    if (rc)
        return rc;
    memset(v, 0, sizeof *v);
    v->text = e->disp ? e->disp : (const uint8_t*)"";
    v->text_len = e->disp_n;
    v->rows = e->rows;
    v->nrows = e->rows_n;
    v->cursor_row = e->cur_row;
    v->cursor_col = e->cur_col;
    v->ncand = e->c_shown ? e->cl_n : 0;
    v->cand_index = e->c_menu ? e->c_idx : SIZE_MAX;
    v->search = e->s_on;
    v->search_back = e->s_back;
    v->search_failing = e->s_fail;
    v->query = e->sq ? e->sq : (const uint8_t*)"";
    v->query_len = e->sq_n;
    v->vi_normal = e->vi_norm;
    return 0;
}

const uint8_t* le_cand(const le_t* e, size_t i, size_t* n)
{
    size_t from;
    if (!e->c_shown || i >= e->cl_n)
        return NULL;
    from = i ? e->cl[i - 1] : 0;
    *n = e->cl[i] - from;
    return e->cb + from;
}
