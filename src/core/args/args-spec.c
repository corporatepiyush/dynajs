#include <stdarg.h>

#include "args-int.h"

void args_arena_init(args_arena* a)
{
    a->head = NULL;
    a->oom = 0;
}

void args_arena_free(args_arena* a)
{
    args_chunk* c = a->head;
    while (c) {
        args_chunk* nx = c->next;
        free(c);
        c = nx;
    }
    a->head = NULL;
}

void* args_arena_alloc(args_arena* a, size_t n)
{
    args_chunk* c = a->head;
    size_t need = (n + 15u) & ~(size_t)15u;
    if (!c || c->cap - c->used < need) {
        size_t cap = need > 16384u ? need : 65536u;
        args_chunk* nc = malloc(ARGS_CHUNK_HDR + cap);
        if (!nc) {
            a->oom = 1;
            return NULL;
        }
        nc->cap = cap;
        nc->used = 0;
        if (need > 16384u && c) {
            nc->next = c->next;
            c->next = nc;
            nc->used = need;
            return (char*)nc + ARGS_CHUNK_HDR;
        }
        nc->next = c;
        a->head = nc;
        c = nc;
    }
    c->used += need;
    return (char*)c + ARGS_CHUNK_HDR + (c->used - need);
}

char* args_arena_dup(args_arena* a, const char* s, size_t n)
{
    char* p = args_arena_alloc(a, n + 1u);
    if (!p)
        return NULL;
    if (n)
        memcpy(p, s, n);
    p[n] = 0;
    return p;
}

void args_set_status(args_status* st, int code, const char* fmt, ...)
{
    va_list ap;
    if (!st)
        return;
    st->code = code;
    va_start(ap, fmt);
    (void)vsnprintf(st->msg, sizeof st->msg, fmt, ap);
    va_end(ap);
}

static int utf8_len(const unsigned char* s, size_t n)
{
    unsigned c = s[0];
    if (c < 0x80)
        return 1;
    if (c >= 0xC2 && c <= 0xDF && n >= 2 && (s[1] & 0xC0) == 0x80)
        return 2;
    if (c >= 0xE0 && c <= 0xEF && n >= 3 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        unsigned cp = (c & 15u) << 12 | (s[1] & 63u) << 6 | (s[2] & 63u);
        if (cp >= 0x800 && (cp < 0xD800 || cp > 0xDFFF))
            return 3;
    }
    if (c >= 0xF0 && c <= 0xF4 && n >= 4 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        unsigned cp = (c & 7u) << 18 | (s[1] & 63u) << 12 | (s[2] & 63u) << 6 | (s[3] & 63u);
        if (cp >= 0x10000 && cp <= 0x10FFFF)
            return 4;
    }
    return 0;
}

size_t args_escape(const char* s, size_t n, size_t cap, char* out, size_t outcap)
{
    static const char hex[] = "0123456789abcdef";
    size_t i = 0, o = 0;
    int cut = 0;
    while (i < n) {
        const unsigned char* p = (const unsigned char*)s + i;
        int l = utf8_len(p, n - i);
        size_t need;
        if (o >= cap) {
            cut = 1;
            break;
        }
        if (l == 1 && *p >= 0x20 && *p != 0x7F) {
            need = 1;
            if (o + need >= outcap)
                break;
            out[o++] = (char)*p;
            i++;
        } else if (l >= 2) {
            int bad = 0;
            if (l == 2 && p[0] == 0xC2 && p[1] < 0xA0)
                bad = 1;
            if (!bad) {
                if (o + (size_t)l >= outcap)
                    break;
                memcpy(out + o, p, (size_t)l);
                o += (size_t)l;
                i += (size_t)l;
            } else {
                if (o + 4u >= outcap)
                    break;
                out[o++] = '\\';
                out[o++] = 'x';
                out[o++] = hex[p[0] >> 4];
                out[o++] = hex[p[0] & 15u];
                i++;
            }
        } else {
            if (o + 4u >= outcap)
                break;
            out[o++] = '\\';
            out[o++] = 'x';
            out[o++] = hex[*p >> 4];
            out[o++] = hex[*p & 15u];
            i++;
        }
    }
    if ((cut || i < n) && o + 3u < outcap) {
        out[o++] = '.';
        out[o++] = '.';
        out[o++] = '.';
    }
    out[o] = 0;
    return o;
}

int args_name_ok(const char* s, size_t n)
{
    size_t i;
    if (n == 0 || n > ARGS_MAX_NAME)
        return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        int al = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (i == 0 ? !al : !(al || c == '_' || c == '.' || c == '+' || c == '-'))
            return 0;
    }
    return 1;
}

int args_text_ok(const char* s, size_t n)
{
    size_t i = 0;
    if (n > ARGS_MAX_TEXT)
        return 0;
    while (i < n) {
        const unsigned char* p = (const unsigned char*)s + i;
        int l = utf8_len(p, n - i);
        if (!l)
            return 0;
        if (l == 1 && ((*p < 0x20 && *p != '\n') || *p == 0x7F))
            return 0;
        if (l == 2 && p[0] == 0xC2 && p[1] < 0xA0)
            return 0;
        i += (size_t)l;
    }
    return 1;
}

static int line_ok(const char* s, size_t n)
{
    return args_text_ok(s, n) && !memchr(s, '\n', n);
}

static int word_ok(const char* s, size_t n)
{
    size_t i;
    if (n == 0 || n > ARGS_MAX_NAME || !line_ok(s, n))
        return 0;
    for (i = 0; i < n; i++)
        if ((unsigned char)s[i] <= 0x20)
            return 0;
    return 1;
}

