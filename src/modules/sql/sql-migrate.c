#include "sql-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SQL)

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int unc_clear(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return -1;
    JS_FreeValue(ctx, JS_GetException(ctx));
    return 0;
}

static char* js_dup_nonul(JSContext* ctx, JSValueConst v, const char* what, int required)
{
    const char* s;
    size_t n = 0;
    char* r;
    if (JS_IsUndefined(v) && !required)
        return NULL;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "sql: %s must be a string", what);
        return NULL;
    }
    s = dyn_nat_cstring_nonul_len(ctx, &n, v, what);
    if (!s)
        return NULL;
    if (!required && n == 0) {
        JS_FreeCString(ctx, s);
        return NULL;
    }
    r = (char*)malloc(n + 1u);
    if (!r) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    memcpy(r, s, n + 1u);
    JS_FreeCString(ctx, s);
    return r;
}

typedef struct {
    char* schema;
    sqlk_table_t* tables;
    uint32_t ntables;
    char** strs;
    uint32_t nstrs, cstrs;
    char*** ptrs;
    uint32_t nptrs, cptrs;
    sqlk_col_t** col_arrs;
    uint32_t ncol_arrs;
    sqlk_idx_t** idx_arrs;
    uint32_t nidx_arrs;
    sqlk_fk_t** fk_arrs;
    uint32_t nfk_arrs;
    sqlk_chk_t** chk_arrs;
    uint32_t nchk_arrs;
    sqlk_schema_t view;
} js_schema_hold_t;

static void hold_free(js_schema_hold_t* h)
{
    uint32_t i;
    if (!h)
        return;
    for (i = 0; i < h->nstrs; i++)
        free(h->strs[i]);
    free(h->strs);
    for (i = 0; i < h->nptrs; i++)
        free(h->ptrs[i]);
    free(h->ptrs);
    for (i = 0; i < h->ncol_arrs; i++)
        free(h->col_arrs[i]);
    free(h->col_arrs);
    for (i = 0; i < h->nidx_arrs; i++)
        free(h->idx_arrs[i]);
    free(h->idx_arrs);
    for (i = 0; i < h->nfk_arrs; i++)
        free(h->fk_arrs[i]);
    free(h->fk_arrs);
    for (i = 0; i < h->nchk_arrs; i++)
        free(h->chk_arrs[i]);
    free(h->chk_arrs);
    free(h->tables);
    free(h->schema);
    memset(h, 0, sizeof *h);
}

