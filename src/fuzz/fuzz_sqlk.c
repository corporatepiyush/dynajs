#include "core/dyn-sqlk.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void die(const char* why, int line)
{
    fprintf(stderr, "fuzz_sqlk oracle: %s (line %d)\n", why, line);
    abort();
}

#define MUST(c, why)         \
    do {                     \
        if (!(c))            \
            die(why, __LINE__); \
    } while (0)

#define NODES 1600
#define KIDS 6000
#define TEXT 40000
#define SEQ 6000

unsigned long sqlk_fuzz_ok, sqlk_fuzz_refused;

static struct {
    const uint8_t* p;
    size_t n, i;
    sqlk_node_t node[NODES];
    const sqlk_node_t* kid[KIDS];
    char text[TEXT];
    size_t nnode, nkid, ntext;
    const sqlk_node_t* done[64];
    size_t ndone;
    long live, fail_at;
} g;

static unsigned rd(unsigned n)
{
    unsigned v;
    if (g.i >= g.n)
        return 0;
    v = g.p[g.i++];
    if (n > 256 && g.i < g.n)
        v = v << 8 | g.p[g.i++];
    return v % n;
}

static sqlk_node_t* node(sqlk_kind_t kind, uint32_t nkid)
{
    static sqlk_node_t spare;
    sqlk_node_t* n = g.nnode < NODES ? &g.node[g.nnode++] : &spare;
    memset(n, 0, sizeof(*n));
    n->kind = (uint8_t)kind;
    if (g.nkid + nkid > KIDS)
        nkid = 0;
    n->nkid = nkid;
    n->kid = g.kid + g.nkid;
    for (uint32_t i = 0; i < nkid; i++)
        g.kid[g.nkid + i] = NULL;
    g.nkid += nkid;
    n->text = "";
    return n;
}

static void set_kid(sqlk_node_t* n, uint32_t i, const sqlk_node_t* k)
{
    if (i < n->nkid)
        g.kid[(size_t)(n->kid - g.kid) + i] = k;
}

static sqlk_node_t* with_text(sqlk_node_t* n, const char* s, size_t len)
{
    if (g.ntext + len > TEXT)
        len = 0;
    memcpy(g.text + g.ntext, s, len);
    n->text = g.text + g.ntext;
    n->len = (uint32_t)len;
    g.ntext += len;
    return n;
}

static sqlk_node_t* name_node(void)
{
    static const char* const bits[] = { "a", "b", "Z", "_", "0", " ", "\"", "`", "'", "\\", "?", "$1", ";", "--", "/*", "*", ".", "\xc3\xa9",
        "\xe4\xb8\xad", "\xf0\x9d\x84\x9e", "\n", "]", "[", "%", ":", "\"\"", "``" };
    static const char* const bad[] = { "", "\xff", "\xc0\xaf", "\xed\xa0\x80", "\xc3", "\x80", "\xf4\x90\x80\x80", "\xe0\x80\x80" };
    char buf[1100];
    size_t len = 0;
    unsigned mode = rd(256), i, k;
    if (mode == 0) {
        const char* s = bad[rd(8)];
        len = strlen(s);
        memcpy(buf, s, len);
        if (rd(8) == 0)
            buf[len++] = 0;
    } else if (mode == 1) {
        len = 60 + rd(10);
        memset(buf, 'n', len);
    } else if (mode == 2) {
        len = 1020 + rd(10);
        memset(buf, 'n', len);
    } else {
        k = 1 + rd(5);
        for (i = 0; i < k; i++) {
            const char* s = bits[rd(sizeof(bits) / sizeof(bits[0]))];
            size_t l = strlen(s);
            memcpy(buf + len, s, l);
            len += l;
        }
    }
    return with_text(node(SQLK_NAME, 0), buf, len);
}

static const sqlk_node_t* expr(int depth, int flags);
static const sqlk_node_t* select_stmt(int depth);

