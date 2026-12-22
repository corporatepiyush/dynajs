#include "../../tests/lib/dyn-fuzzkit.h"
#include "../../tests/term/le-model.h"

#include <sanitizer/allocator_interface.h>

#define MAXIN 1024

static void die(const char* m)
{
    fprintf(stderr, "oracle: %s\n", m);
    abort();
}

static const char* const vkeys[] = { "h", "l", "w", "b", "e", "W", "B", "E", "0", "^", "$", "x", "X", "D", "C", "s", "S", "p", "P", "u", "r", "~", "i", "a", "A", "I", "o", "O", "d", "c", "y", "f", "t", "F", "T", ";", ",", "j", "k", "1", "2", "3", "esc", "enter", "tab", "up", "down", "C-r", "C-s", "C-g", "C-c", "C-j", "M-p", "M-n", "M-<", "M->", "C-p", "C-n", "S-tab", "C-x", "C-l", "M-enter", "pageup", "f5" };
#define NVK ((int)(sizeof vkeys / sizeof vkeys[0]))

static int hook(void* ud, const uint8_t* b, size_t nb, const uint8_t* a, size_t na, le_comp_t* c)
{
    const uint8_t* seed = (const uint8_t*)ud;
    size_t i, k = (size_t)(seed[0] % 7);
    (void)a;
    (void)na;
    if (seed[1] % 11 == 0)
        return 1;
    if (seed[1] % 5 == 0)
        le_comp_replace(c, nb > 3 ? 3 : nb);
    for (i = 0; i < k; i++) {
        uint8_t t[8];
        size_t n = 0;
        t[n++] = (uint8_t)('a' + (seed[2] + i) % 3);
        if (nb)
            t[n++] = b[nb - 1];
        t[n++] = (uint8_t)(0xc3);
        t[n++] = (uint8_t)(0xa9);
        if (le_comp_add(c, t, n) < 0)
            break;
    }
    return 0;
}

static void model_pass(const uint8_t* d, size_t n, unsigned flags, size_t maxb)
{
    le_cfg_t c;
    le_t* e;
    mdl_t m;
    size_t i = 0;
    uint8_t buf[512];
    memset(&c, 0, sizeof c);
    c.flags = flags & LE_MULTILINE;
    c.max_bytes = maxb;
    e = le_new(&c);
    if (!e)
        die("le_new");
    mdl_init(&m, maxb, (flags & LE_MULTILINE) != 0);
    while (i < n) {
        uint8_t b = d[i++];
        int op = b >> 5, ev, mev;
        uint8_t arg = i < n ? d[i++] : 0;
        size_t tn = 0;
        if (op <= 3 || op == 4 || op == 7) {
            if (op == 7 || (op == 3 && arg & 0x80)) {
                size_t want = (size_t)(arg & 0x3f), avail = n - i;
                tn = want > avail ? avail : want;
                if (tn > sizeof buf)
                    tn = sizeof buf;
                memcpy(buf, d + i, tn);
                i += tn;
            } else {
                const char* s = pool[arg % NPOOL];
                tn = strlen(s);
                memcpy(buf, s, tn);
            }
        }
        if (op <= 3) {
            ev = le_insert(e, buf, tn);
            mev = mdl_ins(&m, buf, tn, 0);
        } else if (op == 4) {
            ev = le_paste(e, buf, tn);
            mev = mdl_ins(&m, buf, tn, 1);
        } else if (op == 7) {
            size_t cur = arg % 48;
            ev = le_set(e, buf, tn, cur);
            mdl_set(&m, buf, tn, cur);
            mev = ev;
        } else {
            const char* k = mkeys[arg % NMK];
            ev = le_key(e, k, strlen(k));
            mev = mdl_key(&m, k);
        }
        {
            size_t fn, redo, un;
            uint8_t* t = flat(e, &fn);
            int same = fn == m.n && !memcmp(t, m.t, fn) && le_cursor(e) == m.cur;
            free(t);
            if (!same)
                die("text or cursor differs from the model");
            if (ev != mev)
                die("events differ from the model");
            un = le_undo_count(e, &redo);
            if (un != m.gcur || redo != m.gn - m.gcur)
                die("undo depth differs from the model");
            if (le_kill_count(e) != m.krc)
                die("kill ring count differs from the model");
        }
    }
    mdl_free(&m);
    le_free(e);
}

