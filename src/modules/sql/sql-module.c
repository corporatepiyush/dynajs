#include "sql-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SQL)

#include <math.h>
#include <string.h>

enum { C_EXPR,
    C_SELECT,
    C_INSERT,
    C_UPDATE,
    C_DELETE,
    C_N };

typedef struct {
    sqlk_node_t n;
    JSValue v;
} sqlo_slot_t;

/* One allocation: slot[nslot], kid pointers, text bytes; slot.v owns a child object or a parameter. */
typedef struct {
    sqlk_node_t n;
    const sqlk_node_t** kid;
    uint32_t nslot;
    sqlo_slot_t slot[];
} sqlo_t;

static JSClassID sqlo_ids[C_N];

static const char* const sqlo_names[C_N] = { "SqlExpr", "SqlSelect", "SqlInsert", "SqlUpdate", "SqlDelete" };

static sqlo_t* sqlo_of(JSValueConst v, int* cls)
{
    JSClassID id;
    int i;
    if (!JS_IsObject(v))
        return NULL;
    id = JS_GetClassID(v);
    for (i = 0; i < C_N; i++)
        if (id == sqlo_ids[i]) {
            if (cls)
                *cls = i;
            return JS_GetOpaque(v, id);
        }
    return NULL;
}

static void sqlo_finalize(JSRuntime* rt, JSValue val)
{
    sqlo_t* o = sqlo_of(val, NULL);
    uint32_t i;
    if (!o)
        return;
    for (i = 0; i < o->nslot; i++)
        JS_FreeValueRT(rt, o->slot[i].v);
    js_free_rt(rt, o);
}

static void sqlo_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    sqlo_t* o = sqlo_of(val, NULL);
    uint32_t i;
    if (!o)
        return;
    for (i = 0; i < o->nslot; i++)
        JS_MarkValue(rt, o->slot[i].v, mark);
}

static JSValue sqlo_drop(JSContext* ctx, JSValue obj)
{
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue sqlo_new(JSContext* ctx, int cls, sqlk_kind_t kind, uint32_t nslot, const char* text, size_t len, sqlo_t** po)
{
    JSValue obj;
    sqlo_t* o;
    uint32_t i;
    char* t;
    if (nslot > SQLK_MAX_KIDS) {
        JS_ThrowRangeError(ctx, "sql: more than 65535 items in one list");
        return JS_EXCEPTION;
    }
    if (len > SQLK_MAX_SQL) {
        JS_ThrowRangeError(ctx, "sql: text exceeds 4 MiB");
        return JS_EXCEPTION;
    }
    obj = JS_NewObjectClass(ctx, (int)sqlo_ids[cls]);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    o = js_mallocz(ctx, sizeof(*o) + nslot * (sizeof(o->slot[0]) + sizeof(o->kid[0])) + len + 1);
    if (!o)
        return sqlo_drop(ctx, obj);
    o->nslot = nslot;
    o->kid = (const sqlk_node_t**)(void*)(o->slot + nslot);
    for (i = 0; i < nslot; i++)
        o->slot[i].v = JS_UNDEFINED;
    t = (char*)(o->kid + nslot);
    if (len)
        memcpy(t, text, len);
    o->n.kind = (uint8_t)kind;
    o->n.nkid = nslot;
    o->n.kid = o->kid;
    o->n.text = t;
    o->n.len = (uint32_t)len;
    JS_SetOpaque(obj, o);
    if (po)
        *po = o;
    return obj;
}

/* Takes ownership of child, which must be one of our nodes. */
static int sqlo_put_node(JSContext* ctx, sqlo_t* o, uint32_t i, JSValue child)
{
    sqlo_t* c;
    if (JS_IsException(child))
        return -1;
    c = sqlo_of(child, NULL);
    if (!c) {
        JS_FreeValue(ctx, child);
        return -1;
    }
    o->slot[i].v = child;
    o->kid[i] = &c->n;
    return 0;
}

/* Takes ownership of value. */
static int sqlo_put_param(sqlo_t* o, uint32_t i, JSValue value)
{
    if (JS_IsException(value))
        return -1;
    o->slot[i].v = value;
    o->slot[i].n.kind = SQLK_PARAM;
    o->kid[i] = &o->slot[i].n;
    return 0;
}

static void sqlo_copy_slot(JSContext* ctx, sqlo_t* dst, uint32_t di, const sqlo_t* src, uint32_t si)
{
    if (!src->kid[si])
        return;
    if (src->kid[si] == &src->slot[si].n) {
        sqlo_put_param(dst, di, JS_DupValue(ctx, src->slot[si].v));
        return;
    }
    dst->slot[di].v = JS_DupValue(ctx, src->slot[si].v);
    dst->kid[di] = src->kid[si];
}

static JSValue sqlo_text(JSContext* ctx, sqlk_kind_t kind, uint32_t nslot, JSValueConst v, const char* what, sqlo_t** po)
{
    const char* s;
    size_t n;
    JSValue obj;
    sqlo_t* o = NULL;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "sql: %s must be a string", what);
        return JS_EXCEPTION;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return JS_EXCEPTION;
    obj = sqlo_new(ctx, C_EXPR, kind, nslot, s, n, &o);
    JS_FreeCString(ctx, s);
    if (po)
        *po = o;
    return obj;
}

