#include "lexparse-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_LEXPARSE)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PG_MAX_GRAMMAR (256u * 1024u)
#define PG_MAX_RULES 2048u
#define PG_MAX_EXPRS (1u << 20)
#define PG_MAX_OPS 4096u
#define PG_DEF_DEPTH 256u
#define PG_MAX_DEPTH 2048u
#define PG_DEF_STEPS 50000000u
#define PG_MAX_STEPS 4000000000u
#define PG_DEF_NODES (1u << 24)
#define PG_MAX_NODES (1u << 27)
#define PG_NONE UINT32_MAX
#define PG_TOK_ERROR 0xffffu
#define PG_MAX_EXPECT 12u
#define PG_EXPECT_EOI 255u

enum { E_KIND, E_TEXT, E_ANY, E_NAME, E_RULE, E_SEQ, E_CHOICE, E_STAR, E_PLUS, E_OPT, E_AND, E_NOT, E_DROP, E_PRATT };

typedef struct {
    uint8_t t;
    uint32_t a, b;
} pg_expr;

typedef struct {
    uint32_t name_off, name_len;
    uint32_t body;
    uint32_t kind;
    uint8_t inl, defined, nullable;
} pg_rule;

typedef struct {
    uint8_t role;
    uint8_t right, is_text;
    uint16_t prec;
    uint32_t a, b;
} pg_op;

typedef struct {
    uint32_t atom, owner, op0, nops;
} pg_pratt;

typedef struct {
    char* pool;
    size_t pool_n, pool_cap;
    pg_expr* ex;
    size_t nex, capex;
    uint32_t* kids;
    size_t nkids, capkids;
    pg_rule* rules;
    uint32_t nrules, caprules;
    pg_op* ops;
    size_t nops, capops;
    pg_pratt* pratts;
    size_t npratt, cappratt;
    uint32_t start;
    uint32_t nrk, nkinds;
    uint32_t* kind_off;
    uint32_t* kind_len;
    JSValue lexer_val;
    dlp_lexer* lexer;
    uint32_t maxdepth, maxnodes;
    uint64_t maxsteps;
} pg_t;

static JSClassID pg_class_id;

static void pg_free(void* p)
{
    pg_t* G = (pg_t*)p;

    if (!G)
        return;
    free(G->pool);
    free(G->ex);
    free(G->kids);
    free(G->rules);
    free(G->ops);
    free(G->pratts);
    free(G->kind_off);
    free(G->kind_len);
    free(G);
}

static void pg_finalizer(JSRuntime* rt, JSValue val)
{
    pg_t* G = (pg_t*)JS_GetOpaque(val, pg_class_id);

    if (!G)
        return;
    JS_FreeValueRT(rt, G->lexer_val);
    pg_free(G);
}

static void pg_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    pg_t* G = (pg_t*)JS_GetOpaque(val, pg_class_id);

    if (G)
        JS_MarkValue(rt, G->lexer_val, mark_func);
}

static const JSClassDef pg_cdef = { "Parser", .finalizer = pg_finalizer, .gc_mark = pg_gc_mark };

static int pg_grow(void** arr, size_t* cap, size_t need, size_t esz, size_t limit)
{
    size_t nc = *cap ? *cap : 16;
    void* g;

    if (need <= *cap)
        return 0;
    if (need > limit)
        return -2;
    while (nc < need)
        nc *= 2;
    if (nc > limit)
        nc = limit;
    g = realloc(*arr, dyn_sat_mul(nc, esz));
    if (!g)
        return -1;
    *arr = g;
    *cap = nc;
    return 0;
}

enum { T_EOF, T_ID, T_STR, T_NUM, T_ARROW, T_SLASH, T_STAR, T_PLUS, T_Q, T_AMP, T_BANG, T_LP, T_RP, T_DOT, T_TILDE, T_LB, T_RB, T_SEMI };

typedef struct {
    uint8_t t;
    uint32_t a, b, line;
} gtok;

typedef struct {
    pg_t* G;
    gtok* tk;
    size_t ntk, i;
    char err[200];
    int oom;
} pg_parse;

static int pg_fail(pg_parse* P, uint32_t line, const char* msg)
{
    if (!P->err[0])
        snprintf(P->err, sizeof(P->err), "line %u: %s", (unsigned)line, msg);
    return -1;
}

static int pg_pool_add(pg_parse* P, const char* s, size_t n, uint32_t* off)
{
    pg_t* G = P->G;
    size_t cap = G->pool_cap;
    int rc = pg_grow((void**)&G->pool, &cap, G->pool_n + n + 1, 1, PG_MAX_GRAMMAR * 2u);

    if (rc) {
        P->oom = rc == -1;
        return pg_fail(P, 0, rc == -1 ? "out of memory" : "grammar too large");
    }
    G->pool_cap = cap;
    memcpy(G->pool + G->pool_n, s, n);
    G->pool[G->pool_n + n] = 0;
    *off = (uint32_t)G->pool_n;
    G->pool_n += n + 1;
    return 0;
}

static int pg_hexv(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int pg_lex(pg_parse* P, const uint8_t* s, size_t n)
{
    size_t i = 0, cap = 0;
    uint32_t line = 1;
    char* tmp = (char*)malloc(n + 1);

    if (!tmp) {
        P->oom = 1;
        return -1;
    }
    for (;;) {
        gtok t;
        int rc;

        while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == '#')) {
            if (s[i] == '#') {
                while (i < n && s[i] != '\n')
                    i++;
                continue;
            }
            if (s[i] == '\n')
                line++;
            i++;
        }
        memset(&t, 0, sizeof(t));
        t.line = line;
        if (i >= n) {
            t.t = T_EOF;
        } else if ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || s[i] == '_') {
            size_t b = i;

            while (i < n && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || s[i] == '_' || (s[i] >= '0' && s[i] <= '9')))
                i++;
            if (pg_pool_add(P, (const char*)s + b, i - b, &t.a) < 0)
                goto fail;
            t.b = (uint32_t)(i - b);
            t.t = T_ID;
        } else if (s[i] >= '0' && s[i] <= '9') {
            uint32_t v = 0;

            while (i < n && s[i] >= '0' && s[i] <= '9') {
                v = v * 10 + (uint32_t)(s[i] - '0');
                if (v > 1000000u) {
                    pg_fail(P, line, "number too large");
                    goto fail;
                }
                i++;
            }
            t.t = T_NUM;
            t.a = v;
        } else if (s[i] == '"' || s[i] == '\'') {
            char q = (char)s[i++];
            size_t m = 0;

            while (i < n && s[i] != (uint8_t)q) {
                uint8_t c = s[i++];

                if (c == '\n') {
                    pg_fail(P, line, "unterminated string");
                    goto fail;
                }
                if (c == '\\') {
                    int h1, h2;

                    if (i >= n) {
                        pg_fail(P, line, "unterminated string");
                        goto fail;
                    }
                    c = s[i++];
                    switch (c) {
                    case 'n': c = '\n'; break;
                    case 'r': c = '\r'; break;
                    case 't': c = '\t'; break;
                    case '0': c = 0; break;
                    case '\\': case '"': case '\'': break;
                    case 'x':
                        if (i + 2 > n || (h1 = pg_hexv(s[i])) < 0 || (h2 = pg_hexv(s[i + 1])) < 0) {
                            pg_fail(P, line, "\\x needs two hex digits");
                            goto fail;
                        }
                        i += 2;
                        c = (uint8_t)(h1 * 16 + h2);
                        break;
                    default:
                        pg_fail(P, line, "unknown escape in a string");
                        goto fail;
                    }
                }
                tmp[m++] = (char)c;
            }
            if (i >= n) {
                pg_fail(P, line, "unterminated string");
                goto fail;
            }
            i++;
            if (m == 0) {
                pg_fail(P, line, "an empty string matches nothing useful");
                goto fail;
            }
            if (pg_pool_add(P, tmp, m, &t.a) < 0)
                goto fail;
            t.b = (uint32_t)m;
            t.t = T_STR;
        } else {
            uint8_t c = s[i++];

            switch (c) {
            case '<':
                if (i < n && s[i] == '-') {
                    i++;
                    t.t = T_ARROW;
                } else {
                    pg_fail(P, line, "stray '<'");
                    goto fail;
                }
                break;
            case '/': t.t = T_SLASH; break;
            case '*': t.t = T_STAR; break;
            case '+': t.t = T_PLUS; break;
            case '?': t.t = T_Q; break;
            case '&': t.t = T_AMP; break;
            case '!': t.t = T_BANG; break;
            case '(': t.t = T_LP; break;
            case ')': t.t = T_RP; break;
            case '.': t.t = T_DOT; break;
            case '~': t.t = T_TILDE; break;
            case '{': t.t = T_LB; break;
            case '}': t.t = T_RB; break;
            case ';': t.t = T_SEMI; break;
            default:
                pg_fail(P, line, "unexpected character in the grammar");
                goto fail;
            }
        }
        rc = pg_grow((void**)&P->tk, &cap, P->ntk + 1, sizeof(gtok), (size_t)PG_MAX_GRAMMAR + 1);
        if (rc) {
            P->oom = rc == -1;
            pg_fail(P, line, rc == -1 ? "out of memory" : "grammar too large");
            goto fail;
        }
        P->tk[P->ntk++] = t;
        if (t.t == T_EOF)
            break;
    }
    free(tmp);
    return 0;
