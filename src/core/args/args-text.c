#include "args-int.h"
#include "../dyn-unicode-width.h"

#define HELP_INDENT 2u
#define HELP_STACK_INDENT 6u
#define HELP_MIN_DESC 12u
#define HELP_MAX_HEADINGS 64u

typedef struct {
    size_t lo, ll, ro, rl;
    uint32_t heading;
} hent;

typedef struct {
    dyn_sb_t* out;
    uint32_t width;
    dyn_sb_t lb, rb;
    hent* e;
    uint32_t n, cap;
    int oom;
} hctx;

static uint32_t osa_banded(const char* a, size_t la, const char* b, size_t lb, uint32_t thr)
{
    uint16_t m[3][132];
    uint32_t inf = 1000u, i, j;
    uint16_t* prev2 = m[0];
    uint16_t* prev = m[1];
    uint16_t* cur = m[2];
    if (la > 128u || lb > 128u)
        return inf;
    for (j = 0; j <= lb; j++)
        prev[j] = (uint16_t)j;
    for (j = 0; j <= lb; j++)
        prev2[j] = (uint16_t)inf;
    for (i = 1; i <= la; i++) {
        uint32_t lo = i > thr ? i - thr : 1u, hi = i + thr < lb ? i + thr : (uint32_t)lb, best = inf;
        for (j = 0; j <= lb; j++)
            cur[j] = (uint16_t)inf;
        if (lo == 1u)
            cur[0] = (uint16_t)i;
        for (j = lo; j <= hi; j++) {
            uint32_t cost = a[i - 1u] == b[j - 1u] ? 0u : 1u;
            uint32_t v = prev[j - 1u] + cost;
            if (prev[j] + 1u < v)
                v = prev[j] + 1u;
            if (cur[j - 1u] + 1u < v)
                v = cur[j - 1u] + 1u;
            if (i > 1u && j > 1u && a[i - 1u] == b[j - 2u] && a[i - 2u] == b[j - 1u] && prev2[j - 2u] + 1u < v)
                v = prev2[j - 2u] + 1u;
            if (v > inf)
                v = inf;
            cur[j] = (uint16_t)v;
            if (v < best)
                best = v;
        }
        if (best > thr && (lo > 1u || best > thr))
            if (best >= inf || best > thr)
                return inf;
        {
            uint16_t* t = prev2;
            prev2 = prev;
            prev = cur;
            cur = t;
        }
    }
    return prev[lb];
}

uint32_t args_suggest(const char* needle, size_t nlen, const char* const* cands, uint32_t ncands, uint32_t* out, uint32_t max_out)
{
    uint32_t thr = nlen <= 3u ? 1u : nlen <= 7u ? 2u : 3u;
    uint32_t score[8], k = 0, i, j;
    if (nlen == 0 || nlen > 128u || max_out == 0 || max_out > 8u)
        return 0;
    for (i = 0; i < ncands; i++) {
        size_t lc = strlen(cands[i]);
        uint32_t d;
        int prefix = nlen >= 3u && lc > nlen && memcmp(cands[i], needle, nlen) == 0;
        if (lc == nlen && memcmp(cands[i], needle, nlen) == 0)
            continue;
        if (!prefix && (lc + thr < nlen || nlen + thr < lc))
            continue;
        d = prefix ? thr : osa_banded(needle, nlen, cands[i], lc, thr);
        if (d > thr)
            continue;
        for (j = 0; j < k; j++)
            if (!strcmp(cands[out[j]], cands[i]))
                break;
        if (j < k)
            continue;
        if (k == max_out && d >= score[k - 1u])
            continue;
        j = k < max_out ? k : max_out - 1u;
        while (j > 0 && score[j - 1u] > d) {
            score[j] = score[j - 1u];
            out[j] = out[j - 1u];
            j--;
        }
        score[j] = d;
        out[j] = i;
        if (k < max_out)
            k++;
    }
    return k;
}

size_t args_display_width(const char* s, size_t n)
{
    uw_opts o = uw_opts_default();
    uint64_t c = 0;
    if (uw_width(&o, (const uint8_t*)s, n, &c))
        return n;
    return (size_t)c;
}