static const sqlk_node_t* id_node(int star)
{
    uint32_t n = 1 + rd(3), i;
    sqlk_node_t* id = node(SQLK_ID, rd(256) == 1 ? 0 : n);
    for (i = 0; i < id->nkid; i++)
        set_kid(id, i, i + 1 == id->nkid && star && rd(4) == 0 ? node(SQLK_STAR, 0) : name_node());
    return id;
}

static const sqlk_node_t* list_of(uint32_t n, int depth, int flags, int ids)
{
    sqlk_node_t* l = node(SQLK_LIST, n);
    for (uint32_t i = 0; i < l->nkid; i++)
        set_kid(l, i, ids ? name_node() : expr(depth, flags));
    return l;
}

static const sqlk_node_t* raw_node(int depth)
{
    static const char* const words[] = { "r", " w ", "rw", "", " ", "wr ", "r w", "?", "$1", ":1", "@1" };
    uint32_t n = 1 + rd(5), i;
    sqlk_node_t* r = node(SQLK_RAW, n);
    for (i = 0; i < r->nkid; i++) {
        if (i & 1) {
            set_kid(r, i, expr(depth + 1, 0));
        } else {
            const char* s = words[rd(11)];
            size_t l = strlen(s);
            if (rd(200) == 0) {
                s = rd(2) ? "r\0w" : "\xed\xb0\x80";
                l = 3;
            }
            set_kid(r, i, with_text(node(SQLK_TEXT, 0), s, l));
        }
    }
    return r;
}

static const sqlk_node_t* leaf(void)
{
    sqlk_node_t* v;
    if (rd(2))
        return id_node(0);
    if (rd(2))
        return node(SQLK_PARAM, 0);
    v = node(SQLK_VALUE, 1);
    set_kid(v, 0, node(SQLK_PARAM, 0));
    return v;
}

static const sqlk_node_t* expr(int depth, int flags)
{
    sqlk_node_t* n;
    uint32_t i, k;
    if (g.i >= g.n || depth > 5 || g.nnode > NODES - 40)
        return leaf();
    if (rd(16) == 0 && g.ndone)
        return g.done[rd((unsigned)g.ndone)];
    switch (rd(14)) {
    case 0:
        return id_node(flags & 1);
    case 1:
        n = node(SQLK_BINOP, 2);
        n->op = (uint8_t)rd(rd(64) == 0 ? 256 : SQLK_NOPS);
        set_kid(n, 0, expr(depth + 1, 0));
        if (n->op == SQLK_IS || n->op == SQLK_IS_NOT) {
            n->nkid = 1;
        } else if (n->op == SQLK_IN || n->op == SQLK_NOT_IN) {
            set_kid(n, 1, rd(4) == 0 ? select_stmt(depth + 1) : list_of(rd(4), depth + 1, 0, 0));
        } else {
            set_kid(n, 1, expr(depth + 1, 0));
        }
        break;
    case 2:
        k = rd(32) == 0 ? 0 : 1 + rd(3);
        n = node(rd(2) ? SQLK_AND : SQLK_OR, k);
        for (i = 0; i < n->nkid; i++)
            set_kid(n, i, expr(depth + 1, 0));
        break;
    case 3:
        n = node(SQLK_NOT, 1);
        set_kid(n, 0, expr(depth + 1, 0));
        break;
    case 4: {
        static const char* const bad[] = { "", "1a", "a b", "a;", "a(", "a\"", "a`", "a-", "\xc3\xa9" };
        char name[80];
        size_t len;
        n = node(SQLK_CALL, rd(4));
        if (rd(12) == 0) {
            const char* s = bad[rd(9)];
            len = strlen(s);
            memcpy(name, s, len);
        } else if (rd(16) == 0) {
            len = 62 + rd(4);
            memset(name, 'f', len);
        } else {
            len = 3;
            name[0] = 'f';
            name[1] = (char)('a' + rd(26));
            name[2] = (char)('0' + rd(10));
        }
        with_text(n, name, len);
        for (i = 0; i < n->nkid; i++)
            set_kid(n, i, expr(depth + 1, 1));
        break;
    }
    case 5:
        n = node(SQLK_EXISTS, 1);
        set_kid(n, 0, rd(16) == 0 ? expr(depth + 1, 0) : select_stmt(depth + 1));
        break;
    case 6:
        if (!(flags & 2) && rd(8))
            return leaf();
        n = node(SQLK_ALIAS, 2);
        set_kid(n, 0, expr(depth + 1, 0));
        set_kid(n, 1, name_node());
        break;
    case 7:
        return raw_node(depth);
    case 8:
        return select_stmt(depth + 1);
    case 9:
        if (rd(16))
            return leaf();
        n = node((sqlk_kind_t)rd(SQLK_DELETE + 3), rd(4));
        for (i = 0; i < n->nkid; i++)
            set_kid(n, i, rd(4) ? expr(depth + 1, 3) : NULL);
        break;
    default:
        return leaf();
    }
    if (g.ndone < 64)
        g.done[g.ndone++] = n;
    return n;
}