fail:
    free(tmp);
    return -1;
}

static const gtok* pg_cur(const pg_parse* P)
{
    return &P->tk[P->i < P->ntk ? P->i : P->ntk - 1];
}

static int pg_is(const pg_parse* P, int t)
{
    return pg_cur(P)->t == t;
}

static uint32_t pg_new_expr(pg_parse* P, uint8_t t, uint32_t a, uint32_t b)
{
    pg_t* G = P->G;
    int rc = pg_grow((void**)&G->ex, &G->capex, G->nex + 1, sizeof(pg_expr), PG_MAX_EXPRS);

    if (rc) {
        P->oom = rc == -1;
        pg_fail(P, pg_cur(P)->line, rc == -1 ? "out of memory" : "the grammar has too many expressions");
        return PG_NONE;
    }
    G->ex[G->nex].t = t;
    G->ex[G->nex].a = a;
    G->ex[G->nex].b = b;
    return (uint32_t)G->nex++;
}

static int pg_streq(const pg_t* G, uint32_t off, uint32_t len, const char* s)
{
    return strlen(s) == len && memcmp(G->pool + off, s, len) == 0;
}

static int pg_is_rule_start(const pg_parse* P)
{
    return P->i + 1 < P->ntk && P->tk[P->i].t == T_ID && P->tk[P->i + 1].t == T_ARROW;
}

static uint32_t pg_choice(pg_parse* P, unsigned depth);

static uint32_t pg_primary(pg_parse* P, unsigned depth)
{
    const gtok* t = pg_cur(P);
    uint32_t e;

    if (depth > 200) {
        pg_fail(P, t->line, "expressions nest too deep");
        return PG_NONE;
    }
    switch (t->t) {
    case T_ID:
        e = pg_new_expr(P, E_NAME, t->a, t->b);
        P->i++;
        return e;
    case T_STR:
        e = pg_new_expr(P, E_TEXT, t->a, t->b);
        P->i++;
        return e;
    case T_DOT:
        P->i++;
        return pg_new_expr(P, E_ANY, 0, 0);
    case T_LP:
        P->i++;
        e = pg_choice(P, depth + 1);
        if (e == PG_NONE)
            return PG_NONE;
        if (!pg_is(P, T_RP)) {
            pg_fail(P, pg_cur(P)->line, "expected ')'");
            return PG_NONE;
        }
        P->i++;
        return e;
    default:
        pg_fail(P, t->line, "expected a name, a string, '.' or '('");
        return PG_NONE;
    }
}

static uint32_t pg_prefixed(pg_parse* P, unsigned depth)
{
    const gtok* t = pg_cur(P);
    uint8_t kind = 0;
    uint32_t e;

    if (t->t == T_AMP)
        kind = E_AND;
    else if (t->t == T_BANG)
        kind = E_NOT;
    else if (t->t == T_TILDE)
        kind = E_DROP;
    if (kind) {
        P->i++;
        if (depth > 200) {
            pg_fail(P, t->line, "expressions nest too deep");
            return PG_NONE;
        }
        e = pg_prefixed(P, depth + 1);
        return e == PG_NONE ? PG_NONE : pg_new_expr(P, kind, e, 0);
    }
    e = pg_primary(P, depth);
    if (e == PG_NONE)
        return PG_NONE;
    for (unsigned suffixes = 0;; suffixes++) {
        t = pg_cur(P);
        if (suffixes >= 32 && (t->t == T_STAR || t->t == T_PLUS || t->t == T_Q)) {
            pg_fail(P, t->line, "too many repeat operators on one expression");
            return PG_NONE;
        }
        if (t->t == T_STAR)
            e = pg_new_expr(P, E_STAR, e, 0);
        else if (t->t == T_PLUS)
            e = pg_new_expr(P, E_PLUS, e, 0);
        else if (t->t == T_Q)
            e = pg_new_expr(P, E_OPT, e, 0);
        else
            return e;
        if (e == PG_NONE)
            return PG_NONE;
        P->i++;
    }
}

static uint32_t pg_list(pg_parse* P, uint8_t type, const uint32_t* items, size_t n)
{
    pg_t* G = P->G;
    size_t at = G->nkids;
    int rc;

    if (n == 1)
        return items[0];
    rc = pg_grow((void**)&G->kids, &G->capkids, G->nkids + n, sizeof(uint32_t), PG_MAX_EXPRS * 2u);
    if (rc) {
        P->oom = rc == -1;
        pg_fail(P, pg_cur(P)->line, rc == -1 ? "out of memory" : "the grammar is too large");
        return PG_NONE;
    }
    memcpy(G->kids + at, items, n * sizeof(uint32_t));
    G->nkids += n;
    return pg_new_expr(P, type, (uint32_t)at, (uint32_t)n);
}

static uint32_t pg_sequence(pg_parse* P, unsigned depth)
{
    uint32_t stack_items[16], *items = stack_items, e = PG_NONE;
    size_t n = 0, cap = 16;

    for (;;) {
        uint32_t x;

        if (pg_is(P, T_EOF) || pg_is(P, T_SLASH) || pg_is(P, T_RP) || pg_is(P, T_RB) || pg_is(P, T_SEMI) || pg_is_rule_start(P))
            break;
        x = pg_prefixed(P, depth);
        if (x == PG_NONE)
            goto out;
        if (n == cap) {
            uint32_t* g = (uint32_t*)malloc(cap * 2 * sizeof(uint32_t));

            if (!g) {
                P->oom = 1;
                pg_fail(P, pg_cur(P)->line, "out of memory");
                goto out;
            }
            memcpy(g, items, n * sizeof(uint32_t));
            if (items != stack_items)
                free(items);
            items = g;
            cap *= 2;
        }
        items[n++] = x;
    }
    if (n == 0) {
        pg_fail(P, pg_cur(P)->line, "expected an expression");
        goto out;
    }
    e = pg_list(P, E_SEQ, items, n);
out:
    if (items != stack_items)
        free(items);
    return e;
}