static int env_ok(const char* s, size_t n)
{
    size_t i;
    if (n == 0 || n > ARGS_MAX_NAME)
        return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        int al = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (!(al || (i && c >= '0' && c <= '9')))
            return 0;
    }
    return 1;
}

uint32_t args_hash(const char* s, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ (unsigned char)s[i]) * 16777619u;
    return h;
}

static int table_presize(args_table* t, uint32_t n)
{
    uint32_t cap = 8;
    while (cap < n * 2u)
        cap <<= 1;
    t->t = calloc(cap, sizeof *t->t);
    if (!t->t)
        return ARGS_E_NOMEM;
    t->mask = cap - 1u;
    t->n = 0;
    return ARGS_E_OK;
}

const args_slot_ent* args_table_find(const args_table* t, const char* s, size_t n)
{
    uint32_t i;
    if (!t->t)
        return NULL;
    i = args_hash(s, n) & t->mask;
    while (t->t[i].key) {
        if (t->t[i].len == n && memcmp(t->t[i].key, s, n) == 0)
            return &t->t[i];
        i = (i + 1u) & t->mask;
    }
    return NULL;
}

int args_table_put(args_table* t, const char* s, size_t n, void* ent)
{
    uint32_t i;
    if (!t->t || t->n + 1u > (t->mask + 1u) / 2u + 2u)
        return ARGS_E_NOMEM;
    i = args_hash(s, n) & t->mask;
    while (t->t[i].key) {
        if (t->t[i].len == n && memcmp(t->t[i].key, s, n) == 0)
            return ARGS_E_SPEC;
        i = (i + 1u) & t->mask;
    }
    t->t[i].key = s;
    t->t[i].len = (uint32_t)n;
    t->t[i].ent = ent;
    t->n++;
    return ARGS_E_OK;
}

args_spec* args_spec_new(void)
{
    args_spec* s = calloc(1, sizeof *s);
    args_cmd* r;
    if (!s)
        return NULL;
    args_arena_init(&s->arena);
    r = args_arena_alloc(&s->arena, sizeof *r);
    s->all = malloc(sizeof *s->all * 8u);
    if (!r || !s->all) {
        args_arena_free(&s->arena);
        free(s->all);
        free(s);
        return NULL;
    }
    memset(r, 0, sizeof *r);
    r->spec = s;
    r->name = args_arena_dup(&s->arena, "", 0);
    s->cap_cmds = 8;
    s->all[0] = r;
    s->n_cmds = 1;
    s->root = r;
    return s;
}

void args_spec_free(args_spec* s)
{
    uint32_t i;
    if (!s)
        return;
    for (i = 0; i < s->n_cmds; i++) {
        args_cmd* c = s->all[i];
        free(c->opts);
        free(c->pos);
        free(c->subs);
        free(c->groups);
        free(c->by_long.t);
        free(c->by_short.t);
        free(c->by_sub.t);
    }
    free(s->all);
    free(s->by_id);
    args_arena_free(&s->arena);
    free(s);
}

args_cmd* args_spec_root(args_spec* s)
{
    return s->root;
}

static int dup_list(args_arena* a, const char* const* v, uint32_t n, char*** out)
{
    uint32_t i;
    char** r;
    *out = NULL;
    if (!n)
        return ARGS_E_OK;
    r = args_arena_alloc(a, sizeof *r * n);
    if (!r)
        return ARGS_E_NOMEM;
    for (i = 0; i < n; i++) {
        r[i] = args_arena_dup(a, v[i], strlen(v[i]));
        if (!r[i])
            return ARGS_E_NOMEM;
    }
    *out = r;
    return ARGS_E_OK;
}

static char* opt_str(args_arena* a, const char* s)
{
    return s ? args_arena_dup(a, s, strlen(s)) : NULL;
}

static int check_text(args_status* st, const char* what, const char* s, int multiline)
{
    char e[96];
    size_t n;
    if (!s)
        return ARGS_E_OK;
    n = strlen(s);
    if (multiline ? args_text_ok(s, n) : line_ok(s, n))
        return ARGS_E_OK;
    (void)args_escape(s, n, 40, e, sizeof e);
    args_set_status(st, ARGS_E_SPEC, "%s is not valid text (UTF-8 without control bytes%s, at most %u bytes): '%s'", what, multiline ? " but LF" : "", ARGS_MAX_TEXT, e);
    return ARGS_E_SPEC;
}

static int check_name(args_status* st, const char* what, const char* s)
{
    char e[96];
    if (s && args_name_ok(s, strlen(s)))
        return ARGS_E_OK;
    (void)args_escape(s ? s : "", s ? strlen(s) : 0, 40, e, sizeof e);
    args_set_status(st, ARGS_E_SPEC, "%s must match [A-Za-z0-9][A-Za-z0-9_.+-]* and be at most %u bytes: '%s'", what, ARGS_MAX_NAME, e);
    return ARGS_E_SPEC;
}

static int check_aliases(args_status* st, const char* const* a, uint32_t n)
{
    uint32_t i;
    if (n > ARGS_MAX_ALIASES) {
        args_set_status(st, ARGS_E_LIMIT, "more than %u aliases", ARGS_MAX_ALIASES);
        return ARGS_E_LIMIT;
    }
    for (i = 0; i < n; i++)
        if (check_name(st, "alias", a[i]))
            return ARGS_E_SPEC;
    return ARGS_E_OK;
}

static args_cmd* cmd_alloc(args_arena* a)
{
    args_cmd* c = args_arena_alloc(a, sizeof *c);
    if (c)
        memset(c, 0, sizeof *c);
    return c;
}

static args_opt* opt_alloc(args_arena* a)
{
    args_opt* o = args_arena_alloc(a, sizeof *o);
    if (o)
        memset(o, 0, sizeof *o);
    return o;
}