static char* hold_str(JSContext* ctx, js_schema_hold_t* h, char* owned)
{
    if (!owned)
        return NULL;
    if (h->nstrs == h->cstrs) {
        size_t cap = h->cstrs ? (size_t)h->cstrs * 2u : 32u;
        char** ns;
        if (cap > UINT32_MAX || cap > SIZE_MAX / sizeof *ns) {
            free(owned);
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
        ns = (char**)realloc(h->strs, cap * sizeof *ns);
        if (!ns) {
            free(owned);
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
        h->strs = ns;
        h->cstrs = (uint32_t)cap;
    }
    h->strs[h->nstrs++] = owned;
    return owned;
}

static const char* const* hold_ptr_arr(JSContext* ctx, js_schema_hold_t* h, char** arr)
{
    if (!arr)
        return NULL;
    if (h->nptrs == h->cptrs) {
        size_t cap = h->cptrs ? (size_t)h->cptrs * 2u : 16u;
        char*** np;
        if (cap > UINT32_MAX || cap > SIZE_MAX / sizeof *np) {
            free(arr);
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
        np = (char***)realloc(h->ptrs, cap * sizeof *np);
        if (!np) {
            free(arr);
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
        h->ptrs = np;
        h->cptrs = (uint32_t)cap;
    }
    h->ptrs[h->nptrs++] = arr;
    return (const char* const*)arr;
}

static char* quote_sql_literal(const char* s, size_t n)
{
    size_t i, extra = 0;
    char* out;
    size_t pos = 0;
    for (i = 0; i < n; i++)
        if (s[i] == '\'')
            extra++;
    if (n > SIZE_MAX - extra - 3u)
        return NULL;
    out = (char*)malloc(n + extra + 3u);
    if (!out)
        return NULL;
    out[pos++] = '\'';
    for (i = 0; i < n; i++) {
        out[pos++] = s[i];
        if (s[i] == '\'')
            out[pos++] = '\'';
    }
    out[pos++] = '\'';
    out[pos] = 0;
    return out;
}

static char* parse_expr_or_str(JSContext* ctx, JSValueConst v, sqlk_dialect_t d, const char* what, int is_default)
{
    if (JS_IsUndefined(v))
        return NULL;
    if (is_default) {
        if (JS_IsNull(v))
            return strdup("NULL");
        if (JS_IsBool(v))
            return strdup(JS_ToBool(ctx, v) ? (d == SQLK_PG ? "TRUE" : "1") : (d == SQLK_PG ? "FALSE" : "0"));
        if (JS_IsNumber(v)) {
            double dv = 0;
            char buf[64];
            if (JS_ToFloat64(ctx, &dv, v) < 0 || !isfinite(dv)) {
                JS_ThrowRangeError(ctx, "sql: %s number must be finite", what);
                return NULL;
            }
            if (dv == (double)(int64_t)dv && dv >= -9007199254740991.0 && dv <= 9007199254740991.0)
                snprintf(buf, sizeof buf, "%lld", (long long)(int64_t)dv);
            else
                snprintf(buf, sizeof buf, "%.17g", dv);
            return strdup(buf);
        }
        if (JS_IsBigInt(ctx, v)) {
            const char* s = JS_ToCString(ctx, v);
            char* r = s ? strdup(s) : NULL;
            JS_FreeCString(ctx, s);
            if (!r)
                JS_ThrowOutOfMemory(ctx);
            return r;
        }
        if (JS_IsString(v)) {
            size_t n = 0;
            const char* s = dyn_nat_cstring_nonul_len(ctx, &n, v, what);
            char* r;
            if (!s)
                return NULL;
            r = quote_sql_literal(s, n);
            JS_FreeCString(ctx, s);
            if (!r)
                JS_ThrowOutOfMemory(ctx);
            return r;
        }
    }
    if (sqlo_is_expr(v)) {
        const sqlk_node_t* n = sqlo_node_of(v);
        if (!n || n->kind != SQLK_RAW || n->nkid != 1 || !n->kid[0] || n->kid[0]->kind != SQLK_TEXT) {
            JS_ThrowTypeError(ctx, "sql: %s expression must be unsafeRaw(\"...\") without bound values", what);
            return NULL;
        }
        if (memchr(n->kid[0]->text, 0, n->kid[0]->len)) {
            JS_ThrowTypeError(ctx, "sql: %s contains NUL", what);
            return NULL;
        }
        {
            char* r = (char*)malloc(n->kid[0]->len + 1u);
            if (!r) {
                JS_ThrowOutOfMemory(ctx);
                return NULL;
            }
            memcpy(r, n->kid[0]->text, n->kid[0]->len);
            r[n->kid[0]->len] = 0;
            return r;
        }
    }
    if (!is_default && JS_IsString(v))
        return js_dup_nonul(ctx, v, what, 1);
    JS_ThrowTypeError(ctx, "sql: invalid %s", what);
    return NULL;
}

static int parse_str_array(JSContext* ctx, JSValueConst arr, js_schema_hold_t* h, const char* what,
    const char* const** out, uint32_t* nout, int allow_empty)
{
    JSValue len_v;
    uint32_t n = 0, i;
    char** list = NULL;
    if (!JS_IsArray(ctx, arr)) {
        JS_ThrowTypeError(ctx, "sql: %s must be an array of strings", what);
        return -1;
    }
    len_v = JS_GetPropertyStr(ctx, arr, "length");
    if (JS_IsException(len_v))
        return -1;
    if (JS_ToUint32(ctx, &n, len_v) < 0) {
        JS_FreeValue(ctx, len_v);
        return -1;
    }
    JS_FreeValue(ctx, len_v);
    if (!allow_empty && n == 0) {
        JS_ThrowRangeError(ctx, "sql: %s must not be empty", what);
        return -1;
    }
    if (n > SQLK_MAX_KIDS) {
        JS_ThrowRangeError(ctx, "sql: %s exceeds maximum count", what);
        return -1;
    }
    if (!n) {
        *out = NULL;
        *nout = 0;
        return 0;
    }
    list = (char**)calloc(n, sizeof *list);
    if (!list) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < n; i++) {
        JSValue el = JS_GetPropertyUint32(ctx, arr, i);
        char* s;
        if (JS_IsException(el)) {
            free(list);
            return -1;
        }
        s = js_dup_nonul(ctx, el, what, 1);
        JS_FreeValue(ctx, el);
        if (!s || !(list[i] = hold_str(ctx, h, s))) {
            free(list);
            return -1;
        }
    }
    *out = hold_ptr_arr(ctx, h, list);
    if (!*out)
        return -1;
    *nout = n;
    return 0;
}

static int prop_bool_def(JSContext* ctx, JSValueConst o, const char* k, const char* what, int def, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "sql: %s.%s must be a boolean", what, k);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    return 0;
}

static int parse_schema_obj(JSContext* ctx, JSValueConst obj, sqlk_dialect_t d, js_schema_hold_t* h)
{
    static const char* const sk_keys[] = { "schema", "tables" };
    static const char* const tb_keys[] = { "columns", "primaryKey", "indexes", "foreignKeys", "checks" };
    static const char* const col_keys[] = { "type", "nullable", "primaryKey", "unique", "autoincrement", "default", "references" };
    static const char* const ref_keys[] = { "table", "column", "onDelete", "onUpdate" };
    static const char* const ix_keys[] = { "name", "columns", "unique", "where" };
    static const char* const fk_keys[] = { "name", "columns", "refTable", "refColumns", "onDelete", "onUpdate" };
    static const char* const ck_keys[] = { "name", "expr" };
    JSValue tables_val = JS_UNDEFINED, sch_val = JS_UNDEFINED;
    JSPropertyEnum* tabs = NULL;
    uint32_t nt = 0, ti;
    memset(h, 0, sizeof *h);
    if (!JS_IsObject(obj) || dyn_opts_strict(ctx, obj, sk_keys, countof(sk_keys))) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "sql: schema must be an object { schema?, tables }");
        return -1;
    }
    sch_val = JS_GetPropertyStr(ctx, obj, "schema");
    if (JS_IsException(sch_val))
        return -1;
    if (!JS_IsUndefined(sch_val)) {
        h->schema = js_dup_nonul(ctx, sch_val, "schema.schema", 1);
        JS_FreeValue(ctx, sch_val);
        if (!h->schema)
            goto fail;
    }
    tables_val = JS_GetPropertyStr(ctx, obj, "tables");
    if (JS_IsException(tables_val))
        goto fail;
    if (!JS_IsObject(tables_val)) {
        JS_ThrowTypeError(ctx, "sql: schema.tables must be an object");
        goto fail;
    }
    if (JS_GetOwnPropertyNames(ctx, &tabs, &nt, tables_val, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        goto fail;
    if (nt > SQLK_MAX_KIDS) {
        JS_ThrowRangeError(ctx, "sql: too many tables");
        goto fail;
    }
    if (nt) {
        h->tables = (sqlk_table_t*)calloc(nt, sizeof *h->tables);
        if (!h->tables) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        h->ntables = nt;
    }
    for (ti = 0; ti < nt; ti++) {
        JSValue tdef = JS_GetProperty(ctx, tables_val, tabs[ti].atom);
        const char* tname_raw = JS_AtomToCString(ctx, tabs[ti].atom);
        sqlk_table_t* t = &h->tables[ti];
        JSValue cols_v = JS_UNDEFINED, pk_v = JS_UNDEFINED, ix_v = JS_UNDEFINED, fk_v = JS_UNDEFINED, ck_v = JS_UNDEFINED;
        JSPropertyEnum* cprops = NULL;
        uint32_t nc = 0, ci, inline_fks = 0;
        sqlk_col_t* cols = NULL;
        sqlk_fk_t* fks = NULL;
        uint32_t nfk_in = 0, total_fk = 0, fk_pos = 0;

        if (!tname_raw || JS_IsException(tdef)) {
            if (tname_raw) JS_FreeCString(ctx, tname_raw);
            JS_FreeValue(ctx, tdef);
            goto fail;
        }
        t->name = hold_str(ctx, h, strdup(tname_raw));
        JS_FreeCString(ctx, tname_raw);
        if (!t->name) {
            JS_FreeValue(ctx, tdef);
            goto fail;
        }
        if (!JS_IsObject(tdef) || dyn_opts_strict(ctx, tdef, tb_keys, countof(tb_keys))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "sql: table '%s' must be an object", t->name);
            JS_FreeValue(ctx, tdef);
            goto fail;
        }
        cols_v = JS_GetPropertyStr(ctx, tdef, "columns");
        if (JS_IsException(cols_v) || !JS_IsObject(cols_v)
            || JS_GetOwnPropertyNames(ctx, &cprops, &nc, cols_v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "sql: table '%s'.columns must be an object", t->name);
            JS_FreeValue(ctx, cols_v);
            JS_FreeValue(ctx, tdef);
            goto fail;
        }
        if (!nc || nc > SQLK_MAX_KIDS) {
            JS_ThrowRangeError(ctx, "sql: table '%s' column count out of bounds", t->name);
            js_free(ctx, cprops);
            JS_FreeValue(ctx, cols_v);
            JS_FreeValue(ctx, tdef);
            goto fail;
        }
        cols = (sqlk_col_t*)calloc(nc, sizeof *cols);
        if (!cols) {
            JS_ThrowOutOfMemory(ctx);
            js_free(ctx, cprops);
            JS_FreeValue(ctx, cols_v);
            JS_FreeValue(ctx, tdef);
            goto fail;
        }
        {
            sqlk_col_t** ca = (sqlk_col_t**)realloc(h->col_arrs, ((size_t)h->ncol_arrs + 1u) * sizeof *ca);
            if (!ca) {
                free(cols);
                js_free(ctx, cprops);
                JS_FreeValue(ctx, cols_v);
                JS_FreeValue(ctx, tdef);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            h->col_arrs = ca;
            h->col_arrs[h->ncol_arrs++] = cols;
        }
        t->cols = cols;
        t->ncols = nc;

        for (ci = 0; ci < nc; ci++) {
            const char* cname_raw = JS_AtomToCString(ctx, cprops[ci].atom);
            JSValue cv = JS_GetProperty(ctx, cols_v, cprops[ci].atom);
            sqlk_col_t* col = &cols[ci];
            if (!cname_raw || JS_IsException(cv)) {
                if (cname_raw) JS_FreeCString(ctx, cname_raw);
                JS_FreeValue(ctx, cv);
                js_free(ctx, cprops);
                JS_FreeValue(ctx, cols_v);
                JS_FreeValue(ctx, tdef);
                goto fail;
            }
            col->name = hold_str(ctx, h, strdup(cname_raw));
            JS_FreeCString(ctx, cname_raw);
            col->nullable = 1;
            if (!col->name) {
                JS_FreeValue(ctx, cv);
                js_free(ctx, cprops);
                JS_FreeValue(ctx, cols_v);
                JS_FreeValue(ctx, tdef);
                goto fail;
            }
            if (JS_IsString(cv)) {
                col->type = hold_str(ctx, h, js_dup_nonul(ctx, cv, "column.type", 1));
            } else if (JS_IsObject(cv)) {
                JSValue tv, dv, rv;
                if (dyn_opts_strict(ctx, cv, col_keys, countof(col_keys))) {
                    JS_FreeValue(ctx, cv);
                    js_free(ctx, cprops);
                    JS_FreeValue(ctx, cols_v);
                    JS_FreeValue(ctx, tdef);
                    goto fail;
                }
                tv = JS_GetPropertyStr(ctx, cv, "type");
                col->type = JS_IsException(tv) ? NULL : hold_str(ctx, h, js_dup_nonul(ctx, tv, "column.type", 1));
                JS_FreeValue(ctx, tv);
                if (!col->type
                    || prop_bool_def(ctx, cv, "nullable", col->name, 1, &col->nullable)
                    || prop_bool_def(ctx, cv, "primaryKey", col->name, 0, &col->primary_key)
                    || prop_bool_def(ctx, cv, "unique", col->name, 0, &col->unique)
                    || prop_bool_def(ctx, cv, "autoincrement", col->name, 0, &col->autoincrement)) {
                    JS_FreeValue(ctx, cv);
                    js_free(ctx, cprops);
                    JS_FreeValue(ctx, cols_v);
                    JS_FreeValue(ctx, tdef);
                    goto fail;
                }
                if (col->primary_key)
                    col->nullable = 0;
                dv = JS_GetPropertyStr(ctx, cv, "default");
                if (JS_IsException(dv)) {
                    JS_FreeValue(ctx, cv);
                    js_free(ctx, cprops);
                    JS_FreeValue(ctx, cols_v);
                    JS_FreeValue(ctx, tdef);
                    goto fail;
                }
                if (!JS_IsUndefined(dv)) {
                    char* ds = parse_expr_or_str(ctx, dv, d, "column.default", 1);
                    JS_FreeValue(ctx, dv);
                    if (!ds || !(col->default_sql = hold_str(ctx, h, ds))) {
                        JS_FreeValue(ctx, cv);
                        js_free(ctx, cprops);
                        JS_FreeValue(ctx, cols_v);
                        JS_FreeValue(ctx, tdef);
                        goto fail;
                    }
                }
                rv = JS_GetPropertyStr(ctx, cv, "references");
                if (JS_IsException(rv)) {
                    JS_FreeValue(ctx, cv);
                    js_free(ctx, cprops);
                    JS_FreeValue(ctx, cols_v);
                    JS_FreeValue(ctx, tdef);
                    goto fail;
                }
                if (!JS_IsUndefined(rv)) {
                    JSValue rtv, rcv, rdv, ruv;
                    if (!JS_IsObject(rv) || dyn_opts_strict(ctx, rv, ref_keys, countof(ref_keys))) {
                        if (!JS_HasException(ctx))
                            JS_ThrowTypeError(ctx, "sql: references must be { table, column, onDelete?, onUpdate? }");
                        JS_FreeValue(ctx, rv);
                        JS_FreeValue(ctx, cv);
                        js_free(ctx, cprops);
                        JS_FreeValue(ctx, cols_v);
                        JS_FreeValue(ctx, tdef);
                        goto fail;
                    }
                    rtv = JS_GetPropertyStr(ctx, rv, "table");
                    rcv = JS_GetPropertyStr(ctx, rv, "column");
                    rdv = JS_GetPropertyStr(ctx, rv, "onDelete");
                    ruv = JS_GetPropertyStr(ctx, rv, "onUpdate");
                    col->ref_table = JS_IsException(rtv) ? NULL : hold_str(ctx, h, js_dup_nonul(ctx, rtv, "references.table", 1));
                    col->ref_col = JS_IsException(rcv) ? NULL : hold_str(ctx, h, js_dup_nonul(ctx, rcv, "references.column", 1));
                    if (!JS_IsUndefined(rdv) && !JS_IsException(rdv))
                        col->ref_on_delete = hold_str(ctx, h, js_dup_nonul(ctx, rdv, "references.onDelete", 1));
                    if (!JS_IsUndefined(ruv) && !JS_IsException(ruv))
                        col->ref_on_update = hold_str(ctx, h, js_dup_nonul(ctx, ruv, "references.onUpdate", 1));
                    JS_FreeValue(ctx, rtv);
                    JS_FreeValue(ctx, rcv);
                    JS_FreeValue(ctx, rdv);
                    JS_FreeValue(ctx, ruv);
                    JS_FreeValue(ctx, rv);
                    if (!col->ref_table || !col->ref_col) {
                        JS_FreeValue(ctx, cv);
                        js_free(ctx, cprops);
                        JS_FreeValue(ctx, cols_v);
                        JS_FreeValue(ctx, tdef);
                        goto fail;
                    }
                    inline_fks++;
                }
            } else {
                JS_ThrowTypeError(ctx, "sql: column '%s' must be a type string or definition object", col->name);
            }
            JS_FreeValue(ctx, cv);
            if (!col->type || JS_HasException(ctx)) {
                js_free(ctx, cprops);
                JS_FreeValue(ctx, cols_v);
                JS_FreeValue(ctx, tdef);
                goto fail;
            }
        }
        js_free(ctx, cprops);
        JS_FreeValue(ctx, cols_v);

        pk_v = JS_GetPropertyStr(ctx, tdef, "primaryKey");
        if (JS_IsException(pk_v)) { JS_FreeValue(ctx, tdef); goto fail; }
        if (!JS_IsUndefined(pk_v)) {
            int rc = parse_str_array(ctx, pk_v, h, "table.primaryKey", &t->pk_cols, &t->npk, 1);
            JS_FreeValue(ctx, pk_v);
            if (rc) { JS_FreeValue(ctx, tdef); goto fail; }
        }

        // Parse indexes.
        ix_v = JS_GetPropertyStr(ctx, tdef, "indexes");
        if (JS_IsException(ix_v)) { JS_FreeValue(ctx, tdef); goto fail; }
        if (!JS_IsUndefined(ix_v)) {
            JSValue lv;
            uint32_t ni = 0, i;
            if (!JS_IsArray(ctx, ix_v)) {
                JS_FreeValue(ctx, ix_v);
                JS_FreeValue(ctx, tdef);
                JS_ThrowTypeError(ctx, "sql: table.indexes must be an array");
                goto fail;
            }
            lv = JS_GetPropertyStr(ctx, ix_v, "length");
            if (JS_IsException(lv) || JS_ToUint32(ctx, &ni, lv) < 0) {
                JS_FreeValue(ctx, lv);
                JS_FreeValue(ctx, ix_v);
                JS_FreeValue(ctx, tdef);
                goto fail;
            }
            JS_FreeValue(ctx, lv);
            if (ni) {
                sqlk_idx_t* idxs;
                sqlk_idx_t** ia;
                if (ni > SQLK_MAX_KIDS) {
                    JS_FreeValue(ctx, ix_v);
                    JS_FreeValue(ctx, tdef);
                    JS_ThrowRangeError(ctx, "sql: too many indexes");
                    goto fail;
                }
                idxs = (sqlk_idx_t*)calloc(ni, sizeof *idxs);
                ia = (sqlk_idx_t**)realloc(h->idx_arrs, ((size_t)h->nidx_arrs + 1u) * sizeof *ia);
                if (!idxs || !ia) {
                    free(idxs);
                    free(ia);
                    JS_FreeValue(ctx, ix_v);
                    JS_FreeValue(ctx, tdef);
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                h->idx_arrs = ia;
                h->idx_arrs[h->nidx_arrs++] = idxs;
                t->idxs = idxs;
                t->nidxs = ni;
                for (i = 0; i < ni; i++) {
                    JSValue x = JS_GetPropertyUint32(ctx, ix_v, i), nv, cv2, wv;
                    int bad = JS_IsException(x) || !JS_IsObject(x) || dyn_opts_strict(ctx, x, ix_keys, countof(ix_keys));
                    if (bad) {
                        if (!JS_HasException(ctx))
                            JS_ThrowTypeError(ctx, "sql: index must be { name?, columns, unique?, where? }");
                        JS_FreeValue(ctx, x);
                        JS_FreeValue(ctx, ix_v);
                        JS_FreeValue(ctx, tdef);
                        goto fail;
                    }
                    nv = JS_GetPropertyStr(ctx, x, "name");
                    if (!JS_IsUndefined(nv) && !JS_IsException(nv))
                        idxs[i].name = hold_str(ctx, h, js_dup_nonul(ctx, nv, "index.name", 1));
                    JS_FreeValue(ctx, nv);
                    cv2 = JS_GetPropertyStr(ctx, x, "columns");
                    if (JS_HasException(ctx) || JS_IsException(cv2)
                        || parse_str_array(ctx, cv2, h, "index.columns", &idxs[i].cols, &idxs[i].ncols, 0)
                        || prop_bool_def(ctx, x, "unique", "index", 0, &idxs[i].unique)) {
                        JS_FreeValue(ctx, cv2);
                        JS_FreeValue(ctx, x);
                        JS_FreeValue(ctx, ix_v);
                        JS_FreeValue(ctx, tdef);
                        goto fail;
                    }
                    JS_FreeValue(ctx, cv2);
                    wv = JS_GetPropertyStr(ctx, x, "where");
                    if (!JS_IsUndefined(wv) && !JS_IsException(wv)) {
                        char* ws = parse_expr_or_str(ctx, wv, d, "index.where", 0);
                        if (!ws || !(idxs[i].where_sql = hold_str(ctx, h, ws))) {
                            JS_FreeValue(ctx, wv);
                            JS_FreeValue(ctx, x);
                            JS_FreeValue(ctx, ix_v);
                            JS_FreeValue(ctx, tdef);
                            goto fail;
                        }
                    }
                    JS_FreeValue(ctx, wv);
                    JS_FreeValue(ctx, x);
                    if (JS_HasException(ctx)) {
                        JS_FreeValue(ctx, ix_v);
                        JS_FreeValue(ctx, tdef);
                        goto fail;
                    }
                }
            }
            JS_FreeValue(ctx, ix_v);
        }

        // Parse foreignKeys (plus normalize column-level references into table fks for 1-to-1 diff equality).
        fk_v = JS_GetPropertyStr(ctx, tdef, "foreignKeys");
        if (JS_IsException(fk_v)) { JS_FreeValue(ctx, tdef); goto fail; }
        if (!JS_IsUndefined(fk_v)) {
            JSValue lv;
            if (!JS_IsArray(ctx, fk_v)) {
                JS_FreeValue(ctx, fk_v);
                JS_FreeValue(ctx, tdef);
                JS_ThrowTypeError(ctx, "sql: table.foreignKeys must be an array");
                goto fail;
            }
            lv = JS_GetPropertyStr(ctx, fk_v, "length");
            if (JS_IsException(lv) || JS_ToUint32(ctx, &nfk_in, lv) < 0) {
                JS_FreeValue(ctx, lv);
                JS_FreeValue(ctx, fk_v);
                JS_FreeValue(ctx, tdef);
                goto fail;
            }
            JS_FreeValue(ctx, lv);
        }
        total_fk = nfk_in + inline_fks;
        if (total_fk) {
            sqlk_fk_t** fa;
            uint32_t i;
            if (total_fk > SQLK_MAX_KIDS) {
                JS_FreeValue(ctx, fk_v);
                JS_FreeValue(ctx, tdef);
                JS_ThrowRangeError(ctx, "sql: too many foreignKeys");
                goto fail;
            }
            fks = (sqlk_fk_t*)calloc(total_fk, sizeof *fks);
            fa = (sqlk_fk_t**)realloc(h->fk_arrs, ((size_t)h->nfk_arrs + 1u) * sizeof *fa);
            if (!fks || !fa) {
                free(fks);
                free(fa);
                JS_FreeValue(ctx, fk_v);
                JS_FreeValue(ctx, tdef);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            h->fk_arrs = fa;
            h->fk_arrs[h->nfk_arrs++] = fks;
            t->fks = fks;
            t->nfks = total_fk;
            for (i = 0; i < nfk_in; i++) {
                JSValue x = JS_GetPropertyUint32(ctx, fk_v, i), nv, cv2, rtv, rcv2, odv, ouv;
                int bad = JS_IsException(x) || !JS_IsObject(x) || dyn_opts_strict(ctx, x, fk_keys, countof(fk_keys));
                if (bad) {
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "sql: foreignKey must be { name?, columns, refTable, refColumns, onDelete?, onUpdate? }");
                    JS_FreeValue(ctx, x);
                    JS_FreeValue(ctx, fk_v);
                    JS_FreeValue(ctx, tdef);
                    goto fail;
                }
                nv = JS_GetPropertyStr(ctx, x, "name");
                if (!JS_IsUndefined(nv) && !JS_IsException(nv))
                    fks[fk_pos].name = hold_str(ctx, h, js_dup_nonul(ctx, nv, "fk.name", 1));
                JS_FreeValue(ctx, nv);
                cv2 = JS_GetPropertyStr(ctx, x, "columns");
                rtv = JS_GetPropertyStr(ctx, x, "refTable");
                rcv2 = JS_GetPropertyStr(ctx, x, "refColumns");
                odv = JS_GetPropertyStr(ctx, x, "onDelete");
                ouv = JS_GetPropertyStr(ctx, x, "onUpdate");
                fks[fk_pos].ref_table = JS_IsException(rtv) ? NULL : hold_str(ctx, h, js_dup_nonul(ctx, rtv, "fk.refTable", 1));
                if (!JS_IsUndefined(odv) && !JS_IsException(odv))
                    fks[fk_pos].on_delete = hold_str(ctx, h, js_dup_nonul(ctx, odv, "fk.onDelete", 1));
                if (!JS_IsUndefined(ouv) && !JS_IsException(ouv))
                    fks[fk_pos].on_update = hold_str(ctx, h, js_dup_nonul(ctx, ouv, "fk.onUpdate", 1));
                if (!fks[fk_pos].ref_table || JS_IsException(cv2) || JS_IsException(rcv2) || JS_HasException(ctx)
                    || parse_str_array(ctx, cv2, h, "fk.columns", &fks[fk_pos].cols, &fks[fk_pos].ncols, 0)
                    || parse_str_array(ctx, rcv2, h, "fk.refColumns", &fks[fk_pos].ref_cols, &fks[fk_pos].nref_cols, 0)) {
                    JS_FreeValue(ctx, cv2);
                    JS_FreeValue(ctx, rtv);
                    JS_FreeValue(ctx, rcv2);
                    JS_FreeValue(ctx, odv);
                    JS_FreeValue(ctx, ouv);
                    JS_FreeValue(ctx, x);
                    JS_FreeValue(ctx, fk_v);
                    JS_FreeValue(ctx, tdef);
                    goto fail;
                }
                JS_FreeValue(ctx, cv2);
                JS_FreeValue(ctx, rtv);
                JS_FreeValue(ctx, rcv2);
                JS_FreeValue(ctx, odv);
                JS_FreeValue(ctx, ouv);
                JS_FreeValue(ctx, x);
                fk_pos++;
            }
            for (ci = 0; ci < nc; ci++) {
                if (cols[ci].ref_table) {
                    char** lc = (char**)calloc(1, sizeof *lc);
                    char** rc2 = (char**)calloc(1, sizeof *rc2);
                    if (!lc || !rc2
                        || !(lc[0] = hold_str(ctx, h, cols[ci].name ? strdup(cols[ci].name) : NULL))
                        || !(rc2[0] = hold_str(ctx, h, cols[ci].ref_col ? strdup(cols[ci].ref_col) : NULL))) {
                        free(lc);
                        free(rc2);
                        JS_FreeValue(ctx, fk_v);
                        JS_FreeValue(ctx, tdef);
                        if (!JS_HasException(ctx))
                            JS_ThrowOutOfMemory(ctx);
                        goto fail;
                    }
                    fks[fk_pos].cols = hold_ptr_arr(ctx, h, lc);
                    fks[fk_pos].ncols = 1;
                    fks[fk_pos].ref_table = cols[ci].ref_table;
                    fks[fk_pos].ref_cols = hold_ptr_arr(ctx, h, rc2);
                    fks[fk_pos].nref_cols = 1;
                    fks[fk_pos].on_delete = cols[ci].ref_on_delete;
                    fks[fk_pos].on_update = cols[ci].ref_on_update;
                    if (!fks[fk_pos].cols || !fks[fk_pos].ref_cols) {
                        JS_FreeValue(ctx, fk_v);
                        JS_FreeValue(ctx, tdef);
                        goto fail;
                    }
                    // Clear inline ref_* after promoting to table.fks so diffing is canonical.
                    cols[ci].ref_table = NULL;
                    cols[ci].ref_col = NULL;
                    cols[ci].ref_on_delete = NULL;
                    cols[ci].ref_on_update = NULL;
                    fk_pos++;
                }
            }
        }
        JS_FreeValue(ctx, fk_v);

        // Parse checks.
        ck_v = JS_GetPropertyStr(ctx, tdef, "checks");
        if (JS_IsException(ck_v)) { JS_FreeValue(ctx, tdef); goto fail; }
        if (!JS_IsUndefined(ck_v)) {
            JSValue lv;
            uint32_t nck = 0, i;
            if (!JS_IsArray(ctx, ck_v)) {
                JS_FreeValue(ctx, ck_v);
                JS_FreeValue(ctx, tdef);
                JS_ThrowTypeError(ctx, "sql: table.checks must be an array");
                goto fail;
            }
            lv = JS_GetPropertyStr(ctx, ck_v, "length");
            if (JS_IsException(lv) || JS_ToUint32(ctx, &nck, lv) < 0) {
                JS_FreeValue(ctx, lv);
                JS_FreeValue(ctx, ck_v);
                JS_FreeValue(ctx, tdef);
                goto fail;
            }
            JS_FreeValue(ctx, lv);
            if (nck) {
                sqlk_chk_t* chks;
                sqlk_chk_t** ca;
                if (nck > SQLK_MAX_KIDS) {
                    JS_FreeValue(ctx, ck_v);
                    JS_FreeValue(ctx, tdef);
                    JS_ThrowRangeError(ctx, "sql: too many checks");
                    goto fail;
                }
                chks = (sqlk_chk_t*)calloc(nck, sizeof *chks);
                ca = (sqlk_chk_t**)realloc(h->chk_arrs, ((size_t)h->nchk_arrs + 1u) * sizeof *ca);
                if (!chks || !ca) {
                    free(chks);
                    free(ca);
                    JS_FreeValue(ctx, ck_v);
                    JS_FreeValue(ctx, tdef);
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                h->chk_arrs = ca;
                h->chk_arrs[h->nchk_arrs++] = chks;
                t->chks = chks;
                t->nchks = nck;
                for (i = 0; i < nck; i++) {
                    JSValue x = JS_GetPropertyUint32(ctx, ck_v, i), nv, ev;
                    char* es;
                    if (JS_IsException(x) || !JS_IsObject(x) || dyn_opts_strict(ctx, x, ck_keys, countof(ck_keys))) {
                        if (!JS_HasException(ctx))
                            JS_ThrowTypeError(ctx, "sql: check must be { name?, expr }");
                        JS_FreeValue(ctx, x);
                        JS_FreeValue(ctx, ck_v);
                        JS_FreeValue(ctx, tdef);
                        goto fail;
                    }
                    nv = JS_GetPropertyStr(ctx, x, "name");
                    if (!JS_IsUndefined(nv) && !JS_IsException(nv))
                        chks[i].name = hold_str(ctx, h, js_dup_nonul(ctx, nv, "check.name", 1));
                    JS_FreeValue(ctx, nv);
                    ev = JS_GetPropertyStr(ctx, x, "expr");
                    es = JS_IsException(ev) ? NULL : parse_expr_or_str(ctx, ev, d, "check.expr", 0);
                    JS_FreeValue(ctx, ev);
                    JS_FreeValue(ctx, x);
                    if (!es || !(chks[i].expr_sql = hold_str(ctx, h, es)) || JS_HasException(ctx)) {
                        JS_FreeValue(ctx, ck_v);
                        JS_FreeValue(ctx, tdef);
                        goto fail;
                    }
                }
            }
            JS_FreeValue(ctx, ck_v);
        }
        JS_FreeValue(ctx, tdef);
    }
    js_free(ctx, tabs);
    JS_FreeValue(ctx, tables_val);
    h->view.schema_name = h->schema;
    h->view.tables = h->tables;
    h->view.ntables = h->ntables;
    return 0;
fail:
    js_free(ctx, tabs);
    JS_FreeValue(ctx, tables_val);
    hold_free(h);
    return -1;
}

static const char* diff_kind_name(uint8_t kind)
{
    static const char* const names[] = {
        "createTable", "dropTable", "addColumn", "dropColumn", "alterColumn",
        "rebuildTable", "createIndex", "dropIndex", "addForeignKey", "dropForeignKey",
        "addCheck", "dropCheck"
    };
    return kind < countof(names) ? names[kind] : "unknown";
}

static JSValue diff_to_js(JSContext* ctx, const sqlk_diff_t* d, sqlk_dialect_t dialect)
{
    JSValue res = JS_NewObject(ctx), up = JS_UNDEFINED, dn = JS_UNDEFINED, ops = JS_UNDEFINED;
    uint32_t i;
    if (JS_IsException(res))
        return res;
    if (JS_DefinePropertyValueStr(ctx, res, "dialect", JS_NewString(ctx, dialect == SQLK_PG ? "postgres" : "sqlite"), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "destructive", JS_NewBool(ctx, d->destructive), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "requiresForeignKeysOff", JS_NewBool(ctx, d->requires_fk_off), JS_PROP_C_W_E) < 0)
        goto fail;
    up = JS_NewArray(ctx);
    dn = JS_NewArray(ctx);
    ops = JS_NewArray(ctx);
    if (JS_IsException(up) || JS_IsException(dn) || JS_IsException(ops))
        goto fail;
    for (i = 0; i < d->nup; i++) {
        JSValue s = JS_NewString(ctx, d->up[i]);
        if (JS_IsException(s) || JS_DefinePropertyValueUint32(ctx, up, i, s, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    for (i = 0; i < d->ndown; i++) {
        JSValue s = JS_NewString(ctx, d->down[i]);
        if (JS_IsException(s) || JS_DefinePropertyValueUint32(ctx, dn, i, s, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    for (i = 0; i < d->nops; i++) {
        JSValue o = JS_NewObject(ctx);
        if (JS_IsException(o)
            || JS_DefinePropertyValueStr(ctx, o, "kind", JS_NewString(ctx, diff_kind_name(d->ops[i].kind)), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, o, "table", JS_NewString(ctx, d->ops[i].table), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, o, "destructive", JS_NewBool(ctx, d->ops[i].destructive), JS_PROP_C_W_E) < 0
            || (d->ops[i].name && JS_DefinePropertyValueStr(ctx, o, "name", JS_NewString(ctx, d->ops[i].name), JS_PROP_C_W_E) < 0)) {
            JS_FreeValue(ctx, o);
            goto fail;
        }
        if (JS_DefinePropertyValueUint32(ctx, ops, i, o, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "up", up, JS_PROP_C_W_E) < 0) { up = JS_UNDEFINED; goto fail; }
    up = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "down", dn, JS_PROP_C_W_E) < 0) { dn = JS_UNDEFINED; goto fail; }
    dn = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "ops", ops, JS_PROP_C_W_E) < 0) { ops = JS_UNDEFINED; goto fail; }
    ops = JS_UNDEFINED;
    return res;
fail:
    JS_FreeValue(ctx, up);
    JS_FreeValue(ctx, dn);
    JS_FreeValue(ctx, ops);
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static int parse_mig_dialect(JSContext* ctx, JSValueConst v, const char* fn)
{
    static const char* const ds[] = { "sqlite", "postgres" };
    int idx = sqlo_word(ctx, v, ds, 2, fn);
    if (idx < 0)
        return -1;
    return idx == 0 ? (int)SQLK_SQLITE : (int)SQLK_PG;
}

JSValue sql_diff_schema(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "dialect", "allowDestructive" };
    JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
    JSValue dv;
    int d_i, allow_des = 0;
    js_schema_hold_t from_h = { 0 }, to_h = { 0 };
    sqlk_diff_opts_t dopts;
    sqlk_diff_t diff;
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue ret = JS_EXCEPTION;
    (void)this_val;
    if (argc < 3 || !JS_IsObject(opts) || dyn_opts_strict(ctx, opts, opt_keys, countof(opt_keys))) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "sql: diffSchema(fromSchema, toSchema, { dialect, allowDestructive? })");
        return JS_EXCEPTION;
    }
    dv = JS_GetPropertyStr(ctx, opts, "dialect");
    d_i = JS_IsException(dv) ? -1 : parse_mig_dialect(ctx, dv, "diffSchema: options.dialect must be \"sqlite\" or \"postgres\"");
    JS_FreeValue(ctx, dv);
    if (d_i < 0 || prop_bool_def(ctx, opts, "allowDestructive", "options", 0, &allow_des))
        return JS_EXCEPTION;
    if (parse_schema_obj(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, (sqlk_dialect_t)d_i, &from_h)
        || parse_schema_obj(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, (sqlk_dialect_t)d_i, &to_h)) {
        hold_free(&from_h);
        hold_free(&to_h);
        return JS_EXCEPTION;
    }
    dopts.dialect = (sqlk_dialect_t)d_i;
    dopts.allow_destructive = allow_des;
    if (sqlk_schema_diff(&from_h.view, &to_h.view, &dopts, sqlo_realloc, rt, &diff)) {
        if (diff.oom)
            JS_ThrowOutOfMemory(ctx);
        else if (diff.limit)
            JS_ThrowRangeError(ctx, "sql: %s", diff.err);
        else
            JS_ThrowTypeError(ctx, "sql: %s", diff.err);
    } else {
        ret = diff_to_js(ctx, &diff, (sqlk_dialect_t)d_i);
    }
    sqlk_diff_free(&diff, sqlo_realloc, rt);
    hold_free(&from_h);
    hold_free(&to_h);
    return ret;
}

static int parse_sql_list(JSContext* ctx, JSValueConst v, const char* what, char*** out, uint32_t* nout, int allow_undef)
{
    if (JS_IsUndefined(v) && allow_undef) {
        *out = NULL;
        *nout = 0;
        return 0;
    }
    if (JS_IsString(v)) {
        char** arr = (char**)calloc(1, sizeof *arr);
        if (!arr) { JS_ThrowOutOfMemory(ctx); return -1; }
        arr[0] = js_dup_nonul(ctx, v, what, 1);
        if (!arr[0]) { free(arr); return -1; }
        *out = arr;
        *nout = 1;
        return 0;
    }
    if (JS_IsArray(ctx, v)) {
        JSValue lv = JS_GetPropertyStr(ctx, v, "length");
        uint32_t n = 0, i;
        char** arr = NULL;
        if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0) {
            JS_FreeValue(ctx, lv);
            return -1;
        }
        JS_FreeValue(ctx, lv);
        if (n > SQLK_MAX_KIDS) {
            JS_ThrowRangeError(ctx, "sql: too many statements");
            return -1;
        }
        if (n) {
            arr = (char**)calloc(n, sizeof *arr);
            if (!arr) { JS_ThrowOutOfMemory(ctx); return -1; }
            for (i = 0; i < n; i++) {
                JSValue el = JS_GetPropertyUint32(ctx, v, i);
                arr[i] = JS_IsException(el) ? NULL : js_dup_nonul(ctx, el, what, 1);
                JS_FreeValue(ctx, el);
                if (!arr[i]) {
                    while (i > 0) free(arr[--i]);
                    free(arr);
                    return -1;
                }
            }
        }
        *out = arr;
        *nout = n;
        return 0;
    }
    JS_ThrowTypeError(ctx, "sql: %s must be a string or array of strings", what);
    return -1;
}

static void free_sql_list(char** arr, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        free(arr[i]);
    free(arr);
}

JSValue sql_migration_checksum(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    char **up = NULL, **dn = NULL;
    uint32_t nup = 0, ndn = 0;
    char hex[65];
    (void)this_val;
    if (argc == 1 && JS_IsObject(argv[0]) && !JS_IsArray(ctx, argv[0])) {
        static const char* const cs_keys[] = { "id", "name", "up", "down", "requiresForeignKeysOff" };
        JSValue uv, dv;
        int rc;
        if (dyn_opts_strict(ctx, argv[0], cs_keys, countof(cs_keys)))
            return JS_EXCEPTION;
        uv = JS_GetPropertyStr(ctx, argv[0], "up");
        dv = JS_GetPropertyStr(ctx, argv[0], "down");
        rc = (JS_IsException(uv) || JS_IsException(dv)
              || parse_sql_list(ctx, uv, "up", &up, &nup, 0)
              || parse_sql_list(ctx, dv, "down", &dn, &ndn, 1)) ? -1 : 0;
        JS_FreeValue(ctx, uv);
        JS_FreeValue(ctx, dv);
        if (rc) {
            free_sql_list(up, nup);
            free_sql_list(dn, ndn);
            return JS_EXCEPTION;
        }
    } else if (argc < 1 || parse_sql_list(ctx, argv[0], "up", &up, &nup, 0)
        || parse_sql_list(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "down", &dn, &ndn, 1)) {
        free_sql_list(up, nup);
        free_sql_list(dn, ndn);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "sql: migrationChecksum(migration | up, down?)");
        return JS_EXCEPTION;
    }
    sqlk_sha256_hex((const char* const*)up, nup, (const char* const*)dn, ndn, hex);
    free_sql_list(up, nup);
    free_sql_list(dn, ndn);
    return JS_NewString(ctx, hex);
}

static JSValue db_call(JSContext* ctx, JSValueConst db, const char* method, const char* sql, JSValueConst params)
{
    JSValue fn = JS_GetPropertyStr(ctx, db, method), r, args[2];
    int argc2 = JS_IsUndefined(params) ? 1 : 2;
    if (JS_IsException(fn))
        return JS_EXCEPTION;
    if (!JS_IsFunction(ctx, fn)) {
        JS_FreeValue(ctx, fn);
        return JS_ThrowTypeError(ctx, "sql: database client requires %s(sql, params?)", method);
    }
    args[0] = JS_NewString(ctx, sql);
    if (JS_IsException(args[0])) {
        JS_FreeValue(ctx, fn);
        return JS_EXCEPTION;
    }
    args[1] = params;
    r = JS_Call(ctx, fn, db, argc2, args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(r))
        return JS_EXCEPTION;
    return dyn_fiber_await(ctx, r);
}

static JSValue db_query_rows(JSContext* ctx, JSValueConst db, const char* sql, JSValueConst params)
{
    JSValue res = db_call(ctx, db, "query", sql, params), rows;
    if (JS_IsException(res))
        return JS_EXCEPTION;
    if (JS_IsArray(ctx, res))
        return res;
    if (JS_IsObject(res)) {
        rows = JS_GetPropertyStr(ctx, res, "rows");
        JS_FreeValue(ctx, res);
        if (!JS_IsException(rows) && JS_IsArray(ctx, rows))
            return rows;
        JS_FreeValue(ctx, rows);
        return JS_ThrowTypeError(ctx, "sql: db.query() did not return rows");
    }
    JS_FreeValue(ctx, res);
    return JS_ThrowTypeError(ctx, "sql: db.query() did not return rows");
}

static int db_exec(JSContext* ctx, JSValueConst db, const char* sql, JSValueConst params)
{
    JSValue ex = JS_GetPropertyStr(ctx, db, "exec"), r;
    int has_ex = !JS_IsException(ex) && JS_IsFunction(ctx, ex);
    if (JS_IsException(ex))
        return -1;
    JS_FreeValue(ctx, ex);
    r = db_call(ctx, db, has_ex ? "exec" : "query", sql, params);
    if (JS_IsException(r))
        return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

static void quote_ident_buf(sqlk_dialect_t d, const char* s, char* out, size_t cap)
{
    char q = d == SQLK_PG ? '"' : '`';
    size_t pos = 0, i;
    if (pos + 1u < cap)
        out[pos++] = q;
    for (i = 0; s[i] && pos + 3u < cap; i++) {
        out[pos++] = s[i];
        if (s[i] == q)
            out[pos++] = q;
    }
    if (pos + 1u < cap)
        out[pos++] = q;
    out[pos] = 0;
}

static void quote_table_buf(sqlk_dialect_t d, const char* schema, const char* t, char* out, size_t cap)
{
    if (d == SQLK_PG && schema && schema[0]) {
        char qs[200], qt[200];
        quote_ident_buf(d, schema, qs, sizeof qs);
        quote_ident_buf(d, t, qt, sizeof qt);
        snprintf(out, cap, "%s.%s", qs, qt);
    } else {
        quote_ident_buf(d, t, out, cap);
    }
}

static char* row_str_dup(JSContext* ctx, JSValueConst row, const char* k)
{
    JSValue v = JS_GetPropertyStr(ctx, row, k);
    const char* s;
    char* r = NULL;
    if (JS_IsException(v))
        return NULL;
    if (JS_IsString(v)) {
        s = JS_ToCString(ctx, v);
        r = s ? strdup(s) : NULL;
        JS_FreeCString(ctx, s);
    }
    JS_FreeValue(ctx, v);
    return r;
}

static int row_int(JSContext* ctx, JSValueConst row, const char* k, int64_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, row, k);
    int64_t x = 0;
    int rc = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsBool(v))
        x = JS_ToBool(ctx, v);
    else if (JS_IsNumber(v))
        rc = JS_ToInt64(ctx, &x, v);
    JS_FreeValue(ctx, v);
    if (rc < 0)
        return -1;
    *out = x;
    return 0;
}

static uint32_t arr_len(JSContext* ctx, JSValueConst a)
{
    JSValue lv = JS_GetPropertyStr(ctx, a, "length");
    uint32_t n = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0)
        n = 0;
    JS_FreeValue(ctx, lv);
    return n;
}

static int push_str_elem(JSContext* ctx, JSValueConst arr, const char* s)
{
    uint32_t n = arr_len(ctx, arr);
    JSValue v = JS_NewString(ctx, s);
    return JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, arr, n, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static int parse_paren_list(const char* s, char*** out, uint32_t* nout, size_t* end_pos)
{
    const char* p = strchr(s, '(');
    char** list = NULL;
    uint32_t n = 0, cap = 0;
    if (!p)
        return -1;
    p++;
    while (*p) {
        char buf[256];
        size_t o = 0;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == ')') {
            p++;
            break;
        }
        if (*p == '"') {
            p++;
            while (*p && !(p[0] == '"' && p[1] != '"') && o + 1u < sizeof buf) {
                if (p[0] == '"' && p[1] == '"') p++;
                buf[o++] = *p++;
            }
            if (*p == '"') p++;
        } else {
            while (*p && *p != ',' && *p != ')' && o + 1u < sizeof buf)
                buf[o++] = *p++;
            while (o > 0 && buf[o - 1] == ' ')
                o--;
        }
        buf[o] = 0;
        if (n == cap) {
            uint32_t nc = cap ? cap * 2u : 4u;
            char** nl = (char**)realloc(list, (size_t)nc * sizeof *nl);
            if (!nl) {
                while (n > 0) free(list[--n]);
                free(list);
                return -1;
            }
            list = nl;
            cap = nc;
        }
        list[n] = strdup(buf);
        if (!list[n]) {
            while (n > 0) free(list[--n]);
            free(list);
            return -1;
        }
        n++;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == ',')
            p++;
        else if (*p == ')') {
            p++;
            break;
        }
    }
    if (end_pos)
        *end_pos = (size_t)(p - s);
    *out = list;
    *nout = n;
    return 0;
}