static uint32_t pg_choice(pg_parse* P, unsigned depth)
{
    uint32_t stack_items[16], *items = stack_items, e = PG_NONE;
    size_t n = 0, cap = 16;

    for (;;) {
        uint32_t x = pg_sequence(P, depth);

        if (x == PG_NONE)
            goto out;
        if (n == cap) {
            uint32_t* g = (uint32_t*)malloc(cap * 2 * sizeof(uint32_t));

            if (!g) {
                P->oom = 1;
                pg_fail(P, pg_cur(P)->line, "out of memory");
                goto out;
            }
            memcpy(g, items, n * sizeof(uint32_t));
            if (items != stack_items)
                free(items);
            items = g;
            cap *= 2;
        }
        items[n++] = x;
        if (!pg_is(P, T_SLASH))
            break;
        P->i++;
    }
    e = pg_list(P, E_CHOICE, items, n);
out:
    if (items != stack_items)
        free(items);
    return e;
}

static uint32_t pg_rule_for(pg_parse* P, uint32_t off, uint32_t len, int create, uint32_t line)
{
    pg_t* G = P->G;
    uint32_t i;
    int rc;

    for (i = 0; i < G->nrules; i++)
        if (G->rules[i].name_len == len && memcmp(G->pool + G->rules[i].name_off, G->pool + off, len) == 0)
            return i;
    if (!create)
        return PG_NONE;
    if (G->nrules >= PG_MAX_RULES) {
        pg_fail(P, line, "too many rules");
        return PG_NONE;
    }
    {
        size_t cap = G->caprules;

        rc = pg_grow((void**)&G->rules, &cap, (size_t)G->nrules + 1, sizeof(pg_rule), PG_MAX_RULES);
        G->caprules = (uint32_t)cap;
    }
    if (rc) {
        P->oom = rc == -1;
        pg_fail(P, line, "out of memory");
        return PG_NONE;
    }
    memset(&G->rules[G->nrules], 0, sizeof(pg_rule));
    G->rules[G->nrules].name_off = off;
    G->rules[G->nrules].name_len = len;
    G->rules[G->nrules].body = PG_NONE;
    G->rules[G->nrules].inl = G->pool[off] == '_';
    return G->nrules++;
}

static uint32_t pg_pratt_block(pg_parse* P, uint32_t owner)
{
    pg_t* G = P->G;
    const gtok* t = pg_cur(P);
    pg_pratt pr;
    int rc;

    P->i++;
    if (!pg_is(P, T_ID)) {
        pg_fail(P, t->line, "pratt needs the name of its atom rule");
        return PG_NONE;
    }
    pr.owner = owner;
    G->rules[owner].inl = 1;
    pr.atom = pg_rule_for(P, pg_cur(P)->a, pg_cur(P)->b, 1, pg_cur(P)->line);
    if (pr.atom == PG_NONE)
        return PG_NONE;
    P->i++;
    if (!pg_is(P, T_LB)) {
        pg_fail(P, pg_cur(P)->line, "expected '{' after the pratt atom");
        return PG_NONE;
    }
    P->i++;
    pr.op0 = (uint32_t)G->nops;
    pr.nops = 0;
    while (!pg_is(P, T_RB)) {
        const gtok* k = pg_cur(P);
        pg_op op;
        int right = 0, role;

        memset(&op, 0, sizeof(op));
        if (pg_is(P, T_SEMI)) {
            P->i++;
            continue;
        }
        if (!pg_is(P, T_ID)) {
            pg_fail(P, k->line, "expected infix, prefix or postfix");
            return PG_NONE;
        }
        if (pg_streq(G, k->a, k->b, "infix"))
            role = 0;
        else if (pg_streq(G, k->a, k->b, "prefix"))
            role = 1;
        else if (pg_streq(G, k->a, k->b, "postfix"))
            role = 2;
        else {
            pg_fail(P, k->line, "expected infix, prefix or postfix");
            return PG_NONE;
        }
        P->i++;
        if (role == 0) {
            if (!pg_is(P, T_ID) || !(pg_streq(G, pg_cur(P)->a, pg_cur(P)->b, "left") || pg_streq(G, pg_cur(P)->a, pg_cur(P)->b, "right"))) {
                pg_fail(P, pg_cur(P)->line, "infix needs left or right");
                return PG_NONE;
            }
            right = pg_streq(G, pg_cur(P)->a, pg_cur(P)->b, "right");
            P->i++;
        }
        if (!pg_is(P, T_NUM) || pg_cur(P)->a < 1 || pg_cur(P)->a > 1000) {
            pg_fail(P, pg_cur(P)->line, "the precedence must be a number in [1, 1000]");
            return PG_NONE;
        }
        op.prec = (uint16_t)pg_cur(P)->a;
        op.role = (uint8_t)role;
        op.right = (uint8_t)right;
        P->i++;
        if (role == 2) {
            if (!pg_is(P, T_ID)) {
                pg_fail(P, pg_cur(P)->line, "postfix needs the name of a rule");
                return PG_NONE;
            }
            op.is_text = 2;
            op.a = pg_cur(P)->a;
            op.b = pg_cur(P)->b;
            P->i++;
            goto add;
        }
        {
            int any = 0;

            while (pg_is(P, T_STR) || (pg_is(P, T_ID) && !pg_is_rule_start(P) && !pg_streq(G, pg_cur(P)->a, pg_cur(P)->b, "infix")
                                          && !pg_streq(G, pg_cur(P)->a, pg_cur(P)->b, "prefix") && !pg_streq(G, pg_cur(P)->a, pg_cur(P)->b, "postfix"))) {
                pg_op one = op;

                one.is_text = pg_is(P, T_STR) ? 1 : 2;
                one.a = pg_cur(P)->a;
                one.b = pg_cur(P)->b;
                P->i++;
                rc = pg_grow((void**)&G->ops, &G->capops, G->nops + 1, sizeof(pg_op), PG_MAX_OPS);
                if (rc) {
                    P->oom = rc == -1;
                    pg_fail(P, k->line, rc == -1 ? "out of memory" : "too many operators");
                    return PG_NONE;
                }
                G->ops[G->nops++] = one;
                pr.nops++;
                any = 1;
            }
            if (!any) {
                pg_fail(P, k->line, "an operator list needs at least one operator");
                return PG_NONE;
            }
            continue;
        }
    add:
        rc = pg_grow((void**)&G->ops, &G->capops, G->nops + 1, sizeof(pg_op), PG_MAX_OPS);
        if (rc) {
            P->oom = rc == -1;
            pg_fail(P, k->line, rc == -1 ? "out of memory" : "too many operators");
            return PG_NONE;
        }
        G->ops[G->nops++] = op;
        pr.nops++;
    }
    P->i++;
    if (pr.nops == 0) {
        pg_fail(P, t->line, "a pratt block needs at least one operator");
        return PG_NONE;
    }
    rc = pg_grow((void**)&G->pratts, &G->cappratt, G->npratt + 1, sizeof(pg_pratt), PG_MAX_RULES);
    if (rc) {
        P->oom = rc == -1;
        pg_fail(P, t->line, "out of memory");
        return PG_NONE;
    }
    G->pratts[G->npratt] = pr;
    return pg_new_expr(P, E_PRATT, (uint32_t)G->npratt++, 0);
}