static JSValue sqlo_id(JSContext* ctx, int argc, JSValueConst* argv)
{
    sqlo_t* o = NULL;
    sqlo_t* leaf = NULL;
    JSValue obj, part;
    int i;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "sql: id() needs at least one name");
    obj = sqlo_new(ctx, C_EXPR, SQLK_ID, (uint32_t)argc, NULL, 0, &o);
    if (JS_IsException(obj))
        return obj;
    for (i = 0; i < argc; i++) {
        part = sqlo_text(ctx, SQLK_NAME, 0, argv[i], "a name", &leaf);
        if (!JS_IsException(part) && leaf->n.len == 1 && leaf->n.text[0] == '*')
            leaf->n.kind = SQLK_STAR;
        if (sqlo_put_node(ctx, o, (uint32_t)i, part))
            return sqlo_drop(ctx, obj);
    }
    return obj;
}

int sqlo_is_expr(JSValueConst v)
{
    int cls = C_N;
    return sqlo_of(v, &cls) && (cls == C_EXPR || cls == C_SELECT);
}

const sqlk_node_t* sqlo_node_of(JSValueConst v)
{
    sqlo_t* o = sqlo_of(v, NULL);
    return o ? &o->n : NULL;
}

JSValue sqlo_make_raw(JSContext* ctx, const char* s, size_t n)
{
    sqlo_t* o = NULL;
    JSValue obj = sqlo_new(ctx, C_EXPR, SQLK_RAW, 1, NULL, 0, &o), t;
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    t = sqlo_new(ctx, C_EXPR, SQLK_TEXT, 0, s, n, NULL);
    if (sqlo_put_node(ctx, o, 0, t))
        return sqlo_drop(ctx, obj);
    return obj;
}

JSValue sqlo_copy_bytes(JSContext* ctx, JSValueConst v)
{
    JSValue buf = JS_UNDEFINED;
    double off = 0, len = 0;
    int type = -1, r;
    size_t n = 0;
    const uint8_t* base = NULL;
    const char* owned = NULL;
    r = JS_GetViewInfo(ctx, v, &buf, &off, &len, &type);
    if (r < 0)
        return JS_EXCEPTION;
    if (r > 0)
        JS_FreeValue(ctx, buf);
    if (r == 0 || type != JS_TYPED_ARRAY_UINT8)
        return JS_ThrowTypeError(ctx, "sql: a value is null, a boolean, number, bigint, string or Uint8Array "
                                      "(JSON.stringify objects, toISOString dates)");
    if (dyn_arg_bytes(ctx, v, DYN_ARG_VIEWANY | DYN_ARG_SAB, "sql", "value", &base, &n, &owned))
        return JS_EXCEPTION;
    if (n > SQLK_MAX_SQL)
        return JS_ThrowRangeError(ctx, "sql: a Uint8Array value exceeds 4 MiB");
    return dyn_nat_u8_copy(ctx, n ? base : (const uint8_t*)"", n);
}

static JSValue sqlo_param_value(JSContext* ctx, JSValueConst v)
{
    if (JS_IsNull(v) || JS_IsBool(v) || JS_IsNumber(v) || JS_IsBigInt(ctx, v) || JS_IsString(v))
        return JS_DupValue(ctx, v);
    if (JS_IsUndefined(v))
        return JS_ThrowTypeError(ctx, "sql: undefined is not a value (use null)");
    return sqlo_copy_bytes(ctx, v);
}

static int sqlo_put_value(JSContext* ctx, sqlo_t* o, uint32_t i, JSValueConst v)
{
    if (sqlo_is_expr(v))
        return sqlo_put_node(ctx, o, i, JS_DupValue(ctx, v));
    return sqlo_put_param(o, i, sqlo_param_value(ctx, v));
}

static int sqlo_put_ident(JSContext* ctx, sqlo_t* o, uint32_t i, JSValueConst v)
{
    sqlo_t* part = NULL;
    JSValue one;
    if (sqlo_is_expr(v))
        return sqlo_put_node(ctx, o, i, JS_DupValue(ctx, v));
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "sql: a column or table is a name or an expression (val() for a value)");
        return -1;
    }
    one = sqlo_new(ctx, C_EXPR, SQLK_ID, 1, NULL, 0, &part);
    if (JS_IsException(one))
        return -1;
    if (sqlo_put_node(ctx, part, 0, sqlo_text(ctx, SQLK_NAME, 0, v, "a name", NULL))) {
        JS_FreeValue(ctx, one);
        return -1;
    }
    return sqlo_put_node(ctx, o, i, one);
}

static int sqlo_put_cond(JSContext* ctx, sqlo_t* o, uint32_t i, JSValueConst v)
{
    if (!sqlo_is_expr(v)) {
        JS_ThrowTypeError(ctx, "sql: a condition is an expression such as op() or unsafeRaw");
        return -1;
    }
    return sqlo_put_node(ctx, o, i, JS_DupValue(ctx, v));
}

int sqlo_word(JSContext* ctx, JSValueConst v, const char* const* words, int n, const char* what)
{
    size_t len = 0;
    const char* s;
    int i, found = -1;
    if (JS_IsString(v)) {
        s = JS_ToCStringLen(ctx, &len, v);
        if (!s)
            return -1;
        for (i = 0; i < n; i++)
            if (strlen(words[i]) == len && !memcmp(words[i], s, len))
                found = i;
        JS_FreeCString(ctx, s);
    }
    if (found < 0)
        JS_ThrowTypeError(ctx, "sql: %s", what);
    return found;
}

/* A new node holding the slots of old (may be NULL) followed by extra empty ones. */
static JSValue sqlo_grow(JSContext* ctx, sqlk_kind_t kind, const sqlo_t* old, uint32_t extra, sqlo_t** po)
{
    uint32_t base = old ? old->nslot : 0, i;
    sqlo_t* o = NULL;
    JSValue obj = sqlo_new(ctx, C_EXPR, kind, base + extra, NULL, 0, &o);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    for (i = 0; i < base; i++)
        sqlo_copy_slot(ctx, o, i, old, i);
    *po = o;
    return obj;
}

