#include <stdarg.h>
#include "../dyn-fmt.h"

#include "args-int.h"

typedef struct {
    uint32_t src, n, cap;
    args_val* v;
    args_val inl;
} args_slot;

struct args_sink {
    args_arena* arena;
    args_str* v;
    uint32_t n, cap;
    int oom;
};

struct args_result {
    const args_spec* spec;
    const args_parse_opts* po;
    int code;
    char msg[640];
    char subject[160];
    char sug[3][ARGS_MAX_NAME + 8];
    uint32_t nsug;
    uint32_t action;
    const args_cmd* chain[ARGS_MAX_DEPTH + 2];
    uint32_t depth;
    int64_t dashdash;
    args_str* unknown;
    uint32_t n_unknown, cap_unknown;
    args_slot* slots;
    args_slot* pslots;
    uint32_t n_pslots;
    args_arena arena;
    const args_opt** setopts;
    uint32_t n_setopts;
    const args_pos** setpos;
    uint32_t n_setpos;
    uint32_t ticks;
    int64_t npos_values;
};

static void slot_free(args_slot* s)
{
    if (s->v && s->v != &s->inl)
        free(s->v);
    s->v = NULL;
    s->n = s->cap = 0;
}

void args_result_free(args_result* r)
{
    uint32_t i;
    if (!r)
        return;
    if (r->slots)
        for (i = 0; i < r->spec->n_opts; i++)
            slot_free(&r->slots[i]);
    if (r->pslots)
        for (i = 0; i < r->n_pslots; i++)
            slot_free(&r->pslots[i]);
    free(r->slots);
    free(r->pslots);
    free(r->unknown);
    free(r->setopts);
    free(r->setpos);
    args_arena_free(&r->arena);
    free(r);
}