static void check_view(le_t* e, size_t cols, size_t pw)
{
    le_view_t v;
    size_t i, bo = 0, tn;
    uint8_t* t;
    int rc = le_render(e, cols, pw, &v);
    if (rc < 0)
        die("render failed");
    t = flat(e, &tn);
    if (!v.nrows || v.cursor_row >= v.nrows)
        die("cursor row outside the rows");
    if (v.cursor_col >= cols)
        die("cursor column outside the row");
    for (i = 0; i < v.nrows; i++) {
        if (v.rows[i].boff != bo)
            die("rows do not partition the line");
        bo += v.rows[i].blen;
        if (bo < tn && t[bo] == '\n' && !(i + 1 < v.nrows && v.rows[i + 1].boff == bo && !v.rows[i + 1].blen))
            bo++;
        if (v.rows[i].doff + v.rows[i].dlen > v.text_len)
            die("row display range outside the text");
    }
    if (bo != tn && bo != tn + 1)
        die("rows do not cover the line");
    free(t);
}

static void robust_pass(const uint8_t* d, size_t n, unsigned flags, size_t maxb)
{
    le_cfg_t c;
    le_t* e;
    uint8_t seed[3];
    size_t i = 0;
    memset(&c, 0, sizeof c);
    seed[0] = n > 0 ? d[0] : 0;
    seed[1] = n > 1 ? d[1] : 0;
    seed[2] = n > 2 ? d[2] : 0;
    c.flags = (flags & 1 ? LE_VI : 0) | (flags & 2 ? LE_MULTILINE : 0) | (flags & 4 ? LE_ENTER_NEWLINE : 0) | (flags & 8 ? LE_WORD_WRAP : 0) | (flags & 16 ? LE_MENU : 0) | (flags & 32 ? LE_HIST_IGNORE_SPACE : 0);
    if (flags & 64) {
        c.flags |= LE_PASSWORD;
        c.mask = "*";
        c.mask_len = 1;
    }
    c.max_bytes = maxb;
    c.dedupe = (flags >> 7) % 3;
    c.hist_max = 1 + (flags % 5);
    c.complete = hook;
    c.complete_ud = seed;
    e = le_new(&c);
    if (!e)
        die("le_new");
    while (i < n) {
        uint8_t b = d[i++];
        int op = b & 7;
        uint8_t arg = i < n ? d[i++] : 0;
        if (op < 2) {
            uint8_t buf[64];
            size_t want = (size_t)(arg & 0x3f), avail = n - i, tn = want > avail ? avail : want;
            memcpy(buf, d + i, tn);
            i += tn;
            (void)(op ? le_paste(e, buf, tn) : le_insert(e, buf, tn));
        } else if (op < 6) {
            const char* k = vkeys[arg % NVK];
            (void)le_key(e, k, strlen(k));
        } else if (op == 6) {
            const char* k = mkeys[arg % NMK];
            (void)le_key(e, k, strlen(k));
        } else {
            switch (arg % 5) {
            case 0:
                (void)le_accept(e);
                break;
            case 1:
                check_view(e, 1 + (size_t)(b >> 3) % 40, (size_t)(b >> 3) % 7);
                break;
            case 2: {
                const char* s = pool[(b >> 3) % NPOOL];
                (void)le_hist_add(e, (const uint8_t*)s, strlen(s));
                break;
            }
            case 3:
                (void)le_set(e, (const uint8_t*)"abc def", 7, (size_t)(b >> 3));
                break;
            default:
                le_clear(e);
                break;
            }
        }
        {
            size_t fn;
            uint8_t* t = flat(e, &fn);
            if (!utf8_ok(t, fn) || !is_boundary(t, fn, le_cursor(e)))
                die("state is not valid UTF-8 or the cursor is not on a grapheme boundary");
            if (fn > maxb)
                die("line longer than the limit");
            free(t);
        }
    }
    check_view(e, 7, 0);
    le_free(e);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    size_t before, maxb, n;
    unsigned flags;
    if (size < 3)
        return 0;
    before = __sanitizer_get_current_allocated_bytes();
    flags = data[0];
    maxb = (data[1] & 1) ? 1024 : 12 + (size_t)(data[1] >> 1) % 64;
    n = size - 2 > MAXIN ? MAXIN : size - 2;
    model_pass(data + 2, n, flags, maxb);
    robust_pass(data + 2, n, flags, maxb);
    if (__sanitizer_get_current_allocated_bytes() != before)
        die("editor leaked");
    return 0;
}