typedef int SqloPut(JSContext* ctx, sqlo_t* o, uint32_t i, JSValueConst v);

/* sqlo_grow() with argv stored through put. */
static JSValue sqlo_list(JSContext* ctx, sqlk_kind_t kind, const sqlo_t* old, int argc, JSValueConst* argv, SqloPut* put)
{
    uint32_t base = old ? old->nslot : 0, i;
    sqlo_t* o = NULL;
    JSValue obj = sqlo_grow(ctx, kind, old, (uint32_t)argc, &o);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    for (i = 0; i < (uint32_t)argc; i++)
        if (put(ctx, o, base + i, argv[i]))
            return sqlo_drop(ctx, obj);
    return obj;
}

static int sqlo_array_len(JSContext* ctx, JSValueConst a, uint32_t* n)
{
    int64_t len = 0;
    JSValue l = JS_GetPropertyStr(ctx, a, "length");
    if (JS_IsException(l))
        return -1;
    if (JS_ToInt64(ctx, &len, l)) {
        JS_FreeValue(ctx, l);
        return -1;
    }
    JS_FreeValue(ctx, l);
    if (len < 0 || len > (int64_t)SQLK_MAX_KIDS) {
        JS_ThrowRangeError(ctx, "sql: more than 65535 items in one list");
        return -1;
    }
    *n = (uint32_t)len;
    return 0;
}

static JSValue sqlo_values_list(JSContext* ctx, JSValueConst arr)
{
    uint32_t n = 0, i;
    sqlo_t* o = NULL;
    JSValue obj, item;
    int r;
    if (sqlo_array_len(ctx, arr, &n))
        return JS_EXCEPTION;
    obj = sqlo_new(ctx, C_EXPR, SQLK_LIST, n, NULL, 0, &o);
    if (JS_IsException(obj))
        return obj;
    for (i = 0; i < n; i++) {
        item = JS_GetPropertyUint32(ctx, arr, i);
        r = JS_IsException(item) ? -1 : sqlo_put_value(ctx, o, i, item);
        JS_FreeValue(ctx, item);
        if (r)
            return sqlo_drop(ctx, obj);
    }
    return obj;
}

static JSValue sqlo_op(JSContext* ctx, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n = 0;
    int op, is, r, arr;
    sqlo_t* o = NULL;
    JSValue obj;
    if (argc != 3 || !JS_IsString(argv[1]))
        return JS_ThrowTypeError(ctx, "sql: op(left, operator, right)");
    s = JS_ToCStringLen(ctx, &n, argv[1]);
    if (!s)
        return JS_EXCEPTION;
    op = sqlk_op_from_name(s, n);
    JS_FreeCString(ctx, s);
    if (op < 0)
        return JS_ThrowTypeError(ctx, "sql: unknown operator");
    is = op == SQLK_IS || op == SQLK_IS_NOT;
    if (is && !JS_IsNull(argv[2]))
        return JS_ThrowTypeError(ctx, "sql: 'is' and 'is not' take null");
    if (!is && JS_IsNull(argv[2]))
        return JS_ThrowTypeError(ctx, "sql: a comparison with null is never true; use 'is' or 'is not'");
    obj = sqlo_new(ctx, C_EXPR, SQLK_BINOP, is ? 1 : 2, NULL, 0, &o);
    if (JS_IsException(obj))
        return obj;
    o->n.op = (uint8_t)op;
    if (sqlo_put_ident(ctx, o, 0, argv[0]))
        goto fail;
    if (is)
        return obj;
    if (op != SQLK_IN && op != SQLK_NOT_IN) {
        r = sqlo_put_value(ctx, o, 1, argv[2]);
    } else if (sqlo_is_expr(argv[2])) {
        r = sqlo_put_node(ctx, o, 1, JS_DupValue(ctx, argv[2]));
    } else {
        arr = JS_IsArray(ctx, argv[2]);
        if (arr == 0)
            JS_ThrowTypeError(ctx, "sql: 'in' takes an array or a select");
        r = arr > 0 ? sqlo_put_node(ctx, o, 1, sqlo_values_list(ctx, argv[2])) : -1;
    }
    if (!r)
        return obj;
fail:
    return sqlo_drop(ctx, obj);
}

static JSValue sqlo_raw(JSContext* ctx, int argc, JSValueConst* argv)
{
    uint32_t n = 0, i;
    sqlo_t* o = NULL;
    JSValue obj, part;
    int arr;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "sql: unsafeRaw(text) or unsafeRaw`text ${value}`");
    arr = JS_IsArray(ctx, argv[0]);
    if (arr < 0)
        return JS_EXCEPTION;
    if (!arr) {
        if (argc != 1)
            return JS_ThrowTypeError(ctx, "sql: values need the tagged form unsafeRaw`text ${value}`");
        obj = sqlo_new(ctx, C_EXPR, SQLK_RAW, 1, NULL, 0, &o);
        if (JS_IsException(obj))
            return obj;
        if (sqlo_put_node(ctx, o, 0, sqlo_text(ctx, SQLK_TEXT, 0, argv[0], "raw SQL", NULL)))
            goto fail;
        return obj;
    }
    if (sqlo_array_len(ctx, argv[0], &n))
        return JS_EXCEPTION;
    if (n != (uint32_t)argc)
        return JS_ThrowTypeError(ctx, "sql: unsafeRaw needs one more text part than values");
    obj = sqlo_new(ctx, C_EXPR, SQLK_RAW, 2 * n - 1, NULL, 0, &o);
    if (JS_IsException(obj))
        return obj;
    for (i = 0; i < n; i++) {
        part = JS_GetPropertyUint32(ctx, argv[0], i);
        if (JS_IsException(part))
            goto fail;
        arr = sqlo_put_node(ctx, o, 2 * i, sqlo_text(ctx, SQLK_TEXT, 0, part, "raw SQL", NULL));
        JS_FreeValue(ctx, part);
        if (arr)
            goto fail;
        if (i + 1 < n && sqlo_put_value(ctx, o, 2 * i + 1, argv[i + 1]))
            goto fail;
    }
    return obj;