static const char* fk_action_code(const char* code)
{
    if (!code)
        return NULL;
    switch (code[0]) {
    case 'r': return "RESTRICT";
    case 'c': return "CASCADE";
    case 'n': return "SET NULL";
    case 'd': return "SET DEFAULT";
    case 'a': return NULL;
    default: return NULL;
    }
}

static void attach_where_if_present(JSContext* ctx, JSValueConst ixobj, const char* wp)
{
    if (!wp)
        return;
    while (*wp == ' ' || *wp == '\t' || *wp == '\n' || *wp == '\r')
        wp++;
    if ((wp[0] == 'W' || wp[0] == 'w') && (wp[1] == 'H' || wp[1] == 'h')
        && (wp[2] == 'E' || wp[2] == 'e') && (wp[3] == 'R' || wp[3] == 'r')
        && (wp[4] == 'E' || wp[4] == 'e')
        && (wp[5] == ' ' || wp[5] == '\t' || wp[5] == '(' || wp[5] == '\n')) {
        wp += 5;
        while (*wp == ' ' || *wp == '\t' || *wp == '\n' || *wp == '\r')
            wp++;
        if (*wp) {
            JSValue wraw = sqlo_make_raw(ctx, wp, strlen(wp));
            if (!JS_IsException(wraw))
                JS_DefinePropertyValueStr(ctx, ixobj, "where", wraw, JS_PROP_C_W_E);
        }
    }
}

