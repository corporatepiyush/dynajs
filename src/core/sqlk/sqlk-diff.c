#include "../dyn-sqlk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char* p;
    size_t len, cap;
} dbuf_t;

typedef struct {
    sqlk_diff_t* o;
    sqlk_realloc_fn* ra;
    void* ud;
    sqlk_dialect_t d;
    const char* schema;
    int allow_destructive;
    uint32_t* up_off;
    uint32_t nup, cup;
    uint32_t* down_off;
    uint32_t ndown, cdown;
    uint32_t* op_tab;
    uint32_t* op_name;
    uint32_t rebuild_seq;
} sd_t;

static void sd_fail(sd_t* c, const char* why)
{
    if (!c->o->err)
        c->o->err = why;
}

static void sd_limit(sd_t* c, const char* why)
{
    if (!c->o->err) {
        c->o->err = why;
        c->o->limit = 1;
    }
}

static void sd_oom(sd_t* c)
{
    sd_fail(c, "out of memory");
    c->o->oom = 1;
}

static int sd_utf8(const char* s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t a = (uint8_t)s[i];
        uint32_t cp;
        size_t need;
        if (a == 0)
            return 0;
        if (a < 0x80) {
            i++;
            continue;
        }
        need = a < 0xc2 ? 9 : a < 0xe0 ? 2 : a < 0xf0 ? 3 : a < 0xf5 ? 4 : 9;
        if (need == 9 || i + need > n)
            return 0;
        if (need == 2) {
            uint8_t b = (uint8_t)s[i + 1];
            if ((b & 0xc0) != 0x80)
                return 0;
            cp = ((uint32_t)(a & 0x1f) << 6) | (b & 0x3f);
        } else if (need == 3) {
            uint8_t b = (uint8_t)s[i + 1], c2 = (uint8_t)s[i + 2];
            if ((b & 0xc0) != 0x80 || (c2 & 0xc0) != 0x80)
                return 0;
            cp = ((uint32_t)(a & 0x0f) << 12) | ((uint32_t)(b & 0x3f) << 6) | (c2 & 0x3f);
            if (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))
                return 0;
        } else {
            uint8_t b = (uint8_t)s[i + 1], c2 = (uint8_t)s[i + 2], d2 = (uint8_t)s[i + 3];
            if ((b & 0xc0) != 0x80 || (c2 & 0xc0) != 0x80 || (d2 & 0xc0) != 0x80)
                return 0;
            cp = ((uint32_t)(a & 0x07) << 18) | ((uint32_t)(b & 0x3f) << 12) | ((uint32_t)(c2 & 0x3f) << 6) | (d2 & 0x3f);
            if (cp < 0x10000 || cp > 0x10ffff)
                return 0;
        }
        i += need;
    }
    return 1;
}

static int sd_check_ident(sd_t* c, const char* s)
{
    size_t n;
    if (!s || !s[0]) {
        sd_fail(c, "identifier must be non-empty");
        return -1;
    }
    n = strlen(s);
    if (!sd_utf8(s, n)) {
        sd_fail(c, "identifier holds NUL, a lone surrogate or invalid UTF-8");
        return -1;
    }
    if (c->d == SQLK_PG && n > SQLK_MAX_IDENT_PG) {
        sd_limit(c, "postgres identifier exceeds 63 bytes");
        return -1;
    }
    if (n > SQLK_MAX_IDENT) {
        sd_limit(c, "identifier exceeds 1024 bytes");
        return -1;
    }
    return 0;
}

