#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "dd-agg.h"

enum { X_LIT = 1,
    X_FIELD,
    X_VAR,
    X_OBJ,
    X_ARR,
    X_OP,
    X_MAP,
    X_FILTER,
    X_SWITCH };

enum {
    O_ADD = 1,
    O_SUB,
    O_MUL,
    O_DIV,
    O_MOD,
    O_ABS,
    O_CEIL,
    O_FLOOR,
    O_ROUND,
    O_SQRT,
    O_POW,
    O_EQ,
    O_NE,
    O_GT,
    O_GTE,
    O_LT,
    O_LTE,
    O_CMP,
    O_AND,
    O_OR,
    O_NOT,
    O_COND,
    O_IFNULL,
    O_CONCAT,
    O_TOLOWER,
    O_TOUPPER,
    O_SUBSTR,
    O_STRLEN,
    O_SPLIT,
    O_TRIM,
    O_SIZE,
    O_ELEMAT,
    O_FIRST,
    O_LAST,
    O_IN,
    O_CONCATARR,
    O_SLICE,
    O_ISARRAY,
    O_TYPE,
    O_TOSTRING,
    O_TOINT,
    O_TOLONG,
    O_TODOUBLE,
    O_TOBOOL,
    O_YEAR,
    O_MONTH,
    O_DAY,
    O_HOUR,
    O_MINUTE,
    O_SECOND,
    O_MILLI,
    O_DOW,
    O_DOY,
    O_LITERAL,
    O_SUMA,
    O_AVGA,
    O_MINA,
    O_MAXA,
    O_TOARRAYOBJ,
    O_MERGEOBJ,
    O_LN,
    O_LOG10,
    O_LOG,
    O_EXP,
    O_TRUNC,
    O_BITAND,
    O_BITOR,
    O_BITXOR,
    O_BITNOT,
    O_REVARR,
    O_INDEXOFARR,
    O_RANGE,
    O_ALLELEMTRUE,
    O_ANYELEMTRUE,
    O_SETUNION,
    O_SETINTER,
    O_SETDIFF,
    O_SETEQUALS,
    O_SETISSUBSET,
    O_LTRIM,
    O_RTRIM,
    O_STRCASECMP,
    O_REPLACEONE,
    O_REPLACEALL,
    O_ARRAYTOOBJ,
    O_REGEXMATCH,
    O_REGEXFIND,
    O_REGEXFINDALL,
};

static const struct {
    const char* name;
    int op;
    int min, max;
} OPS[] = {
    { "$add", O_ADD, 0, 64 },
    { "$subtract", O_SUB, 2, 2 },
    { "$multiply", O_MUL, 0, 64 },
    { "$divide", O_DIV, 2, 2 },
    { "$mod", O_MOD, 2, 2 },
    { "$abs", O_ABS, 1, 1 },
    { "$ceil", O_CEIL, 1, 1 },
    { "$floor", O_FLOOR, 1, 1 },
    { "$round", O_ROUND, 1, 2 },
    { "$sqrt", O_SQRT, 1, 1 },
    { "$pow", O_POW, 2, 2 },
    { "$eq", O_EQ, 2, 2 },
    { "$ne", O_NE, 2, 2 },
    { "$gt", O_GT, 2, 2 },
    { "$gte", O_GTE, 2, 2 },
    { "$lt", O_LT, 2, 2 },
    { "$lte", O_LTE, 2, 2 },
    { "$cmp", O_CMP, 2, 2 },
    { "$and", O_AND, 0, 64 },
    { "$or", O_OR, 0, 64 },
    { "$not", O_NOT, 1, 1 },
    { "$cond", O_COND, 3, 3 },
    { "$ifNull", O_IFNULL, 2, 64 },
    { "$concat", O_CONCAT, 0, 64 },
    { "$toLower", O_TOLOWER, 1, 1 },
    { "$toUpper", O_TOUPPER, 1, 1 },
    { "$substrCP", O_SUBSTR, 3, 3 },
    { "$substr", O_SUBSTR, 3, 3 },
    { "$strLenCP", O_STRLEN, 1, 1 },
    { "$split", O_SPLIT, 2, 2 },
    { "$trim", O_TRIM, 1, 1 },
    { "$size", O_SIZE, 1, 1 },
    { "$arrayElemAt", O_ELEMAT, 2, 2 },
    { "$first", O_FIRST, 1, 1 },
    { "$last", O_LAST, 1, 1 },
    { "$in", O_IN, 2, 2 },
    { "$concatArrays", O_CONCATARR, 0, 64 },
    { "$slice", O_SLICE, 2, 3 },
    { "$isArray", O_ISARRAY, 1, 1 },
    { "$type", O_TYPE, 1, 1 },
    { "$toString", O_TOSTRING, 1, 1 },
    { "$toInt", O_TOINT, 1, 1 },
    { "$toLong", O_TOLONG, 1, 1 },
    { "$toDouble", O_TODOUBLE, 1, 1 },
    { "$toBool", O_TOBOOL, 1, 1 },
    { "$year", O_YEAR, 1, 1 },
    { "$month", O_MONTH, 1, 1 },
    { "$dayOfMonth", O_DAY, 1, 1 },
    { "$hour", O_HOUR, 1, 1 },
    { "$minute", O_MINUTE, 1, 1 },
    { "$second", O_SECOND, 1, 1 },
    { "$millisecond", O_MILLI, 1, 1 },
    { "$dayOfWeek", O_DOW, 1, 1 },
    { "$dayOfYear", O_DOY, 1, 1 },
    { "$literal", O_LITERAL, 1, 1 },
    { "$sum", O_SUMA, 0, 64 },
    { "$avg", O_AVGA, 0, 64 },
    { "$min", O_MINA, 0, 64 },
    { "$max", O_MAXA, 0, 64 },
    { "$objectToArray", O_TOARRAYOBJ, 1, 1 },
    { "$mergeObjects", O_MERGEOBJ, 0, 64 },
    { "$ln", O_LN, 1, 1 },
    { "$log10", O_LOG10, 1, 1 },
    { "$log", O_LOG, 2, 2 },
    { "$exp", O_EXP, 1, 1 },
    { "$trunc", O_TRUNC, 1, 2 },
    { "$bitAnd", O_BITAND, 0, 64 },
    { "$bitOr", O_BITOR, 0, 64 },
    { "$bitXor", O_BITXOR, 0, 64 },
    { "$bitNot", O_BITNOT, 1, 1 },
    { "$reverseArray", O_REVARR, 1, 1 },
    { "$indexOfArray", O_INDEXOFARR, 2, 4 },
    { "$range", O_RANGE, 2, 3 },
    { "$allElementsTrue", O_ALLELEMTRUE, 1, 1 },
    { "$anyElementTrue", O_ANYELEMTRUE, 1, 1 },
    { "$setUnion", O_SETUNION, 0, 64 },
    { "$setIntersection", O_SETINTER, 0, 64 },
    { "$setDifference", O_SETDIFF, 2, 2 },
    { "$setEquals", O_SETEQUALS, 1, 64 },
    { "$setIsSubset", O_SETISSUBSET, 2, 2 },
    { "$ltrim", O_LTRIM, 1, 1 },
    { "$rtrim", O_RTRIM, 1, 1 },
    { "$strcasecmp", O_STRCASECMP, 2, 2 },
    { "$replaceOne", O_REPLACEONE, 3, 3 },
    { "$replaceAll", O_REPLACEALL, 3, 3 },
    { "$arrayToObject", O_ARRAYTOOBJ, 1, 1 },
    { "$regexMatch", O_REGEXMATCH, 2, 3 },
    { "$regexFind", O_REGEXFIND, 2, 3 },
    { "$regexFindAll", O_REGEXFINDALL, 2, 3 },
};

struct dd_xn {
    uint8_t kind;
    uint8_t op;
    uint32_t nk;
    struct dd_xn** k;
    char** keys;
    uint32_t* klens;
    dyn_bson_val lit;
    uint8_t* litbuf;
    dd_path path;
    int has_path;
    char* var;
    size_t varlen;
    size_t* lps;
    size_t lps_len;
    dd_regex* re;
};

static _Thread_local void* g_re_opaque;
static _Thread_local int* g_has_regex;

void dd_expr_free(dd_xn* x)
{
    uint32_t i;
    if (!x)
        return;
    for (i = 0; i < x->nk; i++) {
        dd_expr_free(x->k[i]);
        if (x->keys)
            free(x->keys[i]);
    }
    free(x->k);
    free(x->keys);
    free(x->klens);
    free(x->litbuf);
    if (x->has_path)
        dd_path_free(&x->path);
    free(x->var);
    free(x->lps);
    if (x->re) {
        dd_regex_free(x->re);
        free(x->re);
    }
    free(x);
}

static dd_xn* xn_new(uint8_t kind)
{
    dd_xn* x = calloc(1, sizeof *x);
    if (x)
        x->kind = kind;
    return x;
}

static int xn_add(dd_xn* x, dd_xn* k)
{
    if (x->nk == 0u || (x->nk & (x->nk - 1u)) == 0u) {
        uint32_t nc = x->nk ? x->nk * 2u : 1u;
        dd_xn** nk;
        if (nc < x->nk)
            return -1;
        nk = realloc(x->k, (size_t)nc * sizeof *nk);
        if (!nk)
            return -1;
        x->k = nk;
    }
    x->k[x->nk++] = k;
    return 0;
}

static int compile_into(dd_xn** out, dyn_bson_val v, dd_err* e, int depth);