static int pg_rules(pg_parse* P)
{
    pg_t* G = P->G;

    while (!pg_is(P, T_EOF)) {
        const gtok* t = pg_cur(P);
        uint32_t r, body;

        if (!pg_is_rule_start(P))
            return pg_fail(P, t->line, "expected 'name <-' to start a rule");
        r = pg_rule_for(P, t->a, t->b, 1, t->line);
        if (r == PG_NONE)
            return -1;
        if (G->rules[r].defined)
            return pg_fail(P, t->line, "a rule is defined twice");
        G->rules[r].defined = 1;
        P->i += 2;
        if (pg_is(P, T_ID) && pg_streq(G, pg_cur(P)->a, pg_cur(P)->b, "pratt") && P->i + 2 < P->ntk && P->tk[P->i + 1].t == T_ID && P->tk[P->i + 2].t == T_LB)
            body = pg_pratt_block(P, r);
        else
            body = pg_choice(P, 0);
        if (body == PG_NONE)
            return -1;
        G->rules[r].body = body;
        if (!pg_is(P, T_EOF) && !pg_is_rule_start(P))
            return pg_fail(P, pg_cur(P)->line, "expected the end of the rule");
    }
    if (G->nrules == 0)
        return pg_fail(P, 1, "the grammar has no rules");
    return 0;
}

static int pg_find_kind(const pg_t* G, const char* s, size_t n)
{
    uint32_t i, nr = dlp_lexer_rules(G->lexer);

    for (i = 0; i < nr; i++) {
        size_t len;
        const char* nm = dlp_lexer_name(G->lexer, i, &len);

        if (len == n && memcmp(nm, s, n) == 0)
            return (int)i;
    }
    return -1;
}

static int pg_resolve(pg_parse* P)
{
    pg_t* G = P->G;
    size_t i;
    uint32_t r;

    for (r = 0; r < G->nrules; r++) {
        if (!G->rules[r].defined)
            return pg_fail(P, 1, "a rule is used but never defined");
        if (pg_find_kind(G, G->pool + G->rules[r].name_off, G->rules[r].name_len) >= 0)
            return pg_fail(P, 1, "a rule has the name of a token");
    }
    for (i = 0; i < G->nex; i++) {
        pg_expr* e = &G->ex[i];

        if (e->t != E_NAME)
            continue;
        r = pg_rule_for(P, e->a, e->b, 0, 1);
        if (r != PG_NONE) {
            e->t = E_RULE;
            e->a = r;
            e->b = 0;
        } else {
            int k = pg_find_kind(G, G->pool + e->a, e->b);

            if (k < 0)
                return pg_fail(P, 1, "a name is neither a rule nor a token of the lexer");
            e->t = E_KIND;
            e->a = (uint32_t)k;
            e->b = 0;
        }
    }
    for (i = 0; i < G->nops; i++) {
        pg_op* o = &G->ops[i];

        if (o->is_text != 2)
            continue;
        if (o->role == 2) {
            r = pg_rule_for(P, o->a, o->b, 0, 1);
            if (r == PG_NONE)
                return pg_fail(P, 1, "a postfix names a rule that does not exist");
            if (G->rules[r].inl)
                return pg_fail(P, 1, "a postfix rule must not be an inline (_) rule");
            o->is_text = 0;
            o->a = r;
        } else {
            int k = pg_find_kind(G, G->pool + o->a, o->b);

            if (k < 0)
                return pg_fail(P, 1, "an operator names a token the lexer does not have");
            o->is_text = 0;
            o->a = (uint32_t)k;
            o->b = 0;
        }
    }
    return 0;
}

static int pg_nullable_expr(const pg_t* G, uint32_t e)
{
    const pg_expr* x = &G->ex[e];
    uint32_t i;

    switch (x->t) {
    case E_KIND: case E_TEXT: case E_ANY: case E_PRATT:
        return 0;
    case E_RULE:
        return G->rules[x->a].nullable;
    case E_SEQ:
        for (i = 0; i < x->b; i++)
            if (!pg_nullable_expr(G, G->kids[x->a + i]))
                return 0;
        return 1;
    case E_CHOICE:
        for (i = 0; i < x->b; i++)
            if (pg_nullable_expr(G, G->kids[x->a + i]))
                return 1;
        return 0;
    case E_PLUS: case E_DROP:
        return pg_nullable_expr(G, x->a);
    default:
        return 1;
    }
}

static void pg_lcalls(const pg_t* G, uint32_t e, uint8_t* set)
{
    const pg_expr* x = &G->ex[e];
    uint32_t i;

    switch (x->t) {
    case E_RULE:
        set[x->a] = 1;
        break;
    case E_SEQ:
        for (i = 0; i < x->b; i++) {
            pg_lcalls(G, G->kids[x->a + i], set);
            if (!pg_nullable_expr(G, G->kids[x->a + i]))
                break;
        }
        break;
    case E_CHOICE:
        for (i = 0; i < x->b; i++)
            pg_lcalls(G, G->kids[x->a + i], set);
        break;
    case E_STAR: case E_PLUS: case E_OPT: case E_AND: case E_NOT: case E_DROP:
        pg_lcalls(G, x->a, set);
        break;
    case E_PRATT:
        set[G->pratts[x->a].atom] = 1;
        break;
    default:
        break;
    }
}

static int pg_check_repeats(const pg_t* G, uint32_t e, unsigned depth)
{
    const pg_expr* x = &G->ex[e];
    uint32_t i;

    if (depth > 250)
        return -2;
    switch (x->t) {
    case E_STAR: case E_PLUS:
        if (pg_nullable_expr(G, x->a))
            return -1;
        return pg_check_repeats(G, x->a, depth + 1);
    case E_SEQ: case E_CHOICE:
        for (i = 0; i < x->b; i++) {
            int rc = pg_check_repeats(G, G->kids[x->a + i], depth + 1);

            if (rc)
                return rc;
        }
        return 0;
    case E_OPT: case E_AND: case E_NOT: case E_DROP:
        return pg_check_repeats(G, x->a, depth + 1);
    default:
        return 0;
    }
}