static const sqlk_node_t* table(int depth, int alias_ok)
{
    sqlk_node_t* a;
    const sqlk_node_t* t;
    unsigned how = rd(12);
    if (how == 0)
        return raw_node(depth);
    if (how == 1)
        return expr(depth + 1, 2);
    if (!alias_ok || how > 4)
        return id_node(0);
    a = node(SQLK_ALIAS, 2);
    t = how == 4 ? select_stmt(depth + 1) : id_node(0);
    set_kid(a, 0, t);
    set_kid(a, 1, name_node());
    return a;
}

static const sqlk_node_t* write_table(void)
{
    return rd(12) == 0 ? table(0, 1) : id_node(0);
}

static const sqlk_node_t* returning(int depth)
{
    return rd(3) ? NULL : list_of(rd(3), depth, 3, 0);
}

static const sqlk_node_t* select_stmt(int depth)
{
    sqlk_node_t* s = node(SQLK_SELECT, SQLK_S_N);
    uint32_t i;
    int small = depth > 3 || g.nnode > NODES / 2;
    s->flags = (uint8_t)(rd(4) == 0 ? SQLK_DISTINCT : 0);
    set_kid(s, SQLK_S_COLS, list_of(rd(3), depth + 1, 3, 0));
    if (small)
        return s;
    if (rd(4))
        set_kid(s, SQLK_S_FROM, table(depth, 1));
    if (rd(4) == 0 && (s->kid[SQLK_S_FROM] || rd(16) == 0)) {
        sqlk_node_t* joins = node(SQLK_LIST, 1 + rd(2));
        for (i = 0; i < joins->nkid; i++) {
            sqlk_node_t* j = node(SQLK_JOIN, 2);
            j->op = (uint8_t)rd(2);
            set_kid(j, 0, table(depth, 1));
            set_kid(j, 1, expr(depth + 1, 0));
            set_kid(joins, i, j);
        }
        set_kid(s, SQLK_S_JOINS, joins);
    }
    if (rd(3) == 0)
        set_kid(s, SQLK_S_WHERE, expr(depth + 1, 0));
    if (rd(6) == 0)
        set_kid(s, SQLK_S_GROUP, list_of(1 + rd(2), depth + 1, 0, 0));
    if (rd(6) == 0)
        set_kid(s, SQLK_S_HAVING, expr(depth + 1, 0));
    if (rd(4) == 0) {
        sqlk_node_t* order = node(SQLK_LIST, 1 + rd(2));
        for (i = 0; i < order->nkid; i++) {
            sqlk_node_t* o = node(SQLK_ORDER, 1);
            o->op = (uint8_t)rd(3);
            set_kid(o, 0, expr(depth + 1, 0));
            set_kid(order, i, o);
        }
        set_kid(s, SQLK_S_ORDER, order);
    }
    if (rd(4) == 0)
        set_kid(s, SQLK_S_LIMIT, node(SQLK_PARAM, 0));
    if (rd(4) == 0)
        set_kid(s, SQLK_S_OFFSET, node(SQLK_PARAM, 0));
    return s;
}