static JSValue pg_params1(JSContext* ctx, const char* s);

static JSValue introspect_sqlite_run(JSContext* ctx, JSValueConst db, const char* skip_hist)
{
    JSValue schema = JS_NewObject(ctx), tables = JS_NewObject(ctx);
    JSValue mrows = JS_UNDEFINED;
    uint32_t nt, ti;
    if (JS_IsException(schema) || JS_IsException(tables)) {
        JS_FreeValue(ctx, schema);
        JS_FreeValue(ctx, tables);
        return JS_EXCEPTION;
    }
    mrows = db_query_rows(ctx, db,
        "SELECT name, sql FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' AND name NOT LIKE '__dyna_tmp_%' ORDER BY name",
        JS_UNDEFINED);
    if (JS_IsException(mrows)) {
        JS_FreeValue(ctx, schema);
        JS_FreeValue(ctx, tables);
        return JS_EXCEPTION;
    }
    nt = arr_len(ctx, mrows);
    for (ti = 0; ti < nt; ti++) {
        JSValue r = JS_GetPropertyUint32(ctx, mrows, ti), tobj, cols, idxs, fks, pks;
        char *tname = NULL, *tsql = NULL;
        char qt[2048], qsql[2200];
        JSValue crows = JS_UNDEFINED, irows = JS_UNDEFINED, frows = JS_UNDEFINED;
        uint32_t nc, ci, npk = 0;
        char single_pk[256] = { 0 };
        if (JS_IsException(r)) goto fail_loop;
        tname = row_str_dup(ctx, r, "name");
        tsql = row_str_dup(ctx, r, "sql");
        JS_FreeValue(ctx, r);
        if (!tname) {
            free(tsql);
            goto fail_loop;
        }
        if (skip_hist && strcmp(tname, skip_hist) == 0) {
            free(tname);
            free(tsql);
            continue;
        }
        tobj = JS_NewObject(ctx);
        cols = JS_NewObject(ctx);
        idxs = JS_NewArray(ctx);
        fks = JS_NewArray(ctx);
        pks = JS_NewArray(ctx);
        if (JS_IsException(tobj) || JS_IsException(cols) || JS_IsException(idxs) || JS_IsException(fks) || JS_IsException(pks)) {
            JS_FreeValue(ctx, tobj); JS_FreeValue(ctx, cols); JS_FreeValue(ctx, idxs); JS_FreeValue(ctx, fks); JS_FreeValue(ctx, pks);
            free(tname); free(tsql);
            goto fail_loop;
        }
        quote_ident_buf(SQLK_SQLITE, tname, qt, sizeof qt);
        snprintf(qsql, sizeof qsql, "PRAGMA table_xinfo(%s)", qt);
        crows = db_query_rows(ctx, db, qsql, JS_UNDEFINED);
        if (JS_IsException(crows)) {
            JS_FreeValue(ctx, tobj); JS_FreeValue(ctx, cols); JS_FreeValue(ctx, idxs); JS_FreeValue(ctx, fks); JS_FreeValue(ctx, pks);
            free(tname); free(tsql);
            goto fail_loop;
        }
        nc = arr_len(ctx, crows);
        for (ci = 0; ci < nc; ci++) {
            JSValue cr = JS_GetPropertyUint32(ctx, crows, ci);
            int64_t hidden = 0, notnull = 0, pk = 0;
            char *cname = NULL, *ctype = NULL, *dflt = NULL;
            JSValue colobj;
            if (JS_IsException(cr) || row_int(ctx, cr, "hidden", &hidden) < 0 || row_int(ctx, cr, "notnull", &notnull) < 0
                || row_int(ctx, cr, "pk", &pk) < 0) {
                JS_FreeValue(ctx, cr);
                JS_FreeValue(ctx, crows);
                JS_FreeValue(ctx, tobj); JS_FreeValue(ctx, cols); JS_FreeValue(ctx, idxs); JS_FreeValue(ctx, fks); JS_FreeValue(ctx, pks);
                free(tname); free(tsql);
                goto fail_loop;
            }
            if (hidden != 0) { JS_FreeValue(ctx, cr); continue; }
            cname = row_str_dup(ctx, cr, "name");
            ctype = row_str_dup(ctx, cr, "type");
            dflt = row_str_dup(ctx, cr, "dflt_value");
            JS_FreeValue(ctx, cr);
            colobj = JS_NewObject(ctx);
            if (!cname || JS_IsException(colobj)) {
                free(cname); free(ctype); free(dflt); JS_FreeValue(ctx, colobj); JS_FreeValue(ctx, crows);
                JS_FreeValue(ctx, tobj); JS_FreeValue(ctx, cols); JS_FreeValue(ctx, idxs); JS_FreeValue(ctx, fks); JS_FreeValue(ctx, pks);
                free(tname); free(tsql);
                goto fail_loop;
            }
            JS_DefinePropertyValueStr(ctx, colobj, "type", JS_NewString(ctx, ctype && ctype[0] ? ctype : "TEXT"), JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(ctx, colobj, "nullable", JS_NewBool(ctx, !notnull && !pk), JS_PROP_C_W_E);
            if (pk > 0) {
                npk++;
                if (npk == 1)
                    snprintf(single_pk, sizeof single_pk, "%s", cname);
                JS_DefinePropertyValueStr(ctx, colobj, "primaryKey", JS_NewBool(ctx, 1), JS_PROP_C_W_E);
                if (tsql && strstr(tsql, "AUTOINCREMENT"))
                    JS_DefinePropertyValueStr(ctx, colobj, "autoincrement", JS_NewBool(ctx, 1), JS_PROP_C_W_E);
            }
            if (dflt) {
                JSValue raw = sqlo_make_raw(ctx, dflt, strlen(dflt));
                free(dflt);
                if (!JS_IsException(raw))
                    JS_DefinePropertyValueStr(ctx, colobj, "default", raw, JS_PROP_C_W_E);
            }
            JS_DefinePropertyValueStr(ctx, cols, cname, colobj, JS_PROP_C_W_E);
            free(cname);
            free(ctype);
        }
        if (npk > 1) {
            uint32_t max_pk = npk, k;
            char* pk_list[64];
            JSAtom pk_atom = JS_NewAtom(ctx, "primaryKey");
            if (max_pk <= 64 && pk_atom != JS_ATOM_NULL) {
                memset(pk_list, 0, sizeof pk_list);
                for (ci = 0; ci < nc; ci++) {
                    JSValue cr = JS_GetPropertyUint32(ctx, crows, ci);
                    int64_t pk = 0;
                    if (!JS_IsException(cr) && row_int(ctx, cr, "pk", &pk) == 0 && pk > 0 && pk <= 64) {
                        char* cn = row_str_dup(ctx, cr, "name");
                        if (cn) {
                            JSValue co = JS_GetPropertyStr(ctx, cols, cn);
                            if (JS_IsException(co)) {
                                free(cn);
                                JS_FreeValue(ctx, cr);
                                break;
                            }
                            if (JS_IsObject(co)) {
                                JS_DeleteProperty(ctx, co, pk_atom, 0);
                            }
                            JS_FreeValue(ctx, co);
                            pk_list[pk - 1] = cn;
                        }
                    }
                    JS_FreeValue(ctx, cr);
                }
                for (k = 0; k < max_pk; k++) {
                    if (pk_list[k]) {
                        push_str_elem(ctx, pks, pk_list[k]);
                        free(pk_list[k]);
                    }
                }
            }
            if (pk_atom != JS_ATOM_NULL)
                JS_FreeAtom(ctx, pk_atom);
        }
        JS_FreeValue(ctx, crows);
        free(tsql);
        snprintf(qsql, sizeof qsql, "PRAGMA index_list(%s)", qt);
        irows = db_query_rows(ctx, db, qsql, JS_UNDEFINED);
        if (!JS_IsException(irows)) {
            uint32_t ni = arr_len(ctx, irows), ii;
        {
            JSValue ix_sql_rows = JS_UNDEFINED;
            uint32_t nix_sql = 0;
            // Use bound parameter for safety against quotes in table names.
            {
                JSValue tp = pg_params1(ctx, tname);
                if (!JS_IsException(tp)) {
                    ix_sql_rows = db_query_rows(ctx, db,
                        "SELECT name, sql FROM sqlite_master WHERE type = 'index' AND tbl_name = ? AND sql IS NOT NULL",
                        tp);
                    JS_FreeValue(ctx, tp);
                }
                if (JS_IsException(ix_sql_rows)) {
                    if (unc_clear(ctx) < 0) {
                        JS_FreeValue(ctx, irows);
                        JS_FreeValue(ctx, tobj); JS_FreeValue(ctx, cols); JS_FreeValue(ctx, idxs); JS_FreeValue(ctx, fks); JS_FreeValue(ctx, pks);
                        free(tname);
                        goto fail_loop;
                    }
                    ix_sql_rows = JS_UNDEFINED;
                } else {
                    nix_sql = arr_len(ctx, ix_sql_rows);
                }
            }
            for (ii = 0; ii < ni; ii++) {
                JSValue ir = JS_GetPropertyUint32(ctx, irows, ii);
                char *iname, *orig;
                int64_t uniq = 0;
                if (JS_IsException(ir)) {
                    JS_FreeValue(ctx, ix_sql_rows);
                    JS_FreeValue(ctx, irows);
                    JS_FreeValue(ctx, tobj); JS_FreeValue(ctx, cols); JS_FreeValue(ctx, idxs); JS_FreeValue(ctx, fks); JS_FreeValue(ctx, pks);
                    free(tname);
                    goto fail_loop;
                }
                iname = row_str_dup(ctx, ir, "name");
                orig = row_str_dup(ctx, ir, "origin");
                row_int(ctx, ir, "unique", &uniq);
                JS_FreeValue(ctx, ir);
                if (iname && orig && (strcmp(orig, "c") == 0 || strcmp(orig, "u") == 0)) {
                    char qi[2048], qisql[2200];
                    JSValue icrows;
                    quote_ident_buf(SQLK_SQLITE, iname, qi, sizeof qi);
                    snprintf(qisql, sizeof qisql, "PRAGMA index_info(%s)", qi);
                    icrows = db_query_rows(ctx, db, qisql, JS_UNDEFINED);
                    if (!JS_IsException(icrows)) {
                        uint32_t nic = arr_len(ctx, icrows), ici;
                        JSValue icarr = JS_NewArray(ctx);
                        for (ici = 0; ici < nic; ici++) {
                            JSValue icr = JS_GetPropertyUint32(ctx, icrows, ici);
                            char* cn;
                            if (JS_IsException(icr))
                                break;
                            cn = row_str_dup(ctx, icr, "name");
                            JS_FreeValue(ctx, icr);
                            if (cn) {
                                push_str_elem(ctx, icarr, cn);
                                free(cn);
                            }
                        }
                        if (strcmp(orig, "u") == 0 && nic == 1 && strncmp(iname, "sqlite_autoindex_", 17) == 0) {
                            JSValue cn0 = JS_GetPropertyUint32(ctx, icarr, 0);
                            const char* cs = JS_IsException(cn0) ? NULL : JS_ToCString(ctx, cn0);
                            if (!cs) {
                                JS_FreeValue(ctx, cn0);
                                JS_FreeValue(ctx, icarr);
                                JS_FreeValue(ctx, icrows);
                                free(iname);
                                free(orig);
                                JS_FreeValue(ctx, ix_sql_rows);
                                JS_FreeValue(ctx, irows);
                                JS_FreeValue(ctx, tobj); JS_FreeValue(ctx, cols); JS_FreeValue(ctx, idxs); JS_FreeValue(ctx, fks); JS_FreeValue(ctx, pks);
                                free(tname);
                                goto fail_loop;
                            }
                            {
                                JSValue co = JS_GetPropertyStr(ctx, cols, cs);
                                if (JS_IsException(co)) {
                                    JS_FreeCString(ctx, cs);
                                    JS_FreeValue(ctx, cn0);
                                    JS_FreeValue(ctx, icarr);
                                    JS_FreeValue(ctx, icrows);
                                    free(iname);
                                    free(orig);
                                    JS_FreeValue(ctx, ix_sql_rows);
                                    JS_FreeValue(ctx, irows);
                                    JS_FreeValue(ctx, tobj); JS_FreeValue(ctx, cols); JS_FreeValue(ctx, idxs); JS_FreeValue(ctx, fks); JS_FreeValue(ctx, pks);
                                    free(tname);
                                    goto fail_loop;
                                }
                                if (JS_IsObject(co))
                                    JS_DefinePropertyValueStr(ctx, co, "unique", JS_NewBool(ctx, 1), JS_PROP_C_W_E);
                                JS_FreeValue(ctx, co);
                            }
                            JS_FreeCString(ctx, cs);
                            JS_FreeValue(ctx, cn0);
                            JS_FreeValue(ctx, icarr);
                        } else if (strcmp(orig, "c") == 0) {
                            JSValue ixobj = JS_NewObject(ctx);
                            uint32_t si;
                            JS_DefinePropertyValueStr(ctx, ixobj, "name", JS_NewString(ctx, iname), JS_PROP_C_W_E);
                            JS_DefinePropertyValueStr(ctx, ixobj, "columns", icarr, JS_PROP_C_W_E);
                            JS_DefinePropertyValueStr(ctx, ixobj, "unique", JS_NewBool(ctx, uniq != 0), JS_PROP_C_W_E);
                            for (si = 0; si < nix_sql; si++) {
                                JSValue sr = JS_GetPropertyUint32(ctx, ix_sql_rows, si);
                                char *sname, *isql;
                                if (JS_IsException(sr))
                                    break;
                                sname = row_str_dup(ctx, sr, "name");
                                isql = sname && strcmp(sname, iname) == 0 ? row_str_dup(ctx, sr, "sql") : NULL;
                                JS_FreeValue(ctx, sr);
                                if (isql) {
                                    const char* wp = NULL;
                                    const char* p = strchr(isql, '(');
                                    int depth = 0, sq = 0, dq = 0;
                                    while (p && *p) {
                                        char ch = *p++;
                                        if (sq) { if (ch == '\'') sq = 0; continue; }
                                        if (dq) { if (ch == '"') dq = 0; continue; }
                                        if (ch == '\'') { sq = 1; continue; }
                                        if (ch == '"') { dq = 1; continue; }
                                        if (ch == '(') depth++;
                                        else if (ch == ')' && --depth == 0) { wp = p; break; }
                                    }
                                    attach_where_if_present(ctx, ixobj, wp);
                                    free(isql);
                                    free(sname);
                                    break;
                                }
                                free(sname);
                            }
                            JS_DefinePropertyValueUint32(ctx, idxs, arr_len(ctx, idxs), ixobj, JS_PROP_C_W_E);
                        } else {
                            JS_FreeValue(ctx, icarr);
                        }
                        JS_FreeValue(ctx, icrows);
                    }
                }
                free(iname);
                free(orig);
            }
            JS_FreeValue(ctx, ix_sql_rows);
        }
            JS_FreeValue(ctx, irows);
        }
        snprintf(qsql, sizeof qsql, "PRAGMA foreign_key_list(%s)", qt);
        frows = db_query_rows(ctx, db, qsql, JS_UNDEFINED);
        if (!JS_IsException(frows)) {
            uint32_t nf = arr_len(ctx, frows), fi;
            int64_t cur_id = -1;
            JSValue cur_fk = JS_UNDEFINED, cur_cols = JS_UNDEFINED, cur_rcols = JS_UNDEFINED;
            for (fi = 0; fi < nf; fi++) {
                JSValue fr = JS_GetPropertyUint32(ctx, frows, fi);
                int64_t fid = 0;
                char *reft, *fc, *tc, *ond, *onu;
                if (JS_IsException(fr)) {
                    JS_FreeValue(ctx, cur_fk); JS_FreeValue(ctx, cur_cols); JS_FreeValue(ctx, cur_rcols);
                    JS_FreeValue(ctx, frows);
                    JS_FreeValue(ctx, tobj); JS_FreeValue(ctx, cols); JS_FreeValue(ctx, idxs); JS_FreeValue(ctx, fks); JS_FreeValue(ctx, pks);
                    free(tname);
                    goto fail_loop;
                }
                reft = row_str_dup(ctx, fr, "table");
                fc = row_str_dup(ctx, fr, "from");
                tc = row_str_dup(ctx, fr, "to");
                ond = row_str_dup(ctx, fr, "on_delete");
                onu = row_str_dup(ctx, fr, "on_update");
                row_int(ctx, fr, "id", &fid);
                JS_FreeValue(ctx, fr);
                if (fid != cur_id) {
                    if (!JS_IsUndefined(cur_fk)) {
                        JS_DefinePropertyValueStr(ctx, cur_fk, "columns", cur_cols, JS_PROP_C_W_E);
                        JS_DefinePropertyValueStr(ctx, cur_fk, "refColumns", cur_rcols, JS_PROP_C_W_E);
                        JS_DefinePropertyValueUint32(ctx, fks, arr_len(ctx, fks), cur_fk, JS_PROP_C_W_E);
                    }
                    cur_id = fid;
                    cur_fk = JS_NewObject(ctx);
                    cur_cols = JS_NewArray(ctx);
                    cur_rcols = JS_NewArray(ctx);
                    JS_DefinePropertyValueStr(ctx, cur_fk, "refTable", JS_NewString(ctx, reft ? reft : ""), JS_PROP_C_W_E);
                    if (ond && strcmp(ond, "NO ACTION") != 0)
                        JS_DefinePropertyValueStr(ctx, cur_fk, "onDelete", JS_NewString(ctx, ond), JS_PROP_C_W_E);
                    if (onu && strcmp(onu, "NO ACTION") != 0)
                        JS_DefinePropertyValueStr(ctx, cur_fk, "onUpdate", JS_NewString(ctx, onu), JS_PROP_C_W_E);
                }
                if (fc) push_str_elem(ctx, cur_cols, fc);
                if (tc) push_str_elem(ctx, cur_rcols, tc);
                free(reft); free(fc); free(tc); free(ond); free(onu);
            }
            if (!JS_IsUndefined(cur_fk)) {
                JS_DefinePropertyValueStr(ctx, cur_fk, "columns", cur_cols, JS_PROP_C_W_E);
                JS_DefinePropertyValueStr(ctx, cur_fk, "refColumns", cur_rcols, JS_PROP_C_W_E);
                JS_DefinePropertyValueUint32(ctx, fks, arr_len(ctx, fks), cur_fk, JS_PROP_C_W_E);
            }
            JS_FreeValue(ctx, frows);
        }
        JS_DefinePropertyValueStr(ctx, tobj, "columns", cols, JS_PROP_C_W_E);
        if (arr_len(ctx, idxs))
            JS_DefinePropertyValueStr(ctx, tobj, "indexes", idxs, JS_PROP_C_W_E);
        else
            JS_FreeValue(ctx, idxs);
        if (arr_len(ctx, fks))
            JS_DefinePropertyValueStr(ctx, tobj, "foreignKeys", fks, JS_PROP_C_W_E);
        else
            JS_FreeValue(ctx, fks);
        if (arr_len(ctx, pks))
            JS_DefinePropertyValueStr(ctx, tobj, "primaryKey", pks, JS_PROP_C_W_E);
        else
            JS_FreeValue(ctx, pks);
        JS_DefinePropertyValueStr(ctx, tables, tname, tobj, JS_PROP_C_W_E);
        free(tname);
    }
    JS_FreeValue(ctx, mrows);
    JS_DefinePropertyValueStr(ctx, schema, "tables", tables, JS_PROP_C_W_E);
    return schema;
fail_loop:
    JS_FreeValue(ctx, mrows);
    JS_FreeValue(ctx, tables);
    JS_FreeValue(ctx, schema);
    return JS_EXCEPTION;
}

static JSValue pg_params1(JSContext* ctx, const char* s)
{
    JSValue a = JS_NewArray(ctx);
    JSValue sv = JS_NewString(ctx, s);
    if (JS_IsException(a) || JS_IsException(sv) || JS_DefinePropertyValueUint32(ctx, a, 0, sv, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, a);
        return JS_EXCEPTION;
    }
    return a;
}

static JSValue pg_ensure_table(JSContext* ctx, JSValueConst tables, const char* tname)
{
    JSValue tobj = JS_GetPropertyStr(ctx, tables, tname);
    if (JS_IsException(tobj))
        return JS_EXCEPTION;
    if (JS_IsObject(tobj))
        return tobj;
    JS_FreeValue(ctx, tobj);
    tobj = JS_NewObject(ctx);
    if (JS_IsException(tobj))
        return JS_EXCEPTION;
    if (JS_DefinePropertyValueStr(ctx, tobj, "columns", JS_NewObject(ctx), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, tobj);
        return JS_EXCEPTION;
    }
    JS_DefinePropertyValueStr(ctx, tables, tname, JS_DupValue(ctx, tobj), JS_PROP_C_W_E);
    return tobj;
}

static void pg_add_arr_item(JSContext* ctx, JSValueConst tobj, const char* prop, JSValue item)
{
    JSValue arr = JS_GetPropertyStr(ctx, tobj, prop);
    if (JS_IsException(arr)) {
        JS_FreeValue(ctx, item);
        return;
    }
    if (!JS_IsArray(ctx, arr)) {
        JS_FreeValue(ctx, arr);
        arr = JS_NewArray(ctx);
        JS_DefinePropertyValueStr(ctx, tobj, prop, JS_DupValue(ctx, arr), JS_PROP_C_W_E);
    }
    JS_DefinePropertyValueUint32(ctx, arr, arr_len(ctx, arr), item, JS_PROP_C_W_E);
    JS_FreeValue(ctx, arr);
}

static void pg_set_col_bool(JSContext* ctx, JSValueConst tobj, const char* cname, const char* prop)
{
    JSValue cols = JS_GetPropertyStr(ctx, tobj, "columns");
    JSValue co;
    if (JS_IsException(cols))
        return;
    if (!JS_IsObject(cols)) {
        JS_FreeValue(ctx, cols);
        return;
    }
    co = JS_GetPropertyStr(ctx, cols, cname);
    if (JS_IsException(co)) {
        JS_FreeValue(ctx, cols);
        return;
    }
    if (JS_IsObject(co))
        JS_DefinePropertyValueStr(ctx, co, prop, JS_NewBool(ctx, 1), JS_PROP_C_W_E);
    JS_FreeValue(ctx, co);
    JS_FreeValue(ctx, cols);
}

static JSValue introspect_pg_run(JSContext* ctx, JSValueConst db, const char* pg_schema, const char* skip_hist)
{
    const char* sname = pg_schema && pg_schema[0] ? pg_schema : "public";
    JSValue schema = JS_NewObject(ctx), tables = JS_NewObject(ctx), p1 = pg_params1(ctx, sname);
    JSValue trows = JS_UNDEFINED, crows = JS_UNDEFINED, krows = JS_UNDEFINED, irows = JS_UNDEFINED;
    uint32_t i, n;
    if (JS_IsException(schema) || JS_IsException(tables) || JS_IsException(p1))
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, schema, "schema", JS_NewString(ctx, sname), JS_PROP_C_W_E) < 0)
        goto fail;
    trows = db_query_rows(ctx, db,
        "SELECT c.relname FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
        "WHERE n.nspname = $1 AND c.relkind IN ('r', 'p') ORDER BY c.relname",
        p1);
    if (JS_IsException(trows)) goto fail;
    n = arr_len(ctx, trows);
    for (i = 0; i < n; i++) {
        JSValue r = JS_GetPropertyUint32(ctx, trows, i);
        char* tn;
        if (JS_IsException(r)) goto fail;
        tn = row_str_dup(ctx, r, "relname");
        JS_FreeValue(ctx, r);
        if (tn && (!skip_hist || strcmp(tn, skip_hist) != 0)) {
            JSValue tobj = pg_ensure_table(ctx, tables, tn);
            JS_FreeValue(ctx, tobj);
        }
        free(tn);
    }
    JS_FreeValue(ctx, trows);
    trows = JS_UNDEFINED;

    crows = db_query_rows(ctx, db,
        "SELECT c.relname AS tbl, a.attname AS col, pg_catalog.format_type(a.atttypid, a.atttypmod) AS ty, "
        "NOT a.attnotnull AS nullable, a.attidentity::text AS ident, pg_catalog.pg_get_expr(d.adbin, d.adrelid) AS dflt "
        "FROM pg_catalog.pg_attribute a "
        "JOIN pg_catalog.pg_class c ON c.oid = a.attrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
        "LEFT JOIN pg_catalog.pg_attrdef d ON d.adrelid = a.attrelid AND d.adnum = a.attnum "
        "WHERE n.nspname = $1 AND c.relkind IN ('r', 'p') AND a.attnum > 0 AND NOT a.attisdropped ORDER BY c.relname, a.attnum",
        p1);
    if (JS_IsException(crows)) goto fail;
    n = arr_len(ctx, crows);
    for (i = 0; i < n; i++) {
        JSValue r = JS_GetPropertyUint32(ctx, crows, i), tobj, cols, colobj;
        char *tbl, *col, *ty, *ident, *dflt;
        int64_t nul = 1;
        if (JS_IsException(r)) goto fail;
        tbl = row_str_dup(ctx, r, "tbl");
        col = row_str_dup(ctx, r, "col");
        ty = row_str_dup(ctx, r, "ty");
        ident = row_str_dup(ctx, r, "ident");
        dflt = row_str_dup(ctx, r, "dflt");
        row_int(ctx, r, "nullable", &nul);
        JS_FreeValue(ctx, r);
        if (tbl && col && (!skip_hist || strcmp(tbl, skip_hist) != 0)) {
            tobj = JS_GetPropertyStr(ctx, tables, tbl);
            if (JS_IsException(tobj)) { free(tbl); free(col); free(ty); free(ident); free(dflt); goto fail; }
            cols = JS_IsObject(tobj) ? JS_GetPropertyStr(ctx, tobj, "columns") : JS_UNDEFINED;
            if (JS_IsException(cols)) { JS_FreeValue(ctx, tobj); free(tbl); free(col); free(ty); free(ident); free(dflt); goto fail; }
            if (JS_IsObject(cols)) {
                colobj = JS_NewObject(ctx);
                JS_DefinePropertyValueStr(ctx, colobj, "type", JS_NewString(ctx, ty ? ty : "text"), JS_PROP_C_W_E);
                JS_DefinePropertyValueStr(ctx, colobj, "nullable", JS_NewBool(ctx, nul != 0), JS_PROP_C_W_E);
                if (ident && (ident[0] == 'a' || ident[0] == 'd'))
                    JS_DefinePropertyValueStr(ctx, colobj, "autoincrement", JS_NewBool(ctx, 1), JS_PROP_C_W_E);
                if (dflt) {
                    JSValue raw = sqlo_make_raw(ctx, dflt, strlen(dflt));
                    if (!JS_IsException(raw))
                        JS_DefinePropertyValueStr(ctx, colobj, "default", raw, JS_PROP_C_W_E);
                }
                JS_DefinePropertyValueStr(ctx, cols, col, colobj, JS_PROP_C_W_E);
            }
            JS_FreeValue(ctx, cols);
            JS_FreeValue(ctx, tobj);
        }
        free(tbl); free(col); free(ty); free(ident); free(dflt);
    }
    JS_FreeValue(ctx, crows);
    crows = JS_UNDEFINED;

    krows = db_query_rows(ctx, db,
        "SELECT c.relname AS tbl, con.conname, con.contype::text AS contype, con.confdeltype::text AS deltype, "
        "con.confupdtype::text AS updtype, fc.relname AS ref_tbl, pg_catalog.pg_get_constraintdef(con.oid) AS def "
        "FROM pg_catalog.pg_constraint con "
        "JOIN pg_catalog.pg_class c ON c.oid = con.conrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
        "LEFT JOIN pg_catalog.pg_class fc ON fc.oid = con.confrelid "
        "WHERE n.nspname = $1 AND con.contype IN ('p', 'u', 'f', 'c') ORDER BY c.relname, con.conname",
        p1);
    if (JS_IsException(krows)) goto fail;
    n = arr_len(ctx, krows);
    for (i = 0; i < n; i++) {
        JSValue r = JS_GetPropertyUint32(ctx, krows, i), tobj;
        char *tbl, *cn, *ct, *dt, *ut, *reft, *def;
        if (JS_IsException(r)) goto fail;
        tbl = row_str_dup(ctx, r, "tbl");
        cn = row_str_dup(ctx, r, "conname");
        ct = row_str_dup(ctx, r, "contype");
        dt = row_str_dup(ctx, r, "deltype");
        ut = row_str_dup(ctx, r, "updtype");
        reft = row_str_dup(ctx, r, "ref_tbl");
        def = row_str_dup(ctx, r, "def");
        JS_FreeValue(ctx, r);
        if (tbl && ct && def && (!skip_hist || strcmp(tbl, skip_hist) != 0)) {
            tobj = JS_GetPropertyStr(ctx, tables, tbl);
            if (JS_IsException(tobj)) {
                free(tbl); free(cn); free(ct); free(dt); free(ut); free(reft); free(def);
                goto fail;
            }
            if (JS_IsObject(tobj)) {
                if (ct[0] == 'p') {
                    char** lcols = NULL;
                    uint32_t nl = 0, k;
                    if (parse_paren_list(def, &lcols, &nl, NULL) == 0) {
                        if (nl == 1) {
                            pg_set_col_bool(ctx, tobj, lcols[0], "primaryKey");
                        } else if (nl > 1) {
                            JSValue pka = JS_NewArray(ctx);
                            for (k = 0; k < nl; k++) push_str_elem(ctx, pka, lcols[k]);
                            JS_DefinePropertyValueStr(ctx, tobj, "primaryKey", pka, JS_PROP_C_W_E);
                        }
                        free_sql_list(lcols, nl);
                    }
                } else if (ct[0] == 'u') {
                    char** lcols = NULL;
                    uint32_t nl = 0;
                    if (parse_paren_list(def, &lcols, &nl, NULL) == 0 && nl == 1)
                        pg_set_col_bool(ctx, tobj, lcols[0], "unique");
                    free_sql_list(lcols, nl);
                } else if (ct[0] == 'f' && reft) {
                    char **lcols = NULL, **rcols = NULL;
                    uint32_t nl = 0, nr = 0, k;
                    size_t endp = 0;
                    if (parse_paren_list(def, &lcols, &nl, &endp) == 0 && parse_paren_list(def + endp, &rcols, &nr, NULL) == 0) {
                        JSValue fko = JS_NewObject(ctx), ca = JS_NewArray(ctx), ra2 = JS_NewArray(ctx);
                        const char *od = fk_action_code(dt), *ou = fk_action_code(ut);
                        for (k = 0; k < nl; k++) push_str_elem(ctx, ca, lcols[k]);
                        for (k = 0; k < nr; k++) push_str_elem(ctx, ra2, rcols[k]);
                        if (cn) JS_DefinePropertyValueStr(ctx, fko, "name", JS_NewString(ctx, cn), JS_PROP_C_W_E);
                        JS_DefinePropertyValueStr(ctx, fko, "columns", ca, JS_PROP_C_W_E);
                        JS_DefinePropertyValueStr(ctx, fko, "refTable", JS_NewString(ctx, reft), JS_PROP_C_W_E);
                        JS_DefinePropertyValueStr(ctx, fko, "refColumns", ra2, JS_PROP_C_W_E);
                        if (od) JS_DefinePropertyValueStr(ctx, fko, "onDelete", JS_NewString(ctx, od), JS_PROP_C_W_E);
                        if (ou) JS_DefinePropertyValueStr(ctx, fko, "onUpdate", JS_NewString(ctx, ou), JS_PROP_C_W_E);
                        pg_add_arr_item(ctx, tobj, "foreignKeys", fko);
                    }
                    free_sql_list(lcols, nl);
                    free_sql_list(rcols, nr);
                } else if (ct[0] == 'c') {
                    const char* p = strchr(def, '(');
                    size_t dn = p ? strlen(p + 1) : 0;
                    if (p && dn > 1 && p[dn] == ')') {
                        JSValue cko = JS_NewObject(ctx);
                        if (cn) JS_DefinePropertyValueStr(ctx, cko, "name", JS_NewString(ctx, cn), JS_PROP_C_W_E);
                        JS_DefinePropertyValueStr(ctx, cko, "expr", JS_NewStringLen(ctx, p + 1, dn - 1), JS_PROP_C_W_E);
                        pg_add_arr_item(ctx, tobj, "checks", cko);
                    }
                }
                JS_FreeValue(ctx, tobj);
            }
        }
        free(tbl); free(cn); free(ct); free(dt); free(ut); free(reft); free(def);
    }
    JS_FreeValue(ctx, krows);
    krows = JS_UNDEFINED;

    irows = db_query_rows(ctx, db,
        "SELECT t.relname AS tbl, i.relname AS idx, ix.indisunique AS uniq, pg_catalog.pg_get_indexdef(i.oid) AS def "
        "FROM pg_catalog.pg_index ix JOIN pg_catalog.pg_class t ON t.oid = ix.indrelid "
        "JOIN pg_catalog.pg_class i ON i.oid = ix.indexrelid JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace "
        "LEFT JOIN pg_catalog.pg_constraint con ON con.conindid = i.oid "
        "WHERE n.nspname = $1 AND NOT ix.indisprimary AND con.oid IS NULL ORDER BY t.relname, i.relname",
        p1);
    if (JS_IsException(irows)) goto fail;
    n = arr_len(ctx, irows);
    for (i = 0; i < n; i++) {
        JSValue r = JS_GetPropertyUint32(ctx, irows, i), tobj;
        char *tbl, *idx, *def;
        int64_t uniq = 0;
        if (JS_IsException(r)) goto fail;
        tbl = row_str_dup(ctx, r, "tbl");
        idx = row_str_dup(ctx, r, "idx");
        def = row_str_dup(ctx, r, "def");
        row_int(ctx, r, "uniq", &uniq);
        JS_FreeValue(ctx, r);
        if (tbl && idx && def && (!skip_hist || strcmp(tbl, skip_hist) != 0)) {
            tobj = JS_GetPropertyStr(ctx, tables, tbl);
            if (JS_IsException(tobj)) { free(tbl); free(idx); free(def); goto fail; }
            if (JS_IsObject(tobj)) {
                char** lcols = NULL;
                uint32_t nl = 0, k;
                const char* using_p = strstr(def, " USING ");
                const char* base_p = using_p ? using_p : def;
                size_t endp = 0;
                if (parse_paren_list(base_p, &lcols, &nl, &endp) == 0 && nl > 0) {
                    JSValue ixo = JS_NewObject(ctx), ca = JS_NewArray(ctx);
                    for (k = 0; k < nl; k++) push_str_elem(ctx, ca, lcols[k]);
                    JS_DefinePropertyValueStr(ctx, ixo, "name", JS_NewString(ctx, idx), JS_PROP_C_W_E);
                    JS_DefinePropertyValueStr(ctx, ixo, "columns", ca, JS_PROP_C_W_E);
                    JS_DefinePropertyValueStr(ctx, ixo, "unique", JS_NewBool(ctx, uniq != 0), JS_PROP_C_W_E);
                    attach_where_if_present(ctx, ixo, base_p + endp);
                    pg_add_arr_item(ctx, tobj, "indexes", ixo);
                }
                free_sql_list(lcols, nl);
                JS_FreeValue(ctx, tobj);
            }
        }
        free(tbl); free(idx); free(def);
    }
    JS_FreeValue(ctx, irows);
    JS_FreeValue(ctx, p1);
    JS_DefinePropertyValueStr(ctx, schema, "tables", tables, JS_PROP_C_W_E);
    return schema;