static int grow(void** p, uint32_t* cap, uint32_t n, size_t esz, uint32_t seed)
{
    if (n < *cap)
        return ARGS_E_OK;
    {
        uint32_t nc = *cap ? *cap * 2u : seed;
        void* np;
        if (esz == 0 || nc > SIZE_MAX / esz)
            return ARGS_E_NOMEM;
        np = realloc(*p, esz * nc);
        if (!np)
            return ARGS_E_NOMEM;
        *p = np;
        *cap = nc;
    }
    return ARGS_E_OK;
}

static int set_cmd_fields(args_cmd* c, const args_cmd_def* d, args_status* st)
{
    args_arena* a = &c->spec->arena;
    if (check_text(st, "description", d->description, 1) || check_text(st, "epilog", d->epilog, 1) || check_text(st, "version", d->version, 0)
        || check_text(st, "heading", d->heading, 0) || check_aliases(st, d->aliases, d->n_aliases))
        return ARGS_E_SPEC;
    if (c->parent && check_name(st, "command name", d->name))
        return ARGS_E_SPEC;
    if (!c->parent && d->name && d->name[0] && !args_name_ok(d->name, strlen(d->name))) {
        args_set_status(st, ARGS_E_SPEC, "program name must match [A-Za-z0-9][A-Za-z0-9_.+-]*");
        return ARGS_E_SPEC;
    }
    c->name = opt_str(a, d->name ? d->name : "");
    c->description = opt_str(a, d->description);
    c->epilog = opt_str(a, d->epilog);
    c->version = opt_str(a, d->version);
    c->heading = opt_str(a, d->heading);
    c->flags = d->flags;
    c->n_aliases = d->n_aliases;
    if (!c->name || (d->description && !c->description) || (d->epilog && !c->epilog) || (d->version && !c->version) || (d->heading && !c->heading)
        || dup_list(a, d->aliases, d->n_aliases, &c->aliases))
        return ARGS_E_NOMEM;
    return ARGS_E_OK;
}

int args_cmd_set(args_cmd* c, const args_cmd_def* d, args_status* st)
{
    if (c->spec->finalized) {
        args_set_status(st, ARGS_E_SPEC, "the spec is finalized");
        return ARGS_E_SPEC;
    }
    return set_cmd_fields(c, d, st);
}

args_cmd* args_cmd_add(args_cmd* parent, const args_cmd_def* d, args_status* st)
{
    args_spec* s = parent->spec;
    args_cmd* c;
    if (s->finalized) {
        args_set_status(st, ARGS_E_SPEC, "the spec is finalized");
        return NULL;
    }
    if (s->n_cmds >= ARGS_MAX_CMDS) {
        args_set_status(st, ARGS_E_LIMIT, "more than %u commands", ARGS_MAX_CMDS);
        return NULL;
    }
    if (parent->depth + 1u > ARGS_MAX_DEPTH) {
        args_set_status(st, ARGS_E_LIMIT, "commands nest deeper than %u levels", ARGS_MAX_DEPTH);
        return NULL;
    }
    if (parent->n_pos) {
        args_set_status(st, ARGS_E_SPEC, "a command with positional arguments cannot have subcommands");
        return NULL;
    }
    c = cmd_alloc(&s->arena);
    if (!c || grow((void**)&s->all, &s->cap_cmds, s->n_cmds, sizeof *s->all, 8) || grow((void**)&parent->subs, &parent->cap_subs, parent->n_subs, sizeof *parent->subs, 4)) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return NULL;
    }
    c->spec = s;
    c->parent = parent;
    c->depth = parent->depth + 1u;
    if (set_cmd_fields(c, d, st)) {
        if (st && st->code == 0)
            st->code = ARGS_E_NOMEM;
        return NULL;
    }
    c->id = s->n_cmds;
    s->all[s->n_cmds++] = c;
    parent->subs[parent->n_subs++] = c;
    return c;
}

static int check_values(args_status* st, uint32_t type, uint32_t item, const char* const* choices, uint32_t nch, const char* const* defs, uint32_t ndefs, uint32_t has_range,
    int64_t imin, int64_t imax, double fmin, double fmax, const char* implicit, const char* what)
{
    uint32_t i, vt = type == ARGS_T_LIST ? item : type;
    args_val v;
    if (nch > ARGS_MAX_CHOICES) {
        args_set_status(st, ARGS_E_LIMIT, "%s: more than %u choices", what, ARGS_MAX_CHOICES);
        return ARGS_E_LIMIT;
    }
    if ((vt == ARGS_T_ENUM) != (nch > 0)) {
        args_set_status(st, ARGS_E_SPEC, "%s: choices are required for enum and refused for other types", what);
        return ARGS_E_SPEC;
    }
    for (i = 0; i < nch; i++) {
        uint32_t j;
        if (!choices[i] || !word_ok(choices[i], strlen(choices[i]))) {
            args_set_status(st, ARGS_E_SPEC, "%s: a choice must be non-empty text without whitespace or control bytes", what);
            return ARGS_E_SPEC;
        }
        for (j = 0; j < i; j++)
            if (!strcmp(choices[i], choices[j])) {
                args_set_status(st, ARGS_E_SPEC, "%s: duplicate choice", what);
                return ARGS_E_SPEC;
            }
    }
    if (has_range) {
        if (vt != ARGS_T_INT && vt != ARGS_T_FLOAT) {
            args_set_status(st, ARGS_E_SPEC, "%s: min and max apply to int and float only", what);
            return ARGS_E_SPEC;
        }
        if (vt == ARGS_T_INT && (has_range & ARGS_R_MIN) && (has_range & ARGS_R_MAX) && imin > imax) {
            args_set_status(st, ARGS_E_SPEC, "%s: min is greater than max", what);
            return ARGS_E_SPEC;
        }
        if (vt == ARGS_T_FLOAT && (((has_range & ARGS_R_MIN) && !(fmin == fmin)) || ((has_range & ARGS_R_MAX) && !(fmax == fmax)) || (((has_range & 3u) == 3u) && fmin > fmax))) {
            args_set_status(st, ARGS_E_SPEC, "%s: min and max must be numbers with min <= max", what);
            return ARGS_E_SPEC;
        }
    }
    for (i = 0; i < ndefs; i++) {
        int rc;
        if (!defs[i] || !line_ok(defs[i], strlen(defs[i]))) {
            args_set_status(st, ARGS_E_SPEC, "%s: a default must be single-line text", what);
            return ARGS_E_SPEC;
        }
        rc = args_scalar_parse(vt, choices, nch, has_range, imin, imax, fmin, fmax, defs[i], strlen(defs[i]), &v);
        if (rc) {
            char e[96];
            (void)args_escape(defs[i], strlen(defs[i]), 40, e, sizeof e);
            args_set_status(st, ARGS_E_SPEC, "%s: default '%s' is not a valid value", what, e);
            return ARGS_E_SPEC;
        }
    }
    if (implicit) {
        int rc = args_scalar_parse(vt, choices, nch, has_range, imin, imax, fmin, fmax, implicit, strlen(implicit), &v);
        if (rc || !line_ok(implicit, strlen(implicit))) {
            args_set_status(st, ARGS_E_SPEC, "%s: the implicit value is not valid", what);
            return ARGS_E_SPEC;
        }
    }
    return ARGS_E_OK;
}