fail:
    return sqlo_drop(ctx, obj);
}

enum { F_SELECT,
    F_INSERT,
    F_UPDATE,
    F_DELETE,
    F_ID,
    F_VAL,
    F_OP,
    F_AND,
    F_OR,
    F_NOT,
    F_FN,
    F_EXISTS,
    F_ALIAS,
    F_RAW };

static JSValue sqlo_statement(JSContext* ctx, int cls, int argc, JSValueConst* argv)
{
    sqlo_t* o = NULL;
    JSValue obj;
    int r;
    if (cls == C_SELECT) {
        obj = sqlo_new(ctx, C_SELECT, SQLK_SELECT, SQLK_S_N, NULL, 0, &o);
        if (JS_IsException(obj))
            return obj;
        r = sqlo_put_node(ctx, o, SQLK_S_COLS, sqlo_list(ctx, SQLK_LIST, NULL, argc, argv, sqlo_put_ident));
    } else {
        if (argc != 1)
            return JS_ThrowTypeError(ctx, "sql: a write takes its table name");
        obj = sqlo_new(ctx, cls, cls == C_INSERT ? SQLK_INSERT : cls == C_UPDATE ? SQLK_UPDATE
                                                                                 : SQLK_DELETE,
            SQLK_WRITE_SLOTS, NULL, 0, &o);
        if (JS_IsException(obj))
            return obj;
        r = sqlo_put_ident(ctx, o, 0, argv[0]);
    }
    if (r)
        return sqlo_drop(ctx, obj);
    return obj;
}

static JSValue sqlo_function(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    sqlo_t* o = NULL;
    JSValue obj = JS_UNDEFINED, name;
    int i, r = 0;
    (void)this_val;
    switch (magic) {
    case F_SELECT:
    case F_INSERT:
    case F_UPDATE:
    case F_DELETE:
        return sqlo_statement(ctx, C_SELECT + magic, argc, argv);
    case F_ID:
        return sqlo_id(ctx, argc, argv);
    case F_OP:
        return sqlo_op(ctx, argc, argv);
    case F_RAW:
        return sqlo_raw(ctx, argc, argv);
    case F_AND:
    case F_OR:
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "sql: and()/or() need at least one condition");
        return sqlo_list(ctx, magic == F_AND ? SQLK_AND : SQLK_OR, NULL, argc, argv, sqlo_put_cond);
    case F_VAL:
    case F_NOT:
    case F_EXISTS:
        if (argc != 1)
            return JS_ThrowTypeError(ctx, "sql: one argument is expected");
        obj = sqlo_new(ctx, C_EXPR, magic == F_VAL ? SQLK_VALUE : magic == F_NOT ? SQLK_NOT
                                                                                 : SQLK_EXISTS,
            1, NULL, 0, &o);
        if (JS_IsException(obj))
            return obj;
        if (magic == F_EXISTS && !(sqlo_of(argv[0], &i) && i == C_SELECT)) {
            JS_ThrowTypeError(ctx, "sql: exists() takes a select");
            r = -1;
            break;
        }
        r = magic == F_VAL ? sqlo_put_param(o, 0, sqlo_param_value(ctx, argv[0])) : sqlo_put_cond(ctx, o, 0, argv[0]);
        break;
    case F_FN:
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "sql: fn(name, ...args)");
        obj = sqlo_text(ctx, SQLK_CALL, (uint32_t)argc - 1, argv[0], "a function name", &o);
        if (JS_IsException(obj))
            return obj;
        for (i = 1; i < argc && !r; i++)
            r = sqlo_put_value(ctx, o, (uint32_t)i - 1, argv[i]);
        break;
    case F_ALIAS:
        if (argc != 2)
            return JS_ThrowTypeError(ctx, "sql: alias(expr, name)");
        obj = sqlo_new(ctx, C_EXPR, SQLK_ALIAS, 2, NULL, 0, &o);
        if (JS_IsException(obj))
            return obj;
        r = sqlo_put_ident(ctx, o, 0, argv[0]);
        if (!r) {
            name = sqlo_text(ctx, SQLK_NAME, 0, argv[1], "an alias", NULL);
            r = sqlo_put_node(ctx, o, 1, name);
        }
        break;
    default:
        return JS_UNDEFINED;
    }
    if (r)
        return sqlo_drop(ctx, obj);
    return obj;
}

enum { M_DISTINCT,
    M_FROM,
    M_JOIN,
    M_LEFT_JOIN,
    M_WHERE,
    M_GROUP_BY,
    M_HAVING,
    M_ORDER_BY,
    M_LIMIT,
    M_OFFSET,
    M_VALUES,
    M_RETURNING,
    M_SET,
    M_ALL_ROWS };

static JSValue sqlo_clone(JSContext* ctx, int cls, const sqlo_t* src, sqlo_t** po)
{
    uint32_t i;
    sqlo_t* o = NULL;
    JSValue obj = sqlo_new(ctx, cls, (sqlk_kind_t)src->n.kind, src->nslot, NULL, 0, &o);
    if (JS_IsException(obj))
        return obj;
    o->n.flags = src->n.flags;
    for (i = 0; i < src->nslot; i++)
        sqlo_copy_slot(ctx, o, i, src, i);
    *po = o;
    return obj;
}