typedef struct {
    dyn_sb_t* out;
    const char* base;
    uint32_t indent;
    int first;
} wrapctx;

static int wrap_emit(void* ud, size_t off, size_t len)
{
    wrapctx* w = ud;
    uint32_t i;
    if (!w->first)
        for (i = 0; i < w->indent; i++)
            dyn_sb_putc(w->out, ' ');
    w->first = 0;
    dyn_sb_put(w->out, w->base + off, len);
    dyn_sb_putc(w->out, '\n');
    return 0;
}

int args_wrap_text(dyn_sb_t* out, const char* s, size_t n, uint32_t indent, uint32_t width)
{
    size_t i = 0;
    uint32_t cols = width > indent ? width - indent : 1u;
    wrapctx w;
    uw_opts o = uw_opts_default();
    w.out = out;
    w.indent = indent;
    w.first = 1;
    while (n > 0 && s[n - 1u] == '\n')
        n--;
    if (n == 0) {
        dyn_sb_putc(out, '\n');
        return out->oom ? ARGS_E_NOMEM : ARGS_E_OK;
    }
    for (;;) {
        size_t j = i;
        while (j < n && s[j] != '\n')
            j++;
        if (j == i) {
            dyn_sb_putc(out, '\n');
            w.first = 0;
        } else {
            w.base = s + i;
            if (uw_wrap(&o, (const uint8_t*)s + i, j - i, cols, UW_WRAP_HARD | UW_WRAP_TRIM, wrap_emit, &w))
                return ARGS_E_NOMEM;
            if (w.first) {
                dyn_sb_putc(out, '\n');
                w.first = 0;
            }
        }
        if (j >= n)
            break;
        i = j + 1u;
    }
    return out->oom ? ARGS_E_NOMEM : ARGS_E_OK;
}

static void sb_spaces(dyn_sb_t* o, size_t n)
{
    while (n-- && !o->oom)
        dyn_sb_putc(o, ' ');
}

static void sb_join_choices(dyn_sb_t* b, char* const* v, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (i)
            dyn_sb_puts(b, ", ");
        dyn_sb_puts(b, v[i]);
    }
}

static uint32_t clamp_width(uint32_t w)
{
    return w < ARGS_WIDTH_MIN ? ARGS_WIDTH_MIN : w > ARGS_WIDTH_MAX ? ARGS_WIDTH_MAX : w;
}

static int ent_add(hctx* h, size_t lo, size_t ll, size_t ro, size_t rl, uint32_t heading)
{
    if (h->n == h->cap) {
        uint32_t nc = h->cap ? h->cap * 2u : 32u;
        hent* ne = realloc(h->e, sizeof *ne * nc);
        if (!ne) {
            h->oom = 1;
            return ARGS_E_NOMEM;
        }
        h->e = ne;
        h->cap = nc;
    }
    h->e[h->n].lo = lo;
    h->e[h->n].ll = ll;
    h->e[h->n].ro = ro;
    h->e[h->n].rl = rl;
    h->e[h->n].heading = heading;
    h->n++;
    return ARGS_E_OK;
}

static void opt_left(dyn_sb_t* b, const args_opt* o)
{
    char vn[ARGS_MAX_NAME + 1];
    const char* v;
    if (o->short_ch) {
        dyn_sb_putc(b, '-');
        dyn_sb_putc(b, (char)o->short_ch);
        dyn_sb_puts(b, ", ");
    } else
        dyn_sb_puts(b, "    ");
    dyn_sb_puts(b, "--");
    if (o->type == ARGS_T_BOOL && (o->flags & ARGS_F_NEGATABLE) && o->kind == ARGS_K_USER)
        dyn_sb_puts(b, "[no-]");
    dyn_sb_puts(b, o->name);
    if (o->type == ARGS_T_BOOL || o->type == ARGS_T_COUNT) {
        if (o->type == ARGS_T_COUNT)
            dyn_sb_puts(b, "...");
        return;
    }
    v = args_opt_vname(o, vn, sizeof vn);
    if (o->implicit) {
        dyn_sb_puts(b, "[=<");
        dyn_sb_puts(b, v);
        dyn_sb_puts(b, ">]");
    } else {
        dyn_sb_puts(b, " <");
        dyn_sb_puts(b, v);
        dyn_sb_putc(b, '>');
    }
    if (o->type == ARGS_T_LIST)
        dyn_sb_puts(b, "...");
}

