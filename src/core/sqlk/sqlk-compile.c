#include "../dyn-sqlk.h"

#include <string.h>

enum { F_STAR = 1,
    F_ALIAS = 2 };

typedef struct {
    sqlk_out_t* o;
    sqlk_realloc_fn* ra;
    void* ud;
    sqlk_dialect_t d;
    uint32_t depth, visits;
} sc_t;

static const struct {
    const char* name;
    const char* sql;
} sqlk_ops[SQLK_NOPS] = {
    { "=", " = " },
    { "<>", " <> " },
    { "!=", " <> " },
    { "<", " < " },
    { "<=", " <= " },
    { ">", " > " },
    { ">=", " >= " },
    { "like", " LIKE " },
    { "not like", " NOT LIKE " },
    { "ilike", " ILIKE " },
    { "not ilike", " NOT ILIKE " },
    { "in", " IN " },
    { "not in", " NOT IN " },
    { "is", " IS NULL" },
    { "is not", " IS NOT NULL" },
    { "+", " + " },
    { "-", " - " },
    { "*", " * " },
    { "/", " / " },
    { "%", " % " },
    { "||", " || " },
};

int sqlk_op_from_name(const char* s, size_t n)
{
    int i;
    for (i = 0; i < SQLK_NOPS; i++)
        if (strlen(sqlk_ops[i].name) == n && memcmp(sqlk_ops[i].name, s, n) == 0)
            return i;
    return -1;
}

static void sc_fail(sc_t* c, const char* why)
{
    if (!c->o->err)
        c->o->err = why;
}

static void sc_limit(sc_t* c, const char* why)
{
    if (!c->o->err) {
        c->o->err = why;
        c->o->limit = 1;
    }
}

static void sc_oom(sc_t* c)
{
    sc_fail(c, "out of memory");
    c->o->oom = 1;
}

static void sc_put(sc_t* c, const char* s, size_t n)
{
    sqlk_out_t* o = c->o;
    if (o->err || n == 0)
        return;
    if (n > SQLK_MAX_SQL - o->len) {
        sc_limit(c, "statement exceeds 4 MiB");
        return;
    }
    if (o->len + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 128;
        char* p;
        while (cap < o->len + n + 1)
            cap *= 2;
        p = c->ra(c->ud, o->sql, cap);
        if (!p) {
            sc_oom(c);
            return;
        }
        o->sql = p;
        o->cap = cap;
    }
    memcpy(o->sql + o->len, s, n);
    o->len += n;
    o->sql[o->len] = 0;
}

static void sc_str(sc_t* c, const char* s)
{
    sc_put(c, s, strlen(s));
}

static char sc_last(const sc_t* c)
{
    if (!c->o->len)
        return ' ';
    return c->o->sql[c->o->len - 1];
}