static int pg_analyze(pg_parse* P)
{
    pg_t* G = P->G;
    uint32_t r, k, changed;
    uint64_t* reach;
    size_t n = G->nrules, words, w;

    for (changed = 1; changed;) {
        changed = 0;
        for (r = 0; r < G->nrules; r++) {
            int nl = pg_nullable_expr(G, G->rules[r].body);

            if (nl && !G->rules[r].nullable) {
                G->rules[r].nullable = 1;
                changed = 1;
            }
        }
    }
    for (r = 0; r < G->nrules; r++) {
        int rc = pg_check_repeats(G, G->rules[r].body, 0);

        if (rc == -1)
            return pg_fail(P, 1, "a repetition of an expression that can match nothing loops forever");
        if (rc == -2)
            return pg_fail(P, 1, "expressions nest too deep");
    }
    for (w = 0; w < G->nops; w++)
        if (G->ops[w].role == 2 && G->rules[G->ops[w].a].nullable)
            return pg_fail(P, 1, "a postfix rule must consume a token");
    for (k = 0; k < G->npratt; k++) {
        const pg_rule* a = &G->rules[G->pratts[k].atom];

        if (a->inl || a->nullable)
            return pg_fail(P, 1, "a pratt atom must be a rule that is not inline and consumes a token");
    }
    words = (n + 63) / 64;
    reach = (uint64_t*)calloc(dyn_sat_mul(n, words), sizeof(uint64_t));
    if (!reach) {
        P->oom = 1;
        return pg_fail(P, 1, "out of memory");
    }
    {
        uint8_t* row = (uint8_t*)calloc(n ? n : 1, 1);

        if (!row) {
            free(reach);
            P->oom = 1;
            return pg_fail(P, 1, "out of memory");
        }
        for (r = 0; r < G->nrules; r++) {
            memset(row, 0, n);
            pg_lcalls(G, G->rules[r].body, row);
            for (k = 0; k < G->nrules; k++)
                if (row[k])
                    reach[(size_t)r * words + k / 64] |= (uint64_t)1 << (k % 64);
        }
        free(row);
    }
    for (k = 0; k < G->nrules; k++)
        for (r = 0; r < G->nrules; r++)
            if ((reach[(size_t)r * words + k / 64] >> (k % 64)) & 1)
                for (w = 0; w < words; w++)
                    reach[(size_t)r * words + w] |= reach[(size_t)k * words + w];
    for (r = 0; r < G->nrules; r++)
        if ((reach[(size_t)r * words + r / 64] >> (r % 64)) & 1) {
            snprintf(P->err, sizeof(P->err), "rule %.*s is left recursive; use a pratt block for operator expressions", (int)G->rules[r].name_len, G->pool + G->rules[r].name_off);
            free(reach);
            return -1;
        }
    free(reach);
    return 0;
}

typedef struct {
    uint8_t t;
    uint32_t a, b;
} pg_exp;

typedef struct {
    const pg_t* G;
    const uint16_t* tk;
    const uint32_t *ts, *te;
    const uint8_t* src;
    uint8_t* blk;
    uint16_t* nkind;
    uint32_t *nparent, *ntok, *ntend;
    size_t nn, ncap;
    uint64_t steps;
    uint32_t nt;
    uint32_t cur, last;
    unsigned depth;
    int quiet, oom, limit;
    uint32_t far;
    uint32_t nexp;
    pg_exp exp[PG_MAX_EXPECT];
} pg_run;

// The node columns share one block (R->blk), regrown by copy; the column pointers are interior to it.
static uint32_t pg_new_node(pg_run* R, uint32_t kind, uint32_t parent, uint32_t tok)
{
    if (R->nn == R->ncap) {
        size_t nc = R->ncap ? R->ncap * 2 : 1024;
        uint8_t* blk;

        if (nc > R->G->maxnodes)
            nc = R->G->maxnodes;
        if (R->nn >= nc) {
            R->limit = 3;
            return PG_NONE;
        }
        blk = (uint8_t*)malloc(dyn_sat_mul(nc, 3 * sizeof(uint32_t) + sizeof(uint16_t)));
        if (!blk) {
            R->oom = 1;
            return PG_NONE;
        }
        if (R->nn) {
            memcpy(blk, R->nparent, R->nn * sizeof(uint32_t));
            memcpy(blk + nc * 4, R->ntok, R->nn * sizeof(uint32_t));
            memcpy(blk + nc * 8, R->ntend, R->nn * sizeof(uint32_t));
            memcpy(blk + nc * 12, R->nkind, R->nn * sizeof(uint16_t));
        }
        free(R->blk);
        R->blk = blk;
        R->nparent = (uint32_t*)(void*)blk;
        R->ntok = (uint32_t*)(void*)(blk + nc * 4);
        R->ntend = (uint32_t*)(void*)(blk + nc * 8);
        R->nkind = (uint16_t*)(void*)(blk + nc * 12);
        R->ncap = nc;
    }
    R->nkind[R->nn] = (uint16_t)kind;
    R->nparent[R->nn] = parent;
    R->ntok[R->nn] = tok;
    R->ntend[R->nn] = tok;
    return (uint32_t)R->nn++;
}

static void pg_expect(pg_run* R, uint32_t pos, uint8_t t, uint32_t a, uint32_t b)
{
    uint32_t i;

    if (R->quiet || pos < R->far)
        return;
    if (pos > R->far) {
        R->far = pos;
        R->nexp = 0;
    }
    for (i = 0; i < R->nexp; i++)
        if (R->exp[i].t == t && R->exp[i].a == a && R->exp[i].b == b)
            return;
    if (R->nexp < PG_MAX_EXPECT) {
        R->exp[R->nexp].t = t;
        R->exp[R->nexp].a = a;
        R->exp[R->nexp].b = b;
        R->nexp++;
    }
}

static int64_t pg_expr_run(pg_run* R, uint32_t e, uint32_t pos);

static int pg_tok_text_eq(const pg_run* R, uint32_t pos, const pg_t* G, uint32_t off, uint32_t len)
{
    return R->te[pos] - R->ts[pos] == len && memcmp(R->src + R->ts[pos], G->pool + off, len) == 0;
}

static int pg_op_match(const pg_run* R, const pg_op* o, uint32_t pos)
{
    if (pos >= R->nt)
        return 0;
    if (R->tk[pos] == PG_TOK_ERROR)
        return 0;
    return o->is_text ? pg_tok_text_eq(R, pos, R->G, o->a, o->b) : R->tk[pos] == o->a;
}

static uint32_t pg_leaf(pg_run* R, uint32_t pos)
{
    uint32_t n = pg_new_node(R, R->G->nrk + R->tk[pos], R->cur, pos);

    if (n != PG_NONE)
        R->ntend[n] = pos + 1;
    return n;
}

static int64_t pg_rule_run(pg_run* R, uint32_t r, uint32_t pos)
{
    const pg_rule* rl = &R->G->rules[r];
    uint32_t node = PG_NONE, saved = R->cur;
    int64_t end;

    if (R->depth >= R->G->maxdepth) {
        R->limit = 1;
        return -2;
    }
    R->depth++;
    if (!rl->inl) {
        node = pg_new_node(R, rl->kind, R->cur, pos);
        if (node == PG_NONE) {
            R->depth--;
            return -2;
        }
        R->cur = node;
    }
    end = pg_expr_run(R, rl->body, pos);
    R->cur = saved;
    R->depth--;
    if (end < 0) {
        if (node != PG_NONE)
            R->nn = node;
        return end;
    }
    if (node != PG_NONE)
        R->ntend[node] = (uint32_t)end;
    R->last = node;
    return end;
}