static void annot(dyn_sb_t* b, int* any, const char* label, const char* v1, char* const* vs, uint32_t nvs)
{
    if (*any)
        dyn_sb_putc(b, ' ');
    *any = 1;
    dyn_sb_putc(b, '[');
    dyn_sb_puts(b, label);
    dyn_sb_puts(b, ": ");
    if (v1)
        dyn_sb_puts(b, v1);
    else
        sb_join_choices(b, vs, nvs);
    dyn_sb_putc(b, ']');
}

static void opt_right(dyn_sb_t* b, const args_opt* o)
{
    int any = 0;
    if (o->description && o->description[0]) {
        dyn_sb_puts(b, o->description);
        any = 1;
    }
    if (o->flags & ARGS_F_REQUIRED) {
        if (any)
            dyn_sb_putc(b, ' ');
        dyn_sb_puts(b, "[required]");
        any = 1;
    }
    if (o->env)
        annot(b, &any, "env", o->env, NULL, 0);
    if (o->n_defaults && o->type != ARGS_T_COUNT && !(o->type == ARGS_T_BOOL && o->defaults[0][0] == '0'))
        annot(b, &any, "default", NULL, o->defaults, o->n_defaults);
    if (o->type == ARGS_T_COUNT && o->n_defaults && strcmp(o->defaults[0], "0"))
        annot(b, &any, "default", o->defaults[0], NULL, 0);
    if (o->item_type == ARGS_T_ENUM && o->n_choices)
        annot(b, &any, "possible values", NULL, o->choices, o->n_choices);
    if (o->n_aliases) {
        uint32_t i;
        if (any)
            dyn_sb_putc(b, ' ');
        dyn_sb_puts(b, "[aliases: ");
        for (i = 0; i < o->n_aliases; i++) {
            if (i)
                dyn_sb_puts(b, ", ");
            dyn_sb_puts(b, "--");
            dyn_sb_puts(b, o->aliases[i]);
        }
        dyn_sb_putc(b, ']');
        any = 1;
    }
    if (o->deprecated)
        annot(b, &any, "deprecated", o->deprecated, NULL, 0);
}

static void pos_label(dyn_sb_t* b, const args_pos* p)
{
    dyn_sb_putc(b, (p->flags & ARGS_F_REQUIRED) ? '<' : '[');
    dyn_sb_puts(b, p->placeholder ? p->placeholder : p->name);
    dyn_sb_putc(b, (p->flags & ARGS_F_REQUIRED) ? '>' : ']');
    if (p->flags & ARGS_F_VARIADIC)
        dyn_sb_puts(b, "...");
}

static void usage_tokens(dyn_sb_t* b, const args_cmd* leaf)
{
    const args_cmd* chain[ARGS_MAX_DEPTH + 2];
    uint32_t depth = 0, i, k;
    int has_opts = 0;
    (void)args_chain_of(leaf, chain, &depth);
    for (i = 0; i < depth; i++) {
        if (i)
            dyn_sb_putc(b, ' ');
        dyn_sb_puts(b, chain[i]->name && chain[i]->name[0] ? chain[i]->name : "program");
    }
    for (i = 0; i < depth && !has_opts; i++)
        for (k = 0; k < chain[i]->n_opts; k++) {
            const args_opt* o = chain[i]->opts[k];
            if ((chain[i] == leaf || (o->flags & ARGS_F_GLOBAL)) && !(o->flags & ARGS_F_HIDDEN)) {
                has_opts = 1;
                break;
            }
        }
    if (has_opts)
        dyn_sb_puts(b, " [OPTIONS]");
    for (i = 0; i < leaf->n_pos; i++) {
        if (leaf->pos[i].flags & ARGS_F_HIDDEN)
            continue;
        dyn_sb_putc(b, ' ');
        pos_label(b, &leaf->pos[i]);
    }
    if (leaf->n_subs)
        dyn_sb_puts(b, (leaf->flags & ARGS_F_SUB_OPTIONAL) ? " [COMMAND]" : " <COMMAND>");
}

