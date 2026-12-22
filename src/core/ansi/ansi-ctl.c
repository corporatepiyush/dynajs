#include "ansi-internal.h"

static ptrdiff_t csi_num(char* out, size_t cap, int v, int lo, int hi, char fin)
{
    aw_t w;
    if (v < lo || v > hi)
        return ANSI_E_RANGE;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b[");
    aw_u(&w, (unsigned)v);
    aw_c(&w, fin);
    return aw_done(&w);
}

ptrdiff_t ansi_cursor_to(char* out, size_t cap, int row, int col)
{
    aw_t w;
    if (row < 1 || row > ANSI_COORD_MAX || col < 1 || col > ANSI_COORD_MAX)
        return ANSI_E_RANGE;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b[");
    aw_u(&w, (unsigned)row);
    aw_c(&w, ';');
    aw_u(&w, (unsigned)col);
    aw_c(&w, 'H');
    return aw_done(&w);
}

ptrdiff_t ansi_cursor_move(char* out, size_t cap, int dir, int n)
{
    if (dir != ANSI_UP && dir != ANSI_DOWN && dir != ANSI_FORWARD && dir != ANSI_BACK)
        return ANSI_E_RANGE;
    if (n == 0)
        return 0;
    return csi_num(out, cap, n, 1, ANSI_COORD_MAX, (char)dir);
}

ptrdiff_t ansi_cursor_col(char* out, size_t cap, int col)
{
    return csi_num(out, cap, col, 1, ANSI_COORD_MAX, 'G');
}

ptrdiff_t ansi_cursor_save(char* out, size_t cap)
{
    aw_t w;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b" "7");
    return aw_done(&w);
}

ptrdiff_t ansi_cursor_restore(char* out, size_t cap)
{
    aw_t w;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b" "8");
    return aw_done(&w);
}

ptrdiff_t ansi_cursor_shape(char* out, size_t cap, int shape)
{
    aw_t w;
    if (shape < 0 || shape > 6)
        return ANSI_E_RANGE;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b[");
    aw_u(&w, (unsigned)shape);
    aw_str(&w, " q");
    return aw_done(&w);
}

ptrdiff_t ansi_erase_display(char* out, size_t cap, int mode)
{
    return csi_num(out, cap, mode, 0, 3, 'J');
}

ptrdiff_t ansi_erase_line(char* out, size_t cap, int mode)
{
    return csi_num(out, cap, mode, 0, 2, 'K');
}

ptrdiff_t ansi_erase_chars(char* out, size_t cap, int n)
{
    return csi_num(out, cap, n, 1, ANSI_COORD_MAX, 'X');
}

ptrdiff_t ansi_scroll(char* out, size_t cap, int n)
{
    if (n == 0)
        return 0;
    if (n < -ANSI_COORD_MAX || n > ANSI_COORD_MAX)
        return ANSI_E_RANGE;
    return n > 0 ? csi_num(out, cap, n, 1, ANSI_COORD_MAX, 'S') : csi_num(out, cap, -n, 1, ANSI_COORD_MAX, 'T');
}

ptrdiff_t ansi_scroll_region(char* out, size_t cap, int top, int bottom)
{
    aw_t w;
    aw_init(&w, out, cap);
    if (top == 0 && bottom == 0) {
        aw_str(&w, "\x1b[r");
        return aw_done(&w);
    }
    if (top < 1 || bottom > ANSI_COORD_MAX || top >= bottom)
        return ANSI_E_RANGE;
    aw_str(&w, "\x1b[");
    aw_u(&w, (unsigned)top);
    aw_c(&w, ';');
    aw_u(&w, (unsigned)bottom);
    aw_c(&w, 'r');
    return aw_done(&w);
}

ptrdiff_t ansi_mode(char* out, size_t cap, int mode, int on, int priv)
{
    aw_t w;
    if (mode < 1 || mode > 9999)
        return ANSI_E_RANGE;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b[");
    if (priv)
        aw_c(&w, '?');
    aw_u(&w, (unsigned)mode);
    aw_c(&w, on ? 'h' : 'l');
    return aw_done(&w);
}

ptrdiff_t ansi_soft_reset(char* out, size_t cap)
{
    aw_t w;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b[!p");
    return aw_done(&w);
}