static int64_t pg_pratt_run(pg_run* R, const pg_pratt* P, uint32_t minprec, uint32_t pos, uint32_t* root)
{
    const pg_t* G = R->G;
    uint32_t lhs = PG_NONE, o, parent = R->cur, kind = G->rules[P->owner].kind;
    int64_t r;

    if (R->depth >= G->maxdepth) {
        R->limit = 1;
        return -2;
    }
    R->depth++;
    for (o = 0; o < P->nops && pos < R->nt; o++) {
        const pg_op* op = &G->ops[P->op0 + o];
        uint32_t n, child;

        if (op->role != 1 || !pg_op_match(R, op, pos))
            continue;
        n = pg_new_node(R, kind, parent, pos);
        if (n != PG_NONE)
            R->cur = n;
        if (n == PG_NONE || pg_leaf(R, pos) == PG_NONE) {
            R->cur = parent;
            R->depth--;
            return -2;
        }
        r = pg_pratt_run(R, P, op->prec, pos + 1, &child);
        R->cur = parent;
        if (r < 0) {
            R->nn = n;
            R->depth--;
            return r;
        }
        R->ntend[n] = (uint32_t)r;
        lhs = n;
        pos = (uint32_t)r;
        break;
    }
    if (lhs == PG_NONE) {
        r = pg_rule_run(R, P->atom, pos);
        if (r < 0) {
            R->depth--;
            return r;
        }
        lhs = R->last;
        pos = (uint32_t)r;
        if (lhs == PG_NONE) {
            R->depth--;
            return -1;
        }
    }
    for (;;) {
        int matched = 0;

        if (pos >= R->nt)
            break;
        for (o = 0; o < P->nops && !matched; o++) {
            const pg_op* op = &G->ops[P->op0 + o];
            uint32_t w, rhs;

            if (op->role != 0 || op->prec < minprec || !pg_op_match(R, op, pos))
                continue;
            w = pg_new_node(R, kind, parent, R->ntok[lhs]);
            if (w == PG_NONE) {
                R->depth--;
                return -2;
            }
            R->nparent[lhs] = w;
            R->cur = w;
            if (pg_leaf(R, pos) == PG_NONE) {
                R->cur = parent;
                R->depth--;
                return -2;
            }
            r = pg_pratt_run(R, P, op->right ? op->prec : (uint32_t)op->prec + 1, pos + 1, &rhs);
            R->cur = parent;
            if (r == -2) {
                R->depth--;
                return -2;
            }
            if (r < 0) {
                R->nparent[lhs] = parent;
                R->nn = w;
                matched = 2;
                break;
            }
            R->ntend[w] = (uint32_t)r;
            lhs = w;
            pos = (uint32_t)r;
            matched = 1;
        }
        for (o = 0; o < P->nops && !matched; o++) {
            const pg_op* op = &G->ops[P->op0 + o];
            size_t saved;

            if (op->role != 2 || op->prec < minprec)
                continue;
            saved = R->nn;
            r = pg_rule_run(R, op->a, pos);
            if (r == -2) {
                R->depth--;
                return -2;
            }
            if (r < 0) {
                R->nn = saved;
                continue;
            }
            if (R->last == PG_NONE || (uint32_t)r == pos) {
                R->nn = saved;
                continue;
            }
            R->nparent[lhs] = R->last;
            R->ntok[R->last] = R->ntok[lhs];
            lhs = R->last;
            pos = (uint32_t)r;
            matched = 1;
        }
        if (matched != 1)
            break;
    }
    *root = lhs;
    R->depth--;
    return pos;
}

static int64_t pg_expr_run(pg_run* R, uint32_t e, uint32_t pos)
{
    const pg_t* G = R->G;
    const pg_expr* x = &G->ex[e];
    int64_t r;
    uint32_t i;
    size_t saved;

    if (++R->steps > G->maxsteps) {
        R->limit = 2;
        return -2;
    }
    switch (x->t) {
    case E_KIND:
        if (pos < R->nt && R->tk[pos] == x->a) {
            if (pg_leaf(R, pos) == PG_NONE)
                return -2;
            return (int64_t)pos + 1;
        }
        pg_expect(R, pos, E_KIND, x->a, 0);
        return -1;
    case E_TEXT:
        if (pos < R->nt && R->tk[pos] != PG_TOK_ERROR && pg_tok_text_eq(R, pos, G, x->a, x->b)) {
            if (pg_leaf(R, pos) == PG_NONE)
                return -2;
            return (int64_t)pos + 1;
        }
        pg_expect(R, pos, E_TEXT, x->a, x->b);
        return -1;
    case E_ANY:
        if (pos < R->nt && R->tk[pos] != PG_TOK_ERROR) {
            if (pg_leaf(R, pos) == PG_NONE)
                return -2;
            return (int64_t)pos + 1;
        }
        pg_expect(R, pos, E_ANY, 0, 0);
        return -1;
    case E_RULE:
        return pg_rule_run(R, x->a, pos);
    case E_SEQ:
        for (i = 0; i < x->b; i++) {
            r = pg_expr_run(R, G->kids[x->a + i], pos);
            if (r < 0)
                return r;
            pos = (uint32_t)r;
        }
        return pos;
    case E_CHOICE:
        for (i = 0; i < x->b; i++) {
            saved = R->nn;
            r = pg_expr_run(R, G->kids[x->a + i], pos);
            if (r != -1)
                return r;
            R->nn = saved;
        }
        return -1;
    case E_PLUS:
        r = pg_expr_run(R, x->a, pos);
        if (r < 0)
            return r;
        pos = (uint32_t)r;
        goto repeat;
    case E_STAR:
    repeat:
        for (;;) {
            saved = R->nn;
            r = pg_expr_run(R, x->a, pos);
            if (r == -2)
                return -2;
            if (r < 0) {
                R->nn = saved;
                return pos;
            }
            if ((uint32_t)r == pos)
                return pos;
            pos = (uint32_t)r;
        }
    case E_OPT:
        saved = R->nn;
        r = pg_expr_run(R, x->a, pos);
        if (r == -2)
            return -2;
        if (r < 0) {
            R->nn = saved;
            return pos;
        }
        return r;
    case E_AND:
    case E_NOT:
        saved = R->nn;
        R->quiet++;
        r = pg_expr_run(R, x->a, pos);
        R->quiet--;
        R->nn = saved;
        if (r == -2)
            return -2;
        if (x->t == E_AND)
            return r < 0 ? -1 : (int64_t)pos;
        return r < 0 ? (int64_t)pos : -1;
    case E_DROP:
        saved = R->nn;
        r = pg_expr_run(R, x->a, pos);
        if (r >= 0)
            R->nn = saved;
        return r;
    default: {
        uint32_t root = PG_NONE;

        r = pg_pratt_run(R, &G->pratts[x->a], 0, pos, &root);
        if (r >= 0)
            R->last = root;
        return r;
    }
    }
}

static int pg_finish(pg_parse* P, uint32_t start)
{
    pg_t* G = P->G;
    uint32_t r, ntok = dlp_lexer_rules(G->lexer), k = 0;
    uint32_t i;

    for (i = 0; i < G->npratt; i++)
        G->rules[G->pratts[i].owner].inl = 1;
    for (r = 0; r < G->nrules; r++) {
        int is_pratt = 0;

        for (i = 0; i < G->npratt; i++)
            if (G->pratts[i].owner == r)
                is_pratt = 1;
        if (!G->rules[r].inl || is_pratt)
            G->rules[r].kind = k++;
    }
    G->nrk = k;
    if ((uint64_t)k + ntok > 65535u)
        return pg_fail(P, 1, "too many node kinds (rules plus tokens must stay under 65535)");
    G->nkinds = k + ntok;
    if (G->rules[start].inl)
        return pg_fail(P, 1, "the start rule must not be an inline (_) rule or a pratt rule");
    G->start = start;
    return 0;
}

static int pg_opt_u32(JSContext* ctx, JSValueConst obj, const char* key, double lo, double hi, double* out, int* has)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, key);

    *has = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (JS_ToFloat64(ctx, out, v)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!(*out >= lo && *out <= hi) || *out != (double)(uint64_t)*out) {
        JS_ThrowRangeError(ctx, "Parser: %s must be an integer in [%.0f, %.0f]", key, lo, hi);
        return -1;
    }
    *has = 1;
    return 0;
}