static void db_put(sd_t* c, dbuf_t* b, const char* s, size_t n)
{
    if (c->o->err || !n)
        return;
    if (n > SQLK_MAX_SQL * 4u - b->len) {
        sd_limit(c, "DDL statement exceeds size limit");
        return;
    }
    if (b->len + n + 1u > b->cap) {
        size_t cap = b->cap ? b->cap : 256u;
        char* np;
        while (cap < b->len + n + 1u) {
            if (cap > SIZE_MAX / 2u) {
                sd_oom(c);
                return;
            }
            cap *= 2u;
        }
        np = (char*)c->ra(c->ud, b->p, cap);
        if (!np) {
            sd_oom(c);
            return;
        }
        b->p = np;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

static void db_str(sd_t* c, dbuf_t* b, const char* s)
{
    if (s)
        db_put(c, b, s, strlen(s));
}

static void db_ident(sd_t* c, dbuf_t* b, const char* s)
{
    char q = c->d == SQLK_PG ? '"' : '`';
    size_t i, n;
    if (sd_check_ident(c, s))
        return;
    n = strlen(s);
    db_put(c, b, &q, 1);
    for (i = 0; i < n && !c->o->err; i++) {
        db_put(c, b, s + i, 1);
        if (s[i] == q)
            db_put(c, b, &q, 1);
    }
    db_put(c, b, &q, 1);
}

static void db_qtable(sd_t* c, dbuf_t* b, const char* t)
{
    if (c->d == SQLK_PG && c->schema && c->schema[0]) {
        db_ident(c, b, c->schema);
        db_put(c, b, ".", 1);
    }
    db_ident(c, b, t);
}

static uint32_t sd_intern(sd_t* c, const char* s, size_t n)
{
    sqlk_diff_t* o = c->o;
    uint32_t off;
    if (o->err)
        return 0;
    if (n + 1u > SIZE_MAX - o->sp_len || o->sp_len + n + 1u > (size_t)UINT32_MAX - 16u) {
        sd_limit(c, "migration output exceeds arena limit");
        return 0;
    }
    if (o->sp_len + n + 1u > o->sp_cap) {
        size_t cap = o->sp_cap ? o->sp_cap : 1024u;
        char* np;
        while (cap < o->sp_len + n + 1u) {
            if (cap > SIZE_MAX / 2u) {
                sd_oom(c);
                return 0;
            }
            cap *= 2u;
        }
        np = (char*)c->ra(c->ud, o->strpool, cap);
        if (!np) {
            sd_oom(c);
            return 0;
        }
        o->strpool = np;
        o->sp_cap = cap;
    }
    if (o->sp_len == 0) {
        o->strpool[0] = 0;
        o->sp_len = 1;
    }
    off = (uint32_t)o->sp_len;
    if (n)
        memcpy(o->strpool + off, s, n);
    o->strpool[off + n] = 0;
    o->sp_len += n + 1u;
    return off;
}

static void sd_push_sql(sd_t* c, int is_down, dbuf_t* b)
{
    uint32_t off;
    uint32_t** arr = is_down ? &c->down_off : &c->up_off;
    uint32_t* cnt = is_down ? &c->ndown : &c->nup;
    uint32_t* cap = is_down ? &c->cdown : &c->cup;
    if (c->o->err || !b->len)
        return;
    off = sd_intern(c, b->p, b->len);
    if (c->o->err)
        return;
    if (*cnt == *cap) {
        uint32_t nc = *cap ? *cap * 2u : 16u;
        uint32_t* np;
        if (*cap > UINT32_MAX / 2u) {
            sd_oom(c);
            return;
        }
        np = (uint32_t*)c->ra(c->ud, *arr, (size_t)nc * sizeof *np);
        if (!np) {
            sd_oom(c);
            return;
        }
        *arr = np;
        *cap = nc;
    }
    (*arr)[(*cnt)++] = off;
}

static void sd_push_op(sd_t* c, sqlk_diff_kind_t kind, int destructive, const char* table, const char* name)
{
    sqlk_diff_t* o = c->o;
    uint32_t t_off, n_off;
    if (o->err)
        return;
    if (destructive)
        o->destructive = 1;
    if (destructive && !c->allow_destructive) {
        if (kind == SQLK_DIFF_DROP_TABLE)
            sd_fail(c, "destructive migration drops a table (set allowDestructive: true to allow)");
        else if (kind == SQLK_DIFF_DROP_COLUMN)
            sd_fail(c, "destructive migration drops a column (set allowDestructive: true to allow)");
        else
            sd_fail(c, "destructive schema change blocked (set allowDestructive: true to allow)");
        return;
    }
    t_off = sd_intern(c, table, strlen(table));
    n_off = name ? sd_intern(c, name, strlen(name)) : 0u;
    if (o->err)
        return;
    if (o->nops == o->cops) {
        uint32_t nc = o->cops ? o->cops * 2u : 16u;
        sqlk_diff_op_t* no;
        uint32_t *nt, *nn;
        if (o->cops > UINT32_MAX / 2u) {
            sd_oom(c);
            return;
        }
        no = (sqlk_diff_op_t*)c->ra(c->ud, o->ops, (size_t)nc * sizeof *no);
        if (!no) {
            sd_oom(c);
            return;
        }
        o->ops = no;
        nt = (uint32_t*)c->ra(c->ud, c->op_tab, (size_t)nc * sizeof *nt);
        if (!nt) {
            sd_oom(c);
            return;
        }
        c->op_tab = nt;
        nn = (uint32_t*)c->ra(c->ud, c->op_name, (size_t)nc * sizeof *nn);
        if (!nn) {
            sd_oom(c);
            return;
        }
        c->op_name = nn;
        o->cops = nc;
    }
    o->ops[o->nops].kind = (uint8_t)kind;
    o->ops[o->nops].destructive = destructive;
    o->ops[o->nops].table = NULL;
    o->ops[o->nops].name = NULL;
    c->op_tab[o->nops] = t_off;
    c->op_name[o->nops] = n_off;
    o->nops++;
}

static uint32_t fnv1a_str(const char* s, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h;
}

typedef struct {
    uint32_t* slots;
    uint32_t cap;
} str_ht_t;

static int ht_build_tables(sd_t* c, const sqlk_table_t* tabs, uint32_t n, str_ht_t* ht)
{
    uint32_t cap = 16u, i;
    while (cap < n * 2u + 4u) {
        if (cap > UINT32_MAX / 2u) {
            sd_oom(c);
            return -1;
        }
        cap *= 2u;
    }
    ht->slots = (uint32_t*)c->ra(c->ud, NULL, (size_t)cap * sizeof *ht->slots);
    if (!ht->slots) {
        sd_oom(c);
        return -1;
    }
    ht->cap = cap;
    memset(ht->slots, 0xff, (size_t)cap * sizeof *ht->slots);
    for (i = 0; i < n; i++) {
        const char* nm = tabs[i].name;
        uint32_t mask = cap - 1u, idx;
        if (sd_check_ident(c, nm))
            return -1;
        idx = fnv1a_str(nm, strlen(nm)) & mask;
        while (ht->slots[idx] != UINT32_MAX) {
            if (strcmp(tabs[ht->slots[idx]].name, nm) == 0) {
                sd_fail(c, "duplicate table name in schema");
                return -1;
            }
            idx = (idx + 1u) & mask;
        }
        ht->slots[idx] = i;
    }
    return 0;
}

static uint32_t ht_find_table(const str_ht_t* ht, const sqlk_table_t* tabs, const char* name)
{
    uint32_t mask = ht->cap - 1u, idx = fnv1a_str(name, strlen(name)) & mask;
    while (ht->slots[idx] != UINT32_MAX) {
        uint32_t ti = ht->slots[idx];
        if (strcmp(tabs[ti].name, name) == 0)
            return ti;
        idx = (idx + 1u) & mask;
    }
    return UINT32_MAX;
}

static int ht_build_cols(sd_t* c, const sqlk_col_t* cols, uint32_t n, str_ht_t* ht)
{
    uint32_t cap = 8u, i;
    while (cap < n * 2u + 4u) {
        if (cap > UINT32_MAX / 2u) {
            sd_oom(c);
            return -1;
        }
        cap *= 2u;
    }
    ht->slots = (uint32_t*)c->ra(c->ud, NULL, (size_t)cap * sizeof *ht->slots);
    if (!ht->slots) {
        sd_oom(c);
        return -1;
    }
    ht->cap = cap;
    memset(ht->slots, 0xff, (size_t)cap * sizeof *ht->slots);
    for (i = 0; i < n; i++) {
        const char* nm = cols[i].name;
        uint32_t mask = cap - 1u, idx;
        if (sd_check_ident(c, nm))
            return -1;
        idx = fnv1a_str(nm, strlen(nm)) & mask;
        while (ht->slots[idx] != UINT32_MAX) {
            if (strcmp(cols[ht->slots[idx]].name, nm) == 0) {
                sd_fail(c, "duplicate column name in table");
                return -1;
            }
            idx = (idx + 1u) & mask;
        }
        ht->slots[idx] = i;
    }
    return 0;
}

static uint32_t ht_find_col(const str_ht_t* ht, const sqlk_col_t* cols, const char* name)
{
    uint32_t mask = ht->cap - 1u, idx = fnv1a_str(name, strlen(name)) & mask;
    while (ht->slots[idx] != UINT32_MAX) {
        uint32_t ci = ht->slots[idx];
        if (strcmp(cols[ci].name, name) == 0)
            return ci;
        idx = (idx + 1u) & mask;
    }
    return UINT32_MAX;
}

static void ht_free(sd_t* c, str_ht_t* ht)
{
    if (ht->slots) {
        c->ra(c->ud, ht->slots, 0);
        ht->slots = NULL;
    }
}

/* Normalize SQL type for fair equality checks without spurious alters. */
static void canon_type(const char* raw, sqlk_dialect_t d, char out[128])
{
    char tmp[128];
    size_t i = 0, o = 0, n;
    int sp = 1;
    static const struct { const char* from; const char* to; } aliases[] = {
        { "int", "integer" }, { "int4", "integer" }, { "mediumint", "integer" },
        { "int2", "smallint" }, { "int8", "bigint" }, { "bool", "boolean" },
        { "float4", "real" }, { "float8", "double precision" }, { "float", "double precision" },
        { "timestamp with time zone", "timestamptz" }, { "timestamp without time zone", "timestamp" },
    };
    size_t ai;
    if (!raw || !raw[0]) {
        (void)d;
        snprintf(out, 128, "text");
        return;
    }
    n = strlen(raw);
    while (i < n && o + 1u < sizeof tmp) {
        unsigned char ch = (unsigned char)raw[i++];
        if (ch <= ' ') {
            if (!sp && o > 0) {
                tmp[o++] = ' ';
                sp = 1;
            }
            continue;
        }
        if (ch == '(' || ch == ')' || ch == ',') {
            if (o > 0 && tmp[o - 1] == ' ')
                o--;
            tmp[o++] = (char)ch;
            sp = 1;
            continue;
        }
        if (ch >= 'A' && ch <= 'Z')
            ch = (unsigned char)(ch + 32);
        tmp[o++] = (char)ch;
        sp = 0;
    }
    if (o > 0 && tmp[o - 1] == ' ')
        o--;
    tmp[o] = 0;

    if (strncmp(tmp, "character varying", 17) == 0 && (tmp[17] == 0 || tmp[17] == '('))
        snprintf(out, 128, "varchar%s", tmp + 17);
    else if (strncmp(tmp, "decimal", 7) == 0 && (tmp[7] == 0 || tmp[7] == '('))
        snprintf(out, 128, "numeric%s", tmp + 7);
    else if (d == SQLK_PG && strcmp(tmp, "blob") == 0)
        snprintf(out, 128, "bytea");
    else if (d == SQLK_SQLITE && strcmp(tmp, "bytea") == 0)
        snprintf(out, 128, "blob");
    else {
        const char* mapped = tmp;
        for (ai = 0; ai < sizeof aliases / sizeof aliases[0]; ai++) {
            if (strcmp(tmp, aliases[ai].from) == 0) {
                mapped = aliases[ai].to;
                break;
            }
        }
        snprintf(out, 128, "%s", mapped);
    }
}

static void emit_type(sd_t* c, dbuf_t* b, const char* raw, int autoincrement)
{
    char ct[128];
    if (!raw || !raw[0]) {
        sd_fail(c, "column type must be non-empty");
        return;
    }
    if (!sd_utf8(raw, strlen(raw))) {
        sd_fail(c, "column type holds invalid UTF-8 or NUL");
        return;
    }
    canon_type(raw, c->d, ct);
    if (c->d == SQLK_PG && autoincrement) {
        if (strcmp(ct, "bigint") == 0)
            db_str(c, b, "BIGINT GENERATED BY DEFAULT AS IDENTITY");
        else
            db_str(c, b, "INTEGER GENERATED BY DEFAULT AS IDENTITY");
        return;
    }
    db_str(c, b, raw);
}

static void canon_default(const char* raw, char out[256])
{
    size_t i = 0, n, o = 0;
    if (!raw) {
        out[0] = 0;
        return;
    }
    n = strlen(raw);
    while (n > 0 && (unsigned char)raw[n - 1] <= ' ')
        n--;
    while (i < n && (unsigned char)raw[i] <= ' ')
        i++;
    while (n - i >= 2 && raw[i] == '(' && raw[n - 1] == ')') {
        int d = 0, wrapped = 1;
        size_t k;
        for (k = i; k < n - 1; k++) {
            if (raw[k] == '\'') {
                k++;
                while (k < n - 1 && (raw[k] != '\'' || (k + 1 < n - 1 && raw[k + 1] == '\''))) {
                    if (raw[k] == '\'' && raw[k + 1] == '\'')
                        k++;
                    k++;
                }
            } else if (raw[k] == '(')
                d++;
            else if (raw[k] == ')') {
                d--;
                if (d == 0) {
                    wrapped = 0;
                    break;
                }
            }
        }
        if (!wrapped)
            break;
        i++;
        n--;
    }
    while (i < n && o + 1u < 256u)
        out[o++] = raw[i++];
    /* Strip PG ::type suffix on defaults like 'foo'::character varying for equality. */
    if (o > 2) {
        size_t k;
        int in_sq = 0;
        for (k = 0; k + 1 < o; k++) {
            if (out[k] == '\'') {
                if (in_sq && k + 1 < o && out[k + 1] == '\'') k++;
                else in_sq = !in_sq;
            } else if (!in_sq && out[k] == ':' && out[k + 1] == ':') {
                o = k;
                break;
            }
        }
    }
    /* Lowercase unquoted tokens so TRUE == true and CURRENT_TIMESTAMP == current_timestamp. */
    {
        size_t k;
        int in_sq = 0;
        for (k = 0; k < o; k++) {
            if (out[k] == '\'') {
                if (in_sq && k + 1 < o && out[k + 1] == '\'') k++;
                else in_sq = !in_sq;
            } else if (!in_sq && out[k] >= 'A' && out[k] <= 'Z') {
                out[k] = (char)(out[k] + 32);
            }
        }
    }
    while (o > 0 && (unsigned char)out[o - 1] <= ' ')
        o--;
    out[o] = 0;
}

static int str_eq(const char* a, const char* b)
{
    if (!a && !b)
        return 1;
    if (!a || !b)
        return 0;
    return strcmp(a, b) == 0;
}

static int def_eq(const char* a, const char* b)
{
    char ca[256], cb[256];
    if (!a && !b)
        return 1;
    if (!a || !b)
        return 0;
    canon_default(a, ca);
    canon_default(b, cb);
    return strcmp(ca, cb) == 0;
}

static int strlist_eq(const char* const* a, uint32_t na, const char* const* b, uint32_t nb)
{
    uint32_t i;
    if (na != nb)
        return 0;
    for (i = 0; i < na; i++)
        if (!str_eq(a[i], b[i]))
            return 0;
    return 1;
}

static void auto_idx_name(const char* table, const sqlk_idx_t* ix, char out[256])
{
    uint32_t i;
    size_t pos = 0;
    int nw;
    if (ix->name && ix->name[0]) {
        snprintf(out, 256, "%s", ix->name);
        return;
    }
    nw = snprintf(out, 256, "%s_%s", ix->unique ? "uniq" : "idx", table);
    pos = nw > 0 ? ((size_t)nw < 256u ? (size_t)nw : 255u) : 0u;
    for (i = 0; i < ix->ncols && pos + 2u < 256u; i++) {
        nw = snprintf(out + pos, 256u - pos, "_%s", ix->cols[i]);
        if (nw <= 0 || (size_t)nw >= 256u - pos) {
            pos = 255u;
            break;
        }
        pos += (size_t)nw;
    }
    if (strlen(out) > 60u) {
        uint32_t h = fnv1a_str(out, strlen(out));
        snprintf(out + 50, 256 - 50, "_%08x", h);
    }
}

static void auto_fk_name(const char* table, const sqlk_fk_t* fk, char out[256])
{
    if (fk->name && fk->name[0]) {
        snprintf(out, 256, "%s", fk->name);
        return;
    }
    snprintf(out, 256, "fk_%s_%s_%s", table, fk->ncols ? fk->cols[0] : "col", fk->ref_table);
    if (strlen(out) > 60u) {
        uint32_t h = fnv1a_str(out, strlen(out));
        snprintf(out + 50, 256 - 50, "_%08x", h);
    }
}

static void auto_chk_name(const char* table, const sqlk_chk_t* ch, uint32_t idx, char out[256])
{
    if (ch->name && ch->name[0]) {
        snprintf(out, 256, "%s", ch->name);
        return;
    }
    snprintf(out, 256, "chk_%s_%u", table, idx);
}

static int col_eq(sd_t* c, const sqlk_col_t* a, const sqlk_col_t* b)
{
    char ta[128], tb[128];
    canon_type(a->type, c->d, ta);
    canon_type(b->type, c->d, tb);
    return strcmp(ta, tb) == 0 && !!a->nullable == !!b->nullable && !!a->primary_key == !!b->primary_key
        && !!a->unique == !!b->unique && !!a->autoincrement == !!b->autoincrement && def_eq(a->default_sql, b->default_sql)
        && str_eq(a->ref_table, b->ref_table) && str_eq(a->ref_col, b->ref_col) && str_eq(a->ref_on_delete, b->ref_on_delete)
        && str_eq(a->ref_on_update, b->ref_on_update);
}

static int idx_eq(const char* table, const sqlk_idx_t* a, const sqlk_idx_t* b)
{
    char na[256], nb[256];
    auto_idx_name(table, a, na);
    auto_idx_name(table, b, nb);
    return strcmp(na, nb) == 0 && !!a->unique == !!b->unique && strlist_eq(a->cols, a->ncols, b->cols, b->ncols)
        && str_eq(a->where_sql, b->where_sql);
}

static int fk_eq(const char* table, const sqlk_fk_t* a, const sqlk_fk_t* b)
{
    char na[256], nb[256];
    auto_fk_name(table, a, na);
    auto_fk_name(table, b, nb);
    return strcmp(na, nb) == 0 && str_eq(a->ref_table, b->ref_table) && strlist_eq(a->cols, a->ncols, b->cols, b->ncols)
        && strlist_eq(a->ref_cols, a->nref_cols, b->ref_cols, b->nref_cols) && str_eq(a->on_delete, b->on_delete)
        && str_eq(a->on_update, b->on_update);
}

static int chk_eq(const char* table, const sqlk_chk_t* a, uint32_t ia, const sqlk_chk_t* b, uint32_t ib)
{
    char na[256], nb[256];
    auto_chk_name(table, a, ia, na);
    auto_chk_name(table, b, ib, nb);
    return strcmp(na, nb) == 0 && str_eq(a->expr_sql, b->expr_sql);
}

static int valid_fk_action(const char* s)
{
    if (!s || !s[0])
        return 1;
    return strcmp(s, "RESTRICT") == 0 || strcmp(s, "CASCADE") == 0 || strcmp(s, "SET NULL") == 0
        || strcmp(s, "SET DEFAULT") == 0 || strcmp(s, "NO ACTION") == 0;
}

static void emit_col_def(sd_t* c, dbuf_t* b, const sqlk_col_t* col, int table_has_pk)
{
    db_ident(c, b, col->name);
    db_put(c, b, " ", 1);
    emit_type(c, b, col->type, col->autoincrement);
    if (col->primary_key && !table_has_pk) {
        db_str(c, b, " PRIMARY KEY");
        if (col->autoincrement && c->d == SQLK_SQLITE)
            db_str(c, b, " AUTOINCREMENT");
    }
    if (!col->nullable && !(col->primary_key && !table_has_pk))
        db_str(c, b, " NOT NULL");
    if (col->unique && !(col->primary_key && !table_has_pk))
        db_str(c, b, " UNIQUE");
    if (col->default_sql && col->default_sql[0]) {
        db_str(c, b, " DEFAULT ");
        db_str(c, b, col->default_sql);
    }
    if (col->ref_table && col->ref_table[0] && col->ref_col && col->ref_col[0]) {
        if (!valid_fk_action(col->ref_on_delete) || !valid_fk_action(col->ref_on_update)) {
            sd_fail(c, "invalid foreign key action");
            return;
        }
        db_str(c, b, " REFERENCES ");
        db_qtable(c, b, col->ref_table);
        db_put(c, b, "(", 1);
        db_ident(c, b, col->ref_col);
        db_put(c, b, ")", 1);
        if (col->ref_on_delete && col->ref_on_delete[0]) {
            db_str(c, b, " ON DELETE ");
            db_str(c, b, col->ref_on_delete);
        }
        if (col->ref_on_update && col->ref_on_update[0]) {
            db_str(c, b, " ON UPDATE ");
            db_str(c, b, col->ref_on_update);
        }
    }
}

static void emit_create_table_sql(sd_t* c, dbuf_t* b, const sqlk_table_t* t, const char* override_name)
{
    uint32_t i, k;
    int has_tpk = t->npk > 0;
    const char* tname = override_name ? override_name : t->name;
    db_str(c, b, "CREATE TABLE ");
    if (override_name && c->d == SQLK_SQLITE)
        db_ident(c, b, tname);
    else
        db_qtable(c, b, tname);
    db_put(c, b, " (", 2);
    for (i = 0; i < t->ncols && !c->o->err; i++) {
        if (i)
            db_str(c, b, ", ");
        emit_col_def(c, b, &t->cols[i], has_tpk);
    }
    if (has_tpk) {
        db_str(c, b, ", PRIMARY KEY (");
        for (i = 0; i < t->npk && !c->o->err; i++) {
            if (i)
                db_str(c, b, ", ");
            db_ident(c, b, t->pk_cols[i]);
        }
        db_put(c, b, ")", 1);
    }
    for (i = 0; i < t->nfks && !c->o->err; i++) {
        const sqlk_fk_t* fk = &t->fks[i];
        char fkn[256];
        if (!valid_fk_action(fk->on_delete) || !valid_fk_action(fk->on_update)) {
            sd_fail(c, "invalid foreign key action");
            return;
        }
        auto_fk_name(t->name, fk, fkn);
        db_str(c, b, ", CONSTRAINT ");
        db_ident(c, b, fkn);
        db_str(c, b, " FOREIGN KEY (");
        for (k = 0; k < fk->ncols; k++) {
            if (k)
                db_str(c, b, ", ");
            db_ident(c, b, fk->cols[k]);
        }
        db_str(c, b, ") REFERENCES ");
        db_qtable(c, b, fk->ref_table);
        db_put(c, b, " (", 2);
        for (k = 0; k < fk->nref_cols; k++) {
            if (k)
                db_str(c, b, ", ");
            db_ident(c, b, fk->ref_cols[k]);
        }
        db_put(c, b, ")", 1);
        if (fk->on_delete && fk->on_delete[0]) {
            db_str(c, b, " ON DELETE ");
            db_str(c, b, fk->on_delete);
        }
        if (fk->on_update && fk->on_update[0]) {
            db_str(c, b, " ON UPDATE ");
            db_str(c, b, fk->on_update);
        }
    }
    for (i = 0; i < t->nchks && !c->o->err; i++) {
        char cn[256];
        auto_chk_name(t->name, &t->chks[i], i, cn);
        db_str(c, b, ", CONSTRAINT ");
        db_ident(c, b, cn);
        db_str(c, b, " CHECK (");
        db_str(c, b, t->chks[i].expr_sql);
        db_put(c, b, ")", 1);
    }
    db_put(c, b, ")", 1);
}

static void emit_create_index(sd_t* c, int is_down, const char* table, const sqlk_idx_t* ix)
{
    dbuf_t b = { 0 };
    char iname[256];
    uint32_t i;
    auto_idx_name(table, ix, iname);
    db_str(c, &b, ix->unique ? "CREATE UNIQUE INDEX " : "CREATE INDEX ");
    db_ident(c, &b, iname);
    db_str(c, &b, " ON ");
    db_qtable(c, &b, table);
    db_put(c, &b, " (", 2);
    for (i = 0; i < ix->ncols && !c->o->err; i++) {
        if (i)
            db_str(c, &b, ", ");
        db_ident(c, &b, ix->cols[i]);
    }
    db_put(c, &b, ")", 1);
    if (ix->where_sql && ix->where_sql[0]) {
        db_str(c, &b, " WHERE ");
        db_str(c, &b, ix->where_sql);
    }
    sd_push_sql(c, is_down, &b);
    c->ra(c->ud, b.p, 0);
}

static void emit_drop_index(sd_t* c, int is_down, const char* table, const sqlk_idx_t* ix)
{
    dbuf_t b = { 0 };
    char iname[256];
    auto_idx_name(table, ix, iname);
    db_str(c, &b, "DROP INDEX IF EXISTS ");
    if (c->d == SQLK_PG)
        db_qtable(c, &b, iname);
    else
        db_ident(c, &b, iname);
    sd_push_sql(c, is_down, &b);
    c->ra(c->ud, b.p, 0);
}

static void emit_drop_table(sd_t* c, int is_down, const char* name)
{
    dbuf_t b = { 0 };
    db_str(c, &b, "DROP TABLE ");
    db_qtable(c, &b, name);
    sd_push_sql(c, is_down, &b);
    c->ra(c->ud, b.p, 0);
}

static void emit_create_table_and_idxs(sd_t* c, int is_down, const sqlk_table_t* t)
{
    dbuf_t b = { 0 };
    uint32_t i;
    emit_create_table_sql(c, &b, t, NULL);
    sd_push_sql(c, is_down, &b);
    c->ra(c->ud, b.p, 0);
    for (i = 0; i < t->nidxs && !c->o->err; i++)
        emit_create_index(c, is_down, t->name, &t->idxs[i]);
}

static void emit_sqlite_rebuild(sd_t* c, int is_down, const sqlk_table_t* from_t, const sqlk_table_t* to_t,
    const str_ht_t* from_ht)
{
    char tmp[SQLK_MAX_IDENT + 64];
    dbuf_t b = { 0 };
    uint32_t i, first = 1;
    for (i = 0; i < from_t->nidxs && !c->o->err; i++) {
        if (!is_down)
            emit_drop_index(c, 0, from_t->name, &from_t->idxs[i]);
        else
            emit_drop_index(c, 1, from_t->name, &from_t->idxs[i]);
    }
    snprintf(tmp, sizeof tmp, "__dyna_tmp_%u_%s", ++c->rebuild_seq, to_t->name);
    if (strlen(tmp) > SQLK_MAX_IDENT)
        tmp[SQLK_MAX_IDENT] = 0;
    c->o->requires_fk_off = 1;

    /* Step 4: Create new table under temporary name. */
    emit_create_table_sql(c, &b, to_t, tmp);
    sd_push_sql(c, is_down, &b);
    b.len = 0;

    /* Step 5: Copy shared columns into new table. */
    for (i = 0; i < to_t->ncols && !c->o->err; i++) {
        if (ht_find_col(from_ht, from_t->cols, to_t->cols[i].name) != UINT32_MAX) {
            if (first) {
                db_str(c, &b, "INSERT INTO ");
                db_ident(c, &b, tmp);
                db_str(c, &b, " (");
                first = 0;
            } else {
                db_str(c, &b, ", ");
            }
            db_ident(c, &b, to_t->cols[i].name);
        }
    }
    if (!first) {
        db_str(c, &b, ") SELECT ");
        first = 1;
        for (i = 0; i < to_t->ncols && !c->o->err; i++) {
            if (ht_find_col(from_ht, from_t->cols, to_t->cols[i].name) != UINT32_MAX) {
                if (!first)
                    db_str(c, &b, ", ");
                first = 0;
                db_ident(c, &b, to_t->cols[i].name);
            }
        }
        db_str(c, &b, " FROM ");
        db_ident(c, &b, to_t->name);
        sd_push_sql(c, is_down, &b);
        b.len = 0;
    }

    /* Step 6: Drop old table. */
    db_str(c, &b, "DROP TABLE ");
    db_ident(c, &b, to_t->name);
    sd_push_sql(c, is_down, &b);
    b.len = 0;

    /* Step 7: Rename new table into place. */
    db_str(c, &b, "ALTER TABLE ");
    db_ident(c, &b, tmp);
    db_str(c, &b, " RENAME TO ");
    db_ident(c, &b, to_t->name);
    sd_push_sql(c, is_down, &b);
    c->ra(c->ud, b.p, 0);

    /* Step 8: Recreate target indexes. */
    for (i = 0; i < to_t->nidxs && !c->o->err; i++)
        emit_create_index(c, is_down, to_t->name, &to_t->idxs[i]);
}

static void diff_table(sd_t* c, const sqlk_table_t* ft, const sqlk_table_t* tt)
{
    str_ht_t fht = { 0 }, tht = { 0 };
    uint32_t i;
    int need_rebuild = 0, has_dropped_col = 0;
    if (ht_build_cols(c, ft->cols, ft->ncols, &fht) || ht_build_cols(c, tt->cols, tt->ncols, &tht))
        goto done;

    /* Check deleted or modified columns. */
    for (i = 0; i < ft->ncols; i++) {
        uint32_t ti = ht_find_col(&tht, tt->cols, ft->cols[i].name);
        if (ti == UINT32_MAX) {
            has_dropped_col = 1;
            if (c->d == SQLK_SQLITE)
                need_rebuild = 1;
        } else if (!col_eq(c, &ft->cols[i], &tt->cols[ti])) {
            if (c->d == SQLK_SQLITE)
                need_rebuild = 1;
        }
    }
    for (i = 0; i < tt->ncols; i++) {
        uint32_t fi = ht_find_col(&fht, ft->cols, tt->cols[i].name);
        if (fi == UINT32_MAX && c->d == SQLK_SQLITE) {
            if (tt->cols[i].primary_key || tt->cols[i].unique || (!tt->cols[i].nullable && !tt->cols[i].default_sql))
                need_rebuild = 1;
        }
    }
    if (!strlist_eq(ft->pk_cols, ft->npk, tt->pk_cols, tt->npk) && c->d == SQLK_SQLITE)
        need_rebuild = 1;
    if (c->d == SQLK_SQLITE && (ft->nfks != tt->nfks || ft->nchks != tt->nchks))
        need_rebuild = 1;
    for (i = 0; c->d == SQLK_SQLITE && !need_rebuild && i < ft->nfks; i++)
        if (!fk_eq(ft->name, &ft->fks[i], &tt->fks[i]))
            need_rebuild = 1;
    for (i = 0; c->d == SQLK_SQLITE && !need_rebuild && i < ft->nchks; i++)
        if (!chk_eq(ft->name, &ft->chks[i], i, &tt->chks[i], i))
            need_rebuild = 1;

    if (c->d == SQLK_SQLITE && need_rebuild) {
        if (has_dropped_col) {
            for (i = 0; i < ft->ncols && !c->o->err; i++)
                if (ht_find_col(&tht, tt->cols, ft->cols[i].name) == UINT32_MAX)
                    sd_push_op(c, SQLK_DIFF_DROP_COLUMN, 1, ft->name, ft->cols[i].name);
        }
        sd_push_op(c, SQLK_DIFF_REBUILD_TABLE, has_dropped_col, tt->name, NULL);
        emit_sqlite_rebuild(c, 0, ft, tt, &fht);
        emit_sqlite_rebuild(c, 1, tt, ft, &tht);
        goto done;
    }

    /* Added columns. */
    for (i = 0; i < tt->ncols && !c->o->err; i++) {
        if (ht_find_col(&fht, ft->cols, tt->cols[i].name) == UINT32_MAX) {
            dbuf_t u = { 0 }, d = { 0 };
            sd_push_op(c, SQLK_DIFF_ADD_COLUMN, 0, tt->name, tt->cols[i].name);
            db_str(c, &u, "ALTER TABLE ");
            db_qtable(c, &u, tt->name);
            db_str(c, &u, " ADD COLUMN ");
            emit_col_def(c, &u, &tt->cols[i], tt->npk > 0);
            sd_push_sql(c, 0, &u);
            c->ra(c->ud, u.p, 0);

            db_str(c, &d, "ALTER TABLE ");
            db_qtable(c, &d, tt->name);
            db_str(c, &d, " DROP COLUMN ");
            db_ident(c, &d, tt->cols[i].name);
            sd_push_sql(c, 1, &d);
            c->ra(c->ud, d.p, 0);
        }
    }

    /* Postgres altered & dropped columns, checks, FKs. */
    if (c->d == SQLK_PG) {
        for (i = 0; i < ft->ncols && !c->o->err; i++) {
            uint32_t ti = ht_find_col(&tht, tt->cols, ft->cols[i].name);
            if (ti == UINT32_MAX) {
                dbuf_t u = { 0 }, d = { 0 };
                sd_push_op(c, SQLK_DIFF_DROP_COLUMN, 1, ft->name, ft->cols[i].name);
                db_str(c, &u, "ALTER TABLE ");
                db_qtable(c, &u, ft->name);
                db_str(c, &u, " DROP COLUMN ");
                db_ident(c, &u, ft->cols[i].name);
                sd_push_sql(c, 0, &u);
                c->ra(c->ud, u.p, 0);

                db_str(c, &d, "ALTER TABLE ");
                db_qtable(c, &d, ft->name);
                db_str(c, &d, " ADD COLUMN ");
                emit_col_def(c, &d, &ft->cols[i], ft->npk > 0);
                sd_push_sql(c, 1, &d);
                c->ra(c->ud, d.p, 0);
                continue;
            }
            if (!col_eq(c, &ft->cols[i], &tt->cols[ti])) {
                char ta[128], tb[128];
                dbuf_t u = { 0 }, d = { 0 };
                canon_type(ft->cols[i].type, c->d, ta);
                canon_type(tt->cols[ti].type, c->d, tb);
                sd_push_op(c, SQLK_DIFF_ALTER_COLUMN, 0, tt->name, tt->cols[ti].name);
                if (strcmp(ta, tb) != 0) {
                    db_str(c, &u, "ALTER TABLE ");
                    db_qtable(c, &u, tt->name);
                    db_str(c, &u, " ALTER COLUMN ");
                    db_ident(c, &u, tt->cols[ti].name);
                    db_str(c, &u, " TYPE ");
                    emit_type(c, &u, tt->cols[ti].type, 0);
                    db_str(c, &u, " USING ");
                    db_ident(c, &u, tt->cols[ti].name);
                    db_str(c, &u, "::");
                    emit_type(c, &u, tt->cols[ti].type, 0);
                    sd_push_sql(c, 0, &u);
                    u.len = 0;

                    db_str(c, &d, "ALTER TABLE ");
                    db_qtable(c, &d, ft->name);
                    db_str(c, &d, " ALTER COLUMN ");
                    db_ident(c, &d, ft->cols[i].name);
                    db_str(c, &d, " TYPE ");
                    emit_type(c, &d, ft->cols[i].type, 0);
                    db_str(c, &d, " USING ");
                    db_ident(c, &d, ft->cols[i].name);
                    db_str(c, &d, "::");
                    emit_type(c, &d, ft->cols[i].type, 0);
                    sd_push_sql(c, 1, &d);
                    d.len = 0;
                }
                if (!!ft->cols[i].nullable != !!tt->cols[ti].nullable) {
                    db_str(c, &u, "ALTER TABLE ");
                    db_qtable(c, &u, tt->name);
                    db_str(c, &u, " ALTER COLUMN ");
                    db_ident(c, &u, tt->cols[ti].name);
                    db_str(c, &u, tt->cols[ti].nullable ? " DROP NOT NULL" : " SET NOT NULL");
                    sd_push_sql(c, 0, &u);
                    u.len = 0;

                    db_str(c, &d, "ALTER TABLE ");
                    db_qtable(c, &d, ft->name);
                    db_str(c, &d, " ALTER COLUMN ");
                    db_ident(c, &d, ft->cols[i].name);
                    db_str(c, &d, ft->cols[i].nullable ? " DROP NOT NULL" : " SET NOT NULL");
                    sd_push_sql(c, 1, &d);
                    d.len = 0;
                }
                if (!def_eq(ft->cols[i].default_sql, tt->cols[ti].default_sql)) {
                    db_str(c, &u, "ALTER TABLE ");
                    db_qtable(c, &u, tt->name);
                    db_str(c, &u, " ALTER COLUMN ");
                    db_ident(c, &u, tt->cols[ti].name);
                    if (tt->cols[ti].default_sql && tt->cols[ti].default_sql[0]) {
                        db_str(c, &u, " SET DEFAULT ");
                        db_str(c, &u, tt->cols[ti].default_sql);
                    } else {
                        db_str(c, &u, " DROP DEFAULT");
                    }
                    sd_push_sql(c, 0, &u);
                    u.len = 0;

                    db_str(c, &d, "ALTER TABLE ");
                    db_qtable(c, &d, ft->name);
                    db_str(c, &d, " ALTER COLUMN ");
                    db_ident(c, &d, ft->cols[i].name);
                    if (ft->cols[i].default_sql && ft->cols[i].default_sql[0]) {
                        db_str(c, &d, " SET DEFAULT ");
                        db_str(c, &d, ft->cols[i].default_sql);
                    } else {
                        db_str(c, &d, " DROP DEFAULT");
                    }
                    sd_push_sql(c, 1, &d);
                    d.len = 0;
                }
                c->ra(c->ud, u.p, 0);
                c->ra(c->ud, d.p, 0);
            }
        }
        for (i = 0; i < ft->nfks && !c->o->err; i++) {
            uint32_t j, found = 0;
            char fkn[256];
            for (j = 0; j < tt->nfks; j++)
                if (fk_eq(ft->name, &ft->fks[i], &tt->fks[j])) { found = 1; break; }
            if (!found) {
                dbuf_t u = { 0 }, d = { 0 };
                uint32_t k;
                auto_fk_name(ft->name, &ft->fks[i], fkn);
                sd_push_op(c, SQLK_DIFF_DROP_FK, 0, ft->name, fkn);
                db_str(c, &u, "ALTER TABLE ");
                db_qtable(c, &u, ft->name);
                db_str(c, &u, " DROP CONSTRAINT ");
                db_ident(c, &u, fkn);
                sd_push_sql(c, 0, &u);
                c->ra(c->ud, u.p, 0);

                db_str(c, &d, "ALTER TABLE ");
                db_qtable(c, &d, ft->name);
                db_str(c, &d, " ADD CONSTRAINT ");
                db_ident(c, &d, fkn);
                db_str(c, &d, " FOREIGN KEY (");
                for (k = 0; k < ft->fks[i].ncols; k++) {
                    if (k)
                        db_str(c, &d, ", ");
                    db_ident(c, &d, ft->fks[i].cols[k]);
                }
                db_str(c, &d, ") REFERENCES ");
                db_qtable(c, &d, ft->fks[i].ref_table);
                db_put(c, &d, " (", 2);
                for (k = 0; k < ft->fks[i].nref_cols; k++) {
                    if (k)
                        db_str(c, &d, ", ");
                    db_ident(c, &d, ft->fks[i].ref_cols[k]);
                }
                db_put(c, &d, ")", 1);
                if (ft->fks[i].on_delete) { db_str(c, &d, " ON DELETE "); db_str(c, &d, ft->fks[i].on_delete); }
                if (ft->fks[i].on_update) { db_str(c, &d, " ON UPDATE "); db_str(c, &d, ft->fks[i].on_update); }
                sd_push_sql(c, 1, &d);
                c->ra(c->ud, d.p, 0);
            }
        }
        for (i = 0; i < tt->nfks && !c->o->err; i++) {
            uint32_t j, found = 0;
            char fkn[256];
            for (j = 0; j < ft->nfks; j++)
                if (fk_eq(tt->name, &ft->fks[j], &tt->fks[i])) { found = 1; break; }
            if (!found) {
                dbuf_t u = { 0 }, d = { 0 };
                uint32_t k;
                auto_fk_name(tt->name, &tt->fks[i], fkn);
                sd_push_op(c, SQLK_DIFF_ADD_FK, 0, tt->name, fkn);
                db_str(c, &u, "ALTER TABLE ");
                db_qtable(c, &u, tt->name);
                db_str(c, &u, " ADD CONSTRAINT ");
                db_ident(c, &u, fkn);
                db_str(c, &u, " FOREIGN KEY (");
                for (k = 0; k < tt->fks[i].ncols; k++) {
                    if (k)
                        db_str(c, &u, ", ");
                    db_ident(c, &u, tt->fks[i].cols[k]);
                }
                db_str(c, &u, ") REFERENCES ");
                db_qtable(c, &u, tt->fks[i].ref_table);
                db_put(c, &u, " (", 2);
                for (k = 0; k < tt->fks[i].nref_cols; k++) {
                    if (k)
                        db_str(c, &u, ", ");
                    db_ident(c, &u, tt->fks[i].ref_cols[k]);
                }
                db_put(c, &u, ")", 1);
                if (!valid_fk_action(tt->fks[i].on_delete) || !valid_fk_action(tt->fks[i].on_update)) {
                    sd_fail(c, "invalid foreign key action");
                    break;
                }
                if (tt->fks[i].on_delete) { db_str(c, &u, " ON DELETE "); db_str(c, &u, tt->fks[i].on_delete); }
                if (tt->fks[i].on_update) { db_str(c, &u, " ON UPDATE "); db_str(c, &u, tt->fks[i].on_update); }
                sd_push_sql(c, 0, &u);
                c->ra(c->ud, u.p, 0);

                db_str(c, &d, "ALTER TABLE ");
                db_qtable(c, &d, tt->name);
                db_str(c, &d, " DROP CONSTRAINT ");
                db_ident(c, &d, fkn);
                sd_push_sql(c, 1, &d);
                c->ra(c->ud, d.p, 0);
            }
        }
    }

    /* Indexes: dropped then created (valid for both SQLite and PG). */
    for (i = 0; i < ft->nidxs && !c->o->err; i++) {
        uint32_t j, found = 0;
        for (j = 0; j < tt->nidxs; j++)
            if (idx_eq(ft->name, &ft->idxs[i], &tt->idxs[j])) { found = 1; break; }
        if (!found) {
            char iname[256];
            auto_idx_name(ft->name, &ft->idxs[i], iname);
            sd_push_op(c, SQLK_DIFF_DROP_INDEX, 0, ft->name, iname);
            emit_drop_index(c, 0, ft->name, &ft->idxs[i]);
            emit_create_index(c, 1, ft->name, &ft->idxs[i]);
        }
    }
    for (i = 0; i < tt->nidxs && !c->o->err; i++) {
        uint32_t j, found = 0;
        for (j = 0; j < ft->nidxs; j++)
            if (idx_eq(tt->name, &ft->idxs[j], &tt->idxs[i])) { found = 1; break; }
        if (!found) {
            char iname[256];
            auto_idx_name(tt->name, &tt->idxs[i], iname);
            sd_push_op(c, SQLK_DIFF_CREATE_INDEX, 0, tt->name, iname);
            emit_create_index(c, 0, tt->name, &tt->idxs[i]);
            emit_drop_index(c, 1, tt->name, &tt->idxs[i]);
        }
    }

done:
    ht_free(c, &fht);
    ht_free(c, &tht);
}

/* Linear O(V + E) topological order over a subset of tables (fk dependencies -> parents first). */
static int topo_order(sd_t* c, const sqlk_table_t* tabs, const str_ht_t* ht, const uint32_t* sub, uint32_t k,
    uint32_t* order_out)
{
    uint32_t *indeg = NULL, *head = NULL, *cur = NULL, *edges = NULL, *q = NULL;
    uint32_t nedge = 0, i, qh = 0, qt = 0;
    uint32_t total = 0;
    uint32_t* rev = NULL;
    if (k == 0)
        return 0;
    /* Map full schema index -> subset index [0..k). */
    total = (ht->cap / 2u);
    (void)total;
    indeg = (uint32_t*)c->ra(c->ud, NULL, (size_t)k * sizeof *indeg);
    head = (uint32_t*)c->ra(c->ud, NULL, (size_t)(k + 1u) * sizeof *head);
    cur = (uint32_t*)c->ra(c->ud, NULL, (size_t)k * sizeof *cur);
    q = (uint32_t*)c->ra(c->ud, NULL, (size_t)k * sizeof *q);
    if (!indeg || !head || !cur || !q) {
        sd_oom(c);
        goto fail;
    }
    memset(indeg, 0, (size_t)k * sizeof *indeg);
    memset(head, 0, (size_t)(k + 1u) * sizeof *head);

    /* Reverse lookup map from table name to subset index. */
    rev = (uint32_t*)c->ra(c->ud, NULL, (size_t)ht->cap * sizeof *rev);
    if (!rev) {
        sd_oom(c);
        goto fail;
    }
    memset(rev, 0xff, (size_t)ht->cap * sizeof *rev);
    for (i = 0; i < k; i++) {
        const char* nm = tabs[sub[i]].name;
        uint32_t mask = ht->cap - 1u, idx = fnv1a_str(nm, strlen(nm)) & mask;
        while (rev[idx] != UINT32_MAX)
            idx = (idx + 1u) & mask;
        /* Store encoded subset pos + table idx? Look up directly by comparing tabs[sub[rev[idx]]].name */
        rev[idx] = i;
    }

    for (i = 0; i < k; i++) {
        const sqlk_table_t* t = &tabs[sub[i]];
        uint32_t j;
        uint32_t mask = ht->cap - 1u;
        for (j = 0; j < t->ncols; j++) {
            const char* rt = t->cols[j].ref_table;
            if (rt && rt[0] && strcmp(rt, t->name) != 0) {
                uint32_t idx = fnv1a_str(rt, strlen(rt)) & mask;
                while (rev[idx] != UINT32_MAX) {
                    uint32_t pi = rev[idx];
                    if (strcmp(tabs[sub[pi]].name, rt) == 0) {
                        head[pi + 1u]++;
                        indeg[i]++;
                        nedge++;
                        break;
                    }
                    idx = (idx + 1u) & mask;
                }
            }
        }
        for (j = 0; j < t->nfks; j++) {
            const char* rt = t->fks[j].ref_table;
            if (rt && rt[0] && strcmp(rt, t->name) != 0) {
                uint32_t idx = fnv1a_str(rt, strlen(rt)) & mask;
                while (rev[idx] != UINT32_MAX) {
                    uint32_t pi = rev[idx];
                    if (strcmp(tabs[sub[pi]].name, rt) == 0) {
                        head[pi + 1u]++;
                        indeg[i]++;
                        nedge++;
                        break;
                    }
                    idx = (idx + 1u) & mask;
                }
            }
        }
    }
    for (i = 1; i <= k; i++)
        head[i] += head[i - 1u];
    memcpy(cur, head, (size_t)k * sizeof *cur);
    if (nedge) {
        edges = (uint32_t*)c->ra(c->ud, NULL, (size_t)nedge * sizeof *edges);
        if (!edges) {
            sd_oom(c);
            goto fail;
        }
        for (i = 0; i < k; i++) {
            const sqlk_table_t* t = &tabs[sub[i]];
            uint32_t j;
            uint32_t mask = ht->cap - 1u;
            for (j = 0; j < t->ncols; j++) {
                const char* rt = t->cols[j].ref_table;
                if (rt && rt[0] && strcmp(rt, t->name) != 0) {
                    uint32_t idx = fnv1a_str(rt, strlen(rt)) & mask;
                    while (rev[idx] != UINT32_MAX) {
                        uint32_t pi = rev[idx];
                        if (strcmp(tabs[sub[pi]].name, rt) == 0) {
                            edges[cur[pi]++] = i;
                            break;
                        }
                        idx = (idx + 1u) & mask;
                    }
                }
            }
            for (j = 0; j < t->nfks; j++) {
                const char* rt = t->fks[j].ref_table;
                if (rt && rt[0] && strcmp(rt, t->name) != 0) {
                    uint32_t idx = fnv1a_str(rt, strlen(rt)) & mask;
                    while (rev[idx] != UINT32_MAX) {
                        uint32_t pi = rev[idx];
                        if (strcmp(tabs[sub[pi]].name, rt) == 0) {
                            edges[cur[pi]++] = i;
                            break;
                        }
                        idx = (idx + 1u) & mask;
                    }
                }
            }
        }
    }
    for (i = 0; i < k; i++)
        if (indeg[i] == 0)
            q[qt++] = i;
    while (qh < qt) {
        uint32_t u = q[qh++], ei;
        for (ei = head[u]; ei < head[u + 1u]; ei++) {
            uint32_t v = edges[ei];
            if (--indeg[v] == 0)
                q[qt++] = v;
        }
    }
    if (qt < k) {
        /* Append remaining cyclic tables deterministically. */
        for (i = 0; i < k; i++)
            if (indeg[i] > 0)
                q[qt++] = i;
    }
    for (i = 0; i < k; i++)
        order_out[i] = sub[q[i]];
    c->ra(c->ud, edges, 0);
    c->ra(c->ud, rev, 0);
    c->ra(c->ud, q, 0);
    c->ra(c->ud, cur, 0);
    c->ra(c->ud, head, 0);
    c->ra(c->ud, indeg, 0);
    return 0;
fail:
    c->ra(c->ud, edges, 0);
    c->ra(c->ud, rev, 0);
    c->ra(c->ud, q, 0);
    c->ra(c->ud, cur, 0);
    c->ra(c->ud, head, 0);
    c->ra(c->ud, indeg, 0);
    return -1;
}

int sqlk_schema_diff(const sqlk_schema_t* from, const sqlk_schema_t* to, const sqlk_diff_opts_t* opts,
    sqlk_realloc_fn* ra, void* ud, sqlk_diff_t* out)
{
    sd_t c;
    str_ht_t fht = { 0 }, tht = { 0 };
    uint32_t *new_idx = NULL, *new_ord = NULL, *del_idx = NULL, *del_ord = NULL;
    uint32_t nnew = 0, ndel = 0, i;
    memset(out, 0, sizeof *out);
    memset(&c, 0, sizeof c);
    c.o = out;
    c.ra = ra;
    c.ud = ud;
    c.d = opts ? opts->dialect : SQLK_SQLITE;
    c.allow_destructive = opts ? opts->allow_destructive : 0;
    c.schema = to && to->schema_name ? to->schema_name : (from && from->schema_name ? from->schema_name : NULL);
    if (c.d == SQLK_MYSQL) {
        sd_fail(&c, "schema diff/migrations support sqlite and postgres only");
        return -1;
    }
    if (!from || !to) {
        sd_fail(&c, "from and to schemas are required");
        return -1;
    }
    if (c.schema && c.schema[0] && sd_check_ident(&c, c.schema))
        return -1;
    if (ht_build_tables(&c, from->tables, from->ntables, &fht) || ht_build_tables(&c, to->tables, to->ntables, &tht))
        goto fail;

    if (to->ntables) {
        new_idx = (uint32_t*)ra(ud, NULL, (size_t)to->ntables * sizeof *new_idx);
        new_ord = (uint32_t*)ra(ud, NULL, (size_t)to->ntables * sizeof *new_ord);
        if (!new_idx || !new_ord) { sd_oom(&c); goto fail; }
    }
    if (from->ntables) {
        del_idx = (uint32_t*)ra(ud, NULL, (size_t)from->ntables * sizeof *del_idx);
        del_ord = (uint32_t*)ra(ud, NULL, (size_t)from->ntables * sizeof *del_ord);
        if (!del_idx || !del_ord) { sd_oom(&c); goto fail; }
    }

    for (i = 0; i < to->ntables; i++) {
        if (ht_find_table(&fht, from->tables, to->tables[i].name) == UINT32_MAX)
            new_idx[nnew++] = i;
    }
    for (i = 0; i < from->ntables; i++) {
        if (ht_find_table(&tht, to->tables, from->tables[i].name) == UINT32_MAX)
            del_idx[ndel++] = i;
    }

    if (topo_order(&c, to->tables, &tht, new_idx, nnew, new_ord)
        || topo_order(&c, from->tables, &fht, del_idx, ndel, del_ord))
        goto fail;

    /* 1. Drop removed tables (children first: reverse topological order). */
    for (i = ndel; i > 0 && !out->err; i--) {
        const sqlk_table_t* ft = &from->tables[del_ord[i - 1u]];
        sd_push_op(&c, SQLK_DIFF_DROP_TABLE, 1, ft->name, NULL);
        emit_drop_table(&c, 0, ft->name);
    }
    /* Symmetric DOWN create for dropped tables (parents first: forward order). */
    for (i = 0; i < ndel && !out->err; i++) {
        const sqlk_table_t* ft = &from->tables[del_ord[i]];
        emit_create_table_and_idxs(&c, 1, ft);
    }

    /* 2. Create added tables (parents first: topological order). */
    for (i = 0; i < nnew && !out->err; i++) {
        const sqlk_table_t* tt = &to->tables[new_ord[i]];
        sd_push_op(&c, SQLK_DIFF_CREATE_TABLE, 0, tt->name, NULL);
        emit_create_table_and_idxs(&c, 0, tt);
    }
    /* Symmetric DOWN drop for created tables (children first: reverse order). */
    for (i = nnew; i > 0 && !out->err; i--) {
        const sqlk_table_t* tt = &to->tables[new_ord[i - 1u]];
        emit_drop_table(&c, 1, tt->name);
    }

    /* 3. Diff tables present in both schemas. */
    for (i = 0; i < to->ntables && !out->err; i++) {
        uint32_t fi = ht_find_table(&fht, from->tables, to->tables[i].name);
        if (fi != UINT32_MAX)
            diff_table(&c, &from->tables[fi], &to->tables[i]);
    }
    if (out->err)
        goto fail;

    /* Finalize string pointers from stable strpool arena. */
    if (c.nup) {
        out->up = (char**)ra(ud, NULL, (size_t)c.nup * sizeof *out->up);
        if (!out->up) { sd_oom(&c); goto fail; }
        for (i = 0; i < c.nup; i++)
            out->up[i] = out->strpool + c.up_off[i];
        out->nup = c.nup;
    }
    if (c.ndown) {
        out->down = (char**)ra(ud, NULL, (size_t)c.ndown * sizeof *out->down);
        if (!out->down) { sd_oom(&c); goto fail; }
        for (i = 0; i < c.ndown; i++)
            out->down[i] = out->strpool + c.down_off[i];
        out->ndown = c.ndown;
    }
    for (i = 0; i < out->nops; i++) {
        out->ops[i].table = out->strpool + c.op_tab[i];
        out->ops[i].name = c.op_name[i] ? (out->strpool + c.op_name[i]) : NULL;
    }
    ra(ud, c.up_off, 0);
    ra(ud, c.down_off, 0);
    ra(ud, c.op_tab, 0);
    ra(ud, c.op_name, 0);
    ra(ud, new_idx, 0);
    ra(ud, new_ord, 0);
    ra(ud, del_idx, 0);
    ra(ud, del_ord, 0);
    ht_free(&c, &fht);
    ht_free(&c, &tht);
    return 0;

fail:
    ra(ud, c.up_off, 0);
    ra(ud, c.down_off, 0);
    ra(ud, c.op_tab, 0);
    ra(ud, c.op_name, 0);
    ra(ud, new_idx, 0);
    ra(ud, new_ord, 0);
    ra(ud, del_idx, 0);
    ra(ud, del_ord, 0);
    ht_free(&c, &fht);
    ht_free(&c, &tht);
    {
        const char* err = out->err;
        int oom = out->oom, limit = out->limit;
        sqlk_diff_free(out, ra, ud);
        out->err = err;
        out->oom = oom;
        out->limit = limit;
    }
    return -1;
}

void sqlk_diff_free(sqlk_diff_t* out, sqlk_realloc_fn* ra, void* ud)
{
    if (!out)
        return;
    ra(ud, out->up, 0);
    ra(ud, out->down, 0);
    ra(ud, out->ops, 0);
    ra(ud, out->strpool, 0);
    memset(out, 0, sizeof *out);
}

/* Minimal standalone FIPS 180-4 SHA-256 for migration checksums. */
static const uint32_t SHA_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

typedef struct {
    uint32_t h[8];
    uint64_t total;
    uint8_t buf[64];
    size_t blen;
} sha256_ctx_t;

static void sha256_block(uint32_t h[8], const uint8_t b[64])
{
    uint32_t w[64], a, bv, cv, d, e, f, g, hv;
    size_t i;
    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) | ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = h[0]; bv = h[1]; cv = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; hv = h[7];
    for (i = 0; i < 64; i++) {
        uint32_t S1 = ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hv + S1 + ch + SHA_K[i] + w[i];
        uint32_t S0 = ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22);
        uint32_t maj = (a & bv) ^ (a & cv) ^ (bv & cv);
        uint32_t t2 = S0 + maj;
        hv = g; g = f; f = e; e = d + t1; d = cv; cv = bv; bv = a; a = t1 + t2;
    }
    h[0] += a; h[1] += bv; h[2] += cv; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hv;
}