static int fail(args_result* r, int code, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

static int fail(args_result* r, int code, const char* fmt, ...)
{
    va_list ap;
    if (r->code)
        return r->code;
    r->code = code;
    va_start(ap, fmt);
    (void)vsnprintf(r->msg, sizeof r->msg, fmt, ap);
    va_end(ap);
    return code;
}

static void esc(const char* s, size_t n, char* out, size_t cap)
{
    (void)args_escape(s, n, 60, out, cap);
}

static int slot_reserve(args_slot* s, uint32_t need)
{
    if (need <= s->cap)
        return ARGS_E_OK;
    if (need > ARGS_MAX_ITEMS)
        return ARGS_E_LIMIT;
    {
        uint32_t nc = s->cap < 4u ? 4u : s->cap * 2u;
        args_val* nv;
        if (nc < need)
            nc = need;
        if (s->v == &s->inl || !s->v) {
            nv = malloc(sizeof *nv * nc);
            if (!nv)
                return ARGS_E_NOMEM;
            if (s->n)
                memcpy(nv, s->v, sizeof *nv * s->n);
        } else {
            nv = realloc(s->v, sizeof *nv * nc);
            if (!nv)
                return ARGS_E_NOMEM;
        }
        s->v = nv;
        s->cap = nc;
    }
    return ARGS_E_OK;
}

static int slot_push(args_slot* s, const args_val* v)
{
    if (s->n == 0 && (!s->v || s->v == &s->inl)) {
        s->inl = *v;
        s->v = &s->inl;
        s->n = 1;
        s->cap = 1;
        return ARGS_E_OK;
    }
    {
        int rc = slot_reserve(s, s->n + 1u);
        if (rc)
            return rc;
    }
    s->v[s->n++] = *v;
    return ARGS_E_OK;
}

static int slot_set1(args_slot* s, const args_val* v)
{
    slot_free(s);
    return slot_push(s, v);
}

static int tick(args_result* r)
{
    if (r->po && r->po->poll && ++r->ticks % ARGS_POLL_EVERY == 0 && r->po->poll(r->po->ud))
        return fail(r, ARGS_E_HOST, "interrupted");
    return ARGS_E_OK;
}

static int oomf(args_result* r)
{
    return fail(r, ARGS_E_NOMEM, "out of memory");
}

static void range_text(uint32_t type, uint32_t has, int64_t imin, int64_t imax, double fmin, double fmax, char* out, size_t cap)
{
    if (type == ARGS_T_FLOAT) {
        if ((has & 3u) == 3u)
            (void)snprintf(out, cap, "between %g and %g", fmin, fmax);
        else if (has & ARGS_R_MIN)
            (void)snprintf(out, cap, "at least %g", fmin);
        else if (has & ARGS_R_MAX)
            (void)snprintf(out, cap, "at most %g", fmax);
        else
            (void)snprintf(out, cap, "a finite number");
    } else {
        if ((has & 3u) == 3u)
            (void)snprintf(out, cap, "between %lld and %lld", (long long)imin, (long long)imax);
        else if (has & ARGS_R_MIN)
            (void)snprintf(out, cap, "at least %lld", (long long)imin);
        else if (has & ARGS_R_MAX)
            (void)snprintf(out, cap, "at most %lld", (long long)imax);
        else
            (void)snprintf(out, cap, "a 64-bit integer");
    }
}

typedef struct {
    uint32_t type;
    const char* const* choices;
    uint32_t n_choices, has_range;
    int64_t imin, imax;
    double fmin, fmax;
} vspec;

static size_t appendf(char* buf, size_t cap, size_t o, const char* fmt, ...) __attribute__((format(printf, 4, 5)));

static size_t appendf(char* buf, size_t cap, size_t o, const char* fmt, ...)
{
    va_list ap;
    int k;
    if (o + 1u >= cap)
        return o;
    va_start(ap, fmt);
    k = vsnprintf(buf + o, cap - o, fmt, ap);
    va_end(ap);
    if (k < 0)
        return o;
    return (size_t)k >= cap - o ? cap - 1u : o + (size_t)k;
}

static int value_error(args_result* r, int rc, const vspec* vs, const char* ctx, const char* s, size_t n)
{
    char e[160], rt[96], extra[320];
    esc(s, n, e, sizeof e);
    (void)snprintf(r->subject, sizeof r->subject, "%s", e);
    extra[0] = 0;
    if (rc == ARGS_E_INVALID_CHOICE) {
        uint32_t i, sg[3], k;
        size_t o = 0;
        o = appendf(extra, sizeof extra, 0, "expected one of:");
        for (i = 0; i < vs->n_choices && i < 8u && o + 40u < sizeof extra; i++)
            o = appendf(extra, sizeof extra, o, "%s %s", i ? "," : "", vs->choices[i]);
        if (vs->n_choices > 8u && o + 8u < sizeof extra)
            o = appendf(extra, sizeof extra, o, ", ...");
        k = args_suggest(s, n, vs->choices, vs->n_choices, sg, 1);
        if (k && o + 60u < sizeof extra) {
            (void)snprintf(extra + o, sizeof extra - o, " (did you mean '%s'?)", vs->choices[sg[0]]);
            (void)snprintf(r->sug[0], sizeof r->sug[0], "%s", vs->choices[sg[0]]);
            r->nsug = 1;
        }
        return fail(r, ARGS_E_INVALID_CHOICE, "invalid value '%s' for %s: %s", e, ctx, extra);
    }
    if (rc == ARGS_E_OUT_OF_RANGE) {
        range_text(vs->type, vs->has_range, vs->imin, vs->imax, vs->fmin, vs->fmax, rt, sizeof rt);
        return fail(r, ARGS_E_OUT_OF_RANGE, "value '%s' for %s is out of range: expected %s", e, ctx, rt);
    }
    {
        const char* want = "a valid value";
        switch (vs->type) {
        case ARGS_T_INT:
            want = "an integer";
            break;
        case ARGS_T_COUNT:
            want = "a non-negative integer";
            break;
        case ARGS_T_FLOAT:
            want = "a finite decimal number";
            break;
        case ARGS_T_BOOL:
            want = "true, false, yes, no, on, off, 1 or 0";
            break;
        case ARGS_T_PATH:
            want = "a non-empty path";
            break;
        default:
            break;
        }
        return fail(r, ARGS_E_INVALID_VALUE, "invalid value '%s' for %s: expected %s", e, ctx, want);
    }
}

static void opt_ctx(const args_opt* o, int via_short, char* out, size_t cap)
{
    char vn[ARGS_MAX_NAME + 1];
    const char* v = args_opt_vname(o, vn, sizeof vn);
    if (o->type == ARGS_T_BOOL || o->type == ARGS_T_COUNT) {
        if (via_short && o->short_ch)
            (void)snprintf(out, cap, "'-%c'", o->short_ch);
        else
            (void)snprintf(out, cap, "'--%s'", o->name);
    } else if (via_short && o->short_ch)
        (void)snprintf(out, cap, "'-%c <%s>'", o->short_ch, v);
    else
        (void)snprintf(out, cap, "'--%s <%s>'", o->name, v);
}

static void opt_vspec(const args_opt* o, vspec* vs)
{
    vs->type = o->item_type;
    vs->choices = (const char* const*)o->choices;
    vs->n_choices = o->n_choices;
    vs->has_range = o->has_range;
    vs->imin = o->imin;
    vs->imax = o->imax;
    vs->fmin = o->fmin;
    vs->fmax = o->fmax;
}

static int store_scalar(args_result* r, args_slot* s, const args_opt* o, uint32_t src, const char* ctx, const char* v, size_t n, int append)
{
    vspec vs;
    args_val val;
    int rc;
    opt_vspec(o, &vs);
    rc = args_scalar_parse(vs.type, vs.choices, vs.n_choices, vs.has_range, vs.imin, vs.imax, vs.fmin, vs.fmax, v, n, &val);
    if (rc)
        return value_error(r, rc, &vs, ctx, v, n);
    if (append && s->src == src)
        rc = slot_push(s, &val);
    else
        rc = slot_set1(s, &val);
    s->src = src;
    if (rc == ARGS_E_NOMEM)
        return oomf(r);
    if (rc)
        return fail(r, ARGS_E_LIMIT, "too many values for %s (limit %u)", ctx, ARGS_MAX_ITEMS);
    return ARGS_E_OK;
}

static int store_list(args_result* r, args_slot* s, const args_opt* o, uint32_t src, const char* ctx, const char* v, size_t n, int split)
{
    size_t i = 0;
    if (s->src != src)
        slot_free(s);
    s->src = src;
    if (n == 0 && split && o->delimiter) {
        if (s->n == 0 && !s->v) {
            s->v = &s->inl;
            s->cap = 1;
        }
        return ARGS_E_OK;
    }
    for (;;) {
        size_t j = i;
        int rc;
        if (split && o->delimiter)
            while (j < n && v[j] != (char)o->delimiter)
                j++;
        else
            j = n;
        rc = store_scalar(r, s, o, src, ctx, v + i, j - i, 1);
        if (rc)
            return rc;
        if (j >= n)
            break;
        i = j + 1u;
        if (tick(r))
            return r->code;
    }
    return ARGS_E_OK;
}

static int store_opt(args_result* r, const args_opt* o, uint32_t src, const char* ctx, const char* v, size_t n, int split)
{
    args_slot* s = &r->slots[o->id];
    if (o->type == ARGS_T_LIST)
        return store_list(r, s, o, src, ctx, v, n, split);
    if (src == ARGS_SRC_CLI && s->src == ARGS_SRC_CLI && (o->flags & ARGS_F_REPEAT_ERROR)) {
        char e[96];
        (void)snprintf(e, sizeof e, "%s", ctx);
        return fail(r, ARGS_E_REPEATED, "option %s was given more than once", e);
    }
    return store_scalar(r, s, o, src, ctx, v, n, 0);
}

static int store_bool(args_result* r, const args_opt* o, int64_t b, uint32_t src)
{
    args_slot* s = &r->slots[o->id];
    args_val v;
    memset(&v, 0, sizeof v);
    v.i = b;
    if (slot_set1(s, &v))
        return oomf(r);
    s->src = src;
    return ARGS_E_OK;
}

static int store_count(args_result* r, const args_opt* o)
{
    args_slot* s = &r->slots[o->id];
    args_val v;
    memset(&v, 0, sizeof v);
    v.i = s->src == ARGS_SRC_CLI && s->n ? s->v[0].i : 0;
    if (v.i < INT32_MAX)
        v.i++;
    if (slot_set1(s, &v))
        return oomf(r);
    s->src = ARGS_SRC_CLI;
    return ARGS_E_OK;
}

static int add_unknown(args_result* r, const char* s, size_t n)
{
    if (r->n_unknown == r->cap_unknown) {
        uint32_t nc = r->cap_unknown ? r->cap_unknown * 2u : 8u;
        args_str* nv = realloc(r->unknown, sizeof *nv * nc);
        if (!nv)
            return oomf(r);
        r->unknown = nv;
        r->cap_unknown = nc;
    }
    r->unknown[r->n_unknown].s = s;
    r->unknown[r->n_unknown].n = n;
    r->n_unknown++;
    return ARGS_E_OK;
}

typedef struct {
    const char** names;
    uint32_t n, cap;
} namevec;

static int nv_push(namevec* v, const char* s)
{
    if (v->n == v->cap) {
        uint32_t nc = v->cap ? v->cap * 2u : 64u;
        const char** nn = realloc(v->names, sizeof *nn * nc);
        if (!nn)
            return ARGS_E_NOMEM;
        v->names = nn;
        v->cap = nc;
    }
    v->names[v->n++] = s;
    return ARGS_E_OK;
}

static int suggest_into(args_result* r, const char* needle, size_t nlen, const namevec* v, const char* prefix, char out[][ARGS_MAX_NAME + 8], uint32_t* nout)
{
    uint32_t idx[3], k, i;
    k = args_suggest(needle, nlen, v->names, v->n, idx, 3);
    if (k > v->n)
        k = v->n;
    for (i = 0; i < k; i++)
        (void)snprintf(out[i], ARGS_MAX_NAME + 8, "%s%s", prefix, v->names[idx[i]]);
    *nout = k;
    (void)r;
    return ARGS_E_OK;
}

static int unknown_option(args_result* r, const args_cmd* cur, const char* tok, size_t tlen, int is_long, const char* name, size_t nlen)
{
    namevec nv;
    const args_cmd* c;
    uint32_t i, k;
    char e[160], sg[256];
    memset(&nv, 0, sizeof nv);
    for (c = cur; c; c = c->parent)
        for (i = 0; i < c->n_opts; i++) {
            const args_opt* o = c->opts[i];
            uint32_t a;
            if (c != cur && !(o->flags & ARGS_F_GLOBAL))
                continue;
            if (o->flags & ARGS_F_HIDDEN)
                continue;
            if (is_long) {
                if (nv_push(&nv, o->name)) {
                    free(nv.names);
                    return oomf(r);
                }
                for (a = 0; a < o->n_aliases; a++)
                    if (nv_push(&nv, o->aliases[a])) {
                        free(nv.names);
                        return oomf(r);
                    }
            }
        }
    (void)tlen;
    esc(tok, strlen(tok), e, sizeof e);
    r->nsug = 0;
    if (is_long)
        (void)suggest_into(r, name, nlen, &nv, "--", r->sug, &r->nsug);
    free(nv.names);
    sg[0] = 0;
    for (k = 0; k < r->nsug; k++) {
        size_t o = strlen(sg);
        (void)snprintf(sg + o, sizeof sg - o, "%s'%s'", k ? ", " : "", r->sug[k]);
    }
    (void)snprintf(r->subject, sizeof r->subject, "%s", e);
    if (r->nsug)
        return fail(r, ARGS_E_UNKNOWN_OPTION, "unknown option '%s' (did you mean %s?)", e, sg);
    return fail(r, ARGS_E_UNKNOWN_OPTION, "unexpected option '%s'", e);
}

static int unknown_command(args_result* r, const args_cmd* cur, const char* tok, size_t n)
{
    namevec nv;
    uint32_t i, k;
    char e[160], sg[256];
    memset(&nv, 0, sizeof nv);
    for (i = 0; i < cur->n_subs; i++) {
        uint32_t a;
        if (cur->subs[i]->flags & ARGS_F_HIDDEN)
            continue;
        if (nv_push(&nv, cur->subs[i]->name))
            goto oom;
        for (a = 0; a < cur->subs[i]->n_aliases; a++)
            if (nv_push(&nv, cur->subs[i]->aliases[a]))
                goto oom;
    }
    r->nsug = 0;
    (void)suggest_into(r, tok, n, &nv, "", r->sug, &r->nsug);
    free(nv.names);
    esc(tok, n, e, sizeof e);
    (void)snprintf(r->subject, sizeof r->subject, "%s", e);
    sg[0] = 0;
    for (k = 0; k < r->nsug; k++) {
        size_t o = strlen(sg);
        (void)snprintf(sg + o, sizeof sg - o, "%s'%s'", k ? ", " : "", r->sug[k]);
    }
    if (r->nsug)
        return fail(r, ARGS_E_UNKNOWN_COMMAND, "unknown command '%s' (did you mean %s?)", e, sg);
    return fail(r, ARGS_E_UNKNOWN_COMMAND, "unknown command '%s'", e);
oom:
    free(nv.names);
    return oomf(r);
}

static int enter(args_result* r, const args_cmd* c)
{
    if (r->depth >= ARGS_MAX_DEPTH + 1u)
        return fail(r, ARGS_E_LIMIT, "commands nest deeper than %u levels", ARGS_MAX_DEPTH);
    r->chain[r->depth++] = c;
    if (c->n_pos) {
        r->pslots = calloc(c->n_pos, sizeof *r->pslots);
        if (!r->pslots)
            return oomf(r);
        r->n_pslots = c->n_pos;
    }
    return ARGS_E_OK;
}

static int positional(args_result* r, const args_cmd* cur, const char* tok, size_t n)
{
    uint32_t pi = 0, i;
    const args_pos* p;
    args_slot* s;
    vspec vs;
    args_val val;
    int rc;
    char ctx[ARGS_MAX_NAME + 16], e[160];
    if (cur->n_pos == 0) {
        esc(tok, n, e, sizeof e);
        (void)snprintf(r->subject, sizeof r->subject, "%s", e);
        return fail(r, ARGS_E_UNEXPECTED_ARGUMENT, "unexpected argument '%s'", e);
    }
    for (i = 0; i < cur->n_pos; i++) {
        if (cur->pos[i].flags & ARGS_F_VARIADIC) {
            pi = i;
            break;
        }
        if (r->pslots[i].n == 0) {
            pi = i;
            break;
        }
        pi = i + 1u;
    }
    if (pi >= cur->n_pos) {
        esc(tok, n, e, sizeof e);
        (void)snprintf(r->subject, sizeof r->subject, "%s", e);
        return fail(r, ARGS_E_UNEXPECTED_ARGUMENT, "unexpected argument '%s'", e);
    }
    p = &cur->pos[pi];
    s = &r->pslots[pi];
    vs.type = p->type;
    vs.choices = (const char* const*)p->choices;
    vs.n_choices = p->n_choices;
    vs.has_range = p->has_range;
    vs.imin = p->imin;
    vs.imax = p->imax;
    vs.fmin = p->fmin;
    vs.fmax = p->fmax;
    rc = args_scalar_parse(vs.type, vs.choices, vs.n_choices, vs.has_range, vs.imin, vs.imax, vs.fmin, vs.fmax, tok, n, &val);
    if (rc) {
        (void)snprintf(ctx, sizeof ctx, "'<%s>'", p->placeholder ? p->placeholder : p->name);
        return value_error(r, rc, &vs, ctx, tok, n);
    }
    rc = slot_push(s, &val);
    if (rc == ARGS_E_NOMEM)
        return oomf(r);
    if (rc)
        return fail(r, ARGS_E_LIMIT, "too many values for '<%s>' (limit %u)", p->name, ARGS_MAX_ITEMS);
    s->src = ARGS_SRC_CLI;
    r->npos_values++;
    return ARGS_E_OK;
}

static int abbrev_find(args_result* r, const args_cmd* cur, const char* name, size_t nlen, const args_opt** out)
{
    const args_cmd* c;
    uint32_t i;
    const args_opt* found = NULL;
    uint32_t hits = 0;
    char cands[4][ARGS_MAX_NAME + 8];
    *out = NULL;
    if (nlen == 0)
        return ARGS_E_OK;
    for (c = cur; c; c = c->parent)
        for (i = 0; i < c->n_opts; i++) {
            const args_opt* o = c->opts[i];
            uint32_t a;
            int m = 0;
            if ((c != cur && !(o->flags & ARGS_F_GLOBAL)) || (o->flags & ARGS_F_HIDDEN))
                continue;
            if (strlen(o->name) >= nlen && memcmp(o->name, name, nlen) == 0)
                m = 1;
            for (a = 0; !m && a < o->n_aliases; a++)
                if (strlen(o->aliases[a]) >= nlen && memcmp(o->aliases[a], name, nlen) == 0)
                    m = 1;
            if (m && o != found) {
                if (hits < 4u)
                    (void)snprintf(cands[hits], sizeof cands[hits], "--%s", o->name);
                hits++;
                found = o;
            }
        }
    if (hits == 1u)
        *out = found;
    else if (hits > 1u) {
        char e[160], lst[320];
        uint32_t k;
        esc(name, nlen, e, sizeof e);
        lst[0] = 0;
        for (k = 0; k < hits && k < 4u; k++) {
            size_t o = strlen(lst);
            dyn_fmt_clip(lst + o, sizeof lst - o, "%s'%s'", k ? ", " : "", cands[k]);
        }
        dyn_fmt_clip(r->subject, sizeof r->subject, "--%s", e);
        return fail(r, ARGS_E_AMBIGUOUS_OPTION, "option '--%s' is ambiguous: it could be %s%s", e, lst, hits > 4u ? ", ..." : "");
    }
    return r->code;
}

enum { PS_CONT, PS_DONE };

static int need_value(args_result* r, const args_opt* o, int via_short, uint32_t argc, const char* const* argv, uint32_t* i, const char** v, size_t* n)
{
    char ctx[ARGS_MAX_NAME * 2 + 16], e[160];
    if (o->implicit) {
        *v = o->implicit;
        *n = strlen(o->implicit);
        return ARGS_E_OK;
    }
    if (*i + 1u >= argc) {
        opt_ctx(o, via_short, ctx, sizeof ctx);
        (void)snprintf(e, sizeof e, "%s", o->name);
        (void)snprintf(r->subject, sizeof r->subject, "%s", e);
        return fail(r, ARGS_E_MISSING_VALUE, "a value is required for %s but none was supplied", ctx);
    }
    (*i)++;
    *v = argv[*i];
    *n = strlen(argv[*i]);
    if (*n > ARGS_MAX_ARG_BYTES)
        return fail(r, ARGS_E_LIMIT, "an argument is longer than %u bytes", ARGS_MAX_ARG_BYTES);
    return ARGS_E_OK;
}

static int apply_special(args_result* r, const args_opt* o)
{
    if (o->kind == ARGS_K_HELP)
        r->action = ARGS_ACT_HELP;
    else if (o->kind == ARGS_K_VERSION)
        r->action = ARGS_ACT_VERSION;
    return r->action != ARGS_ACT_RUN;
}

static int long_option(args_result* r, const args_cmd* cur, const args_parse_opts* po, const char* tok, size_t tlen, uint32_t argc, const char* const* argv, uint32_t* i, int* done)
{
    const char* name = tok + 2;
    const char* eq = memchr(name, '=', tlen - 2u);
    size_t nlen = eq ? (size_t)(eq - name) : tlen - 2u;
    const char* val = eq ? eq + 1 : NULL;
    size_t vlen = eq ? tlen - 2u - nlen - 1u : 0;
    const args_opt* o = args_find_long(cur, name, nlen);
    int negate = 0;
    char ctx[ARGS_MAX_NAME * 2 + 16];
    if (!o && nlen > 3 && memcmp(name, "no-", 3) == 0) {
        const args_opt* b = args_find_long(cur, name + 3, nlen - 3u);
        if (b && b->kind == ARGS_K_USER && b->type == ARGS_T_BOOL && (b->flags & ARGS_F_NEGATABLE)) {
            o = b;
            negate = 1;
        }
    }
    if (!o && (po->flags & ARGS_P_ABBREV)) {
        int rc = abbrev_find(r, cur, name, nlen, &o);
        if (rc)
            return rc;
    }
    if (!o) {
        if (cur->flags & ARGS_F_ALLOW_UNKNOWN)
            return add_unknown(r, tok, tlen);
        return unknown_option(r, cur, tok, tlen, 1, name, nlen);
    }
    if (o->kind != ARGS_K_USER) {
        if (val) {
            (void)snprintf(r->subject, sizeof r->subject, "--%s", o->name);
            return fail(r, ARGS_E_UNEXPECTED_VALUE, "option '--%s' does not take a value", o->name);
        }
        apply_special(r, o);
        *done = 1;
        return ARGS_E_OK;
    }
    if (o->type == ARGS_T_BOOL) {
        if (negate) {
            if (val) {
                (void)snprintf(r->subject, sizeof r->subject, "--no-%s", o->name);
                return fail(r, ARGS_E_UNEXPECTED_VALUE, "option '--no-%s' does not take a value", o->name);
            }
            return store_bool(r, o, 0, ARGS_SRC_CLI);
        }
        if (val) {
            int b, rc = args_bool_parse(val, vlen, &b);
            if (rc) {
                vspec vs;
                opt_vspec(o, &vs);
                opt_ctx(o, 0, ctx, sizeof ctx);
                return value_error(r, rc, &vs, ctx, val, vlen);
            }
            return store_bool(r, o, b, ARGS_SRC_CLI);
        }
        return store_bool(r, o, 1, ARGS_SRC_CLI);
    }
    if (o->type == ARGS_T_COUNT) {
        if (val) {
            (void)snprintf(r->subject, sizeof r->subject, "--%s", o->name);
            return fail(r, ARGS_E_UNEXPECTED_VALUE, "option '--%s' does not take a value", o->name);
        }
        return store_count(r, o);
    }
    opt_ctx(o, 0, ctx, sizeof ctx);
    if (!val) {
        int rc = need_value(r, o, 0, argc, argv, i, &val, &vlen);
        if (rc)
            return rc;
    }
    return store_opt(r, o, ARGS_SRC_CLI, ctx, val, vlen, 1);
}

static int short_cluster(args_result* r, const args_cmd* cur, const char* tok, size_t tlen, uint32_t argc, const char* const* argv, uint32_t* i, int* done)
{
    size_t k;
    for (k = 1; k < tlen; k++) {
        unsigned ch = (unsigned char)tok[k];
        const args_opt* o = ch < 0x80 ? args_find_short(cur, ch) : NULL;
        char ctx[ARGS_MAX_NAME * 2 + 16];
        if (!o) {
            if (cur->flags & ARGS_F_ALLOW_UNKNOWN)
                return add_unknown(r, tok, tlen);
            {
                size_t l = 1;
                char e[32], t[16];
                while (k + l < tlen && ((unsigned char)tok[k + l] & 0xC0) == 0x80 && l < 4)
                    l++;
                esc(tok + k, l, e, sizeof e);
                dyn_fmt_clip(t, sizeof t, "-%s", e);
                (void)snprintf(r->subject, sizeof r->subject, "%s", t);
                return fail(r, ARGS_E_UNKNOWN_OPTION, "unexpected option '-%s'", e);
            }
        }
        if (o->kind != ARGS_K_USER) {
            apply_special(r, o);
            *done = 1;
            return ARGS_E_OK;
        }
        if (o->type == ARGS_T_BOOL) {
            int rc = store_bool(r, o, 1, ARGS_SRC_CLI);
            if (rc)
                return rc;
            continue;
        }
        if (o->type == ARGS_T_COUNT) {
            int rc = store_count(r, o);
            if (rc)
                return rc;
            continue;
        }
        opt_ctx(o, 1, ctx, sizeof ctx);
        if (k + 1u < tlen)
            return store_opt(r, o, ARGS_SRC_CLI, ctx, tok + k + 1u, tlen - k - 1u, 1);
        {
            const char* v = NULL;
            size_t vl = 0;
            int rc = need_value(r, o, 1, argc, argv, i, &v, &vl);
            if (rc)
                return rc;
            return store_opt(r, o, ARGS_SRC_CLI, ctx, v, vl, 1);
        }
    }
    return ARGS_E_OK;
}

static int help_path(args_result* r, const args_cmd* cur, uint32_t argc, const char* const* argv, uint32_t* i)
{
    const args_cmd* t = cur;
    while (*i + 1u < argc) {
        const char* tok = argv[*i + 1u];
        size_t n = strlen(tok);
        const args_cmd* sc = args_find_sub(t, tok, n);
        if (!sc)
            return unknown_command(r, t, tok, n);
        (*i)++;
        t = sc;
        if (enter(r, sc))
            return r->code;
    }
    r->action = ARGS_ACT_HELP;
    return ARGS_E_OK;
}

static const char* sink_dup(args_sink* k, const char* s, size_t n)
{
    return args_arena_dup(k->arena, s, n);
}

int args_sink_push(args_sink* k, const char* s, size_t n)
{
    const char* d;
    if (k->oom)
        return ARGS_E_NOMEM;
    if (k->n >= ARGS_MAX_ITEMS)
        return ARGS_E_LIMIT;
    if (k->n == k->cap) {
        uint32_t nc = k->cap ? k->cap * 2u : 8u;
        args_str* nv = realloc(k->v, sizeof *nv * nc);
        if (!nv) {
            k->oom = 1;
            return ARGS_E_NOMEM;
        }
        k->v = nv;
        k->cap = nc;
    }
    d = sink_dup(k, s, n);
    if (!d) {
        k->oom = 1;
        return ARGS_E_NOMEM;
    }
    k->v[k->n].s = d;
    k->v[k->n].n = n;
    k->n++;
    return ARGS_E_OK;
}

static int fill_from_defaults(args_result* r, const args_opt* o)
{
    uint32_t i;
    args_slot* s = &r->slots[o->id];
    char ctx[ARGS_MAX_NAME * 2 + 16];
    if (o->type == ARGS_T_BOOL || o->type == ARGS_T_COUNT) {
        args_val v;
        int b = 0;
        memset(&v, 0, sizeof v);
        if (o->n_defaults) {
            if (o->type == ARGS_T_BOOL)
                (void)args_bool_parse(o->defaults[0], strlen(o->defaults[0]), &b);
            else
                (void)args_scalar_parse(ARGS_T_COUNT, NULL, 0, 0, 0, 0, 0, 0, o->defaults[0], strlen(o->defaults[0]), &v);
            if (o->type == ARGS_T_BOOL)
                v.i = b;
        }
        if (slot_set1(s, &v))
            return oomf(r);
        s->src = ARGS_SRC_DEFAULT;
        return ARGS_E_OK;
    }
    if (!o->n_defaults)
        return ARGS_E_OK;
    opt_ctx(o, 0, ctx, sizeof ctx);
    for (i = 0; i < o->n_defaults; i++) {
        int rc = store_scalar(r, s, o, ARGS_SRC_DEFAULT, ctx, o->defaults[i], strlen(o->defaults[i]), 1);
        if (rc)
            return rc;
    }
    return ARGS_E_OK;
}

static int fill_from_env(args_result* r, const args_opt* o)
{
    const char* v = NULL;
    int rc;
    char ctx[ARGS_MAX_NAME * 3 + 64];
    size_t n;
    char* copy;
    if (!o->env || !r->po || !r->po->env)
        return ARGS_E_OK;
    rc = r->po->env(r->po->ud, o->env, &v);
    if (rc < 0)
        return fail(r, ARGS_E_HOST, "the environment lookup failed");
    if (rc == 0 || !v || !v[0])
        return ARGS_E_OK;
    n = strlen(v);
    if (n > ARGS_MAX_ARG_BYTES)
        return fail(r, ARGS_E_LIMIT, "environment variable %s is longer than %u bytes", o->env, ARGS_MAX_ARG_BYTES);
    copy = args_arena_dup(&r->arena, v, n);
    if (!copy)
        return oomf(r);
    (void)snprintf(ctx, sizeof ctx, "environment variable %s (option --%s)", o->env, o->name);
    if (o->type == ARGS_T_BOOL) {
        int b;
        rc = args_bool_parse(copy, n, &b);
        if (rc) {
            vspec vs;
            opt_vspec(o, &vs);
            return value_error(r, rc, &vs, ctx, copy, n);
        }
        return store_bool(r, o, b, ARGS_SRC_ENV);
    }
    if (o->type == ARGS_T_COUNT) {
        args_slot* s = &r->slots[o->id];
        vspec vs;
        args_val val;
        opt_vspec(o, &vs);
        rc = args_scalar_parse(ARGS_T_COUNT, NULL, 0, 0, 0, 0, 0, 0, copy, n, &val);
        if (rc)
            return value_error(r, rc, &vs, ctx, copy, n);
        if (slot_set1(s, &val))
            return oomf(r);
        s->src = ARGS_SRC_ENV;
        return ARGS_E_OK;
    }
    return store_opt(r, o, ARGS_SRC_ENV, ctx, copy, n, 1);
}

static int fill_from_config(args_result* r, uint32_t level, const args_opt* o)
{
    const char* path[ARGS_MAX_DEPTH + 1];
    uint32_t i;
    args_sink k;
    int rc;
    char ctx[ARGS_MAX_NAME * 3 + 64];
    if (!r->po || !r->po->config || (o->flags & ARGS_F_NO_CONFIG))
        return ARGS_E_OK;
    for (i = 1; i <= level; i++)
        path[i - 1u] = r->chain[i]->name;
    memset(&k, 0, sizeof k);
    k.arena = &r->arena;
    rc = r->po->config(r->po->ud, path, level, o->name, &k);
    if (rc < 0 || k.oom) {
        free(k.v);
        return k.oom ? oomf(r) : fail(r, ARGS_E_HOST, "the config lookup failed");
    }
    if (rc == 0 || k.n == 0) {
        free(k.v);
        return ARGS_E_OK;
    }
    (void)snprintf(ctx, sizeof ctx, "config key '%s' (option --%s)", o->name, o->name);
    rc = ARGS_E_OK;
    if (o->type == ARGS_T_BOOL) {
        int b;
        if (k.n != 1u || args_bool_parse(k.v[0].s, k.v[0].n, &b)) {
            vspec vs;
            opt_vspec(o, &vs);
            rc = value_error(r, ARGS_E_INVALID_VALUE, &vs, ctx, k.n ? k.v[0].s : "", k.n ? k.v[0].n : 0);
        } else
            rc = store_bool(r, o, b, ARGS_SRC_CONFIG);
    } else if (o->type == ARGS_T_COUNT) {
        args_slot* s = &r->slots[o->id];
        vspec vs;
        args_val val;
        opt_vspec(o, &vs);
        rc = k.n != 1u ? ARGS_E_INVALID_VALUE : args_scalar_parse(ARGS_T_COUNT, NULL, 0, 0, 0, 0, 0, 0, k.v[0].s, k.v[0].n, &val);
        if (rc)
            rc = value_error(r, rc, &vs, ctx, k.n ? k.v[0].s : "", k.n ? k.v[0].n : 0);
        else if (slot_set1(s, &val))
            rc = oomf(r);
        else
            s->src = ARGS_SRC_CONFIG;
    } else if (o->type == ARGS_T_LIST) {
        args_slot* s = &r->slots[o->id];
        slot_free(s);
        s->src = ARGS_SRC_CONFIG;
        for (i = 0; !rc && i < k.n; i++) {
            rc = store_scalar(r, s, o, ARGS_SRC_CONFIG, ctx, k.v[i].s, k.v[i].n, 1);
            if (!rc && tick(r))
                rc = r->code;
        }
        if (!rc && !s->v) {
            s->v = &s->inl;
            s->cap = 1;
        }
    } else if (k.n != 1u) {
        rc = fail(r, ARGS_E_INVALID_VALUE, "%s takes one value, not %u", ctx, k.n);
    } else
        rc = store_opt(r, o, ARGS_SRC_CONFIG, ctx, k.v[0].s, k.v[0].n, 0);
    free(k.v);
    return rc;
}

static int explicit_src(const args_slot* s)
{
    return s->src == ARGS_SRC_CLI || s->src == ARGS_SRC_ENV || s->src == ARGS_SRC_CONFIG;
}

static void list_names(const args_spec* sp, const uint32_t* ids, uint32_t n, char* out, size_t cap)
{
    uint32_t i;
    out[0] = 0;
    for (i = 0; i < n && i < 6u; i++) {
        size_t o = strlen(out);
        (void)snprintf(out + o, cap - o, "%s'--%s'", i ? ", " : "", sp->by_id[ids[i]]->name);
    }
    if (n > 6u) {
        size_t o = strlen(out);
        (void)snprintf(out + o, cap - o, ", ...");
    }
}

static int finish(args_result* r)
{
    const args_spec* sp = r->spec;
    uint32_t lv, i, k;
    const args_cmd* leaf = r->chain[r->depth - 1u];
    for (lv = 0; lv < r->depth; lv++) {
        const args_cmd* c = r->chain[lv];
        for (i = 0; i < c->n_opts; i++) {
            const args_opt* o = c->opts[i];
            args_slot* s = &r->slots[o->id];
            int rc;
            if (o->kind != ARGS_K_USER)
                continue;
            if (tick(r))
                return r->code;
            if (s->src != ARGS_SRC_NONE)
                continue;
            if ((rc = fill_from_env(r, o)) != 0 || (s->src == ARGS_SRC_NONE && (rc = fill_from_config(r, lv, o)) != 0))
                return rc;
            if (s->src == ARGS_SRC_NONE && (rc = fill_from_defaults(r, o)) != 0)
                return rc;
        }
    }
    if (leaf->n_subs && !(leaf->flags & ARGS_F_SUB_OPTIONAL))
        return fail(r, ARGS_E_MISSING_COMMAND, "a subcommand is required");
    for (lv = 0; lv < r->depth; lv++) {
        const args_cmd* c = r->chain[lv];
        for (i = 0; i < c->n_opts; i++) {
            const args_opt* o = c->opts[i];
            const args_slot* s = &r->slots[o->id];
            if (o->kind != ARGS_K_USER || !explicit_src(s))
                continue;
            for (k = 0; k < o->n_conflicts; k++)
                if (explicit_src(&r->slots[o->conflicts[k]])) {
                    (void)snprintf(r->subject, sizeof r->subject, "--%s", o->name);
                    return fail(r, ARGS_E_CONFLICT, "option '--%s' cannot be used with '--%s'", o->name, sp->by_id[o->conflicts[k]]->name);
                }
            for (k = 0; k < o->n_requires; k++)
                if (!explicit_src(&r->slots[o->requires_[k]])) {
                    (void)snprintf(r->subject, sizeof r->subject, "--%s", o->name);
                    return fail(r, ARGS_E_REQUIRES, "option '--%s' requires '--%s'", o->name, sp->by_id[o->requires_[k]]->name);
                }
        }
    }
    for (lv = 0; lv < r->depth; lv++) {
        const args_cmd* c = r->chain[lv];
        for (i = 0; i < c->n_groups; i++) {
            const args_group* g = &c->groups[i];
            uint32_t cnt = 0, first = 0, second = 0;
            char lst[320];
            for (k = 0; k < g->n; k++)
                if (explicit_src(&r->slots[g->ids[k]])) {
                    if (cnt == 0)
                        first = g->ids[k];
                    else if (cnt == 1)
                        second = g->ids[k];
                    cnt++;
                }
            if ((g->flags & ARGS_F_EXCLUSIVE) && cnt > 1u)
                return fail(r, ARGS_E_GROUP, "options '--%s' and '--%s' cannot be used together", sp->by_id[first]->name, sp->by_id[second]->name);
            if ((g->flags & ARGS_F_REQUIRED) && cnt == 0) {
                list_names(sp, g->ids, g->n, lst, sizeof lst);
                return fail(r, ARGS_E_GROUP, "one of %s is required", lst);
            }
        }
    }
    for (lv = 0; lv < r->depth; lv++) {
        const args_cmd* c = r->chain[lv];
        for (i = 0; i < c->n_opts; i++) {
            const args_opt* o = c->opts[i];
            if (o->kind == ARGS_K_USER && (o->flags & ARGS_F_REQUIRED) && r->slots[o->id].src == ARGS_SRC_NONE) {
                char ctx[ARGS_MAX_NAME * 2 + 16];
                opt_ctx(o, 0, ctx, sizeof ctx);
                (void)snprintf(r->subject, sizeof r->subject, "--%s", o->name);
                return fail(r, ARGS_E_MISSING_OPTION, "the required option %s was not provided", ctx);
            }
        }
    }
    for (i = 0; i < leaf->n_pos; i++) {
        const args_pos* p = &leaf->pos[i];
        args_slot* s = &r->pslots[i];
        if (s->n == 0 && p->n_defaults) {
            uint32_t d;
            for (d = 0; d < p->n_defaults; d++) {
                args_val v;
                if (args_scalar_parse(p->type, (const char* const*)p->choices, p->n_choices, p->has_range, p->imin, p->imax, p->fmin, p->fmax, p->defaults[d], strlen(p->defaults[d]), &v)
                    || slot_push(s, &v))
                    return oomf(r);
            }
            s->src = ARGS_SRC_DEFAULT;
        }
        if (s->n == 0 && (p->flags & ARGS_F_REQUIRED)) {
            (void)snprintf(r->subject, sizeof r->subject, "<%s>", p->name);
            return fail(r, ARGS_E_MISSING_ARGUMENT, "the required argument '<%s>' was not provided", p->placeholder ? p->placeholder : p->name);
        }
    }
    return ARGS_E_OK;
}

static int build_sets(args_result* r)
{
    uint32_t lv, i, n = 0;
    const args_cmd* leaf = r->chain[r->depth - 1u];
    for (lv = 0; lv < r->depth; lv++)
        for (i = 0; i < r->chain[lv]->n_opts; i++)
            if (r->chain[lv]->opts[i]->kind == ARGS_K_USER && r->slots[r->chain[lv]->opts[i]->id].src != ARGS_SRC_NONE)
                n++;
    r->setopts = malloc(sizeof *r->setopts * (n ? n : 1u));
    r->setpos = malloc(sizeof *r->setpos * (leaf->n_pos ? leaf->n_pos : 1u));
    if (!r->setopts || !r->setpos)
        return oomf(r);
    for (lv = 0; lv < r->depth; lv++)
        for (i = 0; i < r->chain[lv]->n_opts; i++) {
            const args_opt* o = r->chain[lv]->opts[i];
            if (o->kind == ARGS_K_USER && r->slots[o->id].src != ARGS_SRC_NONE)
                r->setopts[r->n_setopts++] = o;
        }
    for (i = 0; i < leaf->n_pos; i++)
        if (r->pslots[i].src != ARGS_SRC_NONE || r->pslots[i].n)
            r->setpos[r->n_setpos++] = (const args_pos*)&leaf->pos[i];
    return ARGS_E_OK;
}

args_result* args_parse(const args_spec* s, const args_parse_opts* po, uint32_t argc, const char* const* argv)
{
    args_result* r = calloc(1, sizeof *r);
    static const args_parse_opts none;
    uint32_t i;
    int no_more = 0, done = 0;
    const args_cmd* cur;
    if (!r)
        return NULL;
    r->spec = s;
    r->po = po ? po : &none;
    r->dashdash = -1;
    args_arena_init(&r->arena);
    r->slots = calloc(s->n_opts ? s->n_opts : 1u, sizeof *r->slots);
    if (!r->slots || enter(r, s->root)) {
        if (!r->code)
            r->code = ARGS_E_NOMEM;
        if (r->code == ARGS_E_NOMEM) {
            args_result_free(r);
            return NULL;
        }
        return r;
    }
    if (!s->finalized) {
        fail(r, ARGS_E_SPEC, "the spec is not finalized");
        return r;
    }
    if (argc > ARGS_MAX_ARGC) {
        fail(r, ARGS_E_LIMIT, "more than %u arguments", ARGS_MAX_ARGC);
        return r;
    }
    cur = s->root;
    for (i = 0; i < argc && !r->code && !done; i++) {
        const char* tok = argv[i];
        size_t len = strlen(tok);
        if (tick(r))
            break;
        if (len > ARGS_MAX_ARG_BYTES) {
            fail(r, ARGS_E_LIMIT, "an argument is longer than %u bytes", ARGS_MAX_ARG_BYTES);
            break;
        }
        if (!no_more && len >= 2u && tok[0] == '-') {
            if (tok[1] == '-') {
                if (len == 2u) {
                    no_more = 1;
                    r->dashdash = r->npos_values;
                    continue;
                }
                (void)long_option(r, cur, r->po, tok, len, argc, argv, &i, &done);
                continue;
            }
            if (!(args_number_like(tok) && !(cur->digit_short & 1u))) {
                (void)short_cluster(r, cur, tok, len, argc, argv, &i, &done);
                continue;
            }
        }
        if (cur->n_subs && !no_more) {
            const args_cmd* sc;
            if (cur->help_cmd && len == 4u && memcmp(tok, "help", 4) == 0 && !args_find_sub(cur, tok, len)) {
                (void)help_path(r, cur, argc, argv, &i);
                done = 1;
                continue;
            }
            sc = args_find_sub(cur, tok, len);
            if (!sc) {
                (void)unknown_command(r, cur, tok, len);
                continue;
            }
            cur = sc;
            (void)enter(r, sc);
            continue;
        }
        if ((r->po->flags & ARGS_P_POSIX) || (cur->flags & ARGS_F_POSIX))
            no_more = 1;
        (void)positional(r, cur, tok, len);
    }
    if (!r->code && r->action == ARGS_ACT_RUN)
        (void)finish(r);
    if (!r->code && r->action == ARGS_ACT_RUN && build_sets(r) && r->code == ARGS_E_NOMEM) {
        args_result_free(r);
        return NULL;
    }
    if (r->code == ARGS_E_NOMEM) {
        args_result_free(r);
        return NULL;
    }
    return r;
}

int args_res_code(const args_result* r)
{
    return r->code;
}

const char* args_res_message(const args_result* r)
{
    return r->msg;
}

const char* args_res_subject(const args_result* r)
{
    return r->subject;
}

uint32_t args_res_nsuggest(const args_result* r)
{
    return r->nsug;
}

const char* args_res_suggest(const args_result* r, uint32_t i)
{
    return i < r->nsug ? r->sug[i] : NULL;
}

uint32_t args_res_action(const args_result* r)
{
    return r->action;
}

uint32_t args_res_depth(const args_result* r)
{
    return r->depth;
}

const args_cmd* args_res_cmd(const args_result* r, uint32_t i)
{
    return i < r->depth ? r->chain[i] : NULL;
}

int64_t args_res_dashdash(const args_result* r)
{
    return r->dashdash;
}

const args_str* args_res_unknown(const args_result* r, uint32_t* n)
{
    *n = r->n_unknown;
    return r->unknown;
}

uint32_t args_res_nopts(const args_result* r)
{
    return r->n_setopts;
}

const args_opt* args_res_opt(const args_result* r, uint32_t i, uint32_t* source, uint32_t* n, const args_val** v)
{
    const args_opt* o;
    const args_slot* s;
    if (i >= r->n_setopts)
        return NULL;
    o = r->setopts[i];
    s = &r->slots[o->id];
    *source = s->src;
    *n = s->n;
    *v = s->v;
    return o;
}

uint32_t args_res_npos(const args_result* r)
{
    return r->n_setpos;
}

const args_pos* args_res_pos(const args_result* r, uint32_t i, uint32_t* source, uint32_t* n, const args_val** v)
{
    const args_pos* p;
    const args_slot* s;
    const args_cmd* leaf = r->chain[r->depth - 1u];
    if (i >= r->n_setpos)
        return NULL;
    p = r->setpos[i];
    s = &r->pslots[p - leaf->pos];
    *source = s->src;
    *n = s->n;
    *v = s->v;
    return p;
}

const char* args_res_error_name(int code)
{
    static const char* const names[] = { "ok", "no-memory", "invalid-spec", "limit", "host-error", "unknown-option", "ambiguous-option", "unknown-command", "missing-command", "missing-value",
        "unexpected-value", "invalid-value", "out-of-range", "invalid-choice", "repeated", "missing-option", "missing-argument", "unexpected-argument", "conflict", "requires", "group" };
    return code >= 0 && (size_t)code < sizeof names / sizeof names[0] ? names[code] : "unknown";
}