static JSValue pg_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const okeys[] = { "start", "maxDepth", "maxSteps", "maxNodes" };
    pg_t* G = NULL;
    pg_parse P;
    const char* text = NULL;
    char* start_name = NULL;
    size_t tlen = 0, slen = 0;
    dlp_lexer* lx;
    JSValue ret = JS_EXCEPTION;
    double d;
    int has;
    uint32_t start = 0;

    memset(&P, 0, sizeof(P));
    if (argc < 2 || argc > 3)
        return JS_ThrowTypeError(ctx, "Parser: expected (grammar, lexer[, options])");
    if (!JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "Parser: grammar must be a string");
    lx = dlp_lexer_get(ctx, argv[1]);
    if (!lx)
        return JS_EXCEPTION;
    G = (pg_t*)calloc(1, sizeof(*G));
    if (!G)
        return JS_ThrowOutOfMemory(ctx);
    G->lexer = lx;
    G->lexer_val = JS_UNDEFINED;
    G->maxdepth = PG_DEF_DEPTH;
    G->maxsteps = PG_DEF_STEPS;
    G->maxnodes = PG_DEF_NODES;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsObject(argv[2])) {
            JS_ThrowTypeError(ctx, "Parser: options must be an object");
            goto done;
        }
        if (dyn_opts_strict(ctx, argv[2], okeys, 4) < 0)
            goto done;
        if (pg_opt_u32(ctx, argv[2], "maxDepth", 1, PG_MAX_DEPTH, &d, &has) < 0)
            goto done;
        if (has)
            G->maxdepth = (uint32_t)d;
        if (pg_opt_u32(ctx, argv[2], "maxSteps", 1, PG_MAX_STEPS, &d, &has) < 0)
            goto done;
        if (has)
            G->maxsteps = (uint64_t)d;
        if (pg_opt_u32(ctx, argv[2], "maxNodes", 1, PG_MAX_NODES, &d, &has) < 0)
            goto done;
        if (has)
            G->maxnodes = (uint32_t)d;
        {
            JSValue v = JS_GetPropertyStr(ctx, argv[2], "start");

            if (JS_IsException(v))
                goto done;
            if (!JS_IsUndefined(v)) {
                const char* sn;

                if (!JS_IsString(v)) {
                    JS_FreeValue(ctx, v);
                    JS_ThrowTypeError(ctx, "Parser: start must be a rule name");
                    goto done;
                }
                sn = JS_ToCStringLen(ctx, &slen, v);
                JS_FreeValue(ctx, v);
                if (!sn)
                    goto done;
                start_name = (char*)malloc(slen + 1);
                if (!start_name) {
                    JS_FreeCString(ctx, sn);
                    JS_ThrowOutOfMemory(ctx);
                    goto done;
                }
                memcpy(start_name, sn, slen);
                start_name[slen] = 0;
                JS_FreeCString(ctx, sn);
            }
        }
    }
    text = JS_ToCStringLen(ctx, &tlen, argv[0]);
    if (!text)
        goto done;
    if (tlen == 0 || tlen > PG_MAX_GRAMMAR || memchr(text, 0, tlen)) {
        JS_ThrowRangeError(ctx, "Parser: the grammar must be 1 to %u bytes without NUL", PG_MAX_GRAMMAR);
        goto done;
    }
    P.G = G;
    if (pg_lex(&P, (const uint8_t*)text, tlen) < 0 || pg_rules(&P) < 0 || pg_resolve(&P) < 0 || pg_analyze(&P) < 0)
        goto bad;
    if (start_name) {
        uint32_t i;

        for (i = 0; i < G->nrules; i++)
            if (G->rules[i].name_len == slen && memcmp(G->pool + G->rules[i].name_off, start_name, slen) == 0)
                break;
        if (i == G->nrules) {
            JS_ThrowRangeError(ctx, "Parser: start rule %s does not exist", start_name);
            goto done;
        }
        start = i;
    }
    if (pg_finish(&P, start) < 0)
        goto bad;
    {
        pg_t* owned = G;

        G = NULL;
        ret = dyn_plain_wrap(ctx, new_target, pg_class_id, owned, pg_free);
        if (!JS_IsException(ret))
            owned->lexer_val = JS_DupValue(ctx, argv[1]);
    }
    goto done;
bad:
    if (P.oom)
        JS_ThrowOutOfMemory(ctx);
    else
        JS_ThrowRangeError(ctx, "Parser: %s", P.err[0] ? P.err : "bad grammar");
done:
    JS_FreeCString(ctx, text);
    free(start_name);
    free(P.tk);
    pg_free(G);
    return ret;
}

static pg_t* pg_this(JSContext* ctx, JSValueConst v)
{
    return (pg_t*)dyn_plain_get(ctx, v, pg_class_id);
}

static size_t pg_describe(const pg_run* R, uint32_t pos, char* out, size_t cap)
{
    const pg_t* G = R->G;
    size_t n = 0, len = 0, tl, i;
    const char* nm;

    if (pos >= R->nt)
        return (size_t)snprintf(out, cap, "end of input");
    if (R->tk[pos] == PG_TOK_ERROR)
        return (size_t)snprintf(out, cap, "unrecognized input");
    nm = dlp_lexer_name(G->lexer, R->tk[pos], &len);
    n = (size_t)snprintf(out, cap, "%.*s \"", (int)len, nm);
    tl = R->te[pos] - R->ts[pos];
    for (i = 0; i < tl && i < 24 && n + 4 < cap; i++) {
        uint8_t c = R->src[R->ts[pos] + i];

        out[n++] = (c >= 32 && c < 127 && c != '"') ? (char)c : '?';
    }
    if (n + 2 < cap) {
        out[n++] = '"';
        out[n] = 0;
    }
    return n;
}

static size_t pg_adv(size_t n, int w, size_t cap)
{
    size_t r = n + (w > 0 ? (size_t)w : 0);

    return r < cap ? r : cap - 1;
}