static int usage_line(dyn_sb_t* out, const args_cmd* leaf, uint32_t width)
{
    dyn_sb_t t;
    int rc;
    dyn_sb_init(&t);
    usage_tokens(&t, leaf);
    dyn_sb_puts(out, "Usage: ");
    rc = t.oom ? ARGS_E_NOMEM : args_wrap_text(out, t.p ? t.p : "", t.n, 7u, width);
    dyn_sb_free(&t);
    return rc;
}

int args_usage(const args_cmd* leaf, uint32_t width, dyn_sb_t* out)
{
    int rc = usage_line(out, leaf, clamp_width(width));
    return rc ? rc : out->oom ? ARGS_E_NOMEM : ARGS_E_OK;
}

static void flush_entries(hctx* h, uint32_t from, uint32_t to)
{
    uint32_t i, width = h->width, limit = width * 2u / 5u, maxl = 0;
    size_t col;
    for (i = from; i < to; i++) {
        size_t lw = args_display_width(h->lb.p + h->e[i].lo, h->e[i].ll);
        if (HELP_INDENT + lw <= limit && HELP_INDENT + lw + 2u + HELP_MIN_DESC <= width && lw > maxl)
            maxl = (uint32_t)lw;
    }
    col = HELP_INDENT + maxl + 2u;
    for (i = from; i < to; i++) {
        const char* l = h->lb.p + h->e[i].lo;
        const char* r = h->e[i].rl ? h->rb.p + h->e[i].ro : "";
        size_t lw = args_display_width(l, h->e[i].ll);
        int inl = HELP_INDENT + lw <= limit && HELP_INDENT + lw + 2u + HELP_MIN_DESC <= width;
        sb_spaces(h->out, HELP_INDENT);
        if (inl) {
            dyn_sb_put(h->out, l, h->e[i].ll);
            if (h->e[i].rl) {
                sb_spaces(h->out, col - HELP_INDENT - lw);
                (void)args_wrap_text(h->out, r, h->e[i].rl, (uint32_t)col, width);
            } else
                dyn_sb_putc(h->out, '\n');
        } else {
            {
                size_t ls = 0;
                while (ls < h->e[i].ll && l[ls] == ' ')
                    ls++;
                sb_spaces(h->out, ls);
                (void)args_wrap_text(h->out, l + ls, h->e[i].ll - ls, HELP_INDENT + (ls > 2u ? (uint32_t)ls : 2u), width);
            }
            if (h->e[i].rl) {
                sb_spaces(h->out, HELP_STACK_INDENT);
                (void)args_wrap_text(h->out, r, h->e[i].rl, HELP_STACK_INDENT, width);
            }
        }
    }
}

static void entry_reset(hctx* h)
{
    h->n = 0;
    h->lb.n = 0;
    h->rb.n = 0;
}

static int push_entry(hctx* h, uint32_t heading, void (*left)(dyn_sb_t*, const void*), const void* l, void (*right)(dyn_sb_t*, const void*), const void* r)
{
    size_t lo = h->lb.n, ro = h->rb.n;
    left(&h->lb, l);
    right(&h->rb, r);
    return ent_add(h, lo, h->lb.n - lo, ro, h->rb.n - ro, heading);
}

static void l_opt(dyn_sb_t* b, const void* v)
{
    opt_left(b, v);
}

static void r_opt(dyn_sb_t* b, const void* v)
{
    opt_right(b, v);
}

static void l_pos(dyn_sb_t* b, const void* v)
{
    pos_label(b, v);
}

static void r_pos(dyn_sb_t* b, const void* v)
{
    const args_pos* p = v;
    int any = 0;
    if (p->description && p->description[0]) {
        dyn_sb_puts(b, p->description);
        any = 1;
    }
    if (p->n_defaults)
        annot(b, &any, "default", NULL, p->defaults, p->n_defaults);
    if (p->type == ARGS_T_ENUM && p->n_choices)
        annot(b, &any, "possible values", NULL, p->choices, p->n_choices);
}