int args_opt_add(args_cmd* c, const args_opt_def* d, args_status* st)
{
    args_spec* s = c->spec;
    args_arena* a = &s->arena;
    args_opt* o;
    char what[160];
    uint32_t i, vt;
    int rc;
    if (s->finalized) {
        args_set_status(st, ARGS_E_SPEC, "the spec is finalized");
        return ARGS_E_SPEC;
    }
    if (s->n_user_opts >= ARGS_MAX_OPTS || c->n_opts >= ARGS_MAX_OPTS) {
        args_set_status(st, ARGS_E_LIMIT, "more than %u options", ARGS_MAX_OPTS);
        return ARGS_E_LIMIT;
    }
    if (check_name(st, "option name", d->name))
        return ARGS_E_SPEC;
    (void)snprintf(what, sizeof what, "option --%s", d->name);
    if (d->short_name && !(strlen(d->short_name) == 1 && ((d->short_name[0] >= 'a' && d->short_name[0] <= 'z') || (d->short_name[0] >= 'A' && d->short_name[0] <= 'Z') || (d->short_name[0] >= '0' && d->short_name[0] <= '9')))) {
        args_set_status(st, ARGS_E_SPEC, "%s: the short name must be one ASCII letter or digit", what);
        return ARGS_E_SPEC;
    }
    if (check_aliases(st, d->aliases, d->n_aliases) || check_text(st, "description", d->description, 1) || check_text(st, "placeholder", d->placeholder, 0)
        || check_text(st, "heading", d->heading, 0) || check_text(st, "deprecated", d->deprecated, 0))
        return ARGS_E_SPEC;
    if (d->placeholder && !word_ok(d->placeholder, strlen(d->placeholder))) {
        args_set_status(st, ARGS_E_SPEC, "%s: the placeholder must be a word without whitespace", what);
        return ARGS_E_SPEC;
    }
    if (d->env && !env_ok(d->env, strlen(d->env))) {
        args_set_status(st, ARGS_E_SPEC, "%s: the env name must match [A-Za-z_][A-Za-z0-9_]*", what);
        return ARGS_E_SPEC;
    }
    if (d->n_conflicts > ARGS_MAX_REFS || d->n_requires > ARGS_MAX_REFS) {
        args_set_status(st, ARGS_E_LIMIT, "%s: too many conflicts or requires", what);
        return ARGS_E_LIMIT;
    }
    if (d->type > ARGS_T_PATH) {
        args_set_status(st, ARGS_E_SPEC, "%s: unknown type", what);
        return ARGS_E_SPEC;
    }
    vt = d->type == ARGS_T_LIST ? d->item_type : d->type;
    if (d->type == ARGS_T_LIST && (vt == ARGS_T_LIST || vt == ARGS_T_BOOL || vt == ARGS_T_COUNT || vt > ARGS_T_PATH)) {
        args_set_status(st, ARGS_E_SPEC, "%s: a list holds string, int, float, enum or path items", what);
        return ARGS_E_SPEC;
    }
    if (d->delimiter != 0 && (d->type != ARGS_T_LIST || d->delimiter < 0x21 || d->delimiter > 0x7E || d->delimiter == '-' || (d->delimiter >= '0' && d->delimiter <= '9')
            || (d->delimiter >= 'A' && d->delimiter <= 'Z') || (d->delimiter >= 'a' && d->delimiter <= 'z'))) {
        args_set_status(st, ARGS_E_SPEC, "%s: a delimiter is one ASCII punctuation byte (not '-') and only a list takes one", what);
        return ARGS_E_SPEC;
    }
    if ((d->flags & ARGS_F_NEGATABLE) && d->type != ARGS_T_BOOL) {
        args_set_status(st, ARGS_E_SPEC, "%s: only a bool can be negatable", what);
        return ARGS_E_SPEC;
    }
    if (d->implicit && (d->type == ARGS_T_BOOL || d->type == ARGS_T_COUNT)) {
        args_set_status(st, ARGS_E_SPEC, "%s: bool and count take no value, so no implicit value", what);
        return ARGS_E_SPEC;
    }
    if ((d->flags & ARGS_F_REQUIRED) && (d->n_defaults || (d->flags & ARGS_F_GLOBAL))) {
        args_set_status(st, ARGS_E_SPEC, "%s: a required option has no default and is not global", what);
        return ARGS_E_SPEC;
    }
    if ((d->flags & ARGS_F_REQUIRED) && (d->type == ARGS_T_BOOL || d->type == ARGS_T_COUNT)) {
        args_set_status(st, ARGS_E_SPEC, "%s: a bool or count is always present, so it cannot be required", what);
        return ARGS_E_SPEC;
    }
    if (d->type != ARGS_T_LIST && d->type != ARGS_T_COUNT && d->n_defaults > 1u) {
        args_set_status(st, ARGS_E_SPEC, "%s: only a list takes several defaults", what);
        return ARGS_E_SPEC;
    }
    if (d->type == ARGS_T_COUNT) {
        if (d->n_defaults > 1u) {
            args_set_status(st, ARGS_E_SPEC, "%s: a count takes one default", what);
            return ARGS_E_SPEC;
        }
    }
    if (d->n_defaults > ARGS_MAX_ITEMS) {
        args_set_status(st, ARGS_E_LIMIT, "%s: too many defaults", what);
        return ARGS_E_LIMIT;
    }
    if (d->type == ARGS_T_COUNT && d->has_range) {
        args_set_status(st, ARGS_E_SPEC, "%s: a count has no range", what);
        return ARGS_E_SPEC;
    }
    rc = check_values(st, d->type, d->item_type, d->choices, d->n_choices, d->defaults, d->n_defaults, d->has_range,
        d->imin, d->imax, d->fmin, d->fmax, d->implicit, what);
    if (rc)
        return rc;
    if (grow((void**)&c->opts, &c->cap_opts, c->n_opts, sizeof *c->opts, 8)) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    o = opt_alloc(a);
    if (!o) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    o->name = opt_str(a, d->name);
    o->placeholder = opt_str(a, d->placeholder);
    o->description = opt_str(a, d->description);
    o->env = opt_str(a, d->env);
    o->heading = opt_str(a, d->heading);
    o->deprecated = opt_str(a, d->deprecated);
    o->implicit = opt_str(a, d->implicit);
    if (!o->name || (d->placeholder && !o->placeholder) || (d->description && !o->description) || (d->env && !o->env) || (d->heading && !o->heading)
        || (d->deprecated && !o->deprecated) || (d->implicit && !o->implicit) || dup_list(a, d->aliases, d->n_aliases, &o->aliases)
        || dup_list(a, d->choices, d->n_choices, &o->choices) || dup_list(a, d->defaults, d->n_defaults, &o->defaults)
        || dup_list(a, d->conflicts, d->n_conflicts, &o->conflict_names) || dup_list(a, d->requires_, d->n_requires, &o->require_names)) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    for (i = 0; i < d->n_conflicts; i++)
        if (!args_name_ok(o->conflict_names[i], strlen(o->conflict_names[i]))) {
            args_set_status(st, ARGS_E_SPEC, "%s: a conflicts entry must be an option name", what);
            return ARGS_E_SPEC;
        }
    for (i = 0; i < d->n_requires; i++)
        if (!args_name_ok(o->require_names[i], strlen(o->require_names[i]))) {
            args_set_status(st, ARGS_E_SPEC, "%s: a requires entry must be an option name", what);
            return ARGS_E_SPEC;
        }
    o->n_aliases = d->n_aliases;
    o->n_choices = d->n_choices;
    o->n_defaults = d->n_defaults;
    o->n_conflicts = d->n_conflicts;
    o->n_requires = d->n_requires;
    o->type = d->type;
    o->item_type = d->type == ARGS_T_LIST ? d->item_type : d->type;
    o->flags = d->flags;
    o->has_range = d->has_range;
    o->delimiter = d->delimiter;
    o->imin = d->imin;
    o->imax = d->imax;
    o->fmin = d->fmin;
    o->fmax = d->fmax;
    o->short_ch = d->short_name ? (unsigned char)d->short_name[0] : 0;
    o->owner = c;
    o->kind = ARGS_K_USER;
    c->opts[c->n_opts++] = o;
    s->n_user_opts++;
    return ARGS_E_OK;
}