static const sqlo_t* sqlo_slot_node(const sqlo_t* q, uint32_t slot)
{
    return q->kid[slot] ? sqlo_of(q->slot[slot].v, NULL) : NULL;
}

static void sqlo_clear_slot(JSContext* ctx, sqlo_t* o, uint32_t i)
{
    JSValue old = o->slot[i].v;
    o->slot[i].v = JS_UNDEFINED;
    o->kid[i] = NULL;
    JS_FreeValue(ctx, old);
}

static JSValue sqlo_and_chain(JSContext* ctx, const sqlo_t* q, uint32_t slot, int argc, JSValueConst* argv)
{
    const sqlo_t* cur = sqlo_slot_node(q, slot);
    sqlo_t* o = NULL;
    JSValue obj;
    if (argc != 1)
        return JS_ThrowTypeError(ctx, "sql: one condition is expected");
    if (!sqlo_is_expr(argv[0]))
        return JS_ThrowTypeError(ctx, "sql: a condition is an expression such as op() or unsafeRaw");
    if (!cur)
        return JS_DupValue(ctx, argv[0]);
    if (cur->n.kind == SQLK_AND) {
        obj = sqlo_list(ctx, SQLK_AND, cur, 1, argv, sqlo_put_cond);
    } else {
        obj = sqlo_new(ctx, C_EXPR, SQLK_AND, 2, NULL, 0, &o);
        if (!JS_IsException(obj)
            && (sqlo_put_node(ctx, o, 0, JS_DupValue(ctx, q->slot[slot].v)) || sqlo_put_cond(ctx, o, 1, argv[0])))
            return sqlo_drop(ctx, obj);
    }
    return obj;
}

static JSValue sqlo_count(JSContext* ctx, int argc, JSValueConst* argv)
{
    double d = 0;
    if (argc != 1 || !JS_IsNumber(argv[0]))
        return JS_ThrowTypeError(ctx, "sql: limit()/offset() take a number");
    if (JS_ToFloat64(ctx, &d, argv[0]))
        return JS_EXCEPTION;
    if (!(d >= 0 && d <= 9007199254740991.0) || d != floor(d))
        return JS_ThrowRangeError(ctx, "sql: limit()/offset() take a non-negative safe integer");
    return JS_DupValue(ctx, argv[0]);
}

typedef struct {
    JSPropertyEnum* tab;
    uint32_t n;
} sqlo_keys_t;

static int sqlo_keys(JSContext* ctx, JSValueConst obj, sqlo_keys_t* k)
{
    int arr = JS_IsObject(obj) && !sqlo_of(obj, NULL) && !JS_IsFunction(ctx, obj) ? JS_IsArray(ctx, obj) : 1;
    memset(k, 0, sizeof(*k));
    if (arr < 0)
        return -1;
    if (arr) {
        JS_ThrowTypeError(ctx, "sql: a row is a plain object of column: value");
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &k->tab, &k->n, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY))
        return -1;
    if (k->n == 0 || k->n > SQLK_MAX_KIDS) {
        JS_FreePropertyEnum(ctx, k->tab, k->n);
        memset(k, 0, sizeof(*k));
        JS_ThrowRangeError(ctx, "sql: a row needs 1 to 65535 columns");
        return -1;
    }
    return 0;
}

static int sqlo_put_key(JSContext* ctx, sqlo_t* o, uint32_t i, JSAtom atom)
{
    JSValue name = JS_AtomToString(ctx, atom);
    int r;
    if (JS_IsException(name))
        return -1;
    r = sqlo_put_node(ctx, o, i, sqlo_text(ctx, SQLK_NAME, 0, name, "a column", NULL));
    JS_FreeValue(ctx, name);
    return r;
}

static int sqlo_put_member(JSContext* ctx, sqlo_t* o, uint32_t i, JSValueConst obj, JSAtom atom)
{
    JSValue v = JS_GetProperty(ctx, obj, atom);
    int r = JS_IsException(v) ? -1 : sqlo_put_value(ctx, o, i, v);
    JS_FreeValue(ctx, v);
    return r;
}

static int sqlo_row(JSContext* ctx, sqlo_t* rows, uint32_t at, JSValueConst row, const sqlo_keys_t* cols)
{
    sqlo_keys_t mine = { NULL, 0 };
    sqlo_t* o = NULL;
    JSValue obj;
    uint32_t i;
    int has, r = -1;
    if (sqlo_keys(ctx, row, &mine))
        return -1;
    obj = sqlo_new(ctx, C_EXPR, SQLK_LIST, cols->n, NULL, 0, &o);
    if (JS_IsException(obj))
        goto done;
    if (mine.n != cols->n)
        goto differ;
    for (i = 0; i < cols->n; i++) {
        JSPropertyDescriptor d;
        has = JS_GetOwnProperty(ctx, &d, row, cols->tab[i].atom);
        if (has < 0)
            goto done;
        if (!has)
            goto differ;
        JS_FreeValue(ctx, d.value);
        JS_FreeValue(ctx, d.getter);
        JS_FreeValue(ctx, d.setter);
        if (!(d.flags & JS_PROP_ENUMERABLE))
            goto differ;
        if (sqlo_put_member(ctx, o, i, row, cols->tab[i].atom))
            goto done;
    }
    r = sqlo_put_node(ctx, rows, at, obj);
    obj = JS_UNDEFINED;
    goto done;
differ:
    JS_ThrowTypeError(ctx, "sql: every row needs the same columns");
done:
    JS_FreeValue(ctx, obj);
    JS_FreePropertyEnum(ctx, mine.tab, mine.n);
    return r;
}