static void l_cmd(dyn_sb_t* b, const void* v)
{
    const args_cmd* c = v;
    uint32_t i;
    dyn_sb_puts(b, c->name);
    for (i = 0; i < c->n_aliases; i++) {
        dyn_sb_puts(b, ", ");
        dyn_sb_puts(b, c->aliases[i]);
    }
}

static void r_cmd(dyn_sb_t* b, const void* v)
{
    const args_cmd* c = v;
    if (c->description) {
        const char* nl = strchr(c->description, '\n');
        dyn_sb_put(b, c->description, nl ? (size_t)(nl - c->description) : strlen(c->description));
    }
}

static void l_str(dyn_sb_t* b, const void* v)
{
    dyn_sb_puts(b, v);
}

typedef struct {
    const char* title[HELP_MAX_HEADINGS];
    uint32_t n;
} buckets;

static uint32_t bucket_of(buckets* b, const char* title)
{
    uint32_t i;
    for (i = 0; i < b->n; i++)
        if (!strcmp(b->title[i], title))
            return i;
    if (b->n < HELP_MAX_HEADINGS) {
        b->title[b->n] = title;
        return b->n++;
    }
    return HELP_MAX_HEADINGS - 1u;
}

static int emit_block(hctx* h, const char* title, int* first)
{
    if (!h->n)
        return ARGS_E_OK;
    if (!*first)
        dyn_sb_putc(h->out, '\n');
    *first = 0;
    dyn_sb_puts(h->out, title);
    dyn_sb_puts(h->out, ":\n");
    flush_entries(h, 0, h->n);
    entry_reset(h);
    return h->oom ? ARGS_E_NOMEM : ARGS_E_OK;
}

static int help_commands(hctx* h, const args_cmd* leaf, int* first)
{
    buckets b;
    uint32_t i, k;
    uint8_t* bk;
    int rc = ARGS_E_OK;
    b.n = 0;
    (void)bucket_of(&b, "Commands");
    bk = malloc(leaf->n_subs ? leaf->n_subs : 1u);
    if (!bk)
        return ARGS_E_NOMEM;
    for (i = 0; i < leaf->n_subs; i++)
        bk[i] = (uint8_t)bucket_of(&b, leaf->subs[i]->heading ? leaf->subs[i]->heading : "Commands");
    for (k = 0; k < b.n && !rc; k++) {
        for (i = 0; i < leaf->n_subs && !rc; i++)
            if (bk[i] == k && !(leaf->subs[i]->flags & ARGS_F_HIDDEN))
                rc = push_entry(h, 0, l_cmd, leaf->subs[i], r_cmd, leaf->subs[i]);
        if (k == 0 && leaf->help_cmd && !rc)
            rc = push_entry(h, 0, l_str, "help", l_str, "Print this message or the help of the given subcommand(s)");
        if (!rc)
            rc = emit_block(h, b.title[k], first);
    }
    free(bk);
    return rc;
}

static int help_options(hctx* h, const args_cmd* leaf, const args_cmd* const* chain, uint32_t depth, int* first)
{
    buckets b;
    const args_opt** vis = NULL;
    uint8_t* bk;
    uint32_t nv = 0, cap = 0, i, k, d;
    int rc = ARGS_E_OK;
    b.n = 0;
    (void)bucket_of(&b, "Options");
    (void)bucket_of(&b, "Global options");
    for (d = depth; d-- > 0;) {
        const args_cmd* c = chain[d];
        for (i = 0; i < c->n_opts; i++) {
            const args_opt* o = c->opts[i];
            if ((c != leaf && !(o->flags & ARGS_F_GLOBAL)) || (o->flags & ARGS_F_HIDDEN))
                continue;
            if (nv == cap) {
                const args_opt** nvp = realloc(vis, sizeof *vis * (cap ? cap * 2u : 64u));
                if (!nvp) {
                    free(vis);
                    return ARGS_E_NOMEM;
                }
                vis = nvp;
                cap = cap ? cap * 2u : 64u;
            }
            vis[nv++] = o;
        }
    }
    bk = malloc(nv ? nv : 1u);
    if (!bk) {
        free(vis);
        return ARGS_E_NOMEM;
    }
    for (i = 0; i < nv; i++)
        bk[i] = (uint8_t)bucket_of(&b, vis[i]->heading ? vis[i]->heading : vis[i]->owner == leaf ? "Options" : "Global options");
    for (k = 0; k < b.n && !rc; k++) {
        for (i = 0; i < nv && !rc; i++)
            if (bk[i] == k)
                rc = push_entry(h, 0, l_opt, vis[i], r_opt, vis[i]);
        if (!rc)
            rc = emit_block(h, b.title[k], first);
    }
    free(bk);
    free(vis);
    return rc;
}

