#include "args-int.h"

static void roff(dyn_sb_t* b, const char* s, size_t n, int line_start)
{
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (line_start && (c == '.' || c == '\'' || c == ' ')) {
            dyn_sb_puts(b, "\\&");
        }
        line_start = 0;
        if (c == '\\')
            dyn_sb_puts(b, "\\\\");
        else if (c == '-')
            dyn_sb_puts(b, "\\-");
        else if (c == '"')
            dyn_sb_puts(b, "\\(dq");
        else if (c == '\n') {
            dyn_sb_putc(b, '\n');
            line_start = 1;
        } else if (c < 0x80)
            dyn_sb_putc(b, (char)c);
        else {
            uint32_t cp = 0;
            size_t l = 1;
            char tmp[16];
            if (c >= 0xF0 && i + 3 < n) {
                cp = (c & 7u) << 18 | ((unsigned char)s[i + 1] & 63u) << 12 | ((unsigned char)s[i + 2] & 63u) << 6 | ((unsigned char)s[i + 3] & 63u);
                l = 4;
            } else if (c >= 0xE0 && i + 2 < n) {
                cp = (c & 15u) << 12 | ((unsigned char)s[i + 1] & 63u) << 6 | ((unsigned char)s[i + 2] & 63u);
                l = 3;
            } else if (c >= 0xC0 && i + 1 < n) {
                cp = (c & 31u) << 6 | ((unsigned char)s[i + 1] & 63u);
                l = 2;
            } else
                cp = 0xFFFDu;
            (void)snprintf(tmp, sizeof tmp, "\\[u%04X]", (unsigned)cp);
            dyn_sb_puts(b, tmp);
            i += l;
            continue;
        }
        i++;
    }
}

static void roffs(dyn_sb_t* b, const char* s)
{
    roff(b, s, strlen(s), 0);
}

static void para(dyn_sb_t* b, const char* s)
{
    size_t i = 0, n = strlen(s);
    int fresh = 1;
    while (i <= n) {
        size_t j = i;
        while (j < n && s[j] != '\n')
            j++;
        if (j == i) {
            if (!fresh)
                dyn_sb_puts(b, ".PP\n");
            fresh = 1;
        } else {
            roff(b, s + i, j - i, 1);
            dyn_sb_putc(b, '\n');
            fresh = 0;
        }
        if (j >= n)
            break;
        i = j + 1u;
    }
}

static void path_words(dyn_sb_t* b, const args_cmd* leaf, char sep, int roff_escape)
{
    const args_cmd* chain[ARGS_MAX_DEPTH + 2];
    uint32_t depth = 0, i;
    (void)args_chain_of(leaf, chain, &depth);
    for (i = 0; i < depth; i++) {
        if (i)
            dyn_sb_putc(b, sep);
        if (roff_escape)
            roffs(b, chain[i]->name && chain[i]->name[0] ? chain[i]->name : "program");
        else
            dyn_sb_puts(b, chain[i]->name && chain[i]->name[0] ? chain[i]->name : "program");
    }
}

static void opt_flags(dyn_sb_t* b, const args_opt* o)
{
    char vn[ARGS_MAX_NAME + 1];
    if (o->short_ch) {
        dyn_sb_puts(b, "\\fB\\-");
        dyn_sb_putc(b, (char)o->short_ch);
        dyn_sb_puts(b, "\\fR, ");
    }
    dyn_sb_puts(b, "\\fB\\-\\-");
    if (o->type == ARGS_T_BOOL && (o->flags & ARGS_F_NEGATABLE) && o->kind == ARGS_K_USER)
        dyn_sb_puts(b, "[no\\-]");
    roffs(b, o->name);
    dyn_sb_puts(b, "\\fR");
    if (o->type != ARGS_T_BOOL && o->type != ARGS_T_COUNT) {
        dyn_sb_puts(b, o->implicit ? "[=\\fI" : " \\fI");
        roffs(b, args_opt_vname(o, vn, sizeof vn));
        dyn_sb_puts(b, o->implicit ? "\\fR]" : "\\fR");
    }
}