static int sc_utf8(const char* s, size_t n, size_t* chars, int* supplementary)
{
    const unsigned char* p = (const unsigned char*)s;
    size_t i = 0, count = 0;
    int sup = 0;
    while (i < n) {
        uint32_t cp = p[i], min = 0;
        size_t need = 0, k;
        if (cp == 0)
            return 0;
        if (cp >= 0xf0 && cp <= 0xf4) {
            need = 3;
            min = 0x10000;
            cp &= 7;
        } else if ((cp & 0xf0) == 0xe0) {
            need = 2;
            min = 0x800;
            cp &= 15;
        } else if ((cp & 0xe0) == 0xc0) {
            need = 1;
            min = 0x80;
            cp &= 31;
        } else if (cp >= 0x80) {
            return 0;
        }
        if (need >= n - i)
            return 0;
        for (k = 1; k <= need; k++) {
            if ((p[i + k] & 0xc0) != 0x80)
                return 0;
            cp = (cp << 6) | (p[i + k] & 0x3fu);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return 0;
        sup |= cp > 0xffff;
        i += need + 1;
        count++;
    }
    if (chars)
        *chars = count;
    if (supplementary)
        *supplementary = sup;
    return 1;
}

static void sc_ident(sc_t* c, const sqlk_node_t* n)
{
    size_t chars = 0, i, run = 0;
    int sup = 0;
    char q = c->d == SQLK_PG ? '"' : '`';
    if (!n || n->kind != SQLK_NAME) {
        sc_fail(c, "malformed node: a name is expected");
        return;
    }
    if (n->len == 0) {
        sc_fail(c, "empty identifier");
        return;
    }
    if (n->len > SQLK_MAX_IDENT) {
        sc_limit(c, "identifier exceeds 1024 bytes");
        return;
    }
    if (!sc_utf8(n->text, n->len, &chars, &sup)) {
        sc_fail(c, "identifier holds NUL, a lone surrogate or invalid UTF-8");
        return;
    }
    if (c->d == SQLK_PG && n->len > SQLK_MAX_IDENT_PG) {
        sc_limit(c, "postgres identifier exceeds 63 bytes (the server would truncate it)");
        return;
    }
    if (c->d == SQLK_MYSQL) {
        if (chars > SQLK_MAX_IDENT_MYSQL) {
            sc_limit(c, "mysql identifier exceeds 64 characters");
            return;
        }
        if (sup || n->text[n->len - 1] == ' ') {
            sc_fail(c, "mysql identifiers allow no supplementary characters and no trailing space");
            return;
        }
    }
    sc_put(c, &q, 1);
    for (i = 0; i < n->len; i++) {
        if (n->text[i] != q)
            continue;
        sc_put(c, n->text + run, i + 1 - run);
        run = i;
    }
    sc_put(c, n->text + run, n->len - run);
    sc_put(c, &q, 1);
}

static void sc_param(sc_t* c, const sqlk_node_t* n)
{
    sqlk_out_t* o = c->o;
    uint32_t max = c->d == SQLK_SQLITE ? SQLK_MAX_PARAMS_SQLITE : SQLK_MAX_PARAMS;
    if (o->err)
        return;
    if (!n || n->kind != SQLK_PARAM) {
        sc_fail(c, "malformed node: a parameter is expected");
        return;
    }
    if (o->nparam >= max) {
        sc_limit(c, "too many parameters for the dialect");
        return;
    }
    if (o->nparam == o->cparam) {
        uint32_t cap = o->cparam ? o->cparam * 2 : 16;
        const sqlk_node_t** p = c->ra(c->ud, o->params, cap * sizeof(*p));
        if (!p) {
            sc_oom(c);
            return;
        }
        o->params = p;
        o->cparam = cap;
    }
    o->params[o->nparam++] = n;
    if (c->d == SQLK_PG) {
        char buf[12];
        size_t i = sizeof(buf);
        uint32_t v = o->nparam;
        do {
            buf[--i] = (char)('0' + v % 10);
            v /= 10;
        } while (v);
        buf[--i] = '$';
        sc_put(c, buf + i, sizeof(buf) - i);
    } else {
        sc_put(c, "?", 1);
    }
}

static void sc_node(sc_t* c, const sqlk_node_t* n, int flags);
static void sc_select(sc_t* c, const sqlk_node_t* n);

static int sc_shape(sc_t* c, const sqlk_node_t* n, sqlk_kind_t kind, uint32_t nkid)
{
    if (n && n->kind == kind && n->nkid == nkid)
        return 1;
    sc_fail(c, "malformed node");
    return 0;
}

static void sc_operand(sc_t* c, const sqlk_node_t* n)
{
    int wrap = n && (n->kind == SQLK_BINOP || n->kind == SQLK_AND || n->kind == SQLK_OR || n->kind == SQLK_NOT || n->kind == SQLK_RAW);
    if (wrap)
        sc_put(c, "(", 1);
    sc_node(c, n, 0);
    if (wrap)
        sc_put(c, ")", 1);
}

static void sc_list(sc_t* c, const sqlk_node_t* n, int flags)
{
    uint32_t i;
    if (!n || n->kind != SQLK_LIST) {
        sc_fail(c, "malformed node: a list is expected");
        return;
    }
    for (i = 0; i < n->nkid && !c->o->err; i++) {
        if (i)
            sc_put(c, ", ", 2);
        sc_node(c, n->kid[i], flags);
    }
}

static void sc_id(sc_t* c, const sqlk_node_t* n, int flags)
{
    uint32_t i;
    if (n->nkid == 0) {
        sc_fail(c, "id() needs at least one part");
        return;
    }
    for (i = 0; i < n->nkid && !c->o->err; i++) {
        const sqlk_node_t* part = n->kid[i];
        if (i)
            sc_put(c, ".", 1);
        if (part && part->kind == SQLK_STAR) {
            if (i + 1 != n->nkid || !(flags & F_STAR))
                sc_fail(c, "'*' is only allowed last, in a column list or a call");
            else
                sc_put(c, "*", 1);
        } else {
            sc_ident(c, part);
        }
    }
}

static void sc_binop(sc_t* c, const sqlk_node_t* n)
{
    if (n->op >= SQLK_NOPS || n->nkid != (n->op == SQLK_IS || n->op == SQLK_IS_NOT ? 1u : 2u)) {
        sc_fail(c, "malformed node");
        return;
    }
    if (c->d != SQLK_PG && (n->op == SQLK_ILIKE || n->op == SQLK_NOT_ILIKE)) {
        sc_fail(c, "ilike exists only in postgres");
        return;
    }
    if (c->d == SQLK_MYSQL && n->op == SQLK_CONCAT) {
        sc_fail(c, "'||' means OR in mysql; use fn(\"concat\", ...)");
        return;
    }
    if (n->op == SQLK_IN || n->op == SQLK_NOT_IN) {
        const sqlk_node_t* set = n->kid[1];
        if (!set || (set->kind != SQLK_LIST && set->kind != SQLK_SELECT)) {
            sc_fail(c, "malformed node: 'in' needs a list or a select");
            return;
        }
        if (set->kind == SQLK_LIST && set->nkid == 0) {
            sc_str(c, n->op == SQLK_IN ? "1 = 0" : "1 = 1");
            return;
        }
        sc_operand(c, n->kid[0]);
        sc_str(c, sqlk_ops[n->op].sql);
        if (set->kind == SQLK_SELECT) {
            sc_node(c, set, 0);
            return;
        }
        sc_put(c, "(", 1);
        sc_list(c, set, 0);
        sc_put(c, ")", 1);
        return;
    }
    sc_operand(c, n->kid[0]);
    sc_str(c, sqlk_ops[n->op].sql);
    if (n->nkid == 2)
        sc_operand(c, n->kid[1]);
}

static void sc_call(sc_t* c, const sqlk_node_t* n)
{
    uint32_t i;
    if (n->len == 0 || n->len > SQLK_MAX_CALL_NAME) {
        sc_fail(c, "function name must be 1 to 64 characters");
        return;
    }
    for (i = 0; i < n->len; i++) {
        char ch = n->text[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || (i && ch >= '0' && ch <= '9'))) {
            sc_fail(c, "function name must match [A-Za-z_][A-Za-z0-9_]*");
            return;
        }
    }
    sc_put(c, n->text, n->len);
    sc_put(c, "(", 1);
    for (i = 0; i < n->nkid && !c->o->err; i++) {
        if (i)
            sc_put(c, ", ", 2);
        sc_node(c, n->kid[i], F_STAR);
    }
    sc_put(c, ")", 1);
}