static int sqlo_insert_values(JSContext* ctx, sqlo_t* q, JSValueConst v)
{
    sqlo_keys_t cols = { NULL, 0 };
    sqlo_t* names = NULL;
    sqlo_t* rows = NULL;
    JSValue first = JS_UNDEFINED, row, obj;
    uint32_t n = 1, i;
    int arr = JS_IsArray(ctx, v), r = -1;
    if (arr < 0)
        return -1;
    if (arr && sqlo_array_len(ctx, v, &n))
        return -1;
    if (!n) {
        JS_ThrowTypeError(ctx, "sql: values() needs at least one row");
        return -1;
    }
    first = arr ? JS_GetPropertyUint32(ctx, v, 0) : JS_DupValue(ctx, v);
    if (JS_IsException(first) || sqlo_keys(ctx, first, &cols))
        goto done;
    obj = sqlo_new(ctx, C_EXPR, SQLK_LIST, cols.n, NULL, 0, &names);
    if (JS_IsException(obj) || sqlo_put_node(ctx, q, SQLK_I_COLS, obj))
        goto done;
    for (i = 0; i < cols.n; i++)
        if (sqlo_put_key(ctx, names, i, cols.tab[i].atom))
            goto done;
    obj = sqlo_new(ctx, C_EXPR, SQLK_LIST, n, NULL, 0, &rows);
    if (JS_IsException(obj) || sqlo_put_node(ctx, q, SQLK_I_ROWS, obj))
        goto done;
    for (i = 0; i < n; i++) {
        row = i == 0 ? JS_DupValue(ctx, first) : JS_GetPropertyUint32(ctx, v, i);
        arr = JS_IsException(row) ? -1 : sqlo_row(ctx, rows, i, row, &cols);
        JS_FreeValue(ctx, row);
        if (arr)
            goto done;
    }
    r = 0;
done:
    JS_FreeValue(ctx, first);
    JS_FreePropertyEnum(ctx, cols.tab, cols.n);
    return r;
}

static JSValue sqlo_set_list(JSContext* ctx, const sqlo_t* old, JSValueConst v)
{
    sqlo_keys_t k = { NULL, 0 };
    uint32_t base = old ? old->nslot : 0, i;
    sqlo_t* o = NULL;
    sqlo_t* pair = NULL;
    JSValue obj = JS_EXCEPTION, p;
    if (sqlo_keys(ctx, v, &k))
        return JS_EXCEPTION;
    obj = sqlo_grow(ctx, SQLK_LIST, old, k.n, &o);
    if (JS_IsException(obj))
        goto done;
    for (i = 0; i < k.n; i++) {
        p = sqlo_new(ctx, C_EXPR, SQLK_SET, 2, NULL, 0, &pair);
        if (JS_IsException(p) || sqlo_put_node(ctx, o, base + i, p) || sqlo_put_key(ctx, pair, 0, k.tab[i].atom)
            || sqlo_put_member(ctx, pair, 1, v, k.tab[i].atom)) {
            JS_FreeValue(ctx, obj);
            obj = JS_EXCEPTION;
            break;
        }
    }
done:
    JS_FreePropertyEnum(ctx, k.tab, k.n);
    return obj;
}

/* Appends one item of kind with nkid slots to the list in q's slot; the item stays owned by that list. */
static sqlo_t* sqlo_append(JSContext* ctx, sqlo_t* q, uint32_t slot, sqlk_kind_t kind, uint32_t nkid)
{
    const sqlo_t* cur = sqlo_slot_node(q, slot);
    uint32_t base = cur ? cur->nslot : 0;
    sqlo_t* list = NULL;
    sqlo_t* item = NULL;
    JSValue obj = sqlo_grow(ctx, SQLK_LIST, cur, 1, &list);
    if (JS_IsException(obj))
        return NULL;
    if (sqlo_put_node(ctx, list, base, sqlo_new(ctx, C_EXPR, kind, nkid, NULL, 0, &item))) {
        JS_FreeValue(ctx, obj);
        return NULL;
    }
    sqlo_clear_slot(ctx, q, slot);
    return sqlo_put_node(ctx, q, slot, obj) ? NULL : item;
}

static int sqlo_order(JSContext* ctx, sqlo_t* q, int argc, JSValueConst* argv)
{
    static const char* const directions[] = { "asc", "desc" };
    sqlo_t* item;
    int dir = SQLK_ORDER_DEFAULT;
    if (argc < 1 || argc > 2) {
        JS_ThrowTypeError(ctx, "sql: orderBy(column, \"asc\" | \"desc\")");
        return -1;
    }
    if (argc == 2 && !JS_IsUndefined(argv[1])) {
        dir = sqlo_word(ctx, argv[1], directions, 2, "the direction is \"asc\" or \"desc\"");
        if (dir < 0)
            return -1;
        dir += SQLK_ASC;
    }
    item = sqlo_append(ctx, q, SQLK_S_ORDER, SQLK_ORDER, 1);
    if (!item)
        return -1;
    item->n.op = (uint8_t)dir;
    return sqlo_put_ident(ctx, item, 0, argv[0]);
}

static int sqlo_join(JSContext* ctx, sqlo_t* q, int kind, int argc, JSValueConst* argv)
{
    sqlo_t* item;
    if (argc != 2) {
        JS_ThrowTypeError(ctx, "sql: join(table, condition)");
        return -1;
    }
    item = sqlo_append(ctx, q, SQLK_S_JOINS, SQLK_JOIN, 2);
    if (!item)
        return -1;
    item->n.op = (uint8_t)kind;
    return sqlo_put_ident(ctx, item, 0, argv[0]) || sqlo_put_cond(ctx, item, 1, argv[1]) ? -1 : 0;
}

static int sqlo_replace(JSContext* ctx, sqlo_t* q, uint32_t slot, JSValue node)
{
    if (JS_IsException(node))
        return -1;
    sqlo_clear_slot(ctx, q, slot);
    return sqlo_put_node(ctx, q, slot, node);
}