fail:
    JS_FreeValue(ctx, trows); JS_FreeValue(ctx, crows); JS_FreeValue(ctx, krows); JS_FreeValue(ctx, irows);
    JS_FreeValue(ctx, p1); JS_FreeValue(ctx, tables); JS_FreeValue(ctx, schema);
    return JS_EXCEPTION;
}

typedef struct {
    int kind;
    sqlk_dialect_t dialect;
    JSValue db;
    JSValue migs;
    JSValue target;
    char* pg_schema;
    char* hist;
    int allow_destructive;
    int dry_run;
    int64_t lock_id;
    uint32_t steps;
} sql_job_t;

enum { SJ_INTROSPECT, SJ_MIGRATE, SJ_ROLLBACK, SJ_SYNC };

static void sql_job_free(JSContext* ctx, sql_job_t* j)
{
    JS_FreeValue(ctx, j->db);
    JS_FreeValue(ctx, j->migs);
    JS_FreeValue(ctx, j->target);
    free(j->pg_schema);
    free(j->hist);
    free(j);
}

typedef struct {
    char* id;
    char* name;
    char** up;
    uint32_t nup;
    char** down;
    uint32_t ndown;
    int fk_off;
    char checksum[65];
} mig_item_t;

static void mig_items_free(mig_item_t* ms, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        free(ms[i].id);
        free(ms[i].name);
        free_sql_list(ms[i].up, ms[i].nup);
        free_sql_list(ms[i].down, ms[i].ndown);
    }
    free(ms);
}