static int sc_id_char(char ch)
{
    return (unsigned char)ch >= 0x80 || ch == '_' || ch == '$' || (ch >= '0' && ch <= '9') || ((ch | 32) >= 'a' && (ch | 32) <= 'z');
}

/* "?" and "$1" count anywhere; sqlite's named forms only outside quotes and comments, tracked in *open across parts. */
static int sc_has_placeholder(sqlk_dialect_t d, const char* s, size_t n, char* open)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char ch = s[i], next = i + 1 < n ? s[i + 1] : 0;
        if (d != SQLK_PG && ch == '?')
            return 1;
        if (d == SQLK_PG && ch == '$' && next >= '0' && next <= '9')
            return 1;
        if (d != SQLK_SQLITE)
            continue;
        if (*open) {
            if (ch == *open && (ch != '*' || next == '/')) {
                i += ch == '*';
                *open = 0;
            }
        } else if (ch == '\'' || ch == '"' || ch == '`') {
            *open = ch;
        } else if (ch == '[') {
            *open = ']';
        } else if (ch == '-' && next == '-') {
            *open = '\n';
        } else if (ch == '/' && next == '*') {
            *open = '*';
            i++;
        } else if ((ch == ':' || ch == '@' || ch == '#' || (ch == '$' && !(i && sc_id_char(s[i - 1])))) && sc_id_char(next)) {
            return 1;
        }
    }
    return 0;
}