/* Applies one clause to q, a private copy that nothing else can see yet. */
static int sqlo_apply(JSContext* ctx, int cls, sqlo_t* q, int magic, int argc, JSValueConst* argv)
{
    const sqlo_t* cur;
    uint32_t slot;
    JSValue v;
    switch (magic) {
    case M_DISTINCT:
        q->n.flags |= SQLK_DISTINCT;
        return 0;
    case M_ALL_ROWS:
        q->n.flags |= SQLK_ALL_ROWS;
        return 0;
    case M_FROM:
        if (argc != 1) {
            JS_ThrowTypeError(ctx, "sql: from(table); use alias() to rename it");
            return -1;
        }
        sqlo_clear_slot(ctx, q, SQLK_S_FROM);
        return sqlo_put_ident(ctx, q, SQLK_S_FROM, argv[0]);
    case M_JOIN:
    case M_LEFT_JOIN:
        return sqlo_join(ctx, q, magic == M_LEFT_JOIN ? SQLK_LEFT : SQLK_INNER, argc, argv);
    case M_WHERE:
    case M_HAVING:
        slot = magic == M_HAVING ? (uint32_t)SQLK_S_HAVING : cls == C_SELECT ? (uint32_t)SQLK_S_WHERE
                                                                             : (uint32_t)SQLK_U_WHERE;
        v = sqlo_and_chain(ctx, q, slot, argc, argv);
        return sqlo_replace(ctx, q, slot, v);
    case M_GROUP_BY:
        cur = sqlo_slot_node(q, SQLK_S_GROUP);
        if (argc < 1) {
            JS_ThrowTypeError(ctx, "sql: groupBy() needs a column");
            return -1;
        }
        return sqlo_replace(ctx, q, SQLK_S_GROUP, sqlo_list(ctx, SQLK_LIST, cur, argc, argv, sqlo_put_ident));
    case M_ORDER_BY:
        return sqlo_order(ctx, q, argc, argv);
    case M_LIMIT:
    case M_OFFSET:
        slot = magic == M_LIMIT ? SQLK_S_LIMIT : SQLK_S_OFFSET;
        v = sqlo_count(ctx, argc, argv);
        if (JS_IsException(v))
            return -1;
        sqlo_clear_slot(ctx, q, slot);
        return sqlo_put_param(q, slot, v);
    case M_RETURNING:
        return sqlo_replace(ctx, q, SQLK_WRITE_RETURNING, sqlo_list(ctx, SQLK_LIST, NULL, argc, argv, sqlo_put_ident));
    case M_VALUES:
        if (argc != 1 || q->kid[SQLK_I_ROWS]) {
            JS_ThrowTypeError(ctx, "sql: values() is called once, with a row or an array of rows");
            return -1;
        }
        return sqlo_insert_values(ctx, q, argv[0]);
    case M_SET:
        if (argc != 1) {
            JS_ThrowTypeError(ctx, "sql: set({ column: value })");
            return -1;
        }
        return sqlo_replace(ctx, q, SQLK_U_SETS, sqlo_set_list(ctx, sqlo_slot_node(q, SQLK_U_SETS), argv[0]));
    default:
        return -1;
    }
}

static JSValue sqlo_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    int cls = magic >> 8;
    sqlo_t* src = JS_GetOpaque2(ctx, this_val, sqlo_ids[cls]);
    sqlo_t* q = NULL;
    JSValue obj;
    if (!src)
        return JS_EXCEPTION;
    obj = sqlo_clone(ctx, cls, src, &q);
    if (JS_IsException(obj))
        return obj;
    if (sqlo_apply(ctx, cls, q, magic & 0xff, argc, argv))
        return sqlo_drop(ctx, obj);
    return obj;
}

void* sqlo_realloc(void* ud, void* p, size_t n)
{
    if (!n) {
        js_free_rt(ud, p);
        return NULL;
    }
    return js_realloc_rt(ud, p, n);
}