int args_pos_add(args_cmd* c, const args_pos_def* d, args_status* st)
{
    args_arena* a = &c->spec->arena;
    args_pos* p;
    uint32_t i;
    char what[160];
    int rc;
    if (c->spec->finalized) {
        args_set_status(st, ARGS_E_SPEC, "the spec is finalized");
        return ARGS_E_SPEC;
    }
    if (c->n_pos >= ARGS_MAX_POS) {
        args_set_status(st, ARGS_E_LIMIT, "more than %u positional arguments", ARGS_MAX_POS);
        return ARGS_E_LIMIT;
    }
    if (c->n_subs) {
        args_set_status(st, ARGS_E_SPEC, "a command with subcommands cannot have positional arguments");
        return ARGS_E_SPEC;
    }
    if (check_name(st, "positional name", d->name))
        return ARGS_E_SPEC;
    (void)snprintf(what, sizeof what, "argument %s", d->name);
    if (check_text(st, "description", d->description, 1) || check_text(st, "placeholder", d->placeholder, 0))
        return ARGS_E_SPEC;
    if (d->placeholder && !word_ok(d->placeholder, strlen(d->placeholder))) {
        args_set_status(st, ARGS_E_SPEC, "%s: the placeholder must be a word without whitespace", what);
        return ARGS_E_SPEC;
    }
    if (d->type == ARGS_T_BOOL || d->type == ARGS_T_COUNT || d->type == ARGS_T_LIST || d->type > ARGS_T_PATH) {
        args_set_status(st, ARGS_E_SPEC, "%s: a positional is a string, int, float, enum or path (variadic gives a list)", what);
        return ARGS_E_SPEC;
    }
    for (i = 0; i < c->n_pos; i++) {
        if (!strcmp(c->pos[i].name, d->name)) {
            args_set_status(st, ARGS_E_SPEC, "%s: duplicate positional name", what);
            return ARGS_E_SPEC;
        }
        if (c->pos[i].flags & ARGS_F_VARIADIC) {
            args_set_status(st, ARGS_E_SPEC, "%s: nothing may follow a variadic positional", what);
            return ARGS_E_SPEC;
        }
        if (!(c->pos[i].flags & ARGS_F_REQUIRED) && (d->flags & ARGS_F_REQUIRED)) {
            args_set_status(st, ARGS_E_SPEC, "%s: a required positional cannot follow an optional one", what);
            return ARGS_E_SPEC;
        }
    }
    if ((d->flags & ARGS_F_REQUIRED) && d->n_defaults) {
        args_set_status(st, ARGS_E_SPEC, "%s: a required positional has no default", what);
        return ARGS_E_SPEC;
    }
    if (d->n_defaults > 1u && !(d->flags & ARGS_F_VARIADIC)) {
        args_set_status(st, ARGS_E_SPEC, "%s: only a variadic positional takes several defaults", what);
        return ARGS_E_SPEC;
    }
    rc = check_values(st, d->type, d->type, d->choices, d->n_choices, d->defaults, d->n_defaults, d->has_range, d->imin, d->imax, d->fmin, d->fmax, NULL, what);
    if (rc)
        return rc;
    if (grow((void**)&c->pos, &c->cap_pos, c->n_pos, sizeof *c->pos, 4)) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    p = &c->pos[c->n_pos];
    memset(p, 0, sizeof *p);
    p->name = opt_str(a, d->name);
    p->placeholder = opt_str(a, d->placeholder);
    p->description = opt_str(a, d->description);
    if (!p->name || (d->placeholder && !p->placeholder) || (d->description && !p->description) || dup_list(a, d->choices, d->n_choices, &p->choices)
        || dup_list(a, d->defaults, d->n_defaults, &p->defaults)) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    p->n_choices = d->n_choices;
    p->n_defaults = d->n_defaults;
    p->type = d->type;
    p->flags = d->flags;
    p->has_range = d->has_range;
    p->imin = d->imin;
    p->imax = d->imax;
    p->fmin = d->fmin;
    p->fmax = d->fmax;
    c->n_pos++;
    return ARGS_E_OK;
}