static void sc_raw(sc_t* c, const sqlk_node_t* n)
{
    uint32_t i;
    int pad = 0;
    char open = 0;
    for (i = 0; i < n->nkid && !c->o->err; i++) {
        const sqlk_node_t* k = n->kid[i];
        if (!(i & 1)) {
            if (!k || k->kind != SQLK_TEXT) {
                sc_fail(c, "malformed node: raw text is expected");
                return;
            }
            if (!k->len)
                continue;
            if (!sc_utf8(k->text, k->len, NULL, NULL)) {
                sc_fail(c, "raw SQL holds NUL, a lone surrogate or invalid UTF-8");
                return;
            }
            if (sc_has_placeholder(c->d, k->text, k->len, &open)) {
                sc_fail(c, "raw SQL holds a placeholder; pass the value as ${value}");
                return;
            }
            if (pad && k->text[0] != ' ' && k->text[0] != ')' && k->text[0] != ',')
                sc_put(c, " ", 1);
            sc_put(c, k->text, k->len);
            pad = 0;
        } else {
            if (sc_last(c) != ' ' && sc_last(c) != '(')
                sc_put(c, " ", 1);
            sc_operand(c, k);
            pad = 1;
        }
    }
}

static void sc_node(sc_t* c, const sqlk_node_t* n, int flags)
{
    uint32_t i;
    if (c->o->err)
        return;
    if (!n) {
        sc_fail(c, "malformed node: missing operand");
        return;
    }
    if (++c->visits > SQLK_MAX_VISITS) {
        sc_limit(c, "statement has too many nodes");
        return;
    }
    if (c->depth >= SQLK_MAX_DEPTH) {
        sc_limit(c, "statement nests deeper than 200");
        return;
    }
    c->depth++;
    switch ((sqlk_kind_t)n->kind) {
    case SQLK_ID:
        sc_id(c, n, flags);
        break;
    case SQLK_PARAM:
        sc_param(c, n);
        break;
    case SQLK_VALUE:
        if (sc_shape(c, n, SQLK_VALUE, 1))
            sc_param(c, n->kid[0]);
        break;
    case SQLK_BINOP:
        sc_binop(c, n);
        break;
    case SQLK_AND:
    case SQLK_OR:
        if (n->nkid == 0)
            sc_fail(c, "and()/or() need at least one condition");
        for (i = 0; i < n->nkid && !c->o->err; i++) {
            if (i)
                sc_str(c, n->kind == SQLK_AND ? " AND " : " OR ");
            sc_operand(c, n->kid[i]);
        }
        break;
    case SQLK_NOT:
        if (sc_shape(c, n, SQLK_NOT, 1)) {
            sc_str(c, "NOT (");
            sc_node(c, n->kid[0], 0);
            sc_put(c, ")", 1);
        }
        break;
    case SQLK_CALL:
        sc_call(c, n);
        break;
    case SQLK_EXISTS:
        if (sc_shape(c, n, SQLK_EXISTS, 1)) {
            if (!n->kid[0] || n->kid[0]->kind != SQLK_SELECT) {
                sc_fail(c, "exists() needs a select");
                break;
            }
            sc_str(c, "EXISTS ");
            sc_node(c, n->kid[0], 0);
        }
        break;
    case SQLK_ALIAS:
        if (!(flags & F_ALIAS)) {
            sc_fail(c, "alias() is only allowed in a column list, from() or join()");
            break;
        }
        if (sc_shape(c, n, SQLK_ALIAS, 2)) {
            sc_node(c, n->kid[0], 0);
            sc_str(c, " AS ");
            sc_ident(c, n->kid[1]);
        }
        break;
    case SQLK_RAW:
        sc_raw(c, n);
        break;
    case SQLK_SELECT:
        sc_put(c, "(", 1);
        sc_select(c, n);
        sc_put(c, ")", 1);
        break;
    case SQLK_NAME:
    case SQLK_STAR:
    case SQLK_TEXT:
    case SQLK_LIST:
    case SQLK_JOIN:
    case SQLK_ORDER:
    case SQLK_SET:
    case SQLK_INSERT:
    case SQLK_UPDATE:
    case SQLK_DELETE:
    default:
        sc_fail(c, "this part cannot be used as an expression");
        break;
    }
    c->depth--;
}