static int compile_args(dd_xn* x, dyn_bson_val v, dd_err* e, int depth)
{
    if (v.type == DYN_BSON_ARRAY) {
        dyn_bson_iter it;
        dyn_bson_iter_init(&it, v.val, v.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            dd_xn* k = NULL;
            if (compile_into(&k, dyn_bson_iter_val(&it), e, depth + 1) < 0)
                return -1;
            if (xn_add(x, k) < 0) {
                dd_expr_free(k);
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
        }
        return 0;
    }
    {
        dd_xn* k = NULL;
        if (compile_into(&k, v, e, depth + 1) < 0)
            return -1;
        if (xn_add(x, k) < 0) {
            dd_expr_free(k);
            return dd_fail(e, DD_E_OOM, "out of memory");
        }
    }
    return 0;
}

static int compile_named(dd_xn* x, dyn_bson_val v, const char* const* names, int n, dd_err* e, int depth, const char* who)
{
    int i;
    dyn_bson_iter it;
    if (v.type != DYN_BSON_DOC)
        return dd_fail(e, DD_E_FAILEDTOPARSE, "%s needs an object argument", who);
    dyn_bson_iter_init(&it, v.val, v.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        for (i = 0; i < n; i++)
            if (strlen(names[i]) == it.klen && memcmp(names[i], it.key, it.klen) == 0)
                break;
        if (i == n)
            return dd_fail(e, DD_E_FAILEDTOPARSE, "%s: unrecognized parameter '%.*s'", who, (int)it.klen, it.key);
    }
    for (i = 0; i < n; i++) {
        dyn_bson_val a;
        dd_xn* k = NULL;
        if (!dyn_bson_find(v.val, names[i], strlen(names[i]), &a)) {
            if (strcmp(names[i], "as"))
                return dd_fail(e, DD_E_FAILEDTOPARSE, "%s: missing parameter '%s'", who, names[i]);
            k = xn_new(X_LIT);
            if (!k)
                return dd_fail(e, DD_E_OOM, "out of memory");
        } else if (compile_into(&k, a, e, depth + 1) < 0) {
            return -1;
        }
        if (xn_add(x, k) < 0) {
            dd_expr_free(k);
            return dd_fail(e, DD_E_OOM, "out of memory");
        }
    }
    return 0;
}

static void build_kmp_lps(const char* fnd, size_t nf, size_t* lps)
{
    size_t len = 0u, k = 1u;
    lps[0] = 0u;
    while (k < nf) {
        if (fnd[k] == fnd[len])
            lps[k++] = ++len;
        else if (len > 0u)
            len = lps[len - 1u];
        else
            lps[k++] = 0u;
    }
}

static int compile_into(dd_xn** out, dyn_bson_val v, dd_err* e, int depth)
{
    dd_xn* x;
    *out = NULL;
    if (depth > 100)
        return dd_fail(e, DD_E_BADVALUE, "expression nesting exceeds 100 levels");
    if (v.type == DYN_BSON_STRING && dyn_bson_rd32(v.val) >= 2 && v.val[4] == '$') {
        const char* s = (const char*)v.val + 4;
        size_t n = dyn_bson_rd32(v.val) - 1;
        if (n >= 2 && s[1] == '$') {
            size_t j = 2;
            x = xn_new(X_VAR);
            if (!x)
                return dd_fail(e, DD_E_OOM, "out of memory");
            while (j < n && s[j] != '.')
                j++;
            x->var = malloc(j - 1);
            if (!x->var) {
                dd_expr_free(x);
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
            memcpy(x->var, s + 2, j - 2);
            x->var[j - 2] = 0;
            x->varlen = j - 2;
            if (j < n) {
                if (dd_path_parse(&x->path, s + j + 1, n - j - 1, e) < 0) {
                    dd_expr_free(x);
                    return -1;
                }
                x->has_path = 1;
            }
            *out = x;
            return 0;
        }
        x = xn_new(X_FIELD);
        if (!x)
            return dd_fail(e, DD_E_OOM, "out of memory");
        if (dd_path_parse(&x->path, s + 1, n - 1, e) < 0) {
            free(x);
            return -1;
        }
        x->has_path = 1;
        *out = x;
        return 0;
    }
    if (v.type == DYN_BSON_ARRAY) {
        x = xn_new(X_ARR);
        if (!x)
            return dd_fail(e, DD_E_OOM, "out of memory");
        if (compile_args(x, v, e, depth) < 0) {
            dd_expr_free(x);
            return -1;
        }
        *out = x;
        return 0;
    }
    if (v.type == DYN_BSON_DOC) {
        dyn_bson_iter it;
        dyn_bson_iter_init(&it, v.val, v.vlen);
        if (dyn_bson_iter_next(&it) > 0 && it.klen > 0 && it.key[0] == '$') {
            size_t i;
            dyn_bson_val arg = dyn_bson_iter_val(&it);
            if (dyn_bson_iter_next(&it) > 0)
                return dd_fail(e, DD_E_FAILEDTOPARSE, "an expression specification must contain exactly one field");
            dyn_bson_iter_init(&it, v.val, v.vlen);
            dyn_bson_iter_next(&it);
            if (it.klen == 4 && memcmp(it.key, "$map", 4) == 0) {
                static const char* const nm[] = { "input", "as", "in" };
                x = xn_new(X_MAP);
                if (!x || compile_named(x, arg, nm, 3, e, depth, "$map") < 0) {
                    dd_expr_free(x);
                    return x ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                }
                *out = x;
                return 0;
            }
            if (it.klen == 7 && memcmp(it.key, "$filter", 7) == 0) {
                static const char* const nm[] = { "input", "as", "cond" };
                x = xn_new(X_FILTER);
                if (!x || compile_named(x, arg, nm, 3, e, depth, "$filter") < 0) {
                    dd_expr_free(x);
                    return x ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                }
                *out = x;
                return 0;
            }
            if (it.klen == 7 && memcmp(it.key, "$switch", 7) == 0) {
                dyn_bson_val br, def;
                dyn_bson_iter bi;
                x = xn_new(X_SWITCH);
                if (!x)
                    return dd_fail(e, DD_E_OOM, "out of memory");
                if (arg.type != DYN_BSON_DOC || !dyn_bson_find(arg.val, "branches", 8, &br) || br.type != DYN_BSON_ARRAY) {
                    dd_expr_free(x);
                    return dd_fail(e, DD_E_FAILEDTOPARSE, "$switch requires an array of branches");
                }
                dyn_bson_iter_init(&bi, br.val, br.vlen);
                while (dyn_bson_iter_next(&bi) > 0) {
                    static const char* const nm[] = { "case", "then" };
                    if (compile_named(x, dyn_bson_iter_val(&bi), nm, 2, e, depth, "$switch branch") < 0) {
                        dd_expr_free(x);
                        return -1;
                    }
                }
                if (dyn_bson_find(arg.val, "default", 7, &def)) {
                    dd_xn* d = NULL;
                    if (compile_into(&d, def, e, depth + 1) < 0 || xn_add(x, d) < 0) {
                        dd_expr_free(d);
                        dd_expr_free(x);
                        return e->code ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                    }
                    x->op = 1;
                }
                *out = x;
                return 0;
            }
            for (i = 0; i < sizeof OPS / sizeof OPS[0]; i++)
                if (strlen(OPS[i].name) == it.klen && memcmp(OPS[i].name, it.key, it.klen) == 0)
                    break;
            if (i == sizeof OPS / sizeof OPS[0])
                return dd_fail(e, 168, "Unrecognized expression '%.*s'", (int)it.klen, it.key);
            x = xn_new(X_OP);
            if (!x)
                return dd_fail(e, DD_E_OOM, "out of memory");
            x->op = (uint8_t)OPS[i].op;
            if ((OPS[i].op == O_TRIM || OPS[i].op == O_LTRIM || OPS[i].op == O_RTRIM)
                && arg.type == DYN_BSON_DOC) {
                int is_expr_obj = 0;
                dyn_bson_iter_init(&it, arg.val, arg.vlen);
                if (dyn_bson_iter_next(&it) > 0 && it.klen > 0u && it.key[0] == '$'
                    && dyn_bson_iter_next(&it) <= 0)
                    is_expr_obj = 1;
                if (!is_expr_obj) {
                    dyn_bson_val iv, cv;
                    dd_xn *ki = NULL, *kc = NULL;
                    int has_chars = 0;
                    dyn_bson_iter_init(&it, arg.val, arg.vlen);
                    while (dyn_bson_iter_next(&it) > 0) {
                        int is_in = it.klen == 5u && memcmp(it.key, "input", 5u) == 0;
                        int is_ch = it.klen == 5u && memcmp(it.key, "chars", 5u) == 0;
                        if (!is_in && !is_ch) {
                            dd_expr_free(x);
                            return dd_fail(e, 50698, "unrecognized option '%.*s' to %s", (int)it.klen, it.key,
                                OPS[i].name);
                        }
                    }
                    if (!dyn_bson_find(arg.val, "input", 5u, &iv)) {
                        dd_expr_free(x);
                        return dd_fail(e, 50696, "missing 'input' parameter to %s", OPS[i].name);
                    }
                    has_chars = dyn_bson_find(arg.val, "chars", 5u, &cv);
                    if (compile_into(&ki, iv, e, depth + 1) < 0 || xn_add(x, ki) < 0) {
                        dd_expr_free(ki);
                        dd_expr_free(x);
                        return e->code ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                    }
                    if (has_chars && (compile_into(&kc, cv, e, depth + 1) < 0 || xn_add(x, kc) < 0)) {
                        dd_expr_free(kc);
                        dd_expr_free(x);
                        return e->code ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                    }
                    *out = x;
                    return 0;
                }
            }
            if (OPS[i].op == O_REGEXMATCH || OPS[i].op == O_REGEXFIND || OPS[i].op == O_REGEXFINDALL) {
                static const char* const nm[] = { "input", "regex", "options" };
                dyn_bson_val iv, rv, ov;
                int has_opts = 0;
                if (g_has_regex)
                    *g_has_regex = 1;
                if (arg.type != DYN_BSON_DOC) {
                    dd_expr_free(x);
                    return dd_fail(e, 51103, "%s requires an object argument", OPS[i].name);
                }
                dyn_bson_iter_init(&it, arg.val, arg.vlen);
                while (dyn_bson_iter_next(&it) > 0) {
                    int m = 0;
                    for (; m < 3; m++)
                        if (strlen(nm[m]) == it.klen && memcmp(nm[m], it.key, it.klen) == 0)
                            break;
                    if (m == 3) {
                        dd_expr_free(x);
                        return dd_fail(e, 51102, "unknown option '%.*s' to %s", (int)it.klen, it.key, OPS[i].name);
                    }
                }
                if (!dyn_bson_find(arg.val, "input", 5, &iv) || !dyn_bson_find(arg.val, "regex", 5, &rv)) {
                    dd_expr_free(x);
                    return dd_fail(e, 51103, "%s requires 'input' and 'regex'", OPS[i].name);
                }
                has_opts = dyn_bson_find(arg.val, "options", 7, &ov);
                if (rv.type == DYN_BSON_REGEX && has_opts) {
                    dd_expr_free(x);
                    return dd_fail(e, 51107, "%s: regex options specified twice", OPS[i].name);
                }
                {
                    dd_xn *kn = NULL, *kr = NULL, *ko = NULL;
                    if (compile_into(&kn, iv, e, depth + 1) < 0 || xn_add(x, kn) < 0) {
                        dd_expr_free(kn);
                        dd_expr_free(x);
                        return e->code ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                    }
                    if (compile_into(&kr, rv, e, depth + 1) < 0 || xn_add(x, kr) < 0) {
                        dd_expr_free(kr);
                        dd_expr_free(x);
                        return e->code ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                    }
                    if (has_opts && (compile_into(&ko, ov, e, depth + 1) < 0 || xn_add(x, ko) < 0)) {
                        dd_expr_free(ko);
                        dd_expr_free(x);
                        return e->code ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                    }
                }
                if (g_re_opaque && x->k[1]->kind == X_LIT && (x->nk < 3 || x->k[2]->kind == X_LIT)) {
                    const char *pat = NULL, *opts = "";
                    size_t plen = 0, olen = 0;
                    dyn_bson_val rlit = x->k[1]->lit;
                    if (rlit.type == DYN_BSON_REGEX) {
                        if (x->nk == 3) {
                            dd_expr_free(x);
                            return dd_fail(e, 51107, "%s: regex options specified twice", OPS[i].name);
                        }
                        pat = (const char*)rlit.val;
                        plen = strlen(pat);
                        opts = pat + plen + 1;
                        olen = strlen(opts);
                    } else if (rlit.type == DYN_BSON_STRING) {
                        pat = (const char*)rlit.val + 4;
                        plen = (size_t)dyn_bson_rd32(rlit.val) - 1u;
                        if (x->nk == 3) {
                            if (x->k[2]->lit.type != DYN_BSON_STRING) {
                                dd_expr_free(x);
                                return dd_fail(e, 51106, "%s 'options' must be a string", OPS[i].name);
                            }
                            opts = (const char*)x->k[2]->lit.val + 4;
                            olen = (size_t)dyn_bson_rd32(x->k[2]->lit.val) - 1u;
                        }
                    } else {
                        dd_expr_free(x);
                        return dd_fail(e, 51105, "%s 'regex' must be a string or RegExp", OPS[i].name);
                    }
                    x->re = calloc(1, sizeof *x->re);
                    if (!x->re || dd_regex_compile(x->re, pat, plen, opts, olen, g_re_opaque, e) < 0) {
                        free(x->re);
                        x->re = NULL;
                        dd_expr_free(x);
                        return e->code ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                    }
                }
                *out = x;
                return 0;
            }
            if (OPS[i].op == O_REPLACEONE || OPS[i].op == O_REPLACEALL) {
                static const char* const nm[] = { "input", "find", "replacement" };
                if (compile_named(x, arg, nm, 3, e, depth, OPS[i].name) < 0) {
                    dd_expr_free(x);
                    return -1;
                }
                if (x->k[1]->kind == X_LIT && x->k[1]->lit.type == DYN_BSON_STRING) {
                    const char* fs = (const char*)x->k[1]->lit.val + 4;
                    size_t fn = (size_t)dyn_bson_rd32(x->k[1]->lit.val) - 1u;
                    if (fn > 1u && fn <= 4096u) {
                        x->lps = malloc(fn * sizeof *x->lps);
                        if (x->lps) {
                            build_kmp_lps(fs, fn, x->lps);
                            x->lps_len = fn;
                        }
                    }
                }
                *out = x;
                return 0;
            }
            if (OPS[i].op == O_COND && arg.type == DYN_BSON_DOC && arg.vlen > 5 && arg.val[4] != 0 && arg.val[5] != '$') {
                static const char* const nm[] = { "if", "then", "else" };
                dyn_bson_val t;
                if (!dyn_bson_find(arg.val, "if", 2, &t) || !dyn_bson_find(arg.val, "then", 4, &t) || !dyn_bson_find(arg.val, "else", 4, &t)) {
                    dd_expr_free(x);
                    return dd_fail(e, 17080, "Missing 'if', 'then' or 'else' parameter to $cond");
                }
                if (compile_named(x, arg, nm, 3, e, depth, "$cond") < 0) {
                    dd_expr_free(x);
                    return -1;
                }
                *out = x;
                return 0;
            }
            if (OPS[i].op == O_LITERAL) {
                x->kind = X_LIT;
                x->litbuf = malloc(arg.vlen ? arg.vlen : 1);
                if (!x->litbuf) {
                    free(x);
                    return dd_fail(e, DD_E_OOM, "out of memory");
                }
                memcpy(x->litbuf, arg.val, arg.vlen);
                x->lit = arg;
                x->lit.val = x->litbuf;
                *out = x;
                return 0;
            }
            if ((OPS[i].op == O_ARRAYTOOBJ || OPS[i].op == O_REVARR
                || OPS[i].op == O_ALLELEMTRUE || OPS[i].op == O_ANYELEMTRUE)
                && arg.type == DYN_BSON_ARRAY && arg.vlen == 5u) {
                dd_xn* k = NULL;
                if (compile_into(&k, arg, e, depth + 1) < 0 || xn_add(x, k) < 0) {
                    dd_expr_free(k);
                    dd_expr_free(x);
                    return e->code ? -1 : dd_fail(e, DD_E_OOM, "out of memory");
                }
                *out = x;
                return 0;
            }
            if (compile_args(x, arg, e, depth) < 0) {
                dd_expr_free(x);
                return -1;
            }
            if ((int)x->nk < OPS[i].min || (int)x->nk > OPS[i].max) {
                int min = OPS[i].min;
                dd_expr_free(x);
                return dd_fail(e, 16020, "Expression %s takes %d argument(s)", OPS[i].name, min);
            }
            *out = x;
            return 0;
        }
        x = xn_new(X_OBJ);
        if (!x)
            return dd_fail(e, DD_E_OOM, "out of memory");
        dyn_bson_iter_init(&it, v.val, v.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            dd_xn* k = NULL;
            char** nk2;
            uint32_t* nl;
            if (it.klen == 0 || it.key[0] == '$' || memchr(it.key, '.', it.klen)) {
                int dot = it.klen > 0 && it.key[0] != '$';
                dd_expr_free(x);
                return dd_fail(e, dot ? 16412 : 16410, "FieldPath field names may not %s: '%.*s'", dot ? "contain '.'" : "be empty or start with '$'",
                    (int)it.klen, it.key);
            }
            if (compile_into(&k, dyn_bson_iter_val(&it), e, depth + 1) < 0) {
                dd_expr_free(x);
                return -1;
            }
            if (x->nk == 0u || (x->nk & (x->nk - 1u)) == 0u) {
                uint32_t nc = x->nk ? x->nk * 2u : 1u;
                nk2 = nc >= x->nk ? realloc(x->keys, (size_t)nc * sizeof *nk2) : NULL;
                if (nk2)
                    x->keys = nk2;
                nl = nc >= x->nk ? realloc(x->klens, (size_t)nc * sizeof *nl) : NULL;
                if (nl)
                    x->klens = nl;
            } else {
                nk2 = x->keys;
                nl = x->klens;
            }
            if (!nk2 || !nl || !(x->keys[x->nk] = malloc(it.klen + 1))) {
                dd_expr_free(k);
                dd_expr_free(x);
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
            memcpy(x->keys[x->nk], it.key, it.klen);
            x->keys[x->nk][it.klen] = 0;
            x->klens[x->nk] = (uint32_t)it.klen;
            if (xn_add(x, k) < 0) {
                free(x->keys[x->nk]);
                dd_expr_free(k);
                dd_expr_free(x);
                return dd_fail(e, DD_E_OOM, "out of memory");
            }
        }
        *out = x;
        return 0;
    }
    x = xn_new(X_LIT);
    if (!x)
        return dd_fail(e, DD_E_OOM, "out of memory");
    x->litbuf = malloc(v.vlen ? v.vlen : 1);
    if (!x->litbuf) {
        free(x);
        return dd_fail(e, DD_E_OOM, "out of memory");
    }
    memcpy(x->litbuf, v.val, v.vlen);
    x->lit = v;
    x->lit.val = x->litbuf;
    *out = x;
    return 0;
}

int dd_expr_compile(dd_xn** out, dyn_bson_val spec, dd_err* e)
{
    return dd_expr_compile_re(out, spec, NULL, NULL, e);
}

int dd_expr_compile_re(dd_xn** out, dyn_bson_val spec, void* re_opaque, int* has_regex, dd_err* e)
{
    void* prev_re = g_re_opaque;
    int* prev_hr = g_has_regex;
    int rc;
    g_re_opaque = re_opaque;
    g_has_regex = has_regex;
    rc = compile_into(out, spec, e, 0);
    g_re_opaque = prev_re;
    g_has_regex = prev_hr;
    return rc;
}

int dd_expr_is_field(const dd_xn* x, const dd_path** p)
{
    if (x && x->kind == X_FIELD) {
        *p = &x->path;
        return 1;
    }
    return 0;
}

int dd_expr_arith(const dd_xn* x, int* op, const dd_xn* const** args, uint32_t* n)
{
    if (!x || x->kind != X_OP || (x->op != O_ADD && x->op != O_SUB && x->op != O_MUL))
        return 0;
    *op = x->op == O_ADD ? DD_XA_ADD : x->op == O_SUB ? DD_XA_SUB
                                                      : DD_XA_MUL;
    *args = (const dd_xn* const*)x->k;
    *n = x->nk;
    return 1;
}

int dd_expr_lit(const dd_xn* x, dyn_bson_val* v)
{
    if (x && x->kind == X_LIT) {
        *v = x->lit;
        return 1;
    }
    return 0;
}

void dd_xctx_init(dd_xctx* c, int64_t now, dd_err* e)
{
    memset(c, 0, sizeof *c);
    dyn_bson_w_init(&c->buf);
    c->now = now;
    c->e = e;
}

void dd_xctx_reset(dd_xctx* c, const uint8_t* root)
{
    c->root = root;
    c->nvars = 0;
    dyn_bson_w_reset(&c->buf);
}

void dd_xctx_free(dd_xctx* c)
{
    dd_kmap_free(&c->kmap[0]);
    dd_kmap_free(&c->kmap[1]);
    dyn_ks_free(&c->kb);
    dyn_bson_w_free(&c->buf);
}

dyn_bson_val dd_xv_val(const dd_xctx* c, const dd_xv* v)
{
    dyn_bson_val r;
    r.type = v->type;
    r.vlen = v->n;
    r.val = v->inbuf ? c->buf.p + v->off : v->p;
    return r;
}

int dd_xv_put(dd_xctx* c, uint8_t type, const void* p, uint32_t n, dd_xv* out)
{
    out->type = type;
    out->inbuf = 1;
    out->off = (uint32_t)c->buf.n;
    out->n = n;
    out->p = NULL;
    dyn_bson_w_bytes(&c->buf, p, n);
    if (c->buf.oom)
        return dd_fail(c->e, DD_E_OOM, "out of memory evaluating an expression");
    return 0;
}

static void xv_ext(dd_xv* out, dyn_bson_val v)
{
    out->type = v.type;
    out->inbuf = 0;
    out->n = v.vlen;
    out->off = 0;
    out->p = v.val;
}

static int put_null(dd_xctx* c, dd_xv* out)
{
    out->type = DYN_BSON_NULL;
    out->inbuf = 0;
    out->n = 0;
    out->p = (const uint8_t*)"";
    (void)c;
    return 0;
}

static int put_bool(dd_xctx* c, int b, dd_xv* out)
{
    uint8_t v = b ? 1 : 0;
    return dd_xv_put(c, DYN_BSON_BOOL, &v, 1, out);
}

static int put_i32(dd_xctx* c, int32_t i, dd_xv* out)
{
    uint8_t b[4];
    dyn_bson_wr32(b, (uint32_t)i);
    return dd_xv_put(c, DYN_BSON_INT32, b, 4, out);
}

static int put_i64(dd_xctx* c, int64_t i, dd_xv* out)
{
    uint8_t b[8];
    if (i >= INT32_MIN && i <= INT32_MAX)
        return put_i32(c, (int32_t)i, out);
    dyn_bson_wr64(b, (uint64_t)i);
    return dd_xv_put(c, DYN_BSON_INT64, b, 8, out);
}

static int put_i64_exact(dd_xctx* c, int64_t i, dd_xv* out)
{
    uint8_t b[8];
    dyn_bson_wr64(b, (uint64_t)i);
    return dd_xv_put(c, DYN_BSON_INT64, b, 8, out);
}

static int put_f64(dd_xctx* c, double d, dd_xv* out)
{
    uint8_t b[8];
    uint64_t u;
    memcpy(&u, &d, 8);
    dyn_bson_wr64(b, u);
    return dd_xv_put(c, DYN_BSON_DOUBLE, b, 8, out);
}

static int put_date(dd_xctx* c, int64_t ms, dd_xv* out)
{
    uint8_t b[8];
    dyn_bson_wr64(b, (uint64_t)ms);
    return dd_xv_put(c, DYN_BSON_DATE, b, 8, out);
}

static int put_str(dd_xctx* c, const char* s, size_t n, dd_xv* out)
{
    uint8_t h[4];
    out->type = DYN_BSON_STRING;
    out->inbuf = 1;
    out->off = (uint32_t)c->buf.n;
    out->n = (uint32_t)n + 5;
    out->p = NULL;
    dyn_bson_wr32(h, (uint32_t)n + 1);
    dyn_bson_w_bytes(&c->buf, h, 4);
    dyn_bson_w_bytes(&c->buf, s, n);
    dyn_bson_w_bytes(&c->buf, "", 1);
    if (c->buf.oom)
        return dd_fail(c->e, DD_E_OOM, "out of memory evaluating an expression");
    return 0;
}

int dd_xv_truthy(const dd_xctx* c, const dd_xv* v)
{
    switch (v->type) {
    case 0:
    case DYN_BSON_NULL:
    case DYN_BSON_UNDEFINED:
        return 0;
    case DYN_BSON_BOOL:
        return dd_xv_val(c, v).val[0] != 0;
    case DYN_BSON_INT32:
    case DYN_BSON_INT64:
    case DYN_BSON_DOUBLE:
    case DYN_BSON_DEC128:
        return dyn_bson_num_f64(dd_xv_val(c, v)) != 0;
    default:
        return 1;
    }
}

static int is_nullish(uint8_t t)
{
    return t == 0 || t == DYN_BSON_NULL || t == DYN_BSON_UNDEFINED;
}

static int xcmp(const dd_xctx* c, const dd_xv* a, const dd_xv* b)
{
    dyn_bson_val va = dd_xv_val(c, a), vb = dd_xv_val(c, b);
    if (va.type == 0)
        va.type = DYN_BSON_UNDEFINED;
    if (vb.type == 0)
        vb.type = DYN_BSON_UNDEFINED;
    if (va.type == DYN_BSON_UNDEFINED && vb.type == DYN_BSON_UNDEFINED)
        return 0;
    return dyn_bson_cmp(va, vb);
}

static int as_exact_i64(dyn_bson_val v, int64_t* out)
{
    double d;
    if (v.type == DYN_BSON_INT32) {
        *out = (int32_t)dyn_bson_rd32(v.val);
        return 1;
    }
    if (v.type == DYN_BSON_INT64) {
        *out = (int64_t)dyn_bson_rd64(v.val);
        return 1;
    }
    if (v.type != DYN_BSON_DOUBLE && v.type != DYN_BSON_DEC128)
        return 0;
    d = dyn_bson_num_f64(v);
    if (!isfinite(d) || floor(d) != d || d < (double)INT64_MIN || d >= 9223372036854775808.0)
        return 0;
    *out = (int64_t)d;
    return 1;
}

static int64_t as_i64(dyn_bson_val v)
{
    if (v.type == DYN_BSON_INT32)
        return (int32_t)dyn_bson_rd32(v.val);
    if (v.type == DYN_BSON_INT64)
        return (int64_t)dyn_bson_rd64(v.val);
    return (int64_t)dyn_bson_num_f64(v);
}

static int build_array(dd_xctx* c, const dd_xv* items, uint32_t n, dd_xv* out)
{
    dyn_bson_w w;
    uint32_t i;
    int rc;
    dyn_bson_w_init(&w);
    dyn_bson_w_doc_begin(&w);
    for (i = 0; i < n; i++) {
        dyn_bson_val v = dd_xv_val(c, &items[i]);
        if (v.type == 0)
            v.type = DYN_BSON_NULL;
        dyn_bson_w_index_key(&w, v.type, i);
        dyn_bson_w_bytes(&w, v.val, v.vlen);
    }
    dyn_bson_w_doc_end(&w);
    rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory") : dd_xv_put(c, DYN_BSON_ARRAY, w.p, (uint32_t)w.n, out);
    dyn_bson_w_free(&w);
    return rc;
}

static int eval_field(const dd_path* p, dyn_bson_val base, dd_xctx* c, dd_xv* out);

static int arr_count(dyn_bson_val a)
{
    dyn_bson_iter it;
    int n = 0;
    dyn_bson_iter_init(&it, a.val, a.vlen);
    while (dyn_bson_iter_next(&it) > 0)
        n++;
    return n;
}

static int eval_field_from(const dd_path* p, int i, dyn_bson_val cur, dd_xctx* c, dd_xv* out)
{
    for (; i < p->n; i++) {
        if (cur.type == DYN_BSON_DOC) {
            if (!dyn_bson_find(cur.val, p->part[i], p->plen[i], &cur)) {
                out->type = 0;
                return 0;
            }
        } else if (cur.type == DYN_BSON_ARRAY) {
            dyn_bson_iter it;
            dd_xv* items = NULL;
            uint32_t n = 0, cap = 0;
            uint8_t* own = NULL;
            int rc;
            if (c->buf.p && cur.val >= c->buf.p && cur.val < c->buf.p + c->buf.cap) {
                own = malloc(cur.vlen ? cur.vlen : 1);
                if (!own)
                    return dd_fail(c->e, DD_E_OOM, "out of memory");
                memcpy(own, cur.val, cur.vlen);
                cur.val = own;
            }
            dyn_bson_iter_init(&it, cur.val, cur.vlen);
            while (dyn_bson_iter_next(&it) > 0) {
                dd_xv sub;
                dyn_bson_val el = dyn_bson_iter_val(&it);
                if (el.type != DYN_BSON_DOC && el.type != DYN_BSON_ARRAY)
                    continue;
                if (eval_field_from(p, i, el, c, &sub) < 0) {
                    free(items);
                    free(own);
                    return -1;
                }
                if (sub.type == 0)
                    continue;
                if (n == cap) {
                    uint32_t nc = cap ? cap * 2 : 8;
                    dd_xv* ni = items ? realloc(items, (size_t)nc * sizeof *ni) : malloc((size_t)nc * sizeof *ni);
                    if (!ni) {
                        free(items);
                        free(own);
                        return dd_fail(c->e, DD_E_OOM, "out of memory");
                    }
                    items = ni;
                    cap = nc;
                }
                items[n++] = sub;
            }
            rc = build_array(c, items, n, out);
            free(items);
            free(own);
            return rc;
        } else {
            out->type = 0;
            return 0;
        }
    }
    xv_ext(out, cur);
    if (cur.val >= c->buf.p && c->buf.p && cur.val < c->buf.p + c->buf.cap) {
        out->inbuf = 1;
        out->off = (uint32_t)(cur.val - c->buf.p);
    }
    return 0;
}

static int eval_field(const dd_path* p, dyn_bson_val base, dd_xctx* c, dd_xv* out)
{
    return eval_field_from(p, 0, base, c, out);
}

static int lookup_var(dd_xctx* c, const char* name, size_t n, dd_xv* out)
{
    int i;
    for (i = c->nvars - 1; i >= 0; i--)
        if (c->vars[i].nlen == n && memcmp(c->vars[i].name, name, n) == 0) {
            *out = c->vars[i].v;
            return 1;
        }
    if ((n == 4 && memcmp(name, "ROOT", 4) == 0) || (n == 7 && memcmp(name, "CURRENT", 7) == 0)) {
        dyn_bson_val r = { DYN_BSON_DOC, c->root, dyn_bson_rd32(c->root) };
        xv_ext(out, r);
        return 1;
    }
    if (n == 3 && memcmp(name, "NOW", 3) == 0)
        return put_date(c, c->now, out) < 0 ? -1 : 1;
    if (n == 6 && memcmp(name, "REMOVE", 6) == 0) {
        memset(out, 0, sizeof *out);
        return 1;
    }
    return 0;
}

static int num_result(dd_xctx* c, int any_double, int any_long, int overflow, int64_t isum, double dsum, dd_xv* out)
{
    if (any_double || overflow)
        return put_f64(c, dsum, out);
    if (any_long)
        return put_i64_exact(c, isum, out);
    return put_i64(c, isum, out);
}

static int date_part(int op, int64_t ms, int64_t* out)
{
    int64_t days = ms >= 0 ? ms / 86400000 : -((-ms + 86399999) / 86400000);
    int64_t rem = ms - days * 86400000;
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2)
        y++;
    switch (op) {
    case O_YEAR:
        *out = y;
        break;
    case O_MONTH:
        *out = m;
        break;
    case O_DAY:
        *out = d;
        break;
    case O_HOUR:
        *out = rem / 3600000;
        break;
    case O_MINUTE:
        *out = rem / 60000 % 60;
        break;
    case O_SECOND:
        *out = rem / 1000 % 60;
        break;
    case O_MILLI:
        *out = rem % 1000;
        break;
    case O_DOW:
        *out = ((days % 7) + 7 + 4) % 7 + 1;
        break;
    default: {
        static const int cum[] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
        int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
        *out = cum[m - 1] + d + (leap && m > 2 ? 1 : 0);
        break;
    }
    }
    return 0;
}

static const char* type_alias(uint8_t t)
{
    switch (t) {
    case 0:
        return "missing";
    case DYN_BSON_DOUBLE:
        return "double";
    case DYN_BSON_STRING:
        return "string";
    case DYN_BSON_DOC:
        return "object";
    case DYN_BSON_ARRAY:
        return "array";
    case DYN_BSON_BINARY:
        return "binData";
    case DYN_BSON_UNDEFINED:
        return "undefined";
    case DYN_BSON_OID:
        return "objectId";
    case DYN_BSON_BOOL:
        return "bool";
    case DYN_BSON_DATE:
        return "date";
    case DYN_BSON_NULL:
        return "null";
    case DYN_BSON_REGEX:
        return "regex";
    case DYN_BSON_INT32:
        return "int";
    case DYN_BSON_TIMESTAMP:
        return "timestamp";
    case DYN_BSON_INT64:
        return "long";
    case DYN_BSON_DEC128:
        return "decimal";
    case DYN_BSON_MINKEY:
        return "minKey";
    case DYN_BSON_MAXKEY:
        return "maxKey";
    default:
        return "other";
    }
}

static int eval_args(const dd_xn* x, dd_xctx* c, dd_xv* av)
{
    uint32_t i;
    for (i = 0; i < x->nk; i++)
        if (dd_expr_eval(x->k[i], c, &av[i]) < 0)
            return -1;
    if (!x->nk)
        memset(av, 0, sizeof *av);
    return 0;
}

static int str_of(const dd_xctx* c, const dd_xv* v, const char** s, size_t* n)
{
    dyn_bson_val b = dd_xv_val(c, v);
    if (v->type != DYN_BSON_STRING && v->type != DYN_BSON_SYMBOL)
        return 0;
    *s = (const char*)b.val + 4;
    *n = dyn_bson_rd32(b.val) - 1;
    return 1;
}

static int utf8_cp_offset(const char* s, size_t n, int64_t cp, size_t* off)
{
    size_t i = 0;
    int64_t k = 0;
    while (i < n && k < cp) {
        unsigned char ch = (unsigned char)s[i];
        i += ch < 0x80 ? 1 : ch < 0xE0 ? 2
            : ch < 0xF0                ? 3
                                       : 4;
        k++;
    }
    *off = i > n ? n : i;
    return 0;
}

static const uint8_t* fast_ks_val(dyn_ks_buf* kb, uint8_t stk[128], dyn_bson_val el, size_t* out_n)
{
    if (kb->oom)
        return NULL;
    if (el.type == DYN_BSON_STRING || el.type == DYN_BSON_SYMBOL) {
        uint32_t raw = dyn_bson_rd32(el.val);
        size_t sn;
        if (raw >= 1u) {
            sn = (size_t)raw - 1u;
            if (sn + 1u <= 128u) {
                stk[0] = 0x02u;
                if (sn)
                    memcpy(stk + 1u, el.val + 4, sn);
                *out_n = sn + 1u;
                return stk;
            }
            if (sn < DD_MAX_DOC) {
                kb->n = 0u;
                if (kb->cap < sn + 1u) {
                    size_t nc = kb->cap ? kb->cap : 256u;
                    uint8_t* np;
                    while (nc < sn + 1u) {
                        if (nc > SIZE_MAX / 2u) {
                            nc = sn + 1u;
                            break;
                        }
                        nc *= 2u;
                    }
                    np = realloc(kb->p, nc);
                    if (!np) {
                        kb->oom = 1;
                        return NULL;
                    }
                    kb->p = np;
                    kb->cap = nc;
                }
                kb->p[0] = 0x02u;
                if (sn)
                    memcpy(kb->p + 1u, el.val + 4, sn);
                kb->n = sn + 1u;
                *out_n = kb->n;
                return kb->p;
            }
        }
    }
    if (el.type == DYN_BSON_INT32 || el.type == DYN_BSON_DOUBLE || el.type == DYN_BSON_DEC128) {
        double d = el.type == DYN_BSON_INT32
            ? (double)(int32_t)dyn_bson_rd32(el.val)
            : dyn_bson_num_f64(el);
        uint64_t bits;
        if (isnan(d))
            bits = UINT64_C(0x7ff8000000000000);
        else if (d == 0.0)
            bits = 0u;
        else
            memcpy(&bits, &d, 8u);
        stk[0] = 0x01u;
        memcpy(stk + 1u, &bits, 8u);
        *out_n = 9u;
        return stk;
    }
    if (el.type == DYN_BSON_INT64) {
        int64_t iv = (int64_t)dyn_bson_rd64(el.val);
        double d = (double)iv;
        if (d >= (double)INT64_MIN && d < 9223372036854775808.0 && (int64_t)d == iv) {
            uint64_t bits;
            if (d == 0.0)
                bits = 0u;
            else
                memcpy(&bits, &d, 8u);
            stk[0] = 0x01u;
            memcpy(stk + 1u, &bits, 8u);
            *out_n = 9u;
            return stk;
        }
    }
    kb->n = 0u;
    if (kb->cap == 0u) {
        kb->p = malloc(256u);
        if (!kb->p) {
            kb->oom = 1;
            return NULL;
        }
        kb->cap = 256u;
    }
    kb->p[0] = 0x03u;
    kb->n = 1u;
    dyn_ks_value(kb, el, 0);
    if (kb->oom)
        return NULL;
    *out_n = kb->n;
    return kb->p;
}

static int kmap_put_val(dd_kmap* m, dyn_ks_buf* kb, dyn_bson_val el, dd_err* e)
{
    uint8_t stk[128];
    size_t kn = 0u;
    const uint8_t* kp = fast_ks_val(kb, stk, el, &kn);
    uint32_t dummy;
    int r;
    if (!kp)
        return dd_fail(e, DD_E_OOM, "out of memory");
    r = dd_kmap_put(m, kp, kn, 1u, &dummy);
    if (r < 0)
        return dd_fail(e, DD_E_OOM, "out of memory");
    return r;
}

static int kmap_load_arr(dd_kmap* m, dyn_ks_buf* kb, dyn_bson_val a, dd_err* e)
{
    dyn_bson_iter it;
    dyn_bson_iter_init(&it, a.val, a.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        if (kmap_put_val(m, kb, dyn_bson_iter_val(&it), e) < 0)
            return -1;
    }
    return 0;
}

static int eval_rev_arr(dd_xctx* c, const dd_xv* av0, dd_xv* out)
{
    dyn_bson_val a = dd_xv_val(c, av0);
    dyn_bson_val stk[32], *els = stk;
    dyn_bson_iter it;
    dyn_bson_w w;
    size_t n = 0u, cap = 32u, j;
    int rc;
    if (is_nullish(a.type))
        return put_null(c, out);
    if (a.type != DYN_BSON_ARRAY)
        return dd_fail(c->e, 34435, "$reverseArray requires an array, not %s", type_alias(a.type));
    dyn_bson_iter_init(&it, a.val, a.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        if (n == cap) {
            size_t nc;
            dyn_bson_val* ne;
            if (cap > SIZE_MAX / 2u / sizeof *ne) {
                if (els != stk)
                    free(els);
                return dd_fail(c->e, DD_E_OOM, "out of memory");
            }
            nc = cap * 2u;
            ne = els == stk ? malloc(nc * sizeof *ne) : realloc(els, nc * sizeof *ne);
            if (!ne) {
                if (els != stk)
                    free(els);
                return dd_fail(c->e, DD_E_OOM, "out of memory");
            }
            if (els == stk)
                memcpy(ne, stk, n * sizeof *ne);
            els = ne;
            cap = nc;
        }
        els[n++] = dyn_bson_iter_val(&it);
    }
    dyn_bson_w_init(&w);
    dyn_bson_w_doc_begin(&w);
    for (j = 0u; j < n && !w.oom; j++) {
        dyn_bson_val el = els[n - 1u - j];
        dyn_bson_w_index_key(&w, el.type, (uint32_t)j);
        dyn_bson_w_bytes(&w, el.val, el.vlen);
    }
    dyn_bson_w_doc_end(&w);
    if (els != stk)
        free(els);
    rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory")
        : dd_xv_put(c, DYN_BSON_ARRAY, w.p, (uint32_t)w.n, out);
    dyn_bson_w_free(&w);
    return rc;
}

static int eval_range(dd_xctx* c, const dd_xn* x, const dd_xv* av, dd_xv* out)
{
    dyn_bson_val a = dd_xv_val(c, &av[0]), b = dd_xv_val(c, &av[1]);
    int64_t st, en, step = 1, cur;
    uint32_t idx = 0;
    dyn_bson_w w;
    int rc;
    if (!as_exact_i64(a, &st) || !as_exact_i64(b, &en)
        || (x->nk == 3 && !as_exact_i64(dd_xv_val(c, &av[2]), &step)))
        return dd_fail(c->e, 34440, "$range arguments must be integers");
    if (step == 0)
        return dd_fail(c->e, 34443, "$range step must be non-zero");
    dyn_bson_w_init(&w);
    dyn_bson_w_doc_begin(&w);
    for (cur = st; !w.oom && (step > 0 ? cur < en : cur > en);) {
        if (idx >= 100000u) {
            dyn_bson_w_free(&w);
            return dd_fail(c->e, DD_E_BADVALUE, "$range output exceeds 100000 elements");
        }
        if (cur >= INT32_MIN && cur <= INT32_MAX) {
            uint8_t b4[4];
            dyn_bson_w_index_key(&w, DYN_BSON_INT32, idx++);
            dyn_bson_wr32(b4, (uint32_t)(int32_t)cur);
            dyn_bson_w_bytes(&w, b4, 4);
        } else {
            uint8_t b8[8];
            dyn_bson_w_index_key(&w, DYN_BSON_INT64, idx++);
            dyn_bson_wr64(b8, (uint64_t)cur);
            dyn_bson_w_bytes(&w, b8, 8);
        }
        if (__builtin_add_overflow(cur, step, &cur))
            break;
    }
    dyn_bson_w_doc_end(&w);
    rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory")
        : dd_xv_put(c, DYN_BSON_ARRAY, w.p, (uint32_t)w.n, out);
    dyn_bson_w_free(&w);
    return rc;
}

static int eval_set_op(dd_xctx* c, const dd_xn* x, const dd_xv* av, dd_xv* out)
{
    dd_kmap* m0 = &c->kmap[0];
    dd_kmap* m1 = &c->kmap[1];
    dyn_ks_buf* kb = &c->kb;
    uint8_t stk[128];
    dyn_bson_w w;
    int rc = 0, ok = 1;
    uint32_t i, idx = 0, dummy;
    int err_on_null = (x->op == O_SETEQUALS || x->op == O_SETISSUBSET);
    dd_kmap_clear(m0);
    dd_kmap_clear(m1);
    dyn_bson_w_init(&w);
    for (i = 0; i < x->nk; i++) {
        dyn_bson_val a = dd_xv_val(c, &av[i]);
        if (is_nullish(a.type)) {
            if (!err_on_null) {
                rc = put_null(c, out);
                goto set_done;
            }
            rc = dd_fail(c->e, 17043, "set operator requires array arguments, not %s", type_alias(a.type));
            goto set_done;
        }
        if (a.type != DYN_BSON_ARRAY) {
            rc = dd_fail(c->e, 17043, "set operator requires array arguments, not %s", type_alias(a.type));
            goto set_done;
        }
    }
    if (x->op == O_SETUNION) {
        dyn_bson_w_doc_begin(&w);
        for (i = 0; i < x->nk; i++) {
            dyn_bson_val a = dd_xv_val(c, &av[i]);
            dyn_bson_iter it;
            dyn_bson_iter_init(&it, a.val, a.vlen);
            while (dyn_bson_iter_next(&it) > 0) {
                dyn_bson_val el = dyn_bson_iter_val(&it);
                int r = kmap_put_val(m0, kb, el, c->e);
                if (r < 0) {
                    rc = -1;
                    goto set_done;
                }
                if (r == 0) {
                    dyn_bson_w_index_key(&w, el.type, idx++);
                    dyn_bson_w_bytes(&w, el.val, el.vlen);
                }
            }
        }
        dyn_bson_w_doc_end(&w);
        rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory")
            : dd_xv_put(c, DYN_BSON_ARRAY, w.p, (uint32_t)w.n, out);
    } else if (x->op == O_SETINTER) {
        dyn_bson_w_doc_begin(&w);
        if (x->nk > 0) {
            dyn_bson_val a0 = dd_xv_val(c, &av[0]);
            dyn_bson_iter it;
            uint32_t alive = 0u;
            if (kmap_load_arr(m0, kb, a0, c->e) < 0) {
                rc = -1;
                goto set_done;
            }
            alive = m0->count;
            for (i = 1u; i < x->nk && alive > 0u; i++) {
                dyn_bson_val ai = dd_xv_val(c, &av[i]);
                uint32_t next_alive = 0u;
                dyn_bson_iter_init(&it, ai.val, ai.vlen);
                while (dyn_bson_iter_next(&it) > 0) {
                    size_t kn = 0u;
                    const uint8_t* kp = fast_ks_val(kb, stk, dyn_bson_iter_val(&it), &kn);
                    uint32_t* vp;
                    if (!kp) {
                        rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                        goto set_done;
                    }
                    vp = dd_kmap_valp(m0, kp, kn);
                    if (vp && *vp == i) {
                        *vp = i + 1u;
                        next_alive++;
                    }
                }
                alive = next_alive;
            }
            if (alive > 0u) {
                uint32_t need = x->nk;
                dyn_bson_iter_init(&it, a0.val, a0.vlen);
                while (dyn_bson_iter_next(&it) > 0) {
                    dyn_bson_val el = dyn_bson_iter_val(&it);
                    size_t kn = 0u;
                    const uint8_t* kp = fast_ks_val(kb, stk, el, &kn);
                    uint32_t* vp;
                    if (!kp) {
                        rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                        goto set_done;
                    }
                    vp = dd_kmap_valp(m0, kp, kn);
                    if (vp && *vp == need) {
                        *vp = 0u;
                        dyn_bson_w_index_key(&w, el.type, idx++);
                        dyn_bson_w_bytes(&w, el.val, el.vlen);
                    }
                }
            }
        }
        dyn_bson_w_doc_end(&w);
        rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory")
            : dd_xv_put(c, DYN_BSON_ARRAY, w.p, (uint32_t)w.n, out);
    } else if (x->op == O_SETDIFF) {
        dyn_bson_val a0 = dd_xv_val(c, &av[0]), a1 = dd_xv_val(c, &av[1]);
        dyn_bson_iter it;
        if (kmap_load_arr(m1, kb, a1, c->e) < 0) {
            rc = -1;
            goto set_done;
        }
        dyn_bson_w_doc_begin(&w);
        dyn_bson_iter_init(&it, a0.val, a0.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            dyn_bson_val el = dyn_bson_iter_val(&it);
            size_t kn = 0u;
            const uint8_t* kp = fast_ks_val(kb, stk, el, &kn);
            if (!kp) {
                rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                goto set_done;
            }
            if (!dd_kmap_get(m1, kp, kn, &dummy)) {
                int r = dd_kmap_put(m0, kp, kn, 1u, &dummy);
                if (r < 0) {
                    rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                    goto set_done;
                }
                if (r == 0) {
                    dyn_bson_w_index_key(&w, el.type, idx++);
                    dyn_bson_w_bytes(&w, el.val, el.vlen);
                }
            }
        }
        dyn_bson_w_doc_end(&w);
        rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory")
            : dd_xv_put(c, DYN_BSON_ARRAY, w.p, (uint32_t)w.n, out);
    } else if (x->op == O_SETISSUBSET) {
        dyn_bson_val a0 = dd_xv_val(c, &av[0]), a1 = dd_xv_val(c, &av[1]);
        dyn_bson_iter it;
        if (kmap_load_arr(m1, kb, a1, c->e) < 0) {
            rc = -1;
            goto set_done;
        }
        dyn_bson_iter_init(&it, a0.val, a0.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            size_t kn = 0u;
            const uint8_t* kp = fast_ks_val(kb, stk, dyn_bson_iter_val(&it), &kn);
            if (!kp) {
                rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                goto set_done;
            }
            if (!dd_kmap_get(m1, kp, kn, &dummy)) {
                ok = 0;
                break;
            }
        }
        rc = put_bool(c, ok, out);
    } else {
        if (x->nk > 1) {
            dyn_bson_val a0 = dd_xv_val(c, &av[0]);
            dyn_bson_iter it;
            if (kmap_load_arr(m0, kb, a0, c->e) < 0) {
                rc = -1;
                goto set_done;
            }
            for (i = 1u; i < x->nk && ok; i++) {
                dyn_bson_val ai = dd_xv_val(c, &av[i]);
                uint32_t seen = 0u;
                dyn_bson_iter_init(&it, ai.val, ai.vlen);
                while (dyn_bson_iter_next(&it) > 0) {
                    size_t kn = 0u;
                    const uint8_t* kp = fast_ks_val(kb, stk, dyn_bson_iter_val(&it), &kn);
                    uint32_t* vp;
                    if (!kp) {
                        rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                        goto set_done;
                    }
                    vp = dd_kmap_valp(m0, kp, kn);
                    if (!vp) {
                        ok = 0;
                        break;
                    }
                    if (*vp == i) {
                        *vp = i + 1u;
                        seen++;
                    }
                }
                if (seen != m0->count)
                    ok = 0;
            }
        }
        rc = put_bool(c, ok, out);
    }
set_done:
    dyn_bson_w_free(&w);
    return rc;
}

static size_t find_kmp(const char* hay, size_t nh, const char* pat, size_t np, const size_t* lps)
{
    size_t i = 0u, q = 0u;
    while (i < nh) {
        if (q == 0u) {
            const char* hit = memchr(hay + i, (unsigned char)pat[0], nh - i);
            if (!hit)
                return nh;
            i = (size_t)(hit - hay);
            i++;
            q = 1u;
            continue;
        }
        if (hay[i] == pat[q]) {
            i++;
            q++;
            if (q == np)
                return i - np;
        } else {
            q = lps[q - 1u];
        }
    }
    return nh;
}

static int eval_replace(dd_xctx* c, const dd_xn* x, const dd_xv* av, dd_xv* out)
{
    const char *in, *fnd, *rep;
    size_t ni, nf, nr, j = 0, pos, maxs = DD_MAX_DOC - 5u;
    size_t lps_stk[128] DD_SCRATCH;
    size_t *lps = NULL, *lps_heap = NULL;
    int op = x->op;
    dyn_bson_w w;
    int rc;
    if (is_nullish(av[0].type) || is_nullish(av[1].type) || is_nullish(av[2].type))
        return put_null(c, out);
    if (!str_of(c, &av[0], &in, &ni) || !str_of(c, &av[1], &fnd, &nf) || !str_of(c, &av[2], &rep, &nr))
        return dd_fail(c->e, 51745, "%s requires string input, find, and replacement",
            op == O_REPLACEONE ? "$replaceOne" : "$replaceAll");
    if (nf == 0u || nf > ni)
        return put_str(c, in, ni, out);
    if (nf == 1u) {
        const char* hit = memchr(in, (unsigned char)fnd[0], ni);
        if (!hit)
            return put_str(c, in, ni, out);
        pos = (size_t)(hit - in);
    } else {
        if (x->lps && x->lps_len == nf) {
            lps = x->lps;
        } else {
            if (nf <= 128u) {
                lps = lps_stk;
            } else {
                lps_heap = malloc(nf * sizeof *lps_heap);
                if (!lps_heap)
                    return dd_fail(c->e, DD_E_OOM, "out of memory");
                lps = lps_heap;
            }
            build_kmp_lps(fnd, nf, lps);
        }
        pos = find_kmp(in, ni, fnd, nf, lps);
        if (pos >= ni) {
            free(lps_heap);
            return put_str(c, in, ni, out);
        }
    }
    dyn_bson_w_init(&w);
    for (;;) {
        size_t pre = pos - j;
        if (pre > maxs || w.n > maxs - pre || nr > maxs - (w.n + pre)) {
            rc = dd_fail(c->e, DD_E_TOOLARGE, "replaced string exceeds maximum document size");
            goto rep_done;
        }
        if (pre)
            dyn_bson_w_bytes(&w, (const uint8_t*)(in + j), pre);
        if (nr)
            dyn_bson_w_bytes(&w, (const uint8_t*)rep, nr);
        j = pos + nf;
        if (op == O_REPLACEONE || nf > ni - j)
            break;
        if (nf == 1u) {
            const char* hit = memchr(in + j, (unsigned char)fnd[0], ni - j);
            if (!hit)
                break;
            pos = (size_t)(hit - in);
        } else {
            size_t rel = find_kmp(in + j, ni - j, fnd, nf, lps);
            if (rel >= ni - j)
                break;
            pos = j + rel;
        }
    }
    if (j < ni) {
        size_t rem = ni - j;
        if (rem > maxs || w.n > maxs - rem) {
            rc = dd_fail(c->e, DD_E_TOOLARGE, "replaced string exceeds maximum document size");
            goto rep_done;
        }
        dyn_bson_w_bytes(&w, (const uint8_t*)(in + j), rem);
    }
    rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory") : put_str(c, (const char*)w.p, w.n, out);
rep_done:
    free(lps_heap);
    dyn_bson_w_free(&w);
    return rc;
}

typedef struct {
    dyn_bson_w* w;
    dd_err* e;
    const char* s;
    uint32_t idx;
    int is_arr;
} regex_emit_ctx;

static int emit_regex_hit(void* ud, uint32_t cp_idx, size_t bs, size_t be, int ncap, const size_t* cs, const size_t* ce)
{
    regex_emit_ctx* rc = ud;
    dyn_bson_w* w = rc->w;
    int g;
    if (rc->is_arr)
        dyn_bson_w_index_key(w, DYN_BSON_DOC, rc->idx++);
    dyn_bson_w_doc_begin(w);
    dyn_bson_w_string(w, "match", 5u, rc->s + bs, be - bs);
    dyn_bson_w_int32(w, "idx", 3u, (int32_t)cp_idx);
    dyn_bson_w_sub_begin(w, DYN_BSON_ARRAY, "captures", 8u);
    for (g = 0; g < ncap; g++) {
        if (cs[g] == SIZE_MAX) {
            dyn_bson_w_index_key(w, DYN_BSON_NULL, (uint32_t)g);
        } else {
            uint8_t lb[4];
            size_t sl = ce[g] - cs[g];
            if (sl >= DYN_BSON_MAX_SIZE) {
                w->oom = 1;
                break;
            }
            dyn_bson_w_index_key(w, DYN_BSON_STRING, (uint32_t)g);
            dyn_bson_wr32(lb, (uint32_t)(sl + 1u));
            dyn_bson_w_bytes(w, lb, 4u);
            if (sl)
                dyn_bson_w_bytes(w, rc->s + cs[g], sl);
            dyn_bson_w_bytes(w, "", 1u);
        }
    }
    dyn_bson_w_sub_end(w);
    dyn_bson_w_doc_end(w);
    if (w->oom)
        return dd_fail(rc->e, DD_E_OOM, "out of memory");
    if (w->n > DD_MAX_DOC)
        return dd_fail(rc->e, DD_E_TOOLARGE, "$regex result exceeds maximum document size");
    return 0;
}

static int eval_regex_op(dd_xctx* c, const dd_xn* x, const dd_xv* av, dd_xv* out)
{
    const char* s = NULL;
    size_t n = 0;
    dd_regex tmp;
    dd_regex* re = x->re;
    int own = 0, rc = 0;
    if (is_nullish(av[0].type)) {
        if (x->op == O_REGEXMATCH)
            return put_bool(c, 0, out);
        if (x->op == O_REGEXFIND) {
            out->type = DYN_BSON_NULL;
            out->inbuf = 0;
            out->n = 0;
            return 0;
        }
        {
            static const uint8_t empty[5] = { 5, 0, 0, 0, 0 };
            return dd_xv_put(c, DYN_BSON_ARRAY, empty, sizeof empty, out);
        }
    }
    if (!str_of(c, &av[0], &s, &n))
        return dd_fail(c->e, 51104, "$regex input must be a string");
    if (!re) {
        dyn_bson_val rv = dd_xv_val(c, &av[1]);
        const char *pat = NULL, *opts = "";
        size_t plen = 0, olen = 0;
        if (rv.type == DYN_BSON_REGEX) {
            if (x->nk == 3)
                return dd_fail(c->e, 51107, "$regex: regex options specified twice");
            pat = (const char*)rv.val;
            plen = strlen(pat);
            opts = pat + plen + 1;
            olen = strlen(opts);
        } else if (rv.type == DYN_BSON_STRING) {
            pat = (const char*)rv.val + 4;
            plen = (size_t)dyn_bson_rd32(rv.val) - 1u;
            if (x->nk == 3) {
                if (!str_of(c, &av[2], &opts, &olen))
                    return dd_fail(c->e, 51106, "$regex 'options' must be a string");
            }
        } else {
            return dd_fail(c->e, 51105, "$regex 'regex' must be a string or RegExp");
        }
        memset(&tmp, 0, sizeof tmp);
        if (dd_regex_compile(&tmp, pat, plen, opts, olen, c->re_opaque, c->e) < 0)
            return -1;
        re = &tmp;
        own = 1;
    }
    if (x->op == O_REGEXMATCH) {
        int m = dd_regex_match(re, (const uint8_t*)s, n, c->re_opaque, c->e);
        if (m < 0)
            rc = -1;
        else
            rc = put_bool(c, m != 0, out);
    } else {
        dyn_bson_w w;
        regex_emit_ctx ec;
        int m;
        dyn_bson_w_init(&w);
        ec.w = &w;
        ec.e = c->e;
        ec.s = s;
        ec.idx = 0u;
        ec.is_arr = (x->op == O_REGEXFINDALL);
        if (ec.is_arr)
            dyn_bson_w_doc_begin(&w);
        m = dd_regex_find(re, (const uint8_t*)s, n, ec.is_arr, c->re_opaque, emit_regex_hit, &ec, c->e);
        if (m < 0) {
            rc = c->e->code ? -1 : dd_fail(c->e, DD_E_OOM, "out of memory");
        } else if (!ec.is_arr && m == 0) {
            out->type = DYN_BSON_NULL;
            out->inbuf = 0;
            out->n = 0;
        } else {
            if (ec.is_arr)
                dyn_bson_w_doc_end(&w);
            if (w.oom)
                rc = dd_fail(c->e, DD_E_OOM, "out of memory");
            else if (w.n > DD_MAX_DOC)
                rc = dd_fail(c->e, DD_E_TOOLARGE, "$regex result exceeds maximum document size");
            else
                rc = dd_xv_put(c, ec.is_arr ? DYN_BSON_ARRAY : DYN_BSON_DOC, w.p, (uint32_t)w.n, out);
        }
        dyn_bson_w_free(&w);
    }
    if (own)
        dd_regex_free(&tmp);
    return rc;
}

static uint32_t trim_cp_next(const uint8_t* s, size_t n, size_t* pos)
{
    size_t i = *pos;
    uint32_t c = s[i];
    if (c < 0x80u) {
        *pos = i + 1u;
        return c;
    }
    if (c >= 0xC2u && c <= 0xDFu && i + 1u < n && (s[i + 1u] & 0xC0u) == 0x80u) {
        *pos = i + 2u;
        return ((c & 0x1Fu) << 6) | (s[i + 1u] & 0x3Fu);
    }
    if (c >= 0xE0u && c <= 0xEFu && i + 2u < n && (s[i + 1u] & 0xC0u) == 0x80u
        && (s[i + 2u] & 0xC0u) == 0x80u) {
        uint32_t v = ((c & 0x0Fu) << 12) | ((uint32_t)(s[i + 1u] & 0x3Fu) << 6) | (s[i + 2u] & 0x3Fu);
        if (v >= 0x800u && !(v >= 0xD800u && v <= 0xDFFFu)) {
            *pos = i + 3u;
            return v;
        }
    }
    if (c >= 0xF0u && c <= 0xF4u && i + 3u < n && (s[i + 1u] & 0xC0u) == 0x80u
        && (s[i + 2u] & 0xC0u) == 0x80u && (s[i + 3u] & 0xC0u) == 0x80u) {
        uint32_t v = ((c & 0x07u) << 18) | ((uint32_t)(s[i + 1u] & 0x3Fu) << 12)
            | ((uint32_t)(s[i + 2u] & 0x3Fu) << 6) | (s[i + 3u] & 0x3Fu);
        if (v >= 0x10000u && v <= 0x10FFFFu) {
            *pos = i + 4u;
            return v;
        }
    }
    *pos = i + 1u;
    return 0xFFFDu;
}

static uint32_t trim_cp_prev(const uint8_t* s, size_t lo, size_t* end)
{
    size_t e = *end, st = e - 1u, p;
    uint32_t cp;
    if (s[st] < 0x80u) {
        *end = st;
        return s[st];
    }
    while (st > lo && (e - st) < 4u && (s[st] & 0xC0u) == 0x80u)
        st--;
    p = st;
    cp = trim_cp_next(s, e, &p);
    if (p == e) {
        *end = st;
        return cp;
    }
    *end = e - 1u;
    return 0xFFFDu;
}

static int u32_cp_cmp(const void* a, const void* b)
{
    uint32_t x, y;
    memcpy(&x, a, sizeof x);
    memcpy(&y, b, sizeof y);
    return x < y ? -1 : x > y ? 1 : 0;
}

static int cp_in_set(const uint32_t* set, size_t nset, uint32_t cp, int sorted)
{
    size_t lo = 0u, hi = nset;
    if (!sorted) {
        size_t i;
        for (i = 0u; i < nset; i++)
            if (set[i] == cp)
                return 1;
        return 0;
    }
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (set[mid] < cp)
            lo = mid + 1u;
        else if (set[mid] > cp)
            hi = mid;
        else
            return 1;
    }
    return 0;
}

static int put_xv_slice(dd_xctx* c, const dd_xv* iv, size_t a0, size_t len, dd_xv* out)
{
    const char* s;
    /* Reserve before reading iv->inbuf so dyn_bson_w_bytes cannot realloc past s. */
    if (!dyn_bson_w_reserve(&c->buf, len + 5u))
        return dd_fail(c->e, DD_E_OOM, "out of memory evaluating an expression");
    s = (const char*)dd_xv_val(c, iv).val + 4u;
    return put_str(c, s + a0, len, out);
}

static int eval_trim_chars(dd_xctx* c, uint8_t op, const dd_xv* iv, const dd_xv* cv, dd_xv* out)
{
    const char *s = NULL, *cs = NULL;
    size_t n = 0u, cn = 0u, a0 = 0u, b0, i;
    uint8_t hi = 0u;
    if (is_nullish(cv->type))
        return put_null(c, out);
    if (!str_of(c, cv, &cs, &cn)) {
        const char* wn = op == O_LTRIM ? "$ltrim" : op == O_RTRIM ? "$rtrim" : "$trim";
        return dd_fail(c->e, 50700, "%s requires its chars to be a string", wn);
    }
    (void)str_of(c, iv, &s, &n);
    b0 = n;
    if (cn == 0u || n == 0u)
        return put_xv_slice(c, iv, 0u, n, out);
    for (i = 0u; i < cn; i++)
        hi |= (uint8_t)cs[i];
    if ((hi & 0x80u) == 0u) {
        uint64_t mask[4] = { 0u, 0u, 0u, 0u };
        for (i = 0u; i < cn; i++) {
            uint8_t b = (uint8_t)cs[i];
            mask[b >> 6] |= UINT64_C(1) << (b & 63u);
        }
        if (op != O_RTRIM)
            while (a0 < b0 && ((mask[(uint8_t)s[a0] >> 6] >> ((uint8_t)s[a0] & 63u)) & 1u))
                a0++;
        if (op != O_LTRIM)
            while (b0 > a0 && ((mask[(uint8_t)s[b0 - 1u] >> 6] >> ((uint8_t)s[b0 - 1u] & 63u)) & 1u))
                b0--;
        return put_xv_slice(c, iv, a0, b0 - a0, out);
    }
    {
        uint32_t stk[32];
        uint32_t* set = stk;
        size_t nset = 0u, pos = 0u;
        int sorted = 0, rc;
        if (cn > 32u) {
            if (cn > SIZE_MAX / sizeof *set)
                return dd_fail(c->e, DD_E_OOM, "out of memory");
            set = malloc(cn * sizeof *set);
            if (!set)
                return dd_fail(c->e, DD_E_OOM, "out of memory");
        }
        while (pos < cn)
            set[nset++] = trim_cp_next((const uint8_t*)cs, cn, &pos);
        if (nset > 32u) {
            qsort(set, nset, sizeof *set, u32_cp_cmp);
            sorted = 1;
        }
        if (op != O_RTRIM) {
            while (a0 < b0) {
                size_t nxt = a0;
                uint32_t cp = trim_cp_next((const uint8_t*)s, b0, &nxt);
                if (!cp_in_set(set, nset, cp, sorted))
                    break;
                a0 = nxt;
            }
        }
        if (op != O_LTRIM) {
            while (b0 > a0) {
                size_t prv = b0;
                uint32_t cp = trim_cp_prev((const uint8_t*)s, a0, &prv);
                if (!cp_in_set(set, nset, cp, sorted))
                    break;
                b0 = prv;
            }
        }
        rc = put_xv_slice(c, iv, a0, b0 - a0, out);
        if (set != stk)
            free(set);
        return rc;
    }
}

static int eval_array_to_obj(dd_xctx* c, const dd_xv* av0, dd_xv* out)
{
    typedef struct {
        const char* ks;
        size_t kn;
        dyn_bson_val vv;
        uint8_t keep;
    } a2o_ent;
    dyn_bson_val a = dd_xv_val(c, av0);
    dyn_bson_iter it;
    dyn_bson_w w;
    a2o_ent ent_stk[32], *ent = ent_stk;
    size_t n = 0u, cap = 32u, j, k;
    int rc = 0;
    if (is_nullish(a.type))
        return put_null(c, out);
    if (a.type != DYN_BSON_ARRAY)
        return dd_fail(c->e, 40391, "$arrayToObject requires an array input, found: %s", type_alias(a.type));
    dyn_bson_w_init(&w);
    dyn_bson_iter_init(&it, a.val, a.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        dyn_bson_val el = dyn_bson_iter_val(&it), kv = { 0 }, vv = { 0 };
        const char* ks;
        size_t kn;
        if (el.type == DYN_BSON_DOC) {
            dyn_bson_iter di;
            size_t nfld = 0;
            dyn_bson_iter_init(&di, el.val, el.vlen);
            while (dyn_bson_iter_next(&di) > 0) {
                nfld++;
                if (di.klen == 1 && di.key[0] == 'k')
                    kv = dyn_bson_iter_val(&di);
                else if (di.klen == 1 && di.key[0] == 'v')
                    vv = dyn_bson_iter_val(&di);
                else {
                    rc = dd_fail(c->e, 40392, "$arrayToObject element must only contain 'k' and 'v' fields");
                    goto a2o_done;
                }
            }
            if (nfld != 2u) {
                rc = dd_fail(c->e, 40392, "$arrayToObject element must have 'k' and 'v' fields");
                goto a2o_done;
            }
        } else if (el.type == DYN_BSON_ARRAY) {
            dyn_bson_iter ei;
            dyn_bson_iter_init(&ei, el.val, el.vlen);
            if (dyn_bson_iter_next(&ei) <= 0) {
                rc = dd_fail(c->e, 40392, "$arrayToObject tuple element must have length 2");
                goto a2o_done;
            }
            kv = dyn_bson_iter_val(&ei);
            if (dyn_bson_iter_next(&ei) <= 0) {
                rc = dd_fail(c->e, 40392, "$arrayToObject tuple element must have length 2");
                goto a2o_done;
            }
            vv = dyn_bson_iter_val(&ei);
            if (dyn_bson_iter_next(&ei) > 0) {
                rc = dd_fail(c->e, 40392, "$arrayToObject tuple element must have length 2");
                goto a2o_done;
            }
        } else {
            rc = dd_fail(c->e, 40392, "$arrayToObject elements must be objects or 2-element arrays");
            goto a2o_done;
        }
        if (kv.type != DYN_BSON_STRING) {
            rc = dd_fail(c->e, 40393, "$arrayToObject key must be a string");
            goto a2o_done;
        }
        ks = (const char*)kv.val + 4;
        kn = (size_t)dyn_bson_rd32(kv.val) - 1u;
        if (memchr(ks, 0, kn)) {
            rc = dd_fail(c->e, 40393, "$arrayToObject key cannot contain NUL byte");
            goto a2o_done;
        }
        if (n == cap) {
            size_t nc;
            a2o_ent* ne;
            if (cap > SIZE_MAX / 2u / sizeof *ne) {
                rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                goto a2o_done;
            }
            nc = cap * 2u;
            ne = ent == ent_stk ? malloc(nc * sizeof *ne) : realloc(ent, nc * sizeof *ne);
            if (!ne) {
                rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                goto a2o_done;
            }
            if (ent == ent_stk)
                memcpy(ne, ent_stk, n * sizeof *ne);
            ent = ne;
            cap = nc;
        }
        ent[n].ks = ks;
        ent[n].kn = kn;
        ent[n].vv = vv;
        ent[n].keep = 1u;
        n++;
    }
    if (n <= 16u) {
        for (j = n; j > 0u; j--) {
            if (!ent[j - 1u].keep)
                continue;
            for (k = 0u; k < j - 1u; k++) {
                if (ent[k].keep && ent[k].kn == ent[j - 1u].kn
                    && memcmp(ent[k].ks, ent[j - 1u].ks, ent[k].kn) == 0)
                    ent[k].keep = 0u;
            }
        }
    } else {
        dd_kmap* seen = &c->kmap[0];
        dd_kmap_clear(seen);
        for (j = n; j > 0u; j--) {
            uint32_t dummy;
            int r = dd_kmap_put(seen, (const uint8_t*)ent[j - 1u].ks, ent[j - 1u].kn, 1u, &dummy);
            if (r < 0) {
                rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                goto a2o_done;
            }
            if (r != 0)
                ent[j - 1u].keep = 0u;
        }
    }
    dyn_bson_w_doc_begin(&w);
    for (j = 0u; j < n && !w.oom; j++) {
        if (ent[j].keep)
            dyn_bson_w_value(&w, ent[j].ks, ent[j].kn, ent[j].vv);
    }
    dyn_bson_w_doc_end(&w);
    rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory")
        : dd_xv_put(c, DYN_BSON_DOC, w.p, (uint32_t)w.n, out);
a2o_done:
    if (ent != ent_stk)
        free(ent);
    dyn_bson_w_free(&w);
    return rc;
}

static int eval_op(const dd_xn* x, dd_xctx* c, dd_xv* out)
{
    dd_xv avs[8];
    dd_xv* av = x->nk <= 8 ? avs : malloc((size_t)x->nk * sizeof *av);
    uint32_t i;
    int rc = 0;
    if (!av)
        return dd_fail(c->e, DD_E_OOM, "out of memory");
    switch (x->op) {
    case O_COND: {
        dd_xv t;
        if (dd_expr_eval(x->k[0], c, &t) < 0)
            goto fail;
        rc = dd_expr_eval(x->k[dd_xv_truthy(c, &t) ? 1 : 2], c, out);
        goto done;
    }
    case O_IFNULL:
        for (i = 0; i < x->nk; i++) {
            if (dd_expr_eval(x->k[i], c, out) < 0)
                goto fail;
            if (!is_nullish(out->type))
                goto done;
        }
        goto done;
    case O_AND:
    case O_OR: {
        int want = x->op == O_OR;
        for (i = 0; i < x->nk; i++) {
            dd_xv t;
            if (dd_expr_eval(x->k[i], c, &t) < 0)
                goto fail;
            if (dd_xv_truthy(c, &t) == want) {
                rc = put_bool(c, want, out);
                goto done;
            }
        }
        rc = put_bool(c, !want, out);
        goto done;
    }
    default:
        break;
    }
    if (eval_args(x, c, av) < 0)
        goto fail;
    switch (x->op) {
    case O_ADD:
    case O_MUL: {
        int any_double = 0, any_long = 0, overflow = 0, date_at = -1;
        int64_t isum = x->op == O_MUL ? 1 : 0;
        double dsum = x->op == O_MUL ? 1 : 0;
        for (i = 0; i < x->nk; i++) {
            dyn_bson_val v = dd_xv_val(c, &av[i]);
            if (is_nullish(v.type)) {
                rc = put_null(c, out);
                goto done;
            }
            if (v.type == DYN_BSON_DATE && x->op == O_ADD && date_at < 0) {
                date_at = (int)i;
                isum += (int64_t)dyn_bson_rd64(v.val);
                dsum += (double)(int64_t)dyn_bson_rd64(v.val);
                continue;
            }
            if (!dyn_bson_is_number(v.type)) {
                rc = dd_fail(c->e, 16554, "%s only supports numeric or date types, not %s", x->op == O_ADD ? "$add" : "$multiply",
                    type_alias(v.type));
                goto done;
            }
            if (v.type == DYN_BSON_DOUBLE || v.type == DYN_BSON_DEC128)
                any_double = 1;
            if (v.type == DYN_BSON_INT64)
                any_long = 1;
            if (x->op == O_ADD) {
                dsum += dyn_bson_num_f64(v);
                if (!any_double && __builtin_add_overflow(isum, as_i64(v), &isum))
                    overflow = 1;
            } else {
                dsum *= dyn_bson_num_f64(v);
                if (!any_double && __builtin_mul_overflow(isum, as_i64(v), &isum))
                    overflow = 1;
            }
        }
        if (date_at >= 0)
            rc = put_date(c, any_double ? (int64_t)llround(dsum) : isum, out);
        else
            rc = num_result(c, any_double, any_long, overflow, isum, dsum, out);
        break;
    }
    case O_SUB: {
        dyn_bson_val a = dd_xv_val(c, &av[0]), b = dd_xv_val(c, &av[1]);
        if (is_nullish(a.type) || is_nullish(b.type)) {
            rc = put_null(c, out);
            break;
        }
        if (a.type == DYN_BSON_DATE && b.type == DYN_BSON_DATE) {
            rc = put_i64_exact(c, (int64_t)dyn_bson_rd64(a.val) - (int64_t)dyn_bson_rd64(b.val), out);
            break;
        }
        if (a.type == DYN_BSON_DATE && dyn_bson_is_number(b.type)) {
            rc = put_date(c, (int64_t)dyn_bson_rd64(a.val) - (int64_t)llround(dyn_bson_num_f64(b)), out);
            break;
        }
        if (!dyn_bson_is_number(a.type) || !dyn_bson_is_number(b.type)) {
            rc = dd_fail(c->e, 16556, "can't $subtract %s from %s", type_alias(b.type), type_alias(a.type));
            break;
        }
        if (a.type == DYN_BSON_DOUBLE || b.type == DYN_BSON_DOUBLE || a.type == DYN_BSON_DEC128 || b.type == DYN_BSON_DEC128)
            rc = put_f64(c, dyn_bson_num_f64(a) - dyn_bson_num_f64(b), out);
        else {
            int64_t r;
            if (__builtin_sub_overflow(as_i64(a), as_i64(b), &r))
                rc = put_f64(c, dyn_bson_num_f64(a) - dyn_bson_num_f64(b), out);
            else
                rc = num_result(c, 0, a.type == DYN_BSON_INT64 || b.type == DYN_BSON_INT64, 0, r, 0, out);
        }
        break;
    }
    case O_DIV:
    case O_MOD:
    case O_POW: {
        dyn_bson_val a = dd_xv_val(c, &av[0]), b = dd_xv_val(c, &av[1]);
        if (is_nullish(a.type) || is_nullish(b.type)) {
            rc = put_null(c, out);
            break;
        }
        if (!dyn_bson_is_number(a.type) || !dyn_bson_is_number(b.type)) {
            rc = dd_fail(c->e, 16609, "%s only supports numeric types", x->op == O_DIV ? "$divide" : x->op == O_MOD ? "$mod"
                                                                                                                    : "$pow");
            break;
        }
        if (x->op != O_POW && dyn_bson_num_f64(b) == 0) {
            rc = dd_fail(c->e, 16608, "can't %s by zero", x->op == O_DIV ? "$divide" : "$mod");
            break;
        }
        if (x->op == O_DIV)
            rc = put_f64(c, dyn_bson_num_f64(a) / dyn_bson_num_f64(b), out);
        else if (x->op == O_POW)
            rc = put_f64(c, pow(dyn_bson_num_f64(a), dyn_bson_num_f64(b)), out);
        else if (a.type == DYN_BSON_DOUBLE || b.type == DYN_BSON_DOUBLE)
            rc = put_f64(c, fmod(dyn_bson_num_f64(a), dyn_bson_num_f64(b)), out);
        else if (as_i64(b) == -1)
            rc = put_i64(c, 0, out);
        else
            rc = num_result(c, 0, a.type == DYN_BSON_INT64 || b.type == DYN_BSON_INT64, 0, as_i64(a) % as_i64(b), 0, out);
        break;
    }
    case O_ABS:
    case O_CEIL:
    case O_FLOOR:
    case O_ROUND:
    case O_SQRT: {
        dyn_bson_val a = dd_xv_val(c, &av[0]);
        double d;
        if (is_nullish(a.type)) {
            rc = put_null(c, out);
            break;
        }
        if (!dyn_bson_is_number(a.type)) {
            rc = dd_fail(c->e, 28765, "this math operator only supports numeric types, not %s", type_alias(a.type));
            break;
        }
        if (a.type != DYN_BSON_DOUBLE && a.type != DYN_BSON_DEC128 && x->op != O_SQRT) {
            int64_t v = as_i64(a);
            rc = x->op == O_ABS ? (v == INT64_MIN ? put_f64(c, 9223372036854775808.0, out)
                                                  : num_result(c, 0, a.type == DYN_BSON_INT64, 0, v < 0 ? -v : v, 0, out))
                                : num_result(c, 0, a.type == DYN_BSON_INT64, 0, v, 0, out);
            break;
        }
        d = dyn_bson_num_f64(a);
        if (x->op == O_ABS)
            d = fabs(d);
        else if (x->op == O_CEIL)
            d = ceil(d);
        else if (x->op == O_FLOOR)
            d = floor(d);
        else if (x->op == O_SQRT)
            d = sqrt(d);
        else {
            int64_t places = x->nk > 1 ? as_i64(dd_xv_val(c, &av[1])) : 0;
            double f = pow(10.0, (double)places), y = d * f, r = nearbyint(y);
            d = r / f;
        }
        rc = put_f64(c, d, out);
        break;
    }
    case O_EQ:
    case O_NE:
    case O_GT:
    case O_GTE:
    case O_LT:
    case O_LTE:
    case O_CMP: {
        int r = xcmp(c, &av[0], &av[1]);
        if (x->op == O_CMP)
            rc = put_i32(c, r < 0 ? -1 : r > 0 ? 1
                                               : 0,
                out);
        else
            rc = put_bool(c,
                x->op == O_EQ        ? r == 0
                    : x->op == O_NE  ? r != 0
                    : x->op == O_GT  ? r > 0
                    : x->op == O_GTE ? r >= 0
                    : x->op == O_LT  ? r < 0
                                     : r <= 0,
                out);
        break;
    }
    case O_NOT:
        rc = put_bool(c, !dd_xv_truthy(c, &av[0]), out);
        break;
    case O_CONCAT: {
        dyn_bson_w w;
        dyn_bson_w_init(&w);
        for (i = 0; i < x->nk; i++) {
            const char* s;
            size_t n;
            if (is_nullish(av[i].type)) {
                dyn_bson_w_free(&w);
                rc = put_null(c, out);
                goto done;
            }
            if (!str_of(c, &av[i], &s, &n)) {
                dyn_bson_w_free(&w);
                rc = dd_fail(c->e, 16702, "$concat only supports strings, not %s", type_alias(av[i].type));
                goto done;
            }
            dyn_bson_w_bytes(&w, s, n);
        }
        rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory") : put_str(c, w.p ? (const char*)w.p : "", w.n, out);
        dyn_bson_w_free(&w);
        break;
    }
    case O_TOLOWER:
    case O_TOUPPER:
    case O_TRIM:
    case O_LTRIM:
    case O_RTRIM:
    case O_TOSTRING: {
        const char* s;
        size_t n, j;
        char* t;
        char num[64];
        dyn_bson_val a = dd_xv_val(c, &av[0]);
        if (is_nullish(a.type)) {
            int keep_null = x->op == O_TOSTRING || x->op == O_TRIM
                || x->op == O_LTRIM || x->op == O_RTRIM;
            rc = keep_null ? put_null(c, out) : put_str(c, "", 0, out);
            break;
        }
        if (!str_of(c, &av[0], &s, &n)) {
            if (dyn_bson_is_number(a.type) || a.type == DYN_BSON_BOOL || a.type == DYN_BSON_DATE || a.type == DYN_BSON_OID) {
                if (a.type == DYN_BSON_INT32 || a.type == DYN_BSON_INT64)
                    n = (size_t)snprintf(num, sizeof num, "%lld", (long long)as_i64(a));
                else if (a.type == DYN_BSON_BOOL)
                    n = (size_t)snprintf(num, sizeof num, "%s", a.val[0] ? "true" : "false");
                else if (a.type == DYN_BSON_OID) {
                    static const char hx[] = "0123456789abcdef";
                    for (j = 0; j < 12; j++) {
                        num[2 * j] = hx[a.val[j] >> 4];
                        num[2 * j + 1] = hx[a.val[j] & 15];
                    }
                    n = 24;
                } else if (a.type == DYN_BSON_DATE) {
                    int64_t ms = (int64_t)dyn_bson_rd64(a.val), p[7];
                    int op;
                    for (op = O_YEAR; op <= O_MILLI; op++)
                        date_part(op, ms, &p[op - O_YEAR]);
                    n = (size_t)snprintf(num, sizeof num, "%04lld-%02lld-%02lldT%02lld:%02lld:%02lld.%03lldZ", (long long)p[0],
                        (long long)p[1], (long long)p[2], (long long)p[3], (long long)p[4], (long long)p[5], (long long)p[6]);
                } else
                    n = (size_t)snprintf(num, sizeof num, "%.17g", dyn_bson_num_f64(a));
                if (x->op == O_TOSTRING || x->op == O_TOLOWER || x->op == O_TOUPPER) {
                    s = num;
                } else {
                    const char* wn = x->op == O_LTRIM ? "$ltrim"
                        : x->op == O_RTRIM ? "$rtrim" : "$trim";
                    rc = dd_fail(c->e, 50699, "%s requires its input to be a string", wn);
                    break;
                }
            } else if (x->op == O_TRIM || x->op == O_LTRIM || x->op == O_RTRIM) {
                const char* wn = x->op == O_LTRIM ? "$ltrim"
                    : x->op == O_RTRIM ? "$rtrim" : "$trim";
                rc = dd_fail(c->e, 50699, "%s requires its input to be a string", wn);
                break;
            } else {
                rc = dd_fail(c->e, 16007, "can't convert %s to a string", type_alias(a.type));
                break;
            }
        }
        if (x->op == O_TOSTRING) {
            rc = put_str(c, s, n, out);
            break;
        }
        if (x->op == O_TRIM || x->op == O_LTRIM || x->op == O_RTRIM) {
            size_t a0 = 0, b0 = n;
            if (x->nk == 2u) {
                rc = eval_trim_chars(c, x->op, &av[0], &av[1], out);
                break;
            }
            if (x->op != O_RTRIM)
                while (a0 < b0 && (s[a0] == ' ' || s[a0] == '\t' || s[a0] == '\n'
                    || s[a0] == '\r' || s[a0] == '\v' || s[a0] == '\f' || s[a0] == 0))
                    a0++;
            if (x->op != O_LTRIM)
                while (b0 > a0 && (s[b0 - 1] == ' ' || s[b0 - 1] == '\t' || s[b0 - 1] == '\n'
                    || s[b0 - 1] == '\r' || s[b0 - 1] == '\v' || s[b0 - 1] == '\f' || s[b0 - 1] == 0))
                    b0--;
            rc = put_xv_slice(c, &av[0], a0, b0 - a0, out);
            break;
        }
        t = malloc(n + 1);
        if (!t) {
            rc = dd_fail(c->e, DD_E_OOM, "out of memory");
            break;
        }
        for (j = 0; j < n; j++) {
            char ch = s[j];
            if (x->op == O_TOLOWER && ch >= 'A' && ch <= 'Z')
                ch = (char)(ch + 32);
            if (x->op == O_TOUPPER && ch >= 'a' && ch <= 'z')
                ch = (char)(ch - 32);
            t[j] = ch;
        }
        rc = put_str(c, t, n, out);
        free(t);
        break;
    }
    case O_SUBSTR: {
        const char* s;
        size_t n, a0, b0;
        int64_t st = as_i64(dd_xv_val(c, &av[1])), ln = as_i64(dd_xv_val(c, &av[2]));
        if (is_nullish(av[0].type)) {
            rc = put_str(c, "", 0, out);
            break;
        }
        if (!str_of(c, &av[0], &s, &n) || !dyn_bson_is_number(av[1].type) || !dyn_bson_is_number(av[2].type)) {
            rc = dd_fail(c->e, 34450, "$substrCP needs a string and two integers");
            break;
        }
        if (st < 0 || ln < 0) {
            rc = dd_fail(c->e, 34455, "$substrCP: starting index and length must be non-negative");
            break;
        }
        utf8_cp_offset(s, n, st, &a0);
        utf8_cp_offset(s + a0, n - a0, ln, &b0);
        rc = put_str(c, s + a0, b0, out);
        break;
    }
    case O_STRLEN: {
        const char* s;
        size_t n, j;
        int64_t k = 0;
        if (!str_of(c, &av[0], &s, &n)) {
            rc = dd_fail(c->e, 34471, "$strLenCP requires a string argument, found: %s", type_alias(av[0].type));
            break;
        }
        for (j = 0; j < n; j++)
            if (((unsigned char)s[j] & 0xC0) != 0x80)
                k++;
        rc = put_i64(c, k, out);
        break;
    }
    case O_SPLIT: {
        const char *s, *d;
        size_t n, dn, j, start = 0;
        dyn_bson_w w;
        uint32_t idx = 0;
        if (is_nullish(av[0].type)) {
            rc = put_null(c, out);
            break;
        }
        if (!str_of(c, &av[0], &s, &n) || !str_of(c, &av[1], &d, &dn) || dn == 0) {
            rc = dd_fail(c->e, 40085, "$split needs a string and a non-empty string delimiter");
            break;
        }
        dyn_bson_w_init(&w);
        dyn_bson_w_doc_begin(&w);
        for (j = 0; j + dn <= n;) {
            if (memcmp(s + j, d, dn) == 0) {
                char kb[12];
                int kl = (int)dyn_bson_u32_key(kb, idx++);
                dyn_bson_w_string(&w, kb, (size_t)kl, s + start, j - start);
                j += dn;
                start = j;
            } else {
                j++;
            }
        }
        {
            char kb[12];
            int kl = (int)dyn_bson_u32_key(kb, idx);
            dyn_bson_w_string(&w, kb, (size_t)kl, s + start, n - start);
        }
        dyn_bson_w_doc_end(&w);
        rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory") : dd_xv_put(c, DYN_BSON_ARRAY, w.p, (uint32_t)w.n, out);
        dyn_bson_w_free(&w);
        break;
    }
    case O_SIZE:
    case O_FIRST:
    case O_LAST:
    case O_ISARRAY: {
        dyn_bson_val a = dd_xv_val(c, &av[0]);
        if (x->op == O_ISARRAY) {
            rc = put_bool(c, a.type == DYN_BSON_ARRAY, out);
            break;
        }
        if (a.type != DYN_BSON_ARRAY) {
            if ((x->op == O_FIRST || x->op == O_LAST) && is_nullish(a.type)) {
                rc = put_null(c, out);
                break;
            }
            rc = dd_fail(c->e, 17124, "The argument to %s must be an array but was of type: %s",
                x->op == O_SIZE ? "$size" : x->op == O_FIRST ? "$first"
                                                             : "$last",
                type_alias(a.type));
            break;
        }
        if (x->op == O_SIZE) {
            rc = put_i32(c, arr_count(a), out);
        } else {
            dyn_bson_iter it;
            dyn_bson_val last = { 0, NULL, 0 };
            int got = 0;
            dyn_bson_iter_init(&it, a.val, a.vlen);
            while (dyn_bson_iter_next(&it) > 0) {
                last = dyn_bson_iter_val(&it);
                got = 1;
                if (x->op == O_FIRST)
                    break;
            }
            if (got) {
                dd_xv base = av[0];
                xv_ext(out, last);
                if (base.inbuf) {
                    out->inbuf = 1;
                    out->off = (uint32_t)(last.val - c->buf.p);
                }
            } else {
                out->type = 0;
            }
        }
        break;
    }
    case O_ELEMAT: {
        dyn_bson_val a = dd_xv_val(c, &av[0]), b = dd_xv_val(c, &av[1]);
        int64_t k, cnt;
        dyn_bson_iter it;
        if (is_nullish(a.type) || is_nullish(b.type)) {
            rc = put_null(c, out);
            break;
        }
        if (a.type != DYN_BSON_ARRAY || !dyn_bson_is_number(b.type)) {
            rc = dd_fail(c->e, 28689, "$arrayElemAt needs an array and an integer index");
            break;
        }
        cnt = arr_count(a);
        k = as_i64(b);
        if (k < 0)
            k += cnt;
        out->type = 0;
        if (k < 0 || k >= cnt)
            break;
        dyn_bson_iter_init(&it, a.val, a.vlen);
        while (dyn_bson_iter_next(&it) > 0 && k-- > 0) {
        }
        {
            dyn_bson_val el = dyn_bson_iter_val(&it);
            xv_ext(out, el);
            if (av[0].inbuf) {
                out->inbuf = 1;
                out->off = (uint32_t)(el.val - c->buf.p);
            }
        }
        break;
    }
    case O_IN: {
        dyn_bson_val a = dd_xv_val(c, &av[0]), b = dd_xv_val(c, &av[1]);
        dyn_bson_iter it;
        int found = 0;
        if (b.type != DYN_BSON_ARRAY) {
            rc = dd_fail(c->e, 40081, "$in requires an array as a second argument, found: %s", type_alias(b.type));
            break;
        }
        if (a.type == 0)
            a.type = DYN_BSON_UNDEFINED;
        dyn_bson_iter_init(&it, b.val, b.vlen);
        while (!found && dyn_bson_iter_next(&it) > 0)
            found = dyn_bson_cmp(a, dyn_bson_iter_val(&it)) == 0;
        rc = put_bool(c, found, out);
        break;
    }
    case O_CONCATARR:
    case O_SLICE: {
        dyn_bson_w w;
        uint32_t idx = 0;
        dyn_bson_w_init(&w);
        dyn_bson_w_doc_begin(&w);
        if (x->op == O_CONCATARR) {
            for (i = 0; i < x->nk; i++) {
                dyn_bson_val a = dd_xv_val(c, &av[i]);
                dyn_bson_iter it;
                if (is_nullish(a.type)) {
                    dyn_bson_w_free(&w);
                    rc = put_null(c, out);
                    goto done;
                }
                if (a.type != DYN_BSON_ARRAY) {
                    dyn_bson_w_free(&w);
                    rc = dd_fail(c->e, 28664, "$concatArrays only supports arrays, not %s", type_alias(a.type));
                    goto done;
                }
                dyn_bson_iter_init(&it, a.val, a.vlen);
                while (dyn_bson_iter_next(&it) > 0) {
                    dyn_bson_val el = dyn_bson_iter_val(&it);
                    dyn_bson_w_index_key(&w, el.type, idx++);
                    dyn_bson_w_bytes(&w, el.val, el.vlen);
                }
            }
        } else {
            dyn_bson_val a = dd_xv_val(c, &av[0]);
            int64_t cnt, from, num, k = 0;
            dyn_bson_iter it;
            if (is_nullish(a.type)) {
                dyn_bson_w_free(&w);
                rc = put_null(c, out);
                goto done;
            }
            if (a.type != DYN_BSON_ARRAY) {
                dyn_bson_w_free(&w);
                rc = dd_fail(c->e, 28724, "First argument to $slice must be an array, but is of type: %s", type_alias(a.type));
                goto done;
            }
            cnt = arr_count(a);
            if (x->nk == 2) {
                num = as_i64(dd_xv_val(c, &av[1]));
                from = num >= 0 ? 0 : (cnt + num < 0 ? 0 : cnt + num);
                num = num >= 0 ? num : -num;
            } else {
                from = as_i64(dd_xv_val(c, &av[1]));
                num = as_i64(dd_xv_val(c, &av[2]));
                if (from < 0)
                    from = cnt + from < 0 ? 0 : cnt + from;
                if (num <= 0) {
                    dyn_bson_w_free(&w);
                    rc = dd_fail(c->e, 28729, "Third argument to $slice must be positive");
                    goto done;
                }
            }
            dyn_bson_iter_init(&it, a.val, a.vlen);
            while (dyn_bson_iter_next(&it) > 0) {
                if (k >= from && k < from + num) {
                    dyn_bson_val el = dyn_bson_iter_val(&it);
                    dyn_bson_w_index_key(&w, el.type, idx++);
                    dyn_bson_w_bytes(&w, el.val, el.vlen);
                }
                k++;
            }
        }
        dyn_bson_w_doc_end(&w);
        rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory") : dd_xv_put(c, DYN_BSON_ARRAY, w.p, (uint32_t)w.n, out);
        dyn_bson_w_free(&w);
        break;
    }
    case O_TYPE: {
        const char* t = type_alias(av[0].type);
        rc = put_str(c, t, strlen(t), out);
        break;
    }
    case O_TOINT:
    case O_TOLONG:
    case O_TODOUBLE:
    case O_TOBOOL: {
        dyn_bson_val a = dd_xv_val(c, &av[0]);
        if (is_nullish(a.type)) {
            rc = put_null(c, out);
            break;
        }
        if (x->op == O_TOBOOL) {
            rc = put_bool(c, dd_xv_truthy(c, &av[0]), out);
            break;
        }
        if (a.type == DYN_BSON_STRING) {
            const char* s = (const char*)a.val + 4;
            char* end;
            double d = strtod(s, &end);
            if (end == s || *end) {
                rc = dd_fail(c->e, 241, "Failed to parse number '%s' in $convert", s);
                break;
            }
            rc = x->op == O_TODOUBLE ? put_f64(c, d, out) : x->op == O_TOINT ? put_i32(c, (int32_t)d, out)
                                                                             : put_i64_exact(c, (int64_t)d, out);
            break;
        }
        if (a.type == DYN_BSON_BOOL || dyn_bson_is_number(a.type) || a.type == DYN_BSON_DATE) {
            double d = a.type == DYN_BSON_BOOL ? (double)a.val[0] : a.type == DYN_BSON_DATE ? (double)(int64_t)dyn_bson_rd64(a.val)
                                                                                            : dyn_bson_num_f64(a);
            if (x->op == O_TODOUBLE)
                rc = put_f64(c, d, out);
            else if (d != d || d >= 9.3e18 || d <= -9.3e18 || (x->op == O_TOINT && (d >= 2147483648.0 || d < -2147483648.0)))
                rc = dd_fail(c->e, 241, "Conversion would overflow target type in $convert");
            else if (x->op == O_TOINT)
                rc = put_i32(c, (int32_t)d, out);
            else
                rc = put_i64_exact(c, a.type == DYN_BSON_INT64 || a.type == DYN_BSON_DATE ? (int64_t)dyn_bson_rd64(a.val) : (int64_t)d, out);
            break;
        }
        rc = dd_fail(c->e, 241, "Unsupported conversion from %s in $convert", type_alias(a.type));
        break;
    }
    case O_YEAR:
    case O_MONTH:
    case O_DAY:
    case O_HOUR:
    case O_MINUTE:
    case O_SECOND:
    case O_MILLI:
    case O_DOW:
    case O_DOY: {
        dyn_bson_val a = dd_xv_val(c, &av[0]);
        int64_t r;
        if (is_nullish(a.type)) {
            rc = put_null(c, out);
            break;
        }
        if (a.type != DYN_BSON_DATE && a.type != DYN_BSON_OID && a.type != DYN_BSON_TIMESTAMP) {
            rc = dd_fail(c->e, 16006, "can't convert from BSON type %s to Date", type_alias(a.type));
            break;
        }
        date_part(x->op,
            a.type == DYN_BSON_DATE      ? (int64_t)dyn_bson_rd64(a.val)
                : a.type == DYN_BSON_OID ? (int64_t)(((uint32_t)a.val[0] << 24) | ((uint32_t)a.val[1] << 16) | ((uint32_t)a.val[2] << 8) | a.val[3]) * 1000
                                         : (int64_t)dyn_bson_rd32(a.val + 4) * 1000,
            &r);
        rc = put_i32(c, (int32_t)r, out);
        break;
    }
    case O_SUMA:
    case O_AVGA:
    case O_MINA:
    case O_MAXA: {
        int any_double = 0, any_long = 0, overflow = 0, cnt = 0, best = -1;
        int64_t isum = 0;
        double dsum = 0;
        dd_xv* items = av;
        uint32_t nitems = x->nk, j;
        dd_xv* tmp = NULL;
        if (x->nk == 1 && av[0].type == DYN_BSON_ARRAY) {
            dyn_bson_val a = dd_xv_val(c, &av[0]);
            dyn_bson_iter it;
            nitems = (uint32_t)arr_count(a);
            tmp = malloc((size_t)(nitems ? nitems : 1) * sizeof *tmp);
            if (!tmp) {
                rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                break;
            }
            j = 0;
            dyn_bson_iter_init(&it, a.val, a.vlen);
            while (dyn_bson_iter_next(&it) > 0) {
                dyn_bson_val el = dyn_bson_iter_val(&it);
                xv_ext(&tmp[j], el);
                if (av[0].inbuf) {
                    tmp[j].inbuf = 1;
                    tmp[j].off = (uint32_t)(el.val - c->buf.p);
                }
                j++;
            }
            items = tmp;
        }
        for (j = 0; j < nitems; j++) {
            dyn_bson_val v = dd_xv_val(c, &items[j]);
            if (x->op == O_MINA || x->op == O_MAXA) {
                if (is_nullish(v.type))
                    continue;
                if (best < 0 || (x->op == O_MINA ? xcmp(c, &items[j], &items[best]) < 0 : xcmp(c, &items[j], &items[best]) > 0))
                    best = (int)j;
                continue;
            }
            if (!dyn_bson_is_number(v.type))
                continue;
            cnt++;
            if (v.type == DYN_BSON_DOUBLE || v.type == DYN_BSON_DEC128)
                any_double = 1;
            if (v.type == DYN_BSON_INT64)
                any_long = 1;
            dsum += dyn_bson_num_f64(v);
            if (!overflow && __builtin_add_overflow(isum, as_i64(v), &isum))
                overflow = 1;
        }
        if (x->op == O_MINA || x->op == O_MAXA) {
            if (best < 0)
                rc = put_null(c, out);
            else
                *out = items[best];
        } else if (x->op == O_AVGA) {
            rc = cnt ? put_f64(c, dsum / cnt, out) : put_null(c, out);
        } else {
            rc = num_result(c, any_double, any_long, overflow, isum, dsum, out);
        }
        free(tmp);
        break;
    }
    case O_TOARRAYOBJ: {
        dyn_bson_val a = dd_xv_val(c, &av[0]);
        dyn_bson_w w;
        dyn_bson_iter it;
        uint32_t idx = 0;
        if (is_nullish(a.type)) {
            rc = put_null(c, out);
            break;
        }
        if (a.type != DYN_BSON_DOC) {
            rc = dd_fail(c->e, 40390, "$objectToArray requires a document input, found: %s", type_alias(a.type));
            break;
        }
        dyn_bson_w_init(&w);
        dyn_bson_w_doc_begin(&w);
        dyn_bson_iter_init(&it, a.val, a.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            dyn_bson_w_index_key(&w, DYN_BSON_DOC, idx++);
            dyn_bson_w_doc_begin(&w);
            dyn_bson_w_string(&w, "k", 1, it.key, it.klen);
            dyn_bson_w_value(&w, "v", 1, dyn_bson_iter_val(&it));
            dyn_bson_w_doc_end(&w);
        }
        dyn_bson_w_doc_end(&w);
        rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory") : dd_xv_put(c, DYN_BSON_ARRAY, w.p, (uint32_t)w.n, out);
        dyn_bson_w_free(&w);
        break;
    }
    case O_MERGEOBJ: {
        dyn_bson_w w;
        dyn_bson_w_init(&w);
        dyn_bson_w_doc_begin(&w);
        for (i = 0; i < x->nk; i++) {
            dyn_bson_val a = dd_xv_val(c, &av[i]);
            dyn_bson_iter it;
            if (is_nullish(a.type))
                continue;
            if (a.type != DYN_BSON_DOC) {
                dyn_bson_w_free(&w);
                rc = dd_fail(c->e, 40400, "$mergeObjects requires object inputs, but input is of type %s", type_alias(a.type));
                goto done;
            }
            dyn_bson_iter_init(&it, a.val, a.vlen);
            while (dyn_bson_iter_next(&it) > 0) {
                uint32_t j2;
                int earlier = 0;
                dyn_bson_val best = dyn_bson_iter_val(&it), tmpv;
                for (j2 = 0; j2 < i && !earlier; j2++) {
                    dyn_bson_val b = dd_xv_val(c, &av[j2]);
                    earlier = b.type == DYN_BSON_DOC && dyn_bson_find(b.val, it.key, it.klen, &tmpv);
                }
                if (earlier)
                    continue;
                for (j2 = i + 1; j2 < x->nk; j2++) {
                    dyn_bson_val b = dd_xv_val(c, &av[j2]);
                    if (b.type == DYN_BSON_DOC && dyn_bson_find(b.val, it.key, it.klen, &tmpv))
                        best = tmpv;
                }
                dyn_bson_w_value(&w, it.key, it.klen, best);
            }
        }
        dyn_bson_w_doc_end(&w);
        rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory") : dd_xv_put(c, DYN_BSON_DOC, w.p, (uint32_t)w.n, out);
        dyn_bson_w_free(&w);
        break;
    }
    case O_LN:
    case O_LOG10:
    case O_EXP: {
        dyn_bson_val a = dd_xv_val(c, &av[0]);
        double d;
        if (is_nullish(a.type)) {
            rc = put_null(c, out);
            break;
        }
        if (!dyn_bson_is_number(a.type)) {
            rc = dd_fail(c->e, 28765, "this math operator only supports numeric types, not %s", type_alias(a.type));
            break;
        }
        d = dyn_bson_num_f64(a);
        if (x->op != O_EXP) {
            if (isnan(d)) {
                rc = put_f64(c, d, out);
                break;
            }
            if (!(d > 0.0)) {
                const char* wn = x->op == O_LN ? "$ln" : "$log10";
                rc = dd_fail(c->e, x->op == O_LN ? 28766 : 28761, "argument to %s must be positive", wn);
                break;
            }
        }
        rc = put_f64(c, x->op == O_LN ? log(d) : x->op == O_LOG10 ? log10(d) : exp(d), out);
        break;
    }
    case O_LOG: {
        dyn_bson_val a = dd_xv_val(c, &av[0]), b = dd_xv_val(c, &av[1]);
        double num, base;
        if (is_nullish(a.type) || is_nullish(b.type)) {
            rc = put_null(c, out);
            break;
        }
        if (!dyn_bson_is_number(a.type) || !dyn_bson_is_number(b.type)) {
            rc = dd_fail(c->e, 28765, "$log only supports numeric types");
            break;
        }
        num = dyn_bson_num_f64(a);
        base = dyn_bson_num_f64(b);
        if (isnan(num) || isnan(base)) {
            rc = put_f64(c, (double)NAN, out);
            break;
        }
        if (!(num > 0.0) || !(base > 0.0) || base == 1.0) {
            rc = dd_fail(c->e, 28758, "$log requires positive number and positive base != 1");
            break;
        }
        rc = put_f64(c, log(num) / log(base), out);
        break;
    }
    case O_TRUNC: {
        static const int64_t P10[19] = {
            1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000,
            10000000000LL, 100000000000LL, 1000000000000LL, 10000000000000LL, 100000000000000LL,
            1000000000000000LL, 10000000000000000LL, 100000000000000000LL, 1000000000000000000LL
        };
        dyn_bson_val a = dd_xv_val(c, &av[0]);
        int64_t places = 0;
        double d;
        if (is_nullish(a.type)) {
            rc = put_null(c, out);
            break;
        }
        if (!dyn_bson_is_number(a.type)) {
            rc = dd_fail(c->e, 28765, "$trunc only supports numeric types, not %s", type_alias(a.type));
            break;
        }
        if (x->nk > 1) {
            dyn_bson_val p = dd_xv_val(c, &av[1]);
            if (is_nullish(p.type)) {
                rc = put_null(c, out);
                break;
            }
            if (!dyn_bson_is_number(p.type)) {
                rc = dd_fail(c->e, 51081, "$trunc place must be an integer");
                break;
            }
            {
                double pd = dyn_bson_num_f64(p);
                if (!isfinite(pd) || floor(pd) != pd) {
                    rc = dd_fail(c->e, 51081, "$trunc place must be an integer");
                    break;
                }
                if (pd < -20.0 || pd > 100.0) {
                    rc = dd_fail(c->e, 51082, "$trunc place must be an integer in [-20, 100]");
                    break;
                }
                places = (int64_t)pd;
            }
        }
        if (a.type == DYN_BSON_INT32 || a.type == DYN_BSON_INT64) {
            int64_t iv = as_i64(a);
            if (places < 0) {
                int64_t k = -places;
                iv = k <= 18 ? (iv / P10[k]) * P10[k] : 0;
            }
            rc = num_result(c, 0, a.type == DYN_BSON_INT64, 0, iv, 0, out);
            break;
        }
        d = dyn_bson_num_f64(a);
        if (!isfinite(d)) {
            rc = put_f64(c, d, out);
            break;
        }
        if (places == 0) {
            d = trunc(d);
        } else if (places < 0) {
            double f = pow(10.0, (double)(-places));
            d = (isfinite(f) && f > 0.0) ? (trunc(d / f) * f) : 0.0;
        } else {
            double f = pow(10.0, (double)places);
            double scaled = d * f;
            if (isfinite(f) && f > 0.0 && isfinite(scaled))
                d = trunc(scaled) / f;
        }
        rc = put_f64(c, d == 0.0 ? 0.0 : d, out);
        break;
    }
    case O_BITAND:
    case O_BITOR:
    case O_BITXOR:
    case O_BITNOT: {
        int any_long = 0;
        uint64_t acc = x->op == O_BITAND ? ~(uint64_t)0 : 0u;
        for (i = 0; i < x->nk; i++) {
            dyn_bson_val a = dd_xv_val(c, &av[i]);
            uint64_t u;
            if (is_nullish(a.type)) {
                rc = put_null(c, out);
                goto done;
            }
            if (a.type != DYN_BSON_INT32 && a.type != DYN_BSON_INT64) {
                rc = dd_fail(c->e, 28765, "bitwise operator requires int or long, not %s", type_alias(a.type));
                goto done;
            }
            if (a.type == DYN_BSON_INT64)
                any_long = 1;
            u = a.type == DYN_BSON_INT32 ? (uint64_t)(int64_t)(int32_t)dyn_bson_rd32(a.val) : dyn_bson_rd64(a.val);
            if (x->op == O_BITNOT)
                acc = ~u;
            else if (x->op == O_BITAND)
                acc &= u;
            else if (x->op == O_BITOR)
                acc |= u;
            else
                acc ^= u;
        }
        if (any_long)
            rc = put_i64_exact(c, (int64_t)acc, out);
        else
            rc = put_i32(c, (int32_t)(uint32_t)acc, out);
        break;
    }
    case O_REVARR:
        rc = eval_rev_arr(c, &av[0], out);
        break;
    case O_INDEXOFARR: {
        dyn_bson_val a = dd_xv_val(c, &av[0]), target = dd_xv_val(c, &av[1]);
        dyn_bson_iter it;
        int64_t start = 0, end = INT64_MAX, k = 0;
        int32_t found = -1;
        if (is_nullish(a.type)) {
            rc = put_null(c, out);
            break;
        }
        if (a.type != DYN_BSON_ARRAY) {
            rc = dd_fail(c->e, 40090, "$indexOfArray requires an array, not %s", type_alias(a.type));
            break;
        }
        if (x->nk >= 3) {
            if (!as_exact_i64(dd_xv_val(c, &av[2]), &start)) {
                rc = dd_fail(c->e, 40096, "$indexOfArray start must be an integer");
                break;
            }
            if (start < 0) {
                rc = dd_fail(c->e, 40097, "$indexOfArray start must be non-negative");
                break;
            }
        }
        if (x->nk >= 4) {
            if (!as_exact_i64(dd_xv_val(c, &av[3]), &end)) {
                rc = dd_fail(c->e, 40096, "$indexOfArray end must be an integer");
                break;
            }
            if (end < 0) {
                rc = dd_fail(c->e, 40097, "$indexOfArray end must be non-negative");
                break;
            }
        }
        if (target.type == 0)
            target.type = DYN_BSON_UNDEFINED;
        dyn_bson_iter_init(&it, a.val, a.vlen);
        while (dyn_bson_iter_next(&it) > 0 && k < end) {
            if (k >= start && dyn_bson_cmp(dyn_bson_iter_val(&it), target) == 0) {
                found = (int32_t)k;
                break;
            }
            k++;
        }
        rc = put_i32(c, found, out);
        break;
    }
    case O_RANGE:
        rc = eval_range(c, x, av, out);
        break;
    case O_ALLELEMTRUE:
    case O_ANYELEMTRUE: {
        dyn_bson_val a = dd_xv_val(c, &av[0]);
        dyn_bson_iter it;
        int res = x->op == O_ALLELEMTRUE ? 1 : 0;
        if (a.type != DYN_BSON_ARRAY) {
            const char* wn = x->op == O_ALLELEMTRUE ? "$allElementsTrue" : "$anyElementTrue";
            rc = dd_fail(c->e, 17040, "%s requires an array, not %s", wn, type_alias(a.type));
            break;
        }
        dyn_bson_iter_init(&it, a.val, a.vlen);
        while (dyn_bson_iter_next(&it) > 0) {
            dyn_bson_val el = dyn_bson_iter_val(&it);
            dd_xv ev = { el.type, 0, el.vlen, 0, el.val };
            int tr = dd_xv_truthy(c, &ev);
            if (x->op == O_ALLELEMTRUE && !tr) {
                res = 0;
                break;
            }
            if (x->op == O_ANYELEMTRUE && tr) {
                res = 1;
                break;
            }
        }
        rc = put_bool(c, res, out);
        break;
    }
    case O_SETUNION:
    case O_SETINTER:
    case O_SETDIFF:
    case O_SETEQUALS:
    case O_SETISSUBSET:
        rc = eval_set_op(c, x, av, out);
        break;
    case O_STRCASECMP: {
        const char *sa = "", *sb = "";
        size_t na = 0, nb = 0, mn, j;
        int cmp = 0;
        if (!is_nullish(av[0].type) && !str_of(c, &av[0], &sa, &na)) {
            rc = dd_fail(c->e, 16007, "$strcasecmp requires string arguments");
            break;
        }
        if (!is_nullish(av[1].type) && !str_of(c, &av[1], &sb, &nb)) {
            rc = dd_fail(c->e, 16007, "$strcasecmp requires string arguments");
            break;
        }
        mn = na < nb ? na : nb;
        for (j = 0; j < mn; j++) {
            unsigned char ca = (unsigned char)sa[j], cb = (unsigned char)sb[j];
            if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
            if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
            if (ca != cb) { cmp = ca < cb ? -1 : 1; break; }
        }
        if (cmp == 0) cmp = na < nb ? -1 : na > nb ? 1 : 0;
        rc = put_i32(c, cmp, out);
        break;
    }
    case O_REPLACEONE:
    case O_REPLACEALL:
        rc = eval_replace(c, x, av, out);
        break;
    case O_ARRAYTOOBJ:
        rc = eval_array_to_obj(c, &av[0], out);
        break;
    case O_REGEXMATCH:
    case O_REGEXFIND:
    case O_REGEXFINDALL:
        rc = eval_regex_op(c, x, av, out);
        break;
    default:
        rc = dd_fail(c->e, DD_E_INTERNAL, "unhandled expression operator %d", x->op);
        break;
    }
done:
    if (av != avs)
        free(av);
    return rc;
fail:
    if (av != avs)
        free(av);
    return -1;
}

static int eval_obj(const dd_xn* x, dd_xctx* c, dd_xv* out)
{
    dd_xv* vals = malloc((size_t)(x->nk ? x->nk : 1) * sizeof *vals);
    dyn_bson_w w;
    uint32_t i;
    int rc;
    if (!vals)
        return dd_fail(c->e, DD_E_OOM, "out of memory");
    for (i = 0; i < x->nk; i++)
        if (dd_expr_eval(x->k[i], c, &vals[i]) < 0) {
            free(vals);
            return -1;
        }
    dyn_bson_w_init(&w);
    dyn_bson_w_doc_begin(&w);
    for (i = 0; i < x->nk; i++) {
        dyn_bson_val v = dd_xv_val(c, &vals[i]);
        if (v.type == 0)
            continue;
        dyn_bson_w_value(&w, x->keys[i], x->klens[i], v);
    }
    dyn_bson_w_doc_end(&w);
    free(vals);
    rc = w.oom ? dd_fail(c->e, DD_E_OOM, "out of memory") : dd_xv_put(c, DYN_BSON_DOC, w.p, (uint32_t)w.n, out);
    dyn_bson_w_free(&w);
    return rc;
}

static int eval_arr(const dd_xn* x, dd_xctx* c, dd_xv* out)
{
    dd_xv* vals = malloc((size_t)(x->nk ? x->nk : 1) * sizeof *vals);
    uint32_t i;
    int rc;
    if (!vals)
        return dd_fail(c->e, DD_E_OOM, "out of memory");
    for (i = 0; i < x->nk; i++)
        if (dd_expr_eval(x->k[i], c, &vals[i]) < 0) {
            free(vals);
            return -1;
        }
    rc = build_array(c, vals, x->nk, out);
    free(vals);
    return rc;
}

static int as_name(const dd_xn* asx, const char** name, size_t* n)
{
    if (!asx || (asx->kind == X_LIT && asx->lit.type == 0)) {
        *name = "this";
        *n = 4;
        return 0;
    }
    if (asx->kind != X_LIT || asx->lit.type != DYN_BSON_STRING)
        return -1;
    *name = (const char*)asx->lit.val + 4;
    *n = dyn_bson_rd32(asx->lit.val) - 1;
    return 0;
}

static int eval_mapfilter(const dd_xn* x, dd_xctx* c, dd_xv* out)
{
    dd_xv in, *items = NULL;
    dyn_bson_val a;
    const char* nm;
    size_t nl;
    uint32_t n = 0, cap = 0;
    uint8_t* own = NULL;
    dyn_bson_iter it;
    int rc = 0;
    if (dd_expr_eval(x->k[0], c, &in) < 0)
        return -1;
    a = dd_xv_val(c, &in);
    if (is_nullish(a.type))
        return put_null(c, out);
    if (a.type != DYN_BSON_ARRAY)
        return dd_fail(c->e, 16883, "input to %s must be an array not %s", x->kind == X_MAP ? "$map" : "$filter", type_alias(a.type));
    if (as_name(x->k[1], &nm, &nl) < 0)
        return dd_fail(c->e, DD_E_FAILEDTOPARSE, "'as' must be a string");
    if (c->nvars >= DD_XVARS)
        return dd_fail(c->e, DD_E_BADVALUE, "too many nested $map/$filter variables");
    if (in.inbuf) {
        own = malloc(a.vlen ? a.vlen : 1);
        if (!own)
            return dd_fail(c->e, DD_E_OOM, "out of memory");
        memcpy(own, a.val, a.vlen);
        a.val = own;
    }
    dyn_bson_iter_init(&it, a.val, a.vlen);
    while (dyn_bson_iter_next(&it) > 0) {
        dd_xv el, r;
        xv_ext(&el, dyn_bson_iter_val(&it));
        c->vars[c->nvars].name = nm;
        c->vars[c->nvars].nlen = nl;
        c->vars[c->nvars].v = el;
        c->nvars++;
        rc = dd_expr_eval(x->k[2], c, &r);
        c->nvars--;
        if (rc < 0)
            goto out;
        if (x->kind == X_FILTER) {
            if (!dd_xv_truthy(c, &r))
                continue;
            r = el;
        }
        if (n == cap) {
            uint32_t nc = cap ? cap * 2 : 8;
            dd_xv* ni = realloc(items, (size_t)nc * sizeof *ni);
            if (!ni) {
                rc = dd_fail(c->e, DD_E_OOM, "out of memory");
                goto out;
            }
            items = ni;
            cap = nc;
        }
        items[n++] = r;
    }
    rc = build_array(c, items, n, out);
out:
    free(items);
    free(own);
    return rc;
}

int dd_expr_eval(const dd_xn* x, dd_xctx* c, dd_xv* out)
{
    switch (x->kind) {
    case X_LIT:
        xv_ext(out, x->lit);
        return 0;
    case X_FIELD: {
        dyn_bson_val r = { DYN_BSON_DOC, c->root, dyn_bson_rd32(c->root) };
        return eval_field(&x->path, r, c, out);
    }
    case X_VAR: {
        dd_xv base;
        int f = lookup_var(c, x->var, x->varlen, &base);
        if (f < 0)
            return -1;
        if (!f)
            return dd_fail(c->e, 17276, "Use of undefined variable: %s", x->var);
        if (!x->has_path) {
            *out = base;
            return 0;
        }
        return eval_field_from(&x->path, 0, dd_xv_val(c, &base), c, out);
    }
    case X_OBJ:
        return eval_obj(x, c, out);
    case X_ARR:
        return eval_arr(x, c, out);
    case X_MAP:
    case X_FILTER:
        return eval_mapfilter(x, c, out);
    case X_SWITCH: {
        uint32_t i, nb = x->nk - (x->op ? 1 : 0);
        for (i = 0; i + 1 < nb; i += 2) {
            dd_xv t;
            if (dd_expr_eval(x->k[i], c, &t) < 0)
                return -1;
            if (dd_xv_truthy(c, &t))
                return dd_expr_eval(x->k[i + 1], c, out);
        }
        if (x->op)
            return dd_expr_eval(x->k[x->nk - 1], c, out);
        return dd_fail(c->e, 40066, "$switch could not find a matching branch for an input, and no default was specified.");
    }
    default:
        return eval_op(x, c, out);
    }
}