static int parse_migrations(JSContext* ctx, JSValueConst arr, mig_item_t** out, uint32_t* nout)
{
    static const char* const m_keys[] = { "id", "name", "up", "down", "requiresForeignKeysOff" };
    uint32_t n, i;
    mig_item_t* ms = NULL;
    if (!JS_IsArray(ctx, arr)) {
        JS_ThrowTypeError(ctx, "sql: migrations must be an array");
        return -1;
    }
    n = arr_len(ctx, arr);
    if (n > SQLK_MAX_KIDS) {
        JS_ThrowRangeError(ctx, "sql: too many migrations");
        return -1;
    }
    if (!n) {
        *out = NULL;
        *nout = 0;
        return 0;
    }
    ms = (mig_item_t*)calloc(n, sizeof *ms);
    if (!ms) { JS_ThrowOutOfMemory(ctx); return -1; }
    for (i = 0; i < n; i++) {
        JSValue x = JS_GetPropertyUint32(ctx, arr, i), iv, nv, uv, dv;
        if (JS_IsException(x) || !JS_IsObject(x) || dyn_opts_strict(ctx, x, m_keys, countof(m_keys))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "sql: migration must be { id, name, up, down?, requiresForeignKeysOff? }");
            JS_FreeValue(ctx, x);
            mig_items_free(ms, n);
            return -1;
        }
        iv = JS_GetPropertyStr(ctx, x, "id");
        nv = JS_GetPropertyStr(ctx, x, "name");
        uv = JS_GetPropertyStr(ctx, x, "up");
        dv = JS_GetPropertyStr(ctx, x, "down");
        ms[i].id = JS_IsException(iv) ? NULL : js_dup_nonul(ctx, iv, "migration.id", 1);
        ms[i].name = JS_IsException(nv) ? NULL : js_dup_nonul(ctx, nv, "migration.name", 1);
        JS_FreeValue(ctx, iv); JS_FreeValue(ctx, nv);
        if (!ms[i].id || !ms[i].name || JS_IsException(uv) || JS_IsException(dv)
            || parse_sql_list(ctx, uv, "migration.up", &ms[i].up, &ms[i].nup, 0)
            || parse_sql_list(ctx, dv, "migration.down", &ms[i].down, &ms[i].ndown, 1)
            || prop_bool_def(ctx, x, "requiresForeignKeysOff", "migration", 0, &ms[i].fk_off)) {
            JS_FreeValue(ctx, uv); JS_FreeValue(ctx, dv); JS_FreeValue(ctx, x);
            mig_items_free(ms, n);
            return -1;
        }
        JS_FreeValue(ctx, uv); JS_FreeValue(ctx, dv); JS_FreeValue(ctx, x);
        sqlk_sha256_hex((const char* const*)ms[i].up, ms[i].nup, (const char* const*)ms[i].down, ms[i].ndown, ms[i].checksum);
    }
    *out = ms;
    *nout = n;
    return 0;
}