static void opt_notes(dyn_sb_t* b, const args_opt* o)
{
    uint32_t i;
    if (o->description) {
        para(b, o->description);
    }
    if (o->flags & ARGS_F_REQUIRED)
        dyn_sb_puts(b, "Required.\n");
    if (o->n_defaults && !(o->type == ARGS_T_BOOL && o->defaults[0][0] == '0') && !(o->type == ARGS_T_COUNT && !strcmp(o->defaults[0], "0"))) {
        dyn_sb_puts(b, "Default: ");
        for (i = 0; i < o->n_defaults; i++) {
            if (i)
                dyn_sb_puts(b, ", ");
            roffs(b, o->defaults[i]);
        }
        dyn_sb_puts(b, ".\n");
    }
    if (o->item_type == ARGS_T_ENUM && o->n_choices) {
        dyn_sb_puts(b, "Possible values: ");
        for (i = 0; i < o->n_choices; i++) {
            if (i)
                dyn_sb_puts(b, ", ");
            roffs(b, o->choices[i]);
        }
        dyn_sb_puts(b, ".\n");
    }
    if (o->env) {
        dyn_sb_puts(b, "Environment: ");
        roffs(b, o->env);
        dyn_sb_puts(b, ".\n");
    }
    if (o->deprecated) {
        dyn_sb_puts(b, "Deprecated: ");
        roffs(b, o->deprecated);
        dyn_sb_puts(b, "\n");
    }
}