static void sc_table(sc_t* c, const sqlk_node_t* n)
{
    const sqlk_node_t* inner;
    if (!n) {
        sc_fail(c, "missing table");
        return;
    }
    inner = n->kind == SQLK_ALIAS && n->nkid == 2 ? n->kid[0] : n;
    if (!inner || (inner->kind != SQLK_ID && inner->kind != SQLK_RAW && !(inner->kind == SQLK_SELECT && inner != n))) {
        sc_fail(c, "a table is a name, unsafeRaw, or an alias()ed select");
        return;
    }
    sc_node(c, n, F_ALIAS);
}

static void sc_clause(sc_t* c, const char* kw, const sqlk_node_t* n)
{
    if (!n)
        return;
    sc_str(c, kw);
    sc_node(c, n, 0);
}

static void sc_returning(sc_t* c, const sqlk_node_t* n)
{
    if (!n)
        return;
    if (c->d == SQLK_MYSQL) {
        sc_fail(c, "mysql has no RETURNING");
        return;
    }
    sc_str(c, " RETURNING ");
    if (n->kind == SQLK_LIST && n->nkid == 0)
        sc_put(c, "*", 1);
    else
        sc_list(c, n, F_STAR | F_ALIAS);
}

static void sc_select(sc_t* c, const sqlk_node_t* n)
{
    const sqlk_node_t* cols;
    const sqlk_node_t* joins;
    const sqlk_node_t* order;
    uint32_t i;
    if (!sc_shape(c, n, SQLK_SELECT, SQLK_S_N))
        return;
    cols = n->kid[SQLK_S_COLS];
    joins = n->kid[SQLK_S_JOINS];
    order = n->kid[SQLK_S_ORDER];
    sc_str(c, n->flags & SQLK_DISTINCT ? "SELECT DISTINCT " : "SELECT ");
    if (cols && cols->kind == SQLK_LIST && cols->nkid == 0)
        sc_put(c, "*", 1);
    else
        sc_list(c, cols, F_STAR | F_ALIAS);
    if (n->kid[SQLK_S_FROM]) {
        sc_str(c, " FROM ");
        sc_table(c, n->kid[SQLK_S_FROM]);
    } else if (joins) {
        sc_fail(c, "join() needs from()");
    }
    for (i = 0; joins && i < joins->nkid && !c->o->err; i++) {
        const sqlk_node_t* j = joins->kid[i];
        if (!sc_shape(c, j, SQLK_JOIN, 2))
            return;
        sc_str(c, j->op == SQLK_LEFT ? " LEFT JOIN " : " JOIN ");
        sc_table(c, j->kid[0]);
        sc_str(c, " ON ");
        sc_node(c, j->kid[1], 0);
    }
    sc_clause(c, " WHERE ", n->kid[SQLK_S_WHERE]);
    if (n->kid[SQLK_S_GROUP]) {
        sc_str(c, " GROUP BY ");
        sc_list(c, n->kid[SQLK_S_GROUP], 0);
    }
    sc_clause(c, " HAVING ", n->kid[SQLK_S_HAVING]);
    for (i = 0; order && i < order->nkid && !c->o->err; i++) {
        const sqlk_node_t* k = order->kid[i];
        if (!sc_shape(c, k, SQLK_ORDER, 1))
            return;
        sc_str(c, i ? ", " : " ORDER BY ");
        sc_node(c, k->kid[0], 0);
        if (k->op != SQLK_ORDER_DEFAULT)
            sc_str(c, k->op == SQLK_DESC ? " DESC" : " ASC");
    }
    if (n->kid[SQLK_S_LIMIT]) {
        sc_str(c, " LIMIT ");
        sc_param(c, n->kid[SQLK_S_LIMIT]);
    } else if (n->kid[SQLK_S_OFFSET] && c->d != SQLK_PG) {
        sc_str(c, c->d == SQLK_SQLITE ? " LIMIT -1" : " LIMIT 18446744073709551615");
    }
    if (n->kid[SQLK_S_OFFSET]) {
        sc_str(c, " OFFSET ");
        sc_param(c, n->kid[SQLK_S_OFFSET]);
    }
}