int args_group_add(args_cmd* c, const args_group_def* d, args_status* st)
{
    args_arena* a = &c->spec->arena;
    args_group* g;
    uint32_t i;
    if (c->spec->finalized) {
        args_set_status(st, ARGS_E_SPEC, "the spec is finalized");
        return ARGS_E_SPEC;
    }
    if (d->n_options < 1u || d->n_options > ARGS_MAX_REFS) {
        args_set_status(st, ARGS_E_SPEC, "a group lists 1 to %u options", ARGS_MAX_REFS);
        return ARGS_E_SPEC;
    }
    for (i = 0; i < d->n_options; i++)
        if (!d->options[i] || !args_name_ok(d->options[i], strlen(d->options[i]))) {
            args_set_status(st, ARGS_E_SPEC, "a group entry must be an option name");
            return ARGS_E_SPEC;
        }
    if (grow((void**)&c->groups, &c->cap_groups, c->n_groups, sizeof *c->groups, 2)) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    g = &c->groups[c->n_groups];
    memset(g, 0, sizeof *g);
    if (dup_list(a, d->options, d->n_options, &g->names)) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    g->n = d->n_options;
    g->flags = d->flags;
    c->n_groups++;
    return ARGS_E_OK;
}

const args_opt* args_find_long(const args_cmd* leaf, const char* s, size_t n)
{
    const args_cmd* c;
    for (c = leaf; c; c = c->parent) {
        const args_slot_ent* e = args_table_find(&c->by_long, s, n);
        if (e && (c == leaf || (((const args_opt*)e->ent)->flags & ARGS_F_GLOBAL)))
            return e->ent;
    }
    return NULL;
}

const args_opt* args_find_short(const args_cmd* leaf, unsigned ch)
{
    const args_cmd* c;
    char k = (char)ch;
    for (c = leaf; c; c = c->parent) {
        const args_slot_ent* e = args_table_find(&c->by_short, &k, 1);
        if (e && (c == leaf || (((const args_opt*)e->ent)->flags & ARGS_F_GLOBAL)))
            return e->ent;
    }
    return NULL;
}

const args_cmd* args_find_sub(const args_cmd* c, const char* s, size_t n)
{
    const args_slot_ent* e = args_table_find(&c->by_sub, s, n);
    return e ? e->ent : NULL;
}

const args_cmd* args_cmd_find(const args_cmd* c, const char* name, size_t n)
{
    return args_find_sub(c, name, n);
}

static const args_opt* find_any_in_chain(const args_cmd* c, const char* s, size_t n)
{
    for (; c; c = c->parent) {
        const args_slot_ent* e = args_table_find(&c->by_long, s, n);
        if (e)
            return e->ent;
    }
    return NULL;
}

static int table_reserve(const args_table* t, uint32_t extra)
{
    return t->t && t->n + extra <= (t->mask + 1u) / 2u + 2u ? ARGS_E_OK : ARGS_E_NOMEM;
}