int args_man(const args_cmd* leaf, const char* date, dyn_sb_t* out)
{
    const args_cmd* chain[ARGS_MAX_DEPTH + 2];
    uint32_t depth = 0, i, k, d;
    dyn_sb_t title;
    int any = 0;
    if (args_chain_of(leaf, chain, &depth))
        return ARGS_E_LIMIT;
    dyn_sb_init(&title);
    for (i = 0; i < depth; i++) {
        const char* nm = chain[i]->name && chain[i]->name[0] ? chain[i]->name : "program";
        size_t j;
        if (i)
            dyn_sb_putc(&title, '-');
        for (j = 0; nm[j]; j++)
            dyn_sb_putc(&title, (nm[j] >= 'a' && nm[j] <= 'z') ? (char)(nm[j] - 32) : nm[j]);
    }
    dyn_sb_puts(out, ".TH \"");
    dyn_sb_put(out, title.p ? title.p : "", title.n);
    dyn_sb_puts(out, "\" \"1\" \"");
    roffs(out, date ? date : "");
    dyn_sb_puts(out, "\" \"");
    if (chain[0]->version) {
        path_words(out, chain[0], '-', 1);
        dyn_sb_putc(out, ' ');
        roffs(out, chain[0]->version);
    }
    dyn_sb_puts(out, "\" \"User Commands\"\n");
    dyn_sb_free(&title);
    dyn_sb_puts(out, ".SH NAME\n");
    path_words(out, leaf, '-', 1);
    dyn_sb_puts(out, " \\- ");
    if (leaf->description) {
        const char* nl = strchr(leaf->description, '\n');
        roff(out, leaf->description, nl ? (size_t)(nl - leaf->description) : strlen(leaf->description), 0);
    } else
        dyn_sb_puts(out, "command");
    dyn_sb_puts(out, "\n.SH SYNOPSIS\n.B ");
    path_words(out, leaf, ' ', 1);
    dyn_sb_puts(out, "\n[\\fIOPTIONS\\fR]");
    for (i = 0; i < leaf->n_pos; i++) {
        dyn_sb_puts(out, " ");
        if (!(leaf->pos[i].flags & ARGS_F_REQUIRED))
            dyn_sb_putc(out, '[');
        dyn_sb_puts(out, "\\fI");
        roffs(out, leaf->pos[i].placeholder ? leaf->pos[i].placeholder : leaf->pos[i].name);
        dyn_sb_puts(out, "\\fR");
        if (leaf->pos[i].flags & ARGS_F_VARIADIC)
            dyn_sb_puts(out, "...");
        if (!(leaf->pos[i].flags & ARGS_F_REQUIRED))
            dyn_sb_putc(out, ']');
    }
    if (leaf->n_subs)
        dyn_sb_puts(out, " \\fICOMMAND\\fR");
    dyn_sb_putc(out, '\n');
    if (leaf->description && strchr(leaf->description, '\n')) {
        dyn_sb_puts(out, ".SH DESCRIPTION\n");
        para(out, leaf->description);
    } else if (leaf->description) {
        dyn_sb_puts(out, ".SH DESCRIPTION\n");
        para(out, leaf->description);
    }
    if (leaf->n_pos) {
        dyn_sb_puts(out, ".SH ARGUMENTS\n");
        for (i = 0; i < leaf->n_pos; i++) {
            const args_pos* p = &leaf->pos[i];
            uint32_t c;
            if (p->flags & ARGS_F_HIDDEN)
                continue;
            dyn_sb_puts(out, ".TP\n\\fI");
            roffs(out, p->placeholder ? p->placeholder : p->name);
            dyn_sb_puts(out, "\\fR\n");
            if (p->description)
                para(out, p->description);
            if (p->type == ARGS_T_ENUM) {
                dyn_sb_puts(out, "Possible values: ");
                for (c = 0; c < p->n_choices; c++) {
                    if (c)
                        dyn_sb_puts(out, ", ");
                    roffs(out, p->choices[c]);
                }
                dyn_sb_puts(out, ".\n");
            }
        }
    }
    dyn_sb_puts(out, ".SH OPTIONS\n");
    for (d = depth; d-- > 0;)
        for (k = 0; k < chain[d]->n_opts; k++) {
            const args_opt* o = chain[d]->opts[k];
            if ((chain[d] != leaf && !(o->flags & ARGS_F_GLOBAL)) || (o->flags & ARGS_F_HIDDEN))
                continue;
            dyn_sb_puts(out, ".TP\n");
            opt_flags(out, o);
            dyn_sb_putc(out, '\n');
            opt_notes(out, o);
            any = 1;
        }
    (void)any;
    if (leaf->n_subs) {
        dyn_sb_puts(out, ".SH COMMANDS\n");
        for (i = 0; i < leaf->n_subs; i++) {
            if (leaf->subs[i]->flags & ARGS_F_HIDDEN)
                continue;
            dyn_sb_puts(out, ".TP\n\\fB");
            path_words(out, leaf, '-', 1);
            dyn_sb_puts(out, "\\-");
            roffs(out, leaf->subs[i]->name);
            dyn_sb_puts(out, "\\fR(1)\n");
            if (leaf->subs[i]->description) {
                const char* nl = strchr(leaf->subs[i]->description, '\n');
                roff(out, leaf->subs[i]->description, nl ? (size_t)(nl - leaf->subs[i]->description) : strlen(leaf->subs[i]->description), 1);
                dyn_sb_putc(out, '\n');
            }
        }
    }
    {
        int hdr = 0;
        for (d = 0; d < depth; d++)
            for (k = 0; k < chain[d]->n_opts; k++) {
                const args_opt* o = chain[d]->opts[k];
                if ((chain[d] != leaf && !(o->flags & ARGS_F_GLOBAL)) || !o->env || (o->flags & ARGS_F_HIDDEN))
                    continue;
                if (!hdr)
                    dyn_sb_puts(out, ".SH ENVIRONMENT\n");
                hdr = 1;
                dyn_sb_puts(out, ".TP\n\\fB");
                roffs(out, o->env);
                dyn_sb_puts(out, "\\fR\nSets \\fB\\-\\-");
                roffs(out, o->name);
                dyn_sb_puts(out, "\\fR.\n");
            }
    }
    dyn_sb_puts(out, ".SH \"EXIT STATUS\"\n.TP\n.B 0\nSuccess, or help or version was printed.\n.TP\n.B 2\nThe command line was invalid.\n");
    if (leaf->n_subs) {
        dyn_sb_puts(out, ".SH \"SEE ALSO\"\n");
        for (i = 0; i < leaf->n_subs; i++) {
            if (leaf->subs[i]->flags & ARGS_F_HIDDEN)
                continue;
            dyn_sb_puts(out, "\\fB");
            path_words(out, leaf, '-', 1);
            dyn_sb_puts(out, "\\-");
            roffs(out, leaf->subs[i]->name);
            dyn_sb_puts(out, "\\fR(1)\n.br\n");
        }
    }
    return out->oom ? ARGS_E_NOMEM : ARGS_E_OK;
}