static const sqlk_node_t* statement(void)
{
    sqlk_node_t* s;
    uint32_t i, j, ncol, nrow;
    switch (rd(4)) {
    case 0:
        return select_stmt(0);
    case 1: {
        sqlk_node_t* rows;
        s = node(SQLK_INSERT, SQLK_I_N);
        ncol = 1 + rd(3);
        nrow = 1 + rd(3);
        set_kid(s, SQLK_I_TABLE, write_table());
        set_kid(s, SQLK_I_COLS, list_of(ncol, 0, 0, 1));
        rows = node(SQLK_LIST, nrow);
        for (i = 0; i < rows->nkid; i++)
            set_kid(rows, i, list_of(rd(32) == 0 ? ncol + 1 : ncol, 1, 0, 0));
        set_kid(s, SQLK_I_ROWS, rows);
        set_kid(s, SQLK_I_RETURNING, returning(1));
        return s;
    }
    default: {
        int del = rd(2);
        s = node(del ? SQLK_DELETE : SQLK_UPDATE, SQLK_U_N);
        s->flags = (uint8_t)(rd(4) ? SQLK_ALL_ROWS : 0);
        set_kid(s, SQLK_U_TABLE, write_table());
        if (!del) {
            sqlk_node_t* sets = node(SQLK_LIST, 1 + rd(3));
            for (j = 0; j < sets->nkid; j++) {
                sqlk_node_t* set = node(SQLK_SET, 2);
                set_kid(set, 0, name_node());
                set_kid(set, 1, expr(1, 0));
                set_kid(sets, j, set);
            }
            set_kid(s, SQLK_U_SETS, sets);
        }
        if (rd(2))
            set_kid(s, SQLK_U_WHERE, expr(0, 0));
        set_kid(s, SQLK_U_RETURNING, returning(1));
        return s;
    }
    }
}

enum { T_NAME, T_WORD, T_PARAM };
static struct {
    int type;
    const char* s;
    size_t n;
    const sqlk_node_t* param;
} want[SEQ];
static size_t nwant, budget;

static void expect(int type, const char* s, size_t n, const sqlk_node_t* param)
{
    MUST(nwant < SEQ, "model sequence overflow");
    want[nwant].type = type;
    want[nwant].s = s;
    want[nwant].n = n;
    want[nwant].param = param;
    nwant++;
}

static const char* const keywords[] = { "SELECT", "DISTINCT", "FROM", "WHERE", "AND", "OR", "NOT", "LIKE", "ILIKE", "IN", "IS", "NULL",
    "AS", "JOIN", "LEFT", "ON", "GROUP", "BY", "HAVING", "ORDER", "ASC", "DESC", "LIMIT", "OFFSET", "INSERT", "INTO", "VALUES",
    "UPDATE", "SET", "DELETE", "RETURNING", "EXISTS" };

static int is_keyword(const char* s, size_t n)
{
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++)
        if (strlen(keywords[i]) == n && memcmp(keywords[i], s, n) == 0)
            return 1;
    return 0;
}