static int add_opt_to_tables(args_cmd* c, args_opt* o, args_status* st)
{
    uint32_t i;
    int rc = table_reserve(&c->by_long, 1u + o->n_aliases);
    if (!rc)
        rc = table_reserve(&c->by_short, 1u);
    if (rc) {
        args_set_status(st, rc, "out of memory");
        return rc;
    }
    rc = args_table_put(&c->by_long, o->name, strlen(o->name), o);
    if (rc) {
        args_set_status(st, rc == ARGS_E_SPEC ? ARGS_E_SPEC : rc, "duplicate option name '%s' in command '%s'", o->name, c->name);
        return rc;
    }
    for (i = 0; i < o->n_aliases; i++) {
        rc = args_table_put(&c->by_long, o->aliases[i], strlen(o->aliases[i]), o);
        if (rc) {
            args_set_status(st, rc == ARGS_E_SPEC ? ARGS_E_SPEC : rc, "duplicate option alias '%s' in command '%s'", o->aliases[i], c->name);
            return rc;
        }
    }
    if (o->short_ch) {
        rc = args_table_put(&c->by_short, (const char*)&o->short_ch, 1, o);
        if (rc) {
            args_set_status(st, rc == ARGS_E_SPEC ? ARGS_E_SPEC : rc, "duplicate short option '-%c' in command '%s'", o->short_ch, c->name);
            return rc;
        }
    }
    return ARGS_E_OK;
}

static int synth(args_cmd* c, uint32_t kind, const char* name, unsigned short_ch, const char* desc, args_status* st)
{
    args_arena* a = &c->spec->arena;
    args_opt* o = args_arena_alloc(a, sizeof *o);
    if (!o || grow((void**)&c->opts, &c->cap_opts, c->n_opts, sizeof *c->opts, 8)) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    memset(o, 0, sizeof *o);
    o->name = args_arena_dup(a, name, strlen(name));
    o->description = args_arena_dup(a, desc, strlen(desc));
    if (!o->name || !o->description) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    o->type = ARGS_T_BOOL;
    o->item_type = ARGS_T_BOOL;
    o->kind = kind;
    o->owner = c;
    o->short_ch = (unsigned char)(short_ch && !args_find_short(c, short_ch) ? short_ch : 0);
    o->id = c->spec->n_opts++;
    c->opts[c->n_opts++] = o;
    return add_opt_to_tables(c, o, st);
}

static uint32_t digits_of(const args_cmd* c, int only_global)
{
    uint32_t i;
    for (i = 0; i < c->n_opts; i++) {
        const args_opt* o = c->opts[i];
        if (o->short_ch >= '0' && o->short_ch <= '9' && (!only_global || (o->flags & ARGS_F_GLOBAL)))
            return 1;
    }
    return 0;
}

static int resolve_refs(args_cmd* c, args_status* st)
{
    uint32_t i, k;
    for (i = 0; i < c->n_opts; i++) {
        args_opt* o = c->opts[i];
        if (o->kind != ARGS_K_USER)
            continue;
        if (o->n_conflicts && !(o->conflicts = args_arena_alloc(&c->spec->arena, sizeof(uint32_t) * o->n_conflicts)))
            return ARGS_E_NOMEM;
        if (o->n_requires && !(o->requires_ = args_arena_alloc(&c->spec->arena, sizeof(uint32_t) * o->n_requires)))
            return ARGS_E_NOMEM;
        for (k = 0; k < o->n_conflicts + o->n_requires; k++) {
            int req = k >= o->n_conflicts;
            const char* nm = req ? o->require_names[k - o->n_conflicts] : o->conflict_names[k];
            const args_opt* t = find_any_in_chain(c, nm, strlen(nm));
            if (!t || t->kind != ARGS_K_USER || t == o) {
                args_set_status(st, ARGS_E_SPEC, "option --%s: %s '%s' %s", o->name, req ? "requires" : "conflicts with", nm, t == o ? "itself" : "is not an option of this command or its parents");
                return ARGS_E_SPEC;
            }
            if (req)
                o->requires_[k - o->n_conflicts] = t->id;
            else
                o->conflicts[k] = t->id;
        }
    }
    for (i = 0; i < c->n_groups; i++) {
        args_group* g = &c->groups[i];
        g->ids = args_arena_alloc(&c->spec->arena, sizeof(uint32_t) * g->n);
        if (!g->ids)
            return ARGS_E_NOMEM;
        for (k = 0; k < g->n; k++) {
            const args_opt* t = args_table_find(&c->by_long, g->names[k], strlen(g->names[k])) ? args_table_find(&c->by_long, g->names[k], strlen(g->names[k]))->ent : NULL;
            if (!t || t->kind != ARGS_K_USER) {
                args_set_status(st, ARGS_E_SPEC, "group of command '%s': '%s' is not an option of this command", c->name, g->names[k]);
                return ARGS_E_SPEC;
            }
            g->ids[k] = t->id;
        }
    }
    return ARGS_E_OK;
}

static int cmd_tables(args_cmd* c, uint32_t* id, args_status* st)
{
    uint32_t i;
    uint32_t nl = 2, ns = 2, nsub = 0;
    for (i = 0; i < c->n_subs; i++)
        nsub += 1u + c->subs[i]->n_aliases;
    for (i = 0; i < c->n_opts; i++) {
        nl += 1u + c->opts[i]->n_aliases;
        ns += c->opts[i]->short_ch ? 1u : 0u;
        c->opts[i]->id = (*id)++;
    }
    if (table_presize(&c->by_long, nl) || table_presize(&c->by_short, ns) || table_presize(&c->by_sub, nsub + 2u)) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    for (i = 0; i < c->n_opts; i++) {
        int rc = add_opt_to_tables(c, c->opts[i], st);
        if (rc)
            return rc;
    }
    for (i = 0; i < c->n_subs; i++) {
        args_cmd* sc = c->subs[i];
        uint32_t k;
        int rc = table_reserve(&c->by_sub, 1u + sc->n_aliases);
        if (rc) {
            args_set_status(st, rc, "out of memory");
            return rc;
        }
        rc = args_table_put(&c->by_sub, sc->name, strlen(sc->name), sc);
        for (k = 0; !rc && k < sc->n_aliases; k++)
            rc = args_table_put(&c->by_sub, sc->aliases[k], strlen(sc->aliases[k]), sc);
        if (rc) {
            args_set_status(st, rc == ARGS_E_SPEC ? ARGS_E_SPEC : rc, "duplicate command name or alias '%s' under '%s'", sc->name, c->name);
            return rc;
        }
    }
    return ARGS_E_OK;
}