static JSValue make_applied_rec(JSContext* ctx, const char* id, const char* name, const char* csum, const char* ts)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    JS_DefinePropertyValueStr(ctx, o, "id", JS_NewString(ctx, id), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "name", JS_NewString(ctx, name), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "checksum", JS_NewString(ctx, csum), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "appliedAt", JS_NewString(ctx, ts), JS_PROP_C_W_E);
    return o;
}

static void iso_now(char out[32])
{
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, 32, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static void build_hist_ddl(sqlk_dialect_t d, const char* schema, const char* hist, char* buf, size_t cap)
{
    char qt[512];
    quote_table_buf(d, schema, hist, qt, sizeof qt);
    snprintf(buf, cap,
        "CREATE TABLE IF NOT EXISTS %s (%s TEXT PRIMARY KEY, %s TEXT NOT NULL, %s TEXT NOT NULL, %s TEXT NOT NULL, %s TEXT NOT NULL, %s TEXT NOT NULL)",
        qt,
        d == SQLK_PG ? "\"id\"" : "`id`",
        d == SQLK_PG ? "\"name\"" : "`name`",
        d == SQLK_PG ? "\"checksum\"" : "`checksum`",
        d == SQLK_PG ? "\"up_sql\"" : "`up_sql`",
        d == SQLK_PG ? "\"down_sql\"" : "`down_sql`",
        d == SQLK_PG ? "\"applied_at\"" : "`applied_at`");
}

static void rollback_quiet(JSContext* ctx, JSValueConst db)
{
    JSValue fn = JS_GetPropertyStr(ctx, db, "exec"), r;
    int has_ex = !JS_IsException(fn) && JS_IsFunction(ctx, fn);
    JS_FreeValue(ctx, fn);
    if (JS_HasUncatchableException(ctx))
        return;
    r = db_call(ctx, db, has_ex ? "exec" : "query", "ROLLBACK", JS_UNDEFINED);
    if (JS_IsException(r))
        (void)unc_clear(ctx);
    else
        JS_FreeValue(ctx, r);
}

static JSValue serialize_sql_arr(JSContext* ctx, char* const* list, uint32_t n)
{
    JSValue a = JS_NewArray(ctx), json;
    uint32_t i;
    for (i = 0; i < n; i++)
        push_str_elem(ctx, a, list[i]);
    json = JS_JSONStringify(ctx, a, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(ctx, a);
    return json;
}

static JSValue run_migrate_core(JSContext* ctx, sql_job_t* j, mig_item_t* ms, uint32_t nm)
{
    const char* hist = j->hist && j->hist[0] ? j->hist : "_dyna_migrations";
    char qt[512], sqlbuf[2048];
    int64_t prev_fk = 0;
    int in_tx = 0, need_fk_off = 0, restored_fk = 1;
    uint32_t i, na = 0;
    JSValue hrows = JS_UNDEFINED, applied_arr = JS_NewArray(ctx), rb_arr = JS_NewArray(ctx), plan_arr = JS_NewArray(ctx);
    JSValue res = JS_NewObject(ctx);
    quote_table_buf(j->dialect, j->pg_schema, hist, qt, sizeof qt);

    if (!j->dry_run) {
        if (j->dialect == SQLK_SQLITE) {
            for (i = 0; i < nm; i++)
                if (ms[i].fk_off) need_fk_off = 1;
            if (need_fk_off) {
                JSValue fkr = db_query_rows(ctx, j->db, "PRAGMA foreign_keys", JS_UNDEFINED);
                if (JS_IsException(fkr)) goto fail;
                if (arr_len(ctx, fkr) > 0) {
                    JSValue r0 = JS_GetPropertyUint32(ctx, fkr, 0);
                    if (JS_IsException(r0)) { JS_FreeValue(ctx, fkr); goto fail; }
                    row_int(ctx, r0, "foreign_keys", &prev_fk);
                    JS_FreeValue(ctx, r0);
                }
                JS_FreeValue(ctx, fkr);
                if (prev_fk == 1 && db_exec(ctx, j->db, "PRAGMA foreign_keys = OFF", JS_UNDEFINED) < 0)
                    goto fail;
                restored_fk = (prev_fk != 1);
            }
            if (db_exec(ctx, j->db, "BEGIN EXCLUSIVE", JS_UNDEFINED) < 0)
                goto fail;
        } else {
            JSValue lk = JS_NewArray(ctx);
            JS_DefinePropertyValueUint32(ctx, lk, 0, JS_NewInt64(ctx, j->lock_id), JS_PROP_C_W_E);
            if (db_exec(ctx, j->db, "BEGIN", JS_UNDEFINED) < 0) { JS_FreeValue(ctx, lk); goto fail; }
            if (db_exec(ctx, j->db, "SELECT pg_advisory_xact_lock($1)", lk) < 0) { JS_FreeValue(ctx, lk); rollback_quiet(ctx, j->db); goto fail; }
            JS_FreeValue(ctx, lk);
        }
        in_tx = 1;
        build_hist_ddl(j->dialect, j->pg_schema, hist, sqlbuf, sizeof sqlbuf);
        if (db_exec(ctx, j->db, sqlbuf, JS_UNDEFINED) < 0) goto fail;
    }

    snprintf(sqlbuf, sizeof sqlbuf,
        j->dialect == SQLK_PG ? "SELECT id, name, checksum, applied_at FROM %s ORDER BY applied_at ASC, id ASC"
                              : "SELECT id, name, checksum, applied_at FROM %s ORDER BY rowid ASC",
        qt);
    hrows = db_query_rows(ctx, j->db, sqlbuf, JS_UNDEFINED);
    if (JS_IsException(hrows)) {
        if (!j->dry_run) goto fail;
        if (unc_clear(ctx) < 0) goto fail;
        hrows = JS_NewArray(ctx);
    }
    na = arr_len(ctx, hrows);

    // Verify already applied checksums.
    for (i = 0; i < nm; i++) {
        uint32_t k;
        int matched = 0;
        for (k = 0; k < na; k++) {
            JSValue hr = JS_GetPropertyUint32(ctx, hrows, k);
            char *hid, *hcs;
            if (JS_IsException(hr)) goto fail;
            hid = row_str_dup(ctx, hr, "id");
            hcs = row_str_dup(ctx, hr, "checksum");
            JS_FreeValue(ctx, hr);
            if (hid && strcmp(hid, ms[i].id) == 0) {
                matched = 1;
                if (!hcs || strcmp(hcs, ms[i].checksum) != 0) {
                    free(hid); free(hcs);
                    JS_ThrowTypeError(ctx, "sql: migration '%s' checksum mismatch (file was edited after apply)", ms[i].id);
                    goto fail;
                }
            }
            free(hid); free(hcs);
        }
        if (matched)
            continue;
        // Pending migration.
        {
            uint32_t si;
            char ts[32];
            iso_now(ts);
            for (si = 0; si < ms[i].nup; si++) {
                if (j->dry_run) {
                    push_str_elem(ctx, plan_arr, ms[i].up[si]);
                } else {
                    if (db_exec(ctx, j->db, ms[i].up[si], JS_UNDEFINED) < 0)
                        goto fail;
                }
            }
            if (!j->dry_run) {
                JSValue up_j = serialize_sql_arr(ctx, ms[i].up, ms[i].nup);
                JSValue dn_j = serialize_sql_arr(ctx, ms[i].down, ms[i].ndown);
                JSValue p = JS_NewArray(ctx);
                if (JS_IsException(up_j) || JS_IsException(dn_j) || JS_IsException(p)) {
                    JS_FreeValue(ctx, up_j); JS_FreeValue(ctx, dn_j); JS_FreeValue(ctx, p);
                    goto fail;
                }
                JS_DefinePropertyValueUint32(ctx, p, 0, JS_NewString(ctx, ms[i].id), JS_PROP_C_W_E);
                JS_DefinePropertyValueUint32(ctx, p, 1, JS_NewString(ctx, ms[i].name), JS_PROP_C_W_E);
                JS_DefinePropertyValueUint32(ctx, p, 2, JS_NewString(ctx, ms[i].checksum), JS_PROP_C_W_E);
                JS_DefinePropertyValueUint32(ctx, p, 3, up_j, JS_PROP_C_W_E);
                JS_DefinePropertyValueUint32(ctx, p, 4, dn_j, JS_PROP_C_W_E);
                JS_DefinePropertyValueUint32(ctx, p, 5, JS_NewString(ctx, ts), JS_PROP_C_W_E);
                snprintf(sqlbuf, sizeof sqlbuf,
                    j->dialect == SQLK_PG
                        ? "INSERT INTO %s (\"id\", \"name\", \"checksum\", \"up_sql\", \"down_sql\", \"applied_at\") VALUES ($1, $2, $3, $4, $5, $6)"
                        : "INSERT INTO %s (`id`, `name`, `checksum`, `up_sql`, `down_sql`, `applied_at`) VALUES (?, ?, ?, ?, ?, ?)",
                    qt);
                if (db_exec(ctx, j->db, sqlbuf, p) < 0) {
                    JS_FreeValue(ctx, p);
                    goto fail;
                }
                JS_FreeValue(ctx, p);
            }
            JS_DefinePropertyValueUint32(ctx, applied_arr, arr_len(ctx, applied_arr),
                make_applied_rec(ctx, ms[i].id, ms[i].name, ms[i].checksum, ts), JS_PROP_C_W_E);
        }
    }
    JS_FreeValue(ctx, hrows);
    hrows = JS_UNDEFINED;

    if (!j->dry_run) {
        if (j->dialect == SQLK_SQLITE && need_fk_off) {
            JSValue fkc = db_query_rows(ctx, j->db, "PRAGMA foreign_key_check", JS_UNDEFINED);
            if (JS_IsException(fkc)) goto fail;
            if (arr_len(ctx, fkc) > 0) {
                JS_FreeValue(ctx, fkc);
                JS_ThrowTypeError(ctx, "sql: PRAGMA foreign_key_check failed after migration");
                goto fail;
            }
            JS_FreeValue(ctx, fkc);
        }
        if (db_exec(ctx, j->db, "COMMIT", JS_UNDEFINED) < 0) goto fail;
        in_tx = 0;
        if (!restored_fk) {
            (void)db_exec(ctx, j->db, "PRAGMA foreign_keys = ON", JS_UNDEFINED);
            restored_fk = 1;
        }
    }

    JS_DefinePropertyValueStr(ctx, res, "applied", applied_arr, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, res, "rolledBack", rb_arr, JS_PROP_C_W_E);
    if (j->dry_run)
        JS_DefinePropertyValueStr(ctx, res, "plan", plan_arr, JS_PROP_C_W_E);
    else
        JS_FreeValue(ctx, plan_arr);
    return res;

fail:
    if (in_tx)
        rollback_quiet(ctx, j->db);
    if (!restored_fk && !JS_HasUncatchableException(ctx))
        (void)db_exec(ctx, j->db, "PRAGMA foreign_keys = ON", JS_UNDEFINED);
    JS_FreeValue(ctx, hrows);
    JS_FreeValue(ctx, applied_arr);
    JS_FreeValue(ctx, rb_arr);
    JS_FreeValue(ctx, plan_arr);
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static void free_unborrowed_down(char** dn, uint32_t ndn, const mig_item_t* ms, uint32_t nm)
{
    uint32_t k;
    if (!dn)
        return;
    for (k = 0; k < nm; k++)
        if (ms[k].down == dn)
            return;
    free_sql_list(dn, ndn);
}

static JSValue run_rollback_core(JSContext* ctx, sql_job_t* j, mig_item_t* ms, uint32_t nm)
{
    const char* hist = j->hist && j->hist[0] ? j->hist : "_dyna_migrations";
    char qt[512], sqlbuf[2048];
    int64_t prev_fk = 0;
    int in_tx = 0, need_fk_off = 0, restored_fk = 1;
    uint32_t i, na, todo;
    JSValue hrows = JS_UNDEFINED, applied_arr = JS_NewArray(ctx), rb_arr = JS_NewArray(ctx), plan_arr = JS_NewArray(ctx);
    JSValue res = JS_NewObject(ctx);
    quote_table_buf(j->dialect, j->pg_schema, hist, qt, sizeof qt);

    if (!j->dry_run) {
        if (j->dialect == SQLK_SQLITE) {
            JSValue fkr = db_query_rows(ctx, j->db, "PRAGMA foreign_keys", JS_UNDEFINED);
            if (JS_IsException(fkr)) goto fail;
            if (arr_len(ctx, fkr) > 0) {
                JSValue r0 = JS_GetPropertyUint32(ctx, fkr, 0);
                if (JS_IsException(r0)) { JS_FreeValue(ctx, fkr); goto fail; }
                row_int(ctx, r0, "foreign_keys", &prev_fk);
                JS_FreeValue(ctx, r0);
            }
            JS_FreeValue(ctx, fkr);
            for (i = 0; i < nm; i++)
                if (ms[i].fk_off) need_fk_off = 1;
            if (need_fk_off) {
                if (prev_fk == 1 && db_exec(ctx, j->db, "PRAGMA foreign_keys = OFF", JS_UNDEFINED) < 0)
                    goto fail;
                restored_fk = (prev_fk != 1);
            }
            if (db_exec(ctx, j->db, "BEGIN EXCLUSIVE", JS_UNDEFINED) < 0)
                goto fail;
        } else {
            JSValue lk = JS_NewArray(ctx);
            JS_DefinePropertyValueUint32(ctx, lk, 0, JS_NewInt64(ctx, j->lock_id), JS_PROP_C_W_E);
            if (db_exec(ctx, j->db, "BEGIN", JS_UNDEFINED) < 0) { JS_FreeValue(ctx, lk); goto fail; }
            if (db_exec(ctx, j->db, "SELECT pg_advisory_xact_lock($1)", lk) < 0) { JS_FreeValue(ctx, lk); rollback_quiet(ctx, j->db); goto fail; }
            JS_FreeValue(ctx, lk);
        }
        in_tx = 1;
        build_hist_ddl(j->dialect, j->pg_schema, hist, sqlbuf, sizeof sqlbuf);
        if (db_exec(ctx, j->db, sqlbuf, JS_UNDEFINED) < 0) goto fail;
    }

    snprintf(sqlbuf, sizeof sqlbuf,
        j->dialect == SQLK_PG ? "SELECT id, name, checksum, down_sql, applied_at FROM %s ORDER BY applied_at DESC, id DESC"
                              : "SELECT id, name, checksum, down_sql, applied_at FROM %s ORDER BY rowid DESC",
        qt);
    hrows = db_query_rows(ctx, j->db, sqlbuf, JS_UNDEFINED);
    if (JS_IsException(hrows)) {
        if (!j->dry_run) goto fail;
        if (unc_clear(ctx) < 0) goto fail;
        hrows = JS_NewArray(ctx);
    }
    na = arr_len(ctx, hrows);
    todo = j->steps < na ? j->steps : na;

    for (i = 0; i < todo; i++) {
        JSValue hr = JS_GetPropertyUint32(ctx, hrows, i), parsed_dn = JS_UNDEFINED;
        char *hid, *hname, *hcs, *hdn, *hats;
        char** dn = NULL;
        uint32_t ndn = 0, k;
        if (JS_IsException(hr)) goto fail;
        hid = row_str_dup(ctx, hr, "id");
        hname = row_str_dup(ctx, hr, "name");
        hcs = row_str_dup(ctx, hr, "checksum");
        hdn = row_str_dup(ctx, hr, "down_sql");
        hats = row_str_dup(ctx, hr, "applied_at");
        JS_FreeValue(ctx, hr);
        if (!hid || !hname || !hcs) {
            free(hid); free(hname); free(hcs); free(hdn); free(hats);
            JS_ThrowTypeError(ctx, "sql: malformed migration history row");
            goto fail;
        }
        for (k = 0; k < nm; k++) {
            if (strcmp(ms[k].id, hid) == 0 && ms[k].ndown) {
                dn = ms[k].down;
                ndn = ms[k].ndown;
                break;
            }
        }
        if (!dn && hdn && hdn[0]) {
            parsed_dn = JS_ParseJSON(ctx, hdn, strlen(hdn), "<sql:down>");
            if (JS_IsException(parsed_dn) || parse_sql_list(ctx, parsed_dn, "down_sql", &dn, &ndn, 1) < 0) {
                JS_FreeValue(ctx, parsed_dn);
                free(hid); free(hname); free(hcs); free(hdn); free(hats);
                goto fail;
            }
            JS_FreeValue(ctx, parsed_dn);
        }
        for (k = 0; k < ndn; k++) {
            if (j->dry_run) {
                push_str_elem(ctx, plan_arr, dn[k]);
            } else if (db_exec(ctx, j->db, dn[k], JS_UNDEFINED) < 0) {
                free_unborrowed_down(dn, ndn, ms, nm);
                free(hid); free(hname); free(hcs); free(hdn); free(hats);
                goto fail;
            }
        }
        free_unborrowed_down(dn, ndn, ms, nm);
        if (!j->dry_run) {
            JSValue p = pg_params1(ctx, hid);
            snprintf(sqlbuf, sizeof sqlbuf,
                j->dialect == SQLK_PG ? "DELETE FROM %s WHERE \"id\" = $1" : "DELETE FROM %s WHERE `id` = ?", qt);
            if (JS_IsException(p) || db_exec(ctx, j->db, sqlbuf, p) < 0) {
                JS_FreeValue(ctx, p);
                free(hid); free(hname); free(hcs); free(hdn); free(hats);
                goto fail;
            }
            JS_FreeValue(ctx, p);
        }
        JS_DefinePropertyValueUint32(ctx, rb_arr, arr_len(ctx, rb_arr),
            make_applied_rec(ctx, hid, hname, hcs, hats ? hats : ""), JS_PROP_C_W_E);
        free(hid); free(hname); free(hcs); free(hdn); free(hats);
    }
    JS_FreeValue(ctx, hrows);
    hrows = JS_UNDEFINED;

    if (!j->dry_run) {
        if (j->dialect == SQLK_SQLITE && need_fk_off) {
            JSValue fkc = db_query_rows(ctx, j->db, "PRAGMA foreign_key_check", JS_UNDEFINED);
            if (JS_IsException(fkc)) goto fail;
            if (arr_len(ctx, fkc) > 0) {
                JS_FreeValue(ctx, fkc);
                JS_ThrowTypeError(ctx, "sql: PRAGMA foreign_key_check failed after rollback");
                goto fail;
            }
            JS_FreeValue(ctx, fkc);
        }
        if (db_exec(ctx, j->db, "COMMIT", JS_UNDEFINED) < 0) goto fail;
        in_tx = 0;
        if (!restored_fk) {
            (void)db_exec(ctx, j->db, "PRAGMA foreign_keys = ON", JS_UNDEFINED);
            restored_fk = 1;
        }
    }

    JS_DefinePropertyValueStr(ctx, res, "applied", applied_arr, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, res, "rolledBack", rb_arr, JS_PROP_C_W_E);
    if (j->dry_run)
        JS_DefinePropertyValueStr(ctx, res, "plan", plan_arr, JS_PROP_C_W_E);
    else
        JS_FreeValue(ctx, plan_arr);
    return res;

fail:
    if (in_tx)
        rollback_quiet(ctx, j->db);
    if (!restored_fk && !JS_HasUncatchableException(ctx))
        (void)db_exec(ctx, j->db, "PRAGMA foreign_keys = ON", JS_UNDEFINED);
    JS_FreeValue(ctx, hrows);
    JS_FreeValue(ctx, applied_arr);
    JS_FreeValue(ctx, rb_arr);
    JS_FreeValue(ctx, plan_arr);
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue sql_job_entry(JSContext* ctx, void* arg)
{
    sql_job_t* j = (sql_job_t*)arg;
    JSValue ret = JS_EXCEPTION;
    const char* hist = j->hist && j->hist[0] ? j->hist : "_dyna_migrations";
    if (j->kind == SJ_INTROSPECT) {
        ret = j->dialect == SQLK_PG ? introspect_pg_run(ctx, j->db, j->pg_schema, NULL) : introspect_sqlite_run(ctx, j->db, NULL);
    } else if (j->kind == SJ_MIGRATE) {
        mig_item_t* ms = NULL;
        uint32_t nm = 0;
        if (parse_migrations(ctx, j->migs, &ms, &nm) == 0) {
            ret = run_migrate_core(ctx, j, ms, nm);
            mig_items_free(ms, nm);
        }
    } else if (j->kind == SJ_ROLLBACK) {
        mig_item_t* ms = NULL;
        uint32_t nm = 0;
        if (JS_IsUndefined(j->migs) || parse_migrations(ctx, j->migs, &ms, &nm) == 0) {
            ret = run_rollback_core(ctx, j, ms, nm);
            mig_items_free(ms, nm);
        }
    } else if (j->kind == SJ_SYNC) {
        JSValue live_js = j->dialect == SQLK_PG ? introspect_pg_run(ctx, j->db, j->pg_schema, hist) : introspect_sqlite_run(ctx, j->db, hist);
        if (!JS_IsException(live_js)) {
            js_schema_hold_t fh = { 0 }, th = { 0 };
            if (parse_schema_obj(ctx, live_js, j->dialect, &fh) == 0 && parse_schema_obj(ctx, j->target, j->dialect, &th) == 0) {
                sqlk_diff_opts_t dopts = { j->dialect, j->allow_destructive };
                sqlk_diff_t diff;
                JSRuntime* rt = JS_GetRuntime(ctx);
                if (sqlk_schema_diff(&fh.view, &th.view, &dopts, sqlo_realloc, rt, &diff)) {
                    if (diff.oom) JS_ThrowOutOfMemory(ctx);
                    else if (diff.limit) JS_ThrowRangeError(ctx, "sql: %s", diff.err);
                    else JS_ThrowTypeError(ctx, "sql: %s", diff.err);
                } else {
                    JSValue diff_js = diff_to_js(ctx, &diff, j->dialect);
                    if (!JS_IsException(diff_js)) {
                        if (diff.nup == 0) {
                            ret = JS_NewObject(ctx);
                            if (!JS_IsException(ret)) {
                                JS_DefinePropertyValueStr(ctx, ret, "applied", JS_NewArray(ctx), JS_PROP_C_W_E);
                                JS_DefinePropertyValueStr(ctx, ret, "rolledBack", JS_NewArray(ctx), JS_PROP_C_W_E);
                                if (j->dry_run)
                                    JS_DefinePropertyValueStr(ctx, ret, "plan", JS_NewArray(ctx), JS_PROP_C_W_E);
                                JS_DefinePropertyValueStr(ctx, ret, "diff", diff_js, JS_PROP_C_W_E);
                            } else {
                                JS_FreeValue(ctx, diff_js);
                            }
                        } else {
                            mig_item_t* m = (mig_item_t*)calloc(1, sizeof *m);
                            uint32_t k;
                            int oom = !m;
                            if (!oom && diff.nup > 0) {
                                m->up = (char**)calloc(diff.nup, sizeof(char*));
                                if (!m->up) oom = 1;
                            }
                            if (!oom && diff.ndown > 0) {
                                m->down = (char**)calloc(diff.ndown, sizeof(char*));
                                if (!m->down) oom = 1;
                            }
                            if (!oom) {
                                static uint64_t sync_seq = 0;
                                char ts[32], idbuf[80];
                                iso_now(ts);
                                m->fk_off = diff.requires_fk_off;
                                m->nup = diff.nup;
                                m->ndown = diff.ndown;
                                for (k = 0; k < m->nup && !oom; k++) {
                                    m->up[k] = strdup(diff.up[k]);
                                    if (!m->up[k]) oom = 1;
                                }
                                for (k = 0; k < m->ndown && !oom; k++) {
                                    m->down[k] = strdup(diff.down[k]);
                                    if (!m->down[k]) oom = 1;
                                }
                                if (!oom) {
                                    sqlk_sha256_hex((const char* const*)m->up, m->nup, (const char* const*)m->down, m->ndown, m->checksum);
                                    snprintf(idbuf, sizeof idbuf, "sync-%s-%llu-%.8s", ts, (unsigned long long)(++sync_seq), m->checksum);
                                    m->id = strdup(idbuf);
                                    m->name = strdup("syncSchema");
                                    if (!m->id || !m->name) oom = 1;
                                }
                            }
                            if (oom) {
                                mig_items_free(m, 1);
                                JS_FreeValue(ctx, diff_js);
                                JS_ThrowOutOfMemory(ctx);
                            } else {
                                ret = run_migrate_core(ctx, j, m, 1);
                                mig_items_free(m, 1);
                                if (!JS_IsException(ret))
                                    JS_DefinePropertyValueStr(ctx, ret, "diff", diff_js, JS_PROP_C_W_E);
                                else
                                    JS_FreeValue(ctx, diff_js);
                            }
                        }
                    }
                }
                sqlk_diff_free(&diff, sqlo_realloc, rt);
            }
            hold_free(&fh);
            hold_free(&th);
            JS_FreeValue(ctx, live_js);
        }
    }
    sql_job_free(ctx, j);
    return ret;
}

static sql_job_t* parse_job_opts(JSContext* ctx, int kind, JSValueConst db, JSValueConst migs_or_target, JSValueConst opts, const char* fn)
{
    static const char* const intro_keys[] = { "dialect", "schema" };
    static const char* const mig_keys[] = { "dialect", "schema", "historyTable", "allowDestructive", "lockId", "dryRun", "steps" };
    JSValue dv = JS_UNDEFINED, hv = JS_UNDEFINED, sv = JS_UNDEFINED, lv = JS_UNDEFINED, stv = JS_UNDEFINED;
    sql_job_t* j;
    const char* const* allowed = kind == SJ_INTROSPECT ? intro_keys : mig_keys;
    int nallowed = kind == SJ_INTROSPECT ? (int)countof(intro_keys) : (int)countof(mig_keys);
    if (!JS_IsObject(db) || !JS_IsObject(opts) || dyn_opts_strict(ctx, opts, allowed, nallowed)) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "sql: %s requires a database client and options object", fn);
        return NULL;
    }
    j = (sql_job_t*)calloc(1, sizeof *j);
    if (!j) { JS_ThrowOutOfMemory(ctx); return NULL; }
    j->kind = kind;
    j->db = JS_DupValue(ctx, db);
    j->migs = kind == SJ_MIGRATE || kind == SJ_ROLLBACK ? JS_DupValue(ctx, migs_or_target) : JS_UNDEFINED;
    j->target = kind == SJ_SYNC ? JS_DupValue(ctx, migs_or_target) : JS_UNDEFINED;
    j->steps = 1;

    dv = JS_GetPropertyStr(ctx, opts, "dialect");
    {
        int d_i = JS_IsException(dv) ? -1 : parse_mig_dialect(ctx, dv, "dialect must be \"sqlite\" or \"postgres\"");
        JS_FreeValue(ctx, dv);
        if (d_i < 0) goto fail;
        j->dialect = (sqlk_dialect_t)d_i;
    }
    sv = JS_GetPropertyStr(ctx, opts, "schema");
    if (JS_IsException(sv)) goto fail;
    if (!JS_IsUndefined(sv)) {
        j->pg_schema = js_dup_nonul(ctx, sv, "options.schema", 1);
        JS_FreeValue(ctx, sv);
        if (!j->pg_schema) goto fail;
    }
    if (kind != SJ_INTROSPECT) {
        hv = JS_GetPropertyStr(ctx, opts, "historyTable");
        if (JS_IsException(hv)) goto fail;
        if (!JS_IsUndefined(hv)) {
            j->hist = js_dup_nonul(ctx, hv, "options.historyTable", 1);
            JS_FreeValue(ctx, hv);
            if (!j->hist) goto fail;
        }
        if (prop_bool_def(ctx, opts, "allowDestructive", "options", 0, &j->allow_destructive)
            || prop_bool_def(ctx, opts, "dryRun", "options", 0, &j->dry_run))
            goto fail;
        lv = JS_GetPropertyStr(ctx, opts, "lockId");
        if (JS_IsException(lv)) goto fail;
        if (!JS_IsUndefined(lv)) {
            if (!JS_IsNumber(lv) || JS_ToInt64(ctx, &j->lock_id, lv) < 0) {
                JS_FreeValue(ctx, lv);
                JS_ThrowTypeError(ctx, "sql: options.lockId must be an integer");
                goto fail;
            }
            JS_FreeValue(ctx, lv);
        } else {
            const char* hn = j->hist ? j->hist : "_dyna_migrations";
            uint32_t h = 2166136261u;
            size_t i;
            for (i = 0; hn[i]; i++) { h ^= (uint8_t)hn[i]; h *= 16777619u; }
            j->lock_id = (int64_t)(int32_t)(h ? h : 1u);
        }
        stv = JS_GetPropertyStr(ctx, opts, "steps");
        if (JS_IsException(stv)) goto fail;
        if (!JS_IsUndefined(stv)) {
            uint32_t st = 0;
            if (!JS_IsNumber(stv) || JS_ToUint32(ctx, &st, stv) < 0 || st == 0) {
                JS_FreeValue(ctx, stv);
                JS_ThrowRangeError(ctx, "sql: options.steps must be a positive integer");
                goto fail;
            }
            j->steps = st;
            JS_FreeValue(ctx, stv);
        }
    }
    return j;
fail:
    sql_job_free(ctx, j);
    return NULL;
}

static JSValue start_job(JSContext* ctx, sql_job_t* j)
{
    JSValue p;
    if (!j)
        return JS_EXCEPTION;
    p = dyn_fiber_start(ctx, sql_job_entry, j);
    if (JS_IsException(p))
        sql_job_free(ctx, j);
    return p;
}

JSValue sql_introspect_schema(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return start_job(ctx, parse_job_opts(ctx, SJ_INTROSPECT, argc > 0 ? argv[0] : JS_UNDEFINED, JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED, "introspectSchema"));
}

JSValue sql_migrate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return start_job(ctx, parse_job_opts(ctx, SJ_MIGRATE, argc > 0 ? argv[0] : JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED, argc > 2 ? argv[2] : JS_UNDEFINED, "migrate"));
}

JSValue sql_rollback(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc == 2 && !JS_IsArray(ctx, argv[1]) && JS_IsObject(argv[1]))
        return start_job(ctx, parse_job_opts(ctx, SJ_ROLLBACK, argv[0], JS_UNDEFINED, argv[1], "rollback"));
    return start_job(ctx, parse_job_opts(ctx, SJ_ROLLBACK, argc > 0 ? argv[0] : JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED, argc > 2 ? argv[2] : JS_UNDEFINED, "rollback"));
}

JSValue sql_sync_schema(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return start_job(ctx, parse_job_opts(ctx, SJ_SYNC, argc > 0 ? argv[0] : JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED, argc > 2 ? argv[2] : JS_UNDEFINED, "syncSchema"));
}

#endif