static void model(const sqlk_node_t* n)
{
    uint32_t i;
    if (!n)
        return;
    MUST(budget++ < 100000, "compile accepted a tree the model cannot finish");
    switch ((sqlk_kind_t)n->kind) {
    case SQLK_NAME:
        expect(T_NAME, n->text, n->len, NULL);
        break;
    case SQLK_PARAM:
        expect(T_PARAM, NULL, 0, n);
        break;
    case SQLK_TEXT: {
        size_t a = 0, b;
        while (a < n->len) {
            while (a < n->len && n->text[a] == ' ')
                a++;
            for (b = a; b < n->len && n->text[b] != ' '; b++) {
            }
            if (b > a && n->text[a] != '?' && n->text[a] != '$' && n->text[a] != ':' && n->text[a] != '@')
                expect(T_WORD, n->text + a, b - a, NULL);
            a = b;
        }
        break;
    }
    case SQLK_RAW:
        for (i = 0; i < n->nkid; i++)
            model(n->kid[i]);
        break;
    case SQLK_CALL:
        if (!is_keyword(n->text, n->len))
            expect(T_WORD, n->text, n->len, NULL);
        for (i = 0; i < n->nkid; i++)
            model(n->kid[i]);
        break;
    case SQLK_BINOP:
        if ((n->op == SQLK_IN || n->op == SQLK_NOT_IN) && n->kid[1]->kind == SQLK_LIST && n->kid[1]->nkid == 0)
            break;
        for (i = 0; i < n->nkid; i++)
            model(n->kid[i]);
        break;
    case SQLK_INSERT:
    case SQLK_SELECT:
    case SQLK_UPDATE:
    case SQLK_DELETE:
    case SQLK_ID:
    case SQLK_VALUE:
    case SQLK_LIST:
    case SQLK_AND:
    case SQLK_OR:
    case SQLK_NOT:
    case SQLK_EXISTS:
    case SQLK_ALIAS:
    case SQLK_JOIN:
    case SQLK_ORDER:
    case SQLK_SET:
    case SQLK_STAR:
    default:
        for (i = 0; i < n->nkid; i++)
            model(n->kid[i]);
        break;
    }
}

static int model_name_ok(const char* s, size_t n, sqlk_dialect_t d)
{
    const unsigned char* p = (const unsigned char*)s;
    size_t i = 0, chars = 0;
    int astral = 0;
    while (i < n) {
        unsigned c = p[i], lo = 0x80, hi = 0xbf;
        size_t len, k;
        if (c >= 0x01 && c <= 0x7f)
            len = 1;
        else if (c >= 0xc2 && c <= 0xdf)
            len = 2;
        else if (c >= 0xe0 && c <= 0xef)
            len = 3;
        else if (c >= 0xf0 && c <= 0xf4)
            len = 4;
        else
            return 0;
        if (i + len > n)
            return 0;
        if (c == 0xe0)
            lo = 0xa0;
        if (c == 0xed)
            hi = 0x9f;
        if (c == 0xf0)
            lo = 0x90;
        if (c == 0xf4)
            hi = 0x8f;
        for (k = 1; k < len; k++)
            if (p[i + k] < (k == 1 ? lo : 0x80) || p[i + k] > (k == 1 ? hi : 0xbf))
                return 0;
        astral |= len == 4;
        i += len;
        chars++;
    }
    if (n == 0 || n > 1024)
        return 0;
    if (d == SQLK_PG)
        return n <= 63;
    if (d == SQLK_MYSQL)
        return chars <= 64 && !astral && s[n - 1] != ' ';
    return 1;
}

static int wordc(char c, int first)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (!first && c >= '0' && c <= '9');
}