static JSValue pg_syntax_error(JSContext* ctx, const pg_run* R, uint32_t pos)
{
    char found[96], msg[512];
    JSValue ex, arr;
    uint32_t i, off;
    size_t n;

    pg_describe(R, pos, found, sizeof(found));
    n = (size_t)snprintf(msg, sizeof(msg), "Parser: unexpected %s", found);
    if (R->nexp && pos == R->far) {
        n = pg_adv(n, snprintf(msg + n, sizeof(msg) - n, "; expected "), sizeof(msg));
        for (i = 0; i < R->nexp && n + 40 < sizeof(msg); i++) {
            const pg_exp* x = &R->exp[i];

            if (x->t == E_KIND) {
                size_t len;
                const char* nm = dlp_lexer_name(R->G->lexer, x->a, &len);

                n = pg_adv(n, snprintf(msg + n, sizeof(msg) - n, "%s%.*s", i ? ", " : "", (int)len, nm), sizeof(msg));
            } else if (x->t == E_TEXT) {
                n = pg_adv(n, snprintf(msg + n, sizeof(msg) - n, "%s\"%.*s\"", i ? ", " : "", (int)(x->b > 24 ? 24 : x->b), R->G->pool + x->a), sizeof(msg));
            } else if (x->t == PG_EXPECT_EOI) {
                n = pg_adv(n, snprintf(msg + n, sizeof(msg) - n, "%send of input", i ? ", " : ""), sizeof(msg));
            } else {
                n = pg_adv(n, snprintf(msg + n, sizeof(msg) - n, "%sany token", i ? ", " : ""), sizeof(msg));
            }
        }
    }
    off = pos < R->nt ? R->ts[pos] : (R->nt ? R->te[R->nt - 1] : 0);
    JS_ThrowSyntaxError(ctx, "%s", msg);
    ex = JS_GetException(ctx);
    if (dlp_annotate(ctx, ex, "offset", JS_NewUint32(ctx, off)) < 0 || dlp_annotate(ctx, ex, "token", JS_NewUint32(ctx, pos)) < 0) {
        JS_FreeValue(ctx, ex);
        return JS_EXCEPTION;
    }
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        JS_FreeValue(ctx, ex);
        return JS_EXCEPTION;
    }
    {
        for (i = 0; R->nexp && pos == R->far && i < R->nexp; i++) {
            const pg_exp* x = &R->exp[i];
            char one[64];
            size_t len = 0;
            const char* nm;

            if (x->t == E_KIND) {
                nm = dlp_lexer_name(R->G->lexer, x->a, &len);
            } else if (x->t == E_TEXT) {
                len = x->b > 60 ? 60 : x->b;
                memcpy(one, R->G->pool + x->a, len);
                nm = one;
            } else {
                nm = x->t == PG_EXPECT_EOI ? "end of input" : "any token";
                len = strlen(nm);
            }
            if (JS_SetPropertyUint32(ctx, arr, i, JS_NewStringLen(ctx, nm, len)) < 0) {
                JS_FreeValue(ctx, arr);
                JS_FreeValue(ctx, ex);
                return JS_EXCEPTION;
            }
        }
        if (dlp_annotate(ctx, ex, "expected", arr) < 0) {
            JS_FreeValue(ctx, ex);
            return JS_EXCEPTION;
        }
    }
    JS_Throw(ctx, ex);
    return JS_EXCEPTION;
}

static JSValue pg_parse_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    pg_t* G = pg_this(ctx, this_val);
    const uint8_t* in = NULL;
    const char* cstr = NULL;
    size_t n = 0, i;
    dlp_tokens tk;
    pg_run R;
    int64_t end;
    JSValue ret = JS_EXCEPTION;
    const char** names = NULL;
    size_t* lens = NULL;

    if (!G)
        return JS_EXCEPTION;
    if (argc != 1)
        return JS_ThrowTypeError(ctx, "Parser.parse: expected (input)");
    if (dlp_input_bytes(ctx, argv[0], "Parser.parse", &in, &n, &cstr) < 0)
        return JS_EXCEPTION;
    if (n > 0xfffffffeu) {
        JS_FreeCString(ctx, cstr);
        return JS_ThrowRangeError(ctx, "Parser.parse: input is longer than 2^32 - 2 bytes");
    }
    memset(&tk, 0, sizeof(tk));
    memset(&R, 0, sizeof(R));
    if (dlp_lexer_run(G->lexer, in, n, &tk) < 0) {
        JS_FreeCString(ctx, cstr);
        free(tk.kind);
        free(tk.start);
        free(tk.end);
        return JS_ThrowOutOfMemory(ctx);
    }
    R.G = G;
    R.tk = tk.kind;
    R.ts = tk.start;
    R.te = tk.end;
    R.nt = (uint32_t)tk.n;
    R.src = in;
    R.cur = PG_NONE;
    R.last = PG_NONE;
    end = pg_rule_run(&R, G->start, 0);
    if (end >= 0 && (uint32_t)end == R.nt) {
        uint32_t nk = G->nkinds;
        uint32_t r;

        names = (const char**)calloc(nk ? nk : 1, sizeof(char*));
        lens = (size_t*)calloc(nk ? nk : 1, sizeof(size_t));
        if (!names || !lens) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        for (r = 0; r < G->nrules; r++) {
            int is_owner = 0;
            uint32_t j;

            for (j = 0; j < G->npratt; j++)
                if (G->pratts[j].owner == r)
                    is_owner = 1;
            if (!G->rules[r].inl || is_owner) {
                names[G->rules[r].kind] = G->pool + G->rules[r].name_off;
                lens[G->rules[r].kind] = G->rules[r].name_len;
            }
        }
        for (i = 0; i < dlp_lexer_rules(G->lexer); i++)
            names[G->nrk + i] = dlp_lexer_name(G->lexer, (uint32_t)i, &lens[G->nrk + i]);
        {
#ifdef CONFIG_NATIVE_MODULE_MMAPDS
            JSValue tree = mds_ast_from_native(ctx, (uint32_t)R.nn, R.nparent, R.nkind, R.ntok, R.ntok, R.ntend, names, lens, nk);
#else
            JSValue tree = JS_ThrowTypeError(ctx, "Parser.parse: dyna:mmapds module is required for SyntaxTree");
#endif
            JSValue toks, obj;

            if (JS_IsException(tree))
                goto done;
            toks = dlp_tokens_to_js(ctx, &tk);
            if (JS_IsException(toks)) {
                JS_FreeValue(ctx, tree);
                goto done;
            }
            obj = JS_NewObject(ctx);
            if (JS_IsException(obj)) {
                JS_FreeValue(ctx, tree);
                JS_FreeValue(ctx, toks);
                goto done;
            }
            if (JS_SetPropertyStr(ctx, obj, "tree", tree) < 0) {
                JS_FreeValue(ctx, toks);
                JS_FreeValue(ctx, obj);
                goto done;
            }
            if (JS_SetPropertyStr(ctx, obj, "tokens", toks) < 0) {
                JS_FreeValue(ctx, obj);
                goto done;
            }
            ret = obj;
        }
        goto done;
    }
    if (end == -2) {
        if (R.oom)
            JS_ThrowOutOfMemory(ctx);
        else if (R.limit == 1)
            JS_ThrowRangeError(ctx, "Parser: rules nest deeper than maxDepth (%u)", G->maxdepth);
        else if (R.limit == 2)
            JS_ThrowRangeError(ctx, "Parser: more than maxSteps (%.0f) steps", (double)G->maxsteps);
        else
            JS_ThrowRangeError(ctx, "Parser: more than maxNodes (%u) nodes", G->maxnodes);
        goto done;
    }
    {
        uint32_t pos = R.far;

        if (end >= 0 && (uint32_t)end > pos) {
            pos = (uint32_t)end;
            R.far = pos;
            R.nexp = 1;
            R.exp[0].t = PG_EXPECT_EOI;
        }
        pg_syntax_error(ctx, &R, pos);
    }
done:
    JS_FreeCString(ctx, cstr);
    free(tk.kind);
    free(tk.start);
    free(tk.end);
    free(R.blk);
    free(names);
    free(lens);
    return ret;
}

static JSValue pg_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    pg_t* G = pg_this(ctx, this_val);
    uint32_t i, k = 0;
    JSValue arr;

    if (!G)
        return JS_EXCEPTION;
    if (magic == 0)
        return JS_DupValue(ctx, G->lexer_val);
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < G->nrules; i++) {
        JSValue s = JS_NewStringLen(ctx, G->pool + G->rules[i].name_off, G->rules[i].name_len);

        if (JS_IsException(s) || JS_SetPropertyUint32(ctx, arr, k++, s) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static const JSCFunctionListEntry pg_proto[] = {
    JS_CGETSET_MAGIC_DEF("lexer", pg_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("rules", pg_get, NULL, 1),
    JS_CFUNC_DEF("parse", 1, pg_parse_js),
};

int dlp_parser_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_plain_class(ctx, m, &pg_class_id, &pg_cdef, pg_proto, (int)countof(pg_proto), pg_ctor, "Parser");
}

#endif