static void sha256_update(sha256_ctx_t* s, const void* p, size_t n)
{
    const uint8_t* d = (const uint8_t*)p;
    size_t i = 0;
    s->total += n;
    while (i < n) {
        size_t take = 64u - s->blen;
        if (take > n - i)
            take = n - i;
        memcpy(s->buf + s->blen, d + i, take);
        s->blen += take;
        i += take;
        if (s->blen == 64u) {
            sha256_block(s->h, s->buf);
            s->blen = 0;
        }
    }
}

void sqlk_sha256_hex(const char* const* up, uint32_t nup, const char* const* down, uint32_t ndown, char out_hex[65])
{
    static const char hex[] = "0123456789abcdef";
    static const uint32_t iv[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
    sha256_ctx_t s;
    uint32_t i;
    uint64_t bits;
    uint8_t pad = 0x80, zero = 0, lenb[8];
    memcpy(s.h, iv, sizeof iv);
    s.total = 0;
    s.blen = 0;
    for (i = 0; i < nup; i++) {
        const char* x = up[i] ? up[i] : "";
        sha256_update(&s, x, strlen(x) + 1u);
    }
    sha256_update(&s, "\x01", 1);
    for (i = 0; i < ndown; i++) {
        const char* x = down[i] ? down[i] : "";
        sha256_update(&s, x, strlen(x) + 1u);
    }
    bits = s.total * 8u;
    sha256_update(&s, &pad, 1);
    while (s.blen != 56u)
        sha256_update(&s, &zero, 1);
    for (i = 0; i < 8; i++)
        lenb[i] = (uint8_t)(bits >> (56 - i * 8));
    sha256_update(&s, lenb, 8);
    for (i = 0; i < 8; i++) {
        uint32_t w = s.h[i];
        uint32_t k;
        for (k = 0; k < 4; k++) {
            uint8_t b = (uint8_t)(w >> (24u - k * 8u));
            out_hex[i * 8u + k * 2u] = hex[b >> 4];
            out_hex[i * 8u + k * 2u + 1u] = hex[b & 15u];
        }
    }
    out_hex[64] = 0;
}