static void lex(const char* s, size_t n, sqlk_dialect_t d, const sqlk_out_t* o)
{
    char q = d == SQLK_PG ? '"' : '`';
    size_t i = 0, at = 0;
    uint32_t np = 0;
    static char name[2200];
    while (i < n) {
        char c = s[i];
        if (c == q) {
            size_t len = 0;
            for (i++;; i++) {
                MUST(i < n, "unterminated identifier");
                if (s[i] == q) {
                    if (i + 1 < n && s[i + 1] == q)
                        i++;
                    else
                        break;
                }
                MUST(len < sizeof(name), "identifier too long");
                name[len++] = s[i];
            }
            i++;
            MUST(at < nwant && want[at].type == T_NAME, "identifier where none is expected");
            MUST(want[at].n == len && memcmp(want[at].s, name, len) == 0, "identifier differs from the input");
            MUST(model_name_ok(name, len, d), "a name the dialect forbids was accepted");
            at++;
        } else if (c == (d == SQLK_PG ? '$' : '?')) {
            i++;
            if (d == SQLK_PG) {
                unsigned long v = 0;
                MUST(i < n && s[i] >= '1' && s[i] <= '9', "bare $");
                for (; i < n && s[i] >= '0' && s[i] <= '9'; i++)
                    v = v * 10 + (unsigned)(s[i] - '0');
                MUST(v == np + 1, "placeholders out of order");
            }
            MUST(at < nwant && want[at].type == T_PARAM, "placeholder where none is expected");
            MUST(np < o->nparam && o->params[np] == want[at].param, "wrong parameter");
            np++;
            at++;
        } else if (wordc(c, 1)) {
            size_t a = i;
            while (i < n && wordc(s[i], 0))
                i++;
            if (!is_keyword(s + a, i - a)) {
                MUST(at < nwant && want[at].type == T_WORD, "unexpected word");
                MUST(want[at].n == i - a && memcmp(want[at].s, s + a, i - a) == 0, "word differs");
                at++;
            }
        } else if (c >= '0' && c <= '9') {
            size_t a = i;
            while (i < n && s[i] >= '0' && s[i] <= '9')
                i++;
            MUST((i - a == 1 && (s[a] == '0' || s[a] == '1')) || (i - a == 20 && memcmp(s + a, "18446744073709551615", 20) == 0), "literal number");
        } else {
            MUST(c && (strchr("()=<>!+-*/%|,. ", c) || c == (d == SQLK_PG ? '?' : '$') || (d != SQLK_SQLITE && (c == ':' || c == '@'))),
                "byte outside the grammar");
            MUST(!(i + 1 < n && ((c == '-' && s[i + 1] == '-') || (c == '/' && s[i + 1] == '*'))), "comment opener");
            i++;
        }
    }
    MUST(at == nwant, "part of the tree is missing from the text");
    MUST(np == o->nparam, "parameter count");
}

static void* counting(void* ud, void* p, size_t n)
{
    void* q;
    (void)ud;
    if (!n) {
        if (p)
            g.live--;
        free(p);
        return NULL;
    }
    if (g.fail_at && --g.fail_at == 0)
        return NULL;
    q = realloc(p, n);
    if (q && !p)
        g.live++;
    return q;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    const sqlk_node_t* root;
    sqlk_out_t out;
    unsigned fail;
    memset(&g, 0, sizeof(g));
    g.p = data;
    g.n = size;
    fail = rd(32);
    root = statement();
    if (g.nnode >= NODES || g.nkid >= KIDS - SQLK_S_N || g.ntext >= TEXT - 1100)
        return 0;
    for (int d = SQLK_PG; d <= SQLK_MYSQL; d++) {
        g.fail_at = fail < 6 ? (long)fail + 1 : 0;
        if (sqlk_compile(root, (sqlk_dialect_t)d, counting, NULL, &out) == 0) {
            MUST(!out.err && !out.oom && out.sql && out.len == strlen(out.sql), "success with an error state");
            nwant = 0;
            budget = 0;
            if (root->kind == SQLK_UPDATE || root->kind == SQLK_DELETE)
                MUST(root->kid[SQLK_U_WHERE] || (root->flags & SQLK_ALL_ROWS), "every row changed without allRows");
            if (d == SQLK_MYSQL && root->kind != SQLK_SELECT)
                MUST(!root->kid[root->kind == SQLK_INSERT ? (int)SQLK_I_RETURNING : (int)SQLK_U_RETURNING], "mysql RETURNING");
            model(root);
            lex(out.sql, out.len, (sqlk_dialect_t)d, &out);
            sqlk_fuzz_ok++;
        } else {
            MUST(out.err != NULL, "failure without a reason");
            MUST(!out.oom || (fail < 6 && g.fail_at == 0), "oom without a failed allocation");
            sqlk_fuzz_refused++;
        }
        MUST(!(fail < 6 && g.fail_at == 0 && !out.oom), "a failed allocation went unnoticed");
        sqlk_out_free(&out, counting, NULL);
        MUST(g.live == 0, "leak");
    }
    return 0;
}