int args_spec_finalize(args_spec* s, args_status* st)
{
    uint32_t ci, i;
    uint32_t id = 0;
    if (s->finalized)
        return ARGS_E_OK;
    for (ci = 0; ci < s->n_cmds; ci++) {
        int rc = cmd_tables(s->all[ci], &id, st);
        if (rc)
            return rc;
    }
    s->n_opts = id;
    for (ci = 1; ci < s->n_cmds; ci++) {
        args_cmd* c = s->all[ci];
        const args_cmd* p;
        for (i = 0; i < c->n_opts; i++) {
            const args_opt* o = c->opts[i];
            for (p = c->parent; p; p = p->parent) {
                uint32_t k;
                if (args_table_find(&p->by_long, o->name, strlen(o->name))) {
                    args_set_status(st, ARGS_E_SPEC, "option --%s of '%s' is already defined by the parent command '%s'", o->name, c->name, p->name);
                    return ARGS_E_SPEC;
                }
                for (k = 0; k < o->n_aliases; k++)
                    if (args_table_find(&p->by_long, o->aliases[k], strlen(o->aliases[k]))) {
                        args_set_status(st, ARGS_E_SPEC, "option alias --%s of '%s' is already defined by the parent command '%s'", o->aliases[k], c->name, p->name);
                        return ARGS_E_SPEC;
                    }
                if (o->short_ch) {
                    const args_slot_ent* e = args_table_find(&p->by_short, (const char*)&o->short_ch, 1);
                    if (e && (((const args_opt*)e->ent)->flags & ARGS_F_GLOBAL)) {
                        args_set_status(st, ARGS_E_SPEC, "short option -%c of '%s' is already a global option of '%s'", o->short_ch, c->name, p->name);
                        return ARGS_E_SPEC;
                    }
                }
            }
        }
    }
    for (ci = 0; ci < s->n_cmds; ci++) {
        args_cmd* c = s->all[ci];
        int rc;
        uint32_t inherited = c->parent ? (c->parent->digit_short & 2u) : 0;
        if (!(c->flags & ARGS_F_NO_HELP)) {
            if (!args_find_long(c, "help", 4)) {
                rc = synth(c, ARGS_K_HELP, "help", 'h', "Print help", st);
                if (rc)
                    return rc;
            }
            if (c->n_subs && !args_find_sub(c, "help", 4))
                c->help_cmd = 1;
        }
        if (!c->parent && c->version && !args_find_long(c, "version", 7)) {
            rc = synth(c, ARGS_K_VERSION, "version", 'V', "Print version", st);
            if (rc)
                return rc;
        }
        c->digit_short = digits_of(c, 0) | inherited | (digits_of(c, 1) ? 2u : 0u);
        if (c->digit_short & 2u)
            c->digit_short |= 1u;
        if (c->n_subs && c->n_pos) {
            args_set_status(st, ARGS_E_SPEC, "command '%s' has both subcommands and positional arguments", c->name);
            return ARGS_E_SPEC;
        }
        rc = resolve_refs(c, st);
        if (rc) {
            if (rc == ARGS_E_NOMEM)
                args_set_status(st, rc, "out of memory");
            return rc;
        }
    }
    s->by_id = calloc(s->n_opts ? s->n_opts : 1u, sizeof *s->by_id);
    if (!s->by_id) {
        args_set_status(st, ARGS_E_NOMEM, "out of memory");
        return ARGS_E_NOMEM;
    }
    for (ci = 0; ci < s->n_cmds; ci++)
        for (i = 0; i < s->all[ci]->n_opts; i++)
            s->by_id[s->all[ci]->opts[i]->id] = s->all[ci]->opts[i];
    s->finalized = 1;
    return ARGS_E_OK;
}

const char* args_cmd_name(const args_cmd* c)
{
    return c->name;
}

const char* args_cmd_version(const args_cmd* c)
{
    return c->version;
}

const args_cmd* args_cmd_parent(const args_cmd* c)
{
    return c->parent;
}

const char* args_opt_name(const args_opt* o)
{
    return o->name;
}

uint32_t args_opt_type(const args_opt* o)
{
    return o->type;
}

uint32_t args_opt_item_type(const args_opt* o)
{
    return o->item_type;
}

uint32_t args_opt_flags(const args_opt* o)
{
    return o->flags;
}

const char* args_pos_name(const args_pos* p)
{
    return p->name;
}

uint32_t args_pos_type(const args_pos* p)
{
    return p->type;
}

uint32_t args_pos_flags(const args_pos* p)
{
    return p->flags;
}

int args_chain_of(const args_cmd* leaf, const args_cmd** chain, uint32_t* depth)
{
    uint32_t n = 0, i;
    const args_cmd* c;
    for (c = leaf; c; c = c->parent)
        n++;
    if (n > ARGS_MAX_DEPTH + 1u)
        return ARGS_E_LIMIT;
    *depth = n;
    for (c = leaf, i = n; c; c = c->parent)
        chain[--i] = c;
    return ARGS_E_OK;
}