static JSValue sqlo_result(JSContext* ctx, const sqlk_out_t* out)
{
    JSValue res, params = JS_UNDEFINED, v, sql;
    uint32_t i;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        return res;
    sql = JS_NewStringLen(ctx, out->sql, out->len);
    if (JS_IsException(sql) || JS_DefinePropertyValueStr(ctx, res, "sql", sql, JS_PROP_C_W_E) < 0)
        goto fail;
    params = JS_NewArray(ctx);
    if (JS_IsException(params))
        goto fail;
    for (i = 0; i < out->nparam; i++) {
        const sqlo_slot_t* s = (const sqlo_slot_t*)(const void*)((const char*)out->params[i] - offsetof(sqlo_slot_t, n));
        v = JS_IsObject(s->v) ? sqlo_copy_bytes(ctx, s->v) : JS_DupValue(ctx, s->v);
        if (JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, params, i, v, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "params", params, JS_PROP_C_W_E) < 0) {
        params = JS_UNDEFINED;
        goto fail;
    }
    return res;
fail:
    JS_FreeValue(ctx, params);
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue sqlo_compile(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const dialects[] = { "postgres", "sqlite", "mysql" };
    JSRuntime* rt = JS_GetRuntime(ctx);
    sqlo_t* q = sqlo_of(this_val, NULL);
    sqlk_out_t out;
    int d;
    JSValue res;
    if (!q || q->n.kind < SQLK_SELECT)
        return JS_ThrowTypeError(ctx, "sql: compile() is a method of a statement");
    d = sqlo_word(ctx, argc < 1 ? JS_UNDEFINED : argv[0], dialects, 3, "compile(\"postgres\" | \"sqlite\" | \"mysql\")");
    if (d < 0)
        return JS_EXCEPTION;
    if (sqlk_compile(&q->n, (sqlk_dialect_t)d, sqlo_realloc, rt, &out)) {
        if (out.oom)
            res = JS_ThrowOutOfMemory(ctx);
        else if (out.limit)
            res = JS_ThrowRangeError(ctx, "sql: %s", out.err);
        else
            res = JS_ThrowTypeError(ctx, "sql: %s", out.err);
    } else {
        res = sqlo_result(ctx, &out);
    }
    sqlk_out_free(&out, sqlo_realloc, rt);
    return res;
}

#define SQL_FN(name, len, magic) JS_CFUNC_MAGIC_DEF(name, len, sqlo_function, magic)
#define SQL_M(cls, name, len, m) JS_CFUNC_MAGIC_DEF(name, len, sqlo_method, ((cls) << 8) | (m))
#define SQL_COMPILE JS_CFUNC_DEF("compile", 1, sqlo_compile)

static const JSCFunctionListEntry sqlo_funcs[] = {
    SQL_FN("select", 0, F_SELECT),
    SQL_FN("insertInto", 1, F_INSERT),
    SQL_FN("update", 1, F_UPDATE),
    SQL_FN("deleteFrom", 1, F_DELETE),
    SQL_FN("id", 1, F_ID),
    SQL_FN("val", 1, F_VAL),
    SQL_FN("op", 3, F_OP),
    SQL_FN("and", 1, F_AND),
    SQL_FN("or", 1, F_OR),
    SQL_FN("not", 1, F_NOT),
    SQL_FN("fn", 1, F_FN),
    SQL_FN("exists", 1, F_EXISTS),
    SQL_FN("alias", 2, F_ALIAS),
    SQL_FN("unsafeRaw", 1, F_RAW),
    JS_CFUNC_DEF("diffSchema", 3, sql_diff_schema),
    JS_CFUNC_DEF("migrationChecksum", 1, sql_migration_checksum),
    JS_CFUNC_DEF("introspectSchema", 2, sql_introspect_schema),
    JS_CFUNC_DEF("migrate", 3, sql_migrate),
    JS_CFUNC_DEF("rollback", 2, sql_rollback),
    JS_CFUNC_DEF("syncSchema", 3, sql_sync_schema),
};

static const JSCFunctionListEntry sqlo_select_proto[] = {
    SQL_M(C_SELECT, "distinct", 0, M_DISTINCT),
    SQL_M(C_SELECT, "from", 1, M_FROM),
    SQL_M(C_SELECT, "join", 2, M_JOIN),
    SQL_M(C_SELECT, "leftJoin", 2, M_LEFT_JOIN),
    SQL_M(C_SELECT, "where", 1, M_WHERE),
    SQL_M(C_SELECT, "groupBy", 1, M_GROUP_BY),
    SQL_M(C_SELECT, "having", 1, M_HAVING),
    SQL_M(C_SELECT, "orderBy", 1, M_ORDER_BY),
    SQL_M(C_SELECT, "limit", 1, M_LIMIT),
    SQL_M(C_SELECT, "offset", 1, M_OFFSET),
    SQL_COMPILE,
};

static const JSCFunctionListEntry sqlo_insert_proto[] = {
    SQL_M(C_INSERT, "values", 1, M_VALUES),
    SQL_M(C_INSERT, "returning", 0, M_RETURNING),
    SQL_COMPILE,
};

static const JSCFunctionListEntry sqlo_update_proto[] = {
    SQL_M(C_UPDATE, "set", 1, M_SET),
    SQL_M(C_UPDATE, "where", 1, M_WHERE),
    SQL_M(C_UPDATE, "allRows", 0, M_ALL_ROWS),
    SQL_M(C_UPDATE, "returning", 0, M_RETURNING),
    SQL_COMPILE,
};

static const JSCFunctionListEntry sqlo_delete_proto[] = {
    SQL_M(C_DELETE, "where", 1, M_WHERE),
    SQL_M(C_DELETE, "allRows", 0, M_ALL_ROWS),
    SQL_M(C_DELETE, "returning", 0, M_RETURNING),
    SQL_COMPILE,
};

static int sqlo_register_class(JSContext* ctx, int cls, const JSCFunctionListEntry* funcs, int n)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSClassDef def = { sqlo_names[cls], .finalizer = sqlo_finalize, .gc_mark = sqlo_mark };
    JSValue proto;
    JS_NewClassID(&sqlo_ids[cls]);
    if (!JS_IsRegisteredClass(rt, sqlo_ids[cls]) && JS_NewClass(rt, sqlo_ids[cls], &def) < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (n && JS_SetPropertyFunctionList(ctx, proto, funcs, n) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, sqlo_ids[cls], proto);
    return 0;
}

static int dyn_sql_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (sqlo_register_class(ctx, C_EXPR, NULL, 0)
        || sqlo_register_class(ctx, C_SELECT, sqlo_select_proto, countof(sqlo_select_proto))
        || sqlo_register_class(ctx, C_INSERT, sqlo_insert_proto, countof(sqlo_insert_proto))
        || sqlo_register_class(ctx, C_UPDATE, sqlo_update_proto, countof(sqlo_update_proto))
        || sqlo_register_class(ctx, C_DELETE, sqlo_delete_proto, countof(sqlo_delete_proto)))
        return -1;
    return JS_SetModuleExportList(ctx, m, sqlo_funcs, countof(sqlo_funcs));
}

int js_nat_init_sql(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:sql", dyn_sql_init_module);
    if (!m)
        return -1;
    return JS_AddModuleExportList(ctx, m, sqlo_funcs, countof(sqlo_funcs));
}

#endif