static void sc_insert(sc_t* c, const sqlk_node_t* n)
{
    const sqlk_node_t* cols;
    const sqlk_node_t* rows;
    uint32_t i;
    if (!sc_shape(c, n, SQLK_INSERT, SQLK_I_N))
        return;
    cols = n->kid[SQLK_I_COLS];
    rows = n->kid[SQLK_I_ROWS];
    if (!cols || !rows || cols->kind != SQLK_LIST || rows->kind != SQLK_LIST || !cols->nkid || !rows->nkid) {
        sc_fail(c, "insertInto() needs values()");
        return;
    }
    if (!n->kid[SQLK_I_TABLE] || n->kid[SQLK_I_TABLE]->kind != SQLK_ID) {
        sc_fail(c, "the table of a write is a name");
        return;
    }
    sc_str(c, "INSERT INTO ");
    sc_node(c, n->kid[SQLK_I_TABLE], 0);
    sc_str(c, " (");
    for (i = 0; i < cols->nkid && !c->o->err; i++) {
        if (i)
            sc_put(c, ", ", 2);
        sc_ident(c, cols->kid[i]);
    }
    sc_str(c, ") VALUES ");
    for (i = 0; i < rows->nkid && !c->o->err; i++) {
        const sqlk_node_t* row = rows->kid[i];
        if (!sc_shape(c, row, SQLK_LIST, cols->nkid))
            return;
        sc_str(c, i ? ", (" : "(");
        sc_list(c, row, 0);
        sc_put(c, ")", 1);
    }
    sc_returning(c, n->kid[SQLK_I_RETURNING]);
}

static int sc_blank(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != '\r' && s[i] != '\f' && s[i] != '\v')
            return 0;
    }
    return 1;
}

static void sc_change(sc_t* c, const sqlk_node_t* n)
{
    const sqlk_node_t* sets;
    uint32_t i;
    int del = n->kind == SQLK_DELETE;
    if (!sc_shape(c, n, del ? SQLK_DELETE : SQLK_UPDATE, SQLK_U_N))
        return;
    sets = n->kid[SQLK_U_SETS];
    if (!del && (!sets || sets->kind != SQLK_LIST || !sets->nkid)) {
        sc_fail(c, "update() needs set()");
        return;
    }
    if (!n->kid[SQLK_U_WHERE] && !(n->flags & SQLK_ALL_ROWS)) {
        sc_fail(c, "refusing to change every row: add where() or allRows()");
        return;
    }
    if (!n->kid[SQLK_U_TABLE] || n->kid[SQLK_U_TABLE]->kind != SQLK_ID) {
        sc_fail(c, "the table of a write is a name");
        return;
    }
    sc_str(c, del ? "DELETE FROM " : "UPDATE ");
    sc_node(c, n->kid[SQLK_U_TABLE], 0);
    for (i = 0; !del && i < sets->nkid && !c->o->err; i++) {
        const sqlk_node_t* s = sets->kid[i];
        if (!sc_shape(c, s, SQLK_SET, 2))
            return;
        sc_str(c, i ? ", " : " SET ");
        sc_ident(c, s->kid[0]);
        sc_str(c, " = ");
        sc_operand(c, s->kid[1]);
    }
    if (n->kid[SQLK_U_WHERE]) {
        size_t at;
        sc_str(c, " WHERE ");
        at = c->o->len;
        sc_node(c, n->kid[SQLK_U_WHERE], 0);
        if (!c->o->err && !(n->flags & SQLK_ALL_ROWS) && sc_blank(c->o->sql + at, c->o->len - at)) {
            sc_fail(c, "refusing to change every row: add where() or allRows()");
            return;
        }
    }
    sc_returning(c, n->kid[SQLK_U_RETURNING]);
}

int sqlk_compile(const sqlk_node_t* root, sqlk_dialect_t d, sqlk_realloc_fn* ra, void* ud, sqlk_out_t* out)
{
    sc_t c = { out, ra, ud, d, 0, 0 };
    memset(out, 0, sizeof(*out));
    if (!root)
        sc_fail(&c, "no statement");
    else if (root->kind == SQLK_SELECT)
        sc_select(&c, root);
    else if (root->kind == SQLK_INSERT)
        sc_insert(&c, root);
    else if (root->kind == SQLK_UPDATE || root->kind == SQLK_DELETE)
        sc_change(&c, root);
    else
        sc_fail(&c, "not a statement");
    return out->err ? -1 : 0;
}

void sqlk_out_free(sqlk_out_t* out, sqlk_realloc_fn* ra, void* ud)
{
    if (out->sql)
        ra(ud, out->sql, 0);
    if (out->params)
        ra(ud, out->params, 0);
    memset(out, 0, sizeof(*out));
}