int args_help(const args_cmd* leaf, uint32_t width, dyn_sb_t* out)
{
    const args_cmd* chain[ARGS_MAX_DEPTH + 2];
    uint32_t depth = 0, i;
    hctx h;
    int first = 0, rc = ARGS_E_OK;
    width = clamp_width(width);
    memset(&h, 0, sizeof h);
    h.out = out;
    h.width = width;
    dyn_sb_init(&h.lb);
    dyn_sb_init(&h.rb);
    if (args_chain_of(leaf, chain, &depth))
        return ARGS_E_LIMIT;
    if (leaf->description && leaf->description[0]) {
        rc = args_wrap_text(out, leaf->description, strlen(leaf->description), 0, width);
        dyn_sb_putc(out, '\n');
    }
    if (!rc)
        rc = usage_line(out, leaf, width);
    if (!rc && (leaf->n_subs || leaf->help_cmd))
        rc = help_commands(&h, leaf, &first);
    if (!rc && leaf->n_pos) {
        for (i = 0; i < leaf->n_pos && !rc; i++)
            if (!(leaf->pos[i].flags & ARGS_F_HIDDEN))
                rc = push_entry(&h, 0, l_pos, &leaf->pos[i], r_pos, &leaf->pos[i]);
        if (!rc)
            rc = emit_block(&h, "Arguments", &first);
    }
    if (!rc)
        rc = help_options(&h, leaf, chain, depth, &first);
    if (!rc && leaf->epilog && leaf->epilog[0]) {
        dyn_sb_putc(out, '\n');
        rc = args_wrap_text(out, leaf->epilog, strlen(leaf->epilog), 0, width);
    }
    dyn_sb_free(&h.lb);
    dyn_sb_free(&h.rb);
    free(h.e);
    return rc ? rc : (out->oom || h.oom) ? ARGS_E_NOMEM : ARGS_E_OK;
}

int args_error_render(const args_cmd* leaf, const char* message, uint32_t width, dyn_sb_t* out)
{
    dyn_sb_t t;
    int rc;
    width = clamp_width(width);
    dyn_sb_puts(out, "error: ");
    rc = args_wrap_text(out, message, strlen(message), 7u, width);
    if (rc || !leaf)
        return rc;
    dyn_sb_putc(out, '\n');
    rc = usage_line(out, leaf, width);
    if (rc)
        return rc;
    dyn_sb_init(&t);
    {
        const args_cmd* chain[ARGS_MAX_DEPTH + 2];
        uint32_t depth = 0, i;
        (void)args_chain_of(leaf, chain, &depth);
        dyn_sb_puts(&t, "For more information, try '");
        for (i = 0; i < depth; i++) {
            if (i)
                dyn_sb_putc(&t, ' ');
            dyn_sb_puts(&t, chain[i]->name && chain[i]->name[0] ? chain[i]->name : "program");
        }
        dyn_sb_puts(&t, " --help'.");
    }
    if (args_find_long(leaf, "help", 4)) {
        dyn_sb_putc(out, '\n');
        rc = t.oom ? ARGS_E_NOMEM : args_wrap_text(out, t.p, t.n, 0, width);
    }
    dyn_sb_free(&t);
    return rc ? rc : out->oom ? ARGS_E_NOMEM : ARGS_E_OK;
}

int args_error_text(const args_result* r, uint32_t width, dyn_sb_t* out)
{
    return args_error_render(args_res_cmd(r, args_res_depth(r) - 1u), args_res_message(r), width, out);
}
