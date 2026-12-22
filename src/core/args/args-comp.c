#include <stdarg.h>
#include "../dyn-fmt.h"

#include "args-int.h"

static void pf(dyn_sb_t* b, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

static void pf(dyn_sb_t* b, const char* fmt, ...)
{
    char t[256];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if (n > 0)
        dyn_sb_put(b, t, (size_t)n < sizeof t ? (size_t)n : sizeof t - 1u);
}

static void sq(dyn_sb_t* b, const char* s, size_t n)
{
    size_t i;
    dyn_sb_putc(b, '\'');
    for (i = 0; i < n; i++) {
        if (s[i] == '\'')
            dyn_sb_puts(b, "'\\''");
        else
            dyn_sb_putc(b, s[i]);
    }
    dyn_sb_putc(b, '\'');
}

static void sqs(dyn_sb_t* b, const char* s)
{
    sq(b, s, strlen(s));
}

static void fq(dyn_sb_t* b, const char* s, size_t n)
{
    size_t i;
    dyn_sb_putc(b, '\'');
    for (i = 0; i < n; i++) {
        if (s[i] == '\'' || s[i] == '\\')
            dyn_sb_putc(b, '\\');
        dyn_sb_putc(b, s[i]);
    }
    dyn_sb_putc(b, '\'');
}

static void fish_words(dyn_sb_t* b, char* const* ch, uint32_t n)
{
    uint32_t q;
    size_t z;
    dyn_sb_puts(b, "'");
    for (q = 0; q < n; q++) {
        if (q)
            dyn_sb_putc(b, ' ');
        dyn_sb_puts(b, "\\'");
        for (z = 0; ch[q][z]; z++) {
            if (ch[q][z] == '\'')
                dyn_sb_puts(b, "\\\\\\'");
            else if (ch[q][z] == '\\')
                dyn_sb_puts(b, "\\\\\\\\");
            else
                dyn_sb_putc(b, ch[q][z]);
        }
        dyn_sb_puts(b, "\\'");
    }
    dyn_sb_putc(b, '\'');
}

static size_t line1(const char* d)
{
    const char* nl;
    if (!d)
        return 0;
    nl = strchr(d, '\n');
    return nl ? (size_t)(nl - d) : strlen(d);
}

static int takes_value(const args_opt* o)
{
    return o->type != ARGS_T_BOOL && o->type != ARGS_T_COUNT && !o->implicit;
}

static int visible(const args_cmd* leaf, const args_opt* o)
{
    return (o->owner == leaf || (o->flags & ARGS_F_GLOBAL)) && !(o->flags & ARGS_F_HIDDEN);
}

typedef struct {
    const args_opt** v;
    uint32_t n;
} optlist;

static int collect(const args_cmd* c, optlist* l)
{
    const args_cmd* p;
    uint32_t cnt = 0, i;
    l->v = NULL;
    l->n = 0;
    for (p = c; p; p = p->parent)
        for (i = 0; i < p->n_opts; i++)
            if (visible(c, p->opts[i]))
                cnt++;
    l->v = malloc(sizeof *l->v * (cnt ? cnt : 1u));
    if (!l->v)
        return ARGS_E_NOMEM;
    for (p = c; p; p = p->parent)
        for (i = 0; i < p->n_opts; i++)
            if (visible(c, p->opts[i]))
                l->v[l->n++] = p->opts[i];
    return ARGS_E_OK;
}

static void fn_name(const char* prog, char* out, size_t cap)
{
    size_t i, o = 0;
    for (i = 0; prog[i] && o + 2u < cap; i++) {
        char c = prog[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        out[o++] = ok ? c : '_';
    }
    out[o] = 0;
}

static void emit_opt_words(dyn_sb_t* b, const args_opt* o, int desc, int* first)
{
    uint32_t a;
    const char* d = o->description;
    size_t dl = line1(d);
    char dd[512];
    size_t ml;
#define WORD(txt)                          \
    do {                                   \
        if (!*first)                       \
            dyn_sb_putc(b, ' ');           \
        *first = 0;                        \
        if (desc) {                        \
            size_t tl = strlen(txt);       \
            size_t m = tl + 1u + dl;       \
            char* q = malloc(m + 1u);      \
            if (q) {                       \
                memcpy(q, txt, tl);        \
                q[tl] = ':';               \
                if (dl)                    \
                    memcpy(q + tl + 1u, d, dl); \
                sq(b, q, tl + 1u + dl);    \
                free(q);                   \
            }                              \
        } else                             \
            sqs(b, txt);                   \
    } while (0)
    (void)dd;
    (void)ml;
    {
        char w[ARGS_MAX_NAME + 8];
        (void)snprintf(w, sizeof w, "--%s", o->name);
        WORD(w);
        for (a = 0; a < o->n_aliases; a++) {
            (void)snprintf(w, sizeof w, "--%s", o->aliases[a]);
            WORD(w);
        }
        if (o->short_ch) {
            (void)snprintf(w, sizeof w, "-%c", o->short_ch);
            WORD(w);
        }
        if (o->type == ARGS_T_BOOL && (o->flags & ARGS_F_NEGATABLE) && o->kind == ARGS_K_USER) {
            (void)snprintf(w, sizeof w, "--no-%s", o->name);
            WORD(w);
        }
    }
#undef WORD
}

static void emit_vopt_words(dyn_sb_t* b, const args_opt* o, int* first, int shorts_only, int longs_only)
{
    uint32_t a;
    char w[ARGS_MAX_NAME + 8];
    if (!takes_value(o))
        return;
    if (!shorts_only) {
        if (!*first)
            dyn_sb_putc(b, ' ');
        *first = 0;
        (void)snprintf(w, sizeof w, "--%s", o->name);
        sqs(b, w);
        for (a = 0; a < o->n_aliases; a++) {
            (void)snprintf(w, sizeof w, "--%s", o->aliases[a]);
            dyn_sb_putc(b, ' ');
            sqs(b, w);
        }
    }
    if (!longs_only && o->short_ch) {
        if (!*first)
            dyn_sb_putc(b, ' ');
        *first = 0;
        (void)snprintf(w, sizeof w, "-%c", o->short_ch);
        sqs(b, w);
    }
}

static void emit_vals(dyn_sb_t* b, char* const* ch, uint32_t n, int path, const char* ind)
{
    uint32_t i;
    dyn_sb_puts(b, ind);
    if (path) {
        dyn_sb_puts(b, "files=1");
        return;
    }
    dyn_sb_puts(b, "vals=(");
    for (i = 0; i < n; i++) {
        if (i)
            dyn_sb_putc(b, ' ');
        sqs(b, ch[i]);
    }
    dyn_sb_putc(b, ')');
}

static int kind_of(uint32_t item_type, uint32_t n_choices)
{
    return item_type == ARGS_T_PATH ? 1 : (item_type == ARGS_T_ENUM && n_choices) ? 2 : 0;
}

static void emit_val_patterns(dyn_sb_t* b, uint32_t ci, const args_opt* o)
{
    uint32_t a;
    pf(b, "'c%u:--%s'", ci, o->name);
    for (a = 0; a < o->n_aliases; a++)
        pf(b, "|'c%u:--%s'", ci, o->aliases[a]);
    if (o->short_ch)
        pf(b, "|'c%u:-%c'", ci, o->short_ch);
}

static int emit_tables(dyn_sb_t* b, const args_spec* s, const char* fn, int zsh)
{
    uint32_t ci, i, a;
    pf(b, "%s_load() {\n    case \"$cmd\" in\n", fn);
    for (ci = 0; ci < s->n_cmds; ci++) {
        const args_cmd* c = s->all[ci];
        optlist l;
        int first = 1;
        if (collect(c, &l))
            return ARGS_E_NOMEM;
        pf(b, "    c%u)\n        opts=(", ci);
        for (i = 0; i < l.n; i++)
            emit_opt_words(b, l.v[i], zsh, &first);
        dyn_sb_puts(b, ")\n        vopts=(");
        first = 1;
        for (i = 0; i < l.n; i++)
            emit_vopt_words(b, l.v[i], &first, 0, 0);
        dyn_sb_puts(b, ")\n        vshorts='");
        for (i = 0; i < l.n; i++)
            if (takes_value(l.v[i]) && l.v[i]->short_ch)
                dyn_sb_putc(b, (char)l.v[i]->short_ch);
        pf(b, "'\n        hassub=%d\n        subs=(", c->n_subs ? 1 : 0);
        first = 1;
        for (i = 0; i < c->n_subs; i++) {
            const args_cmd* sc = c->subs[i];
            if (sc->flags & ARGS_F_HIDDEN)
                continue;
            for (a = 0; a <= sc->n_aliases; a++) {
                const char* nm = a ? sc->aliases[a - 1u] : sc->name;
                if (!first)
                    dyn_sb_putc(b, ' ');
                first = 0;
                if (zsh) {
                    size_t dl = line1(sc->description);
                    dyn_sb_putc(b, '\'');
                    dyn_sb_puts(b, nm);
                    dyn_sb_putc(b, ':');
                    {
                        size_t k;
                        for (k = 0; k < dl; k++) {
                            if (sc->description[k] == '\'')
                                dyn_sb_puts(b, "'\\''");
                            else
                                dyn_sb_putc(b, sc->description[k]);
                        }
                    }
                    dyn_sb_putc(b, '\'');
                } else
                    sqs(b, nm);
            }
        }
        if (c->help_cmd) {
            if (!first)
                dyn_sb_putc(b, ' ');
            dyn_sb_puts(b, zsh ? "'help:Print this message or the help of the given subcommand(s)'" : "'help'");
        }
        dyn_sb_puts(b, ")\n        ;;\n");
        free(l.v);
    }
    dyn_sb_puts(b, "    esac\n}\n\n");
    pf(b, "%s_child() {\n    case \"$cmd:$w\" in\n", fn);
    for (ci = 0; ci < s->n_cmds; ci++) {
        const args_cmd* c = s->all[ci];
        for (i = 0; i < c->n_subs; i++) {
            const args_cmd* sc = c->subs[i];
            for (a = 0; a <= sc->n_aliases; a++) {
                dyn_sb_puts(b, "    ");
                pf(b, "'c%u:", ci);
                dyn_sb_puts(b, a ? sc->aliases[a - 1u] : sc->name);
                pf(b, "') cmd=c%u ;;\n", sc->id);
            }
        }
    }
    dyn_sb_puts(b, "    esac\n}\n\n");
    pf(b, "%s_val() {\n    vals=()\n    files=0\n    case \"$cmd:$o\" in\n", fn);
    for (ci = 0; ci < s->n_cmds; ci++) {
        const args_cmd* c = s->all[ci];
        optlist l;
        if (collect(c, &l))
            return ARGS_E_NOMEM;
        for (i = 0; i < l.n; i++) {
            const args_opt* o = l.v[i];
            int k = kind_of(o->item_type, o->n_choices);
            if (!takes_value(o) || !k)
                continue;
            dyn_sb_puts(b, "    ");
            emit_val_patterns(b, ci, o);
            dyn_sb_puts(b, ")\n");
            emit_vals(b, o->choices, o->n_choices, k == 1, "        ");
            dyn_sb_puts(b, "\n        ;;\n");
        }
        free(l.v);
    }
    dyn_sb_puts(b, "    esac\n}\n\n");
    pf(b, "%s_pos() {\n    vals=()\n    files=0\n    case \"$cmd\" in\n", fn);
    for (ci = 0; ci < s->n_cmds; ci++) {
        const args_cmd* c = s->all[ci];
        int any = 0;
        for (i = 0; i < c->n_pos; i++)
            if (kind_of(c->pos[i].type, c->pos[i].n_choices))
                any = 1;
        if (!any)
            continue;
        pf(b, "    c%u)\n        case $pos in\n", ci);
        for (i = 0; i < c->n_pos; i++) {
            int k = kind_of(c->pos[i].type, c->pos[i].n_choices);
            if (!k)
                continue;
            if (c->pos[i].flags & ARGS_F_VARIADIC)
                dyn_sb_puts(b, "        *)\n");
            else
                pf(b, "        %u)\n", i);
            emit_vals(b, c->pos[i].choices, c->pos[i].n_choices, k == 1, "            ");
            dyn_sb_puts(b, "\n            ;;\n");
        }
        dyn_sb_puts(b, "        esac\n        ;;\n");
    }
    dyn_sb_puts(b, "    esac\n}\n\n");
    return b->oom ? ARGS_E_NOMEM : ARGS_E_OK;
}

static int bash_script(const args_spec* s, const char* prog, dyn_sb_t* b)
{
    char fn[ARGS_MAX_NAME + 8], fnn[ARGS_MAX_NAME + 8];
    int rc;
    fn_name(prog, fnn, sizeof fnn);
    dyn_fmt_clip(fn, sizeof fn, "_%s_complete", fnn);
    pf(b, "# bash completion for %s\n\n", prog);
    rc = emit_tables(b, s, fn, 0);
    if (rc)
        return rc;
    pf(b, "%s_unq() {\n", fn);
    dyn_sb_puts(b, "    local s=$cur m= ch n\n    ncur=\n    while [ -n \"$s\" ]; do\n        ch=${s:0:1}\n        s=${s:1}\n        case \"$m:$ch\" in\n");
    dyn_sb_puts(b, "        \":'\") m=s ;;\n        ':\"') m=d ;;\n        \"s:'\") m= ;;\n        'd:\"') m= ;;\n        ':\\'|'d:\\')\n            n=${s:0:1}\n            case \"$m:$n\" in\n");
    dyn_sb_puts(b, "            :?|'d:\"'|'d:\\'|'d:$'|'d:`') ncur=$ncur$n; s=${s:1} ;;\n            *) ncur=$ncur$ch ;;\n            esac\n            ;;\n        *) ncur=$ncur$ch ;;\n        esac\n    done\n    qmode=$m\n}\n\n");
    pf(b, "%s_q() {\n    local bs='\\' dq='\"' dol='$' bt='`' sq=\"'\"\n    case $qmode in\n", fn);
    dyn_sb_puts(b, "    s) q=${1//\"$sq\"/\"$sq$bs$sq$sq\"} ;;\n    d)\n        q=$1\n        q=${q//\"$bs\"/\"$bs$bs\"}\n        q=${q//\"$dq\"/\"$bs$dq\"}\n        q=${q//\"$dol\"/\"$bs$dol\"}\n        q=${q//\"$bt\"/\"$bs$bt\"}\n        ;;\n    *) printf -v q %q \"$1\" ;;\n    esac\n}\n\n");
    pf(b, "%s_add() {\n    local q\n    case $1 in\n        \"$ncur\"*)\n            %s_q \"$1\"\n            COMPREPLY[${#COMPREPLY[@]}]=$pre$q\n            ;;\n    esac\n}\n\n", fn, fn);
    pf(b, "%s_files() {\n    local raw=0 f q qf=%s_q\n    if type compopt >/dev/null 2>&1 && compopt -o filenames 2>/dev/null; then raw=1; fi\n    while IFS= read -r f; do\n", fn, fn);
    dyn_sb_puts(b, "        if [ \"$raw\" = 1 ]; then\n            COMPREPLY[${#COMPREPLY[@]}]=$pre$f\n        else\n            $qf \"$f\"\n            if [ -d \"$f\" ]; then q=$q/; fi\n            COMPREPLY[${#COMPREPLY[@]}]=$pre$q\n        fi\n    done < <(compgen -f -- \"$ncur\")\n}\n\n");
    pf(b, "%s() {\n", fn);
    dyn_sb_puts(b, "    local cur ncur qmode w o c j i cmd skip dd pos lastopt helpmode hassub files pre\n");
    dyn_sb_puts(b, "    local -a opts subs vopts vals\n    local vshorts\n");
    dyn_sb_puts(b, "    COMPREPLY=()\n    cur=${COMP_WORDS[COMP_CWORD]}\n    pre=\n    [ \"$cur\" = '=' ] && cur=\n");
    dyn_sb_puts(b, "    cmd=c0 skip=0 dd=0 pos=0 lastopt=0 helpmode=0 o= files=0\n");
    pf(b, "    %s_load\n    i=1\n", fn);
    dyn_sb_puts(b, "    while [ \"$i\" -lt \"$COMP_CWORD\" ]; do\n        w=${COMP_WORDS[i]}\n        i=$((i + 1))\n");
    dyn_sb_puts(b, "        if [ \"$w\" = '=' ] && [ \"$lastopt\" = 1 ]; then skip=1; lastopt=0; continue; fi\n        lastopt=0\n");
    dyn_sb_puts(b, "        if [ \"$skip\" = 1 ]; then skip=0; continue; fi\n");
    dyn_sb_puts(b, "        if [ \"$dd\" = 1 ]; then pos=$((pos + 1)); continue; fi\n");
    dyn_sb_puts(b, "        case $w in\n        --) dd=1 ;;\n        -*)\n            lastopt=1\n");
    dyn_sb_puts(b, "            for c in ${vopts[@]+\"${vopts[@]}\"}; do\n                if [ \"$c\" = \"$w\" ]; then skip=1; o=$w; break; fi\n            done\n");
    dyn_sb_puts(b, "            case $w in\n            --*) ;;\n            *)\n                j=1\n                while [ \"$j\" -lt \"${#w}\" ]; do\n                    c=${w:$j:1}\n");
    dyn_sb_puts(b, "                    case $vshorts in\n                    *\"$c\"*)\n                        if [ $((j + 1)) -eq \"${#w}\" ]; then skip=1; o=-$c; fi\n                        break\n                        ;;\n                    esac\n                    j=$((j + 1))\n                done\n                ;;\n            esac\n            ;;\n");
    dyn_sb_puts(b, "        *)\n            if [ \"$hassub\" = 1 ]; then\n                if [ \"$w\" = help ] && [ \"$helpmode\" = 0 ]; then helpmode=1; else\n");
    pf(b, "                    %s_child\n                    %s_load\n                fi\n", fn, fn);
    dyn_sb_puts(b, "            else\n                pos=$((pos + 1))\n            fi\n            ;;\n        esac\n    done\n");
    dyn_sb_puts(b, "    case $cur in\n    --*=*)\n        if [ \"$skip\" = 0 ]; then o=${cur%%=*}; pre=$o=; cur=${cur#*=}; skip=1; fi\n        ;;\n    esac\n");
    pf(b, "    %s_unq\n", fn);
    dyn_sb_puts(b, "    if [ \"$skip\" = 1 ]; then\n");
    pf(b, "        %s_val\n        if [ \"$files\" = 1 ]; then\n            %s_files\n        else\n", fn, fn);
    pf(b, "            for c in ${vals[@]+\"${vals[@]}\"}; do %s_add \"$c\"; done\n        fi\n", fn);
    dyn_sb_puts(b, "    elif [ \"$dd\" = 0 ] && [ \"$helpmode\" = 0 ] && case $cur in -*) true ;; *) false ;; esac; then\n");
    pf(b, "        for c in ${opts[@]+\"${opts[@]}\"}; do %s_add \"$c\"; done\n", fn);
    dyn_sb_puts(b, "    elif [ \"$hassub\" = 1 ]; then\n");
    pf(b, "        for c in ${subs[@]+\"${subs[@]}\"}; do\n            if [ \"$helpmode\" = 1 ] && [ \"$c\" = help ]; then continue; fi\n            %s_add \"$c\"\n        done\n", fn);
    pf(b, "    else\n        %s_pos\n        if [ \"$files\" = 1 ]; then\n            %s_files\n        else\n", fn, fn);
    pf(b, "            for c in ${vals[@]+\"${vals[@]}\"}; do %s_add \"$c\"; done\n        fi\n    fi\n}\n\n", fn);
    pf(b, "complete -F %s ", fn);
    sqs(b, prog);
    dyn_sb_putc(b, '\n');
    return b->oom ? ARGS_E_NOMEM : ARGS_E_OK;
}

static int zsh_script(const args_spec* s, const char* prog, dyn_sb_t* b)
{
    char fn[ARGS_MAX_NAME + 8], fnn[ARGS_MAX_NAME + 8];
    int rc;
    fn_name(prog, fnn, sizeof fnn);
    dyn_fmt_clip(fn, sizeof fn, "_%s_complete", fnn);
    pf(b, "#compdef %s\n\n", prog);
    rc = emit_tables(b, s, fn, 1);
    if (rc)
        return rc;
    pf(b, "%s() {\n", fn);
    dyn_sb_puts(b, "    local cmd=c0 w o= c j i cur skip=0 dd=0 pos=0 lastopt=0 helpmode=0 hassub=0 files=0 vshorts=\n");
    dyn_sb_puts(b, "    local -a opts subs vopts vals\n");
    pf(b, "    %s_load\n    i=2\n", fn);
    dyn_sb_puts(b, "    while (( i < CURRENT )); do\n        w=$words[i]\n        i=$(( i + 1 ))\n");
    dyn_sb_puts(b, "        if [[ $w == '=' && $lastopt == 1 ]]; then skip=1; lastopt=0; continue; fi\n        lastopt=0\n");
    dyn_sb_puts(b, "        if [[ $skip == 1 ]]; then skip=0; continue; fi\n");
    dyn_sb_puts(b, "        if [[ $dd == 1 ]]; then pos=$(( pos + 1 )); continue; fi\n");
    dyn_sb_puts(b, "        case $w in\n        --) dd=1 ;;\n        -*)\n            lastopt=1\n");
    dyn_sb_puts(b, "            if (( ${vopts[(Ie)$w]} )); then skip=1; o=$w; fi\n");
    dyn_sb_puts(b, "            case $w in\n            --*) ;;\n            *)\n                j=1\n                while (( j < ${#w} )); do\n                    c=${w[j+1]}\n");
    dyn_sb_puts(b, "                    if [[ -n $vshorts && $vshorts == *\"$c\"* ]]; then\n                        if (( j + 1 == ${#w} )); then skip=1; o=-$c; fi\n                        break\n                    fi\n                    j=$(( j + 1 ))\n                done\n                ;;\n            esac\n            ;;\n");
    dyn_sb_puts(b, "        *)\n            if [[ $hassub == 1 ]]; then\n                if [[ $w == help && $helpmode == 0 ]]; then helpmode=1; else\n");
    pf(b, "                    %s_child\n                    %s_load\n                fi\n", fn, fn);
    dyn_sb_puts(b, "            else\n                pos=$(( pos + 1 ))\n            fi\n            ;;\n        esac\n    done\n");
    dyn_sb_puts(b, "    cur=$words[CURRENT]\n    case $cur in\n    --*=*)\n        if [[ $skip == 0 ]]; then o=${cur%%=*}; compset -P '*='; skip=1; fi\n        ;;\n    esac\n");
    dyn_sb_puts(b, "    if [[ $skip == 1 ]]; then\n");
    pf(b, "        %s_val\n        if [[ $files == 1 ]]; then\n            _files\n        else\n            compadd -- \"${vals[@]}\"\n        fi\n", fn);
    dyn_sb_puts(b, "    elif [[ $dd == 0 && $helpmode == 0 && $cur == -* ]]; then\n        _describe -t options option opts\n");
    dyn_sb_puts(b, "    elif [[ $hassub == 1 ]]; then\n        if [[ $helpmode == 1 ]]; then subs=(\"${(@)subs:#help:*}\"); fi\n        _describe -t commands command subs\n");
    pf(b, "    else\n        %s_pos\n        if [[ $files == 1 ]]; then\n            _files\n        else\n            compadd -- \"${vals[@]}\"\n        fi\n    fi\n}\n\n", fn);
    pf(b, "if [[ \"$funcstack[1]\" == %s ]]; then\n    %s \"$@\"\nelse\n    compdef %s ", fn, fn, fn);
    sqs(b, prog);
    dyn_sb_puts(b, "\nfi\n");
    return b->oom ? ARGS_E_NOMEM : ARGS_E_OK;
}

static int fish_script(const args_spec* s, const char* prog, dyn_sb_t* b)
{
    char fn[ARGS_MAX_NAME + 8], fnn[ARGS_MAX_NAME + 8];
    uint32_t ci, i, a;
    fn_name(prog, fnn, sizeof fnn);
    dyn_fmt_clip(fn, sizeof fn, "__%s", fnn);
    pf(b, "# fish completion for %s\n\n", prog);
    pf(b, "function %s_vopts\n    switch $argv[1]\n", fn);
    for (ci = 0; ci < s->n_cmds; ci++) {
        optlist l;
        int first = 1;
        if (collect(s->all[ci], &l))
            return ARGS_E_NOMEM;
        pf(b, "        case c%u\n            printf '%%s\\n' ", ci);
        for (i = 0; i < l.n; i++)
            emit_vopt_words(b, l.v[i], &first, 0, 0);
        if (first)
            dyn_sb_puts(b, "''");
        dyn_sb_putc(b, '\n');
        free(l.v);
    }
    dyn_sb_puts(b, "    end\nend\n\n");
    pf(b, "function %s_child\n    switch \"$argv[1]:$argv[2]\"\n", fn);
    for (ci = 0; ci < s->n_cmds; ci++) {
        const args_cmd* c = s->all[ci];
        for (i = 0; i < c->n_subs; i++)
            for (a = 0; a <= c->subs[i]->n_aliases; a++) {
                pf(b, "        case 'c%u:", ci);
                dyn_sb_puts(b, a ? c->subs[i]->aliases[a - 1u] : c->subs[i]->name);
                pf(b, "'\n            echo c%u\n", c->subs[i]->id);
            }
    }
    dyn_sb_puts(b, "    end\nend\n\n");
    pf(b, "function %s_cmd\n    set -l cmd c0\n    set -l skip 0\n    set -l dd 0\n    set -l toks (commandline -opc)\n    set -e toks[1]\n    for w in $toks\n", fn);
    dyn_sb_puts(b, "        if test $skip = 1\n            set skip 0\n            continue\n        end\n        if test $dd = 1\n            continue\n        end\n        if test \"$w\" = --\n            set dd 1\n            continue\n        end\n");
    pf(b, "        if string match -q -- '-*' \"$w\"\n            if contains -- \"$w\" (%s_vopts $cmd)\n                set skip 1\n            end\n            continue\n        end\n", fn);
    pf(b, "        set -l next (%s_child $cmd $w)\n        if test -n \"$next\"\n            set cmd $next\n        end\n    end\n    echo $cmd\nend\n\n", fn);
    for (ci = 0; ci < s->n_cmds; ci++) {
        const args_cmd* c = s->all[ci];
        optlist l;
        char cond[96];
        if (collect(c, &l))
            return ARGS_E_NOMEM;
        dyn_fmt_clip(cond, sizeof cond, "test (%s_cmd) = c%u", fn, ci);
        for (i = 0; i < c->n_subs; i++) {
            if (c->subs[i]->flags & ARGS_F_HIDDEN)
                continue;
            for (a = 0; a <= c->subs[i]->n_aliases; a++) {
                pf(b, "complete -c %s -f -n '%s' -a ", prog, cond);
                fq(b, a ? c->subs[i]->aliases[a - 1u] : c->subs[i]->name, strlen(a ? c->subs[i]->aliases[a - 1u] : c->subs[i]->name));
                if (c->subs[i]->description) {
                    dyn_sb_puts(b, " -d ");
                    fq(b, c->subs[i]->description, line1(c->subs[i]->description));
                }
                dyn_sb_putc(b, '\n');
            }
        }
        for (i = 0; i < l.n; i++) {
            const args_opt* o = l.v[i];
            int k = kind_of(o->item_type, o->n_choices), form;
            for (form = 0; form < 3; form++) {
                if (form == 1 && !(o->type == ARGS_T_BOOL && (o->flags & ARGS_F_NEGATABLE) && o->kind == ARGS_K_USER))
                    continue;
                if (form == 2 && !o->n_aliases)
                    continue;
                pf(b, "complete -c %s -n '%s'", prog, cond);
                if (form == 0) {
                    if (o->short_ch)
                        pf(b, " -s %c", o->short_ch);
                    pf(b, " -l %s", o->name);
                } else if (form == 1)
                    pf(b, " -l no-%s", o->name);
                else
                    for (a = 0; a < o->n_aliases; a++)
                        pf(b, " -l %s", o->aliases[a]);
                if (takes_value(o)) {
                    dyn_sb_puts(b, " -r");
                    if (k == 1) {
                    } else if (k == 2) {
                        dyn_sb_puts(b, " -f -a ");
                        fish_words(b, o->choices, o->n_choices);
                    } else
                        dyn_sb_puts(b, " -f");
                } else
                    dyn_sb_puts(b, " -f");
                if (o->description && form == 0) {
                    dyn_sb_puts(b, " -d ");
                    fq(b, o->description, line1(o->description));
                }
                dyn_sb_putc(b, '\n');
            }
        }
        for (i = 0; i < c->n_pos; i++) {
            int k = kind_of(c->pos[i].type, c->pos[i].n_choices);
            if (k == 1)
                pf(b, "complete -c %s -n '%s'\n", prog, cond);
            else if (k == 2) {
                pf(b, "complete -c %s -f -n '%s' -a ", prog, cond);
                fish_words(b, c->pos[i].choices, c->pos[i].n_choices);
                dyn_sb_putc(b, '\n');
            }
        }
        free(l.v);
    }
    return b->oom ? ARGS_E_NOMEM : ARGS_E_OK;
}

int args_completion(const args_spec* s, uint32_t shell, const char* prog, dyn_sb_t* out)
{
    if (!s->finalized || !prog || !args_name_ok(prog, strlen(prog)))
        return ARGS_E_SPEC;
    switch (shell) {
    case ARGS_SH_BASH:
        return bash_script(s, prog, out);
    case ARGS_SH_ZSH:
        return zsh_script(s, prog, out);
    case ARGS_SH_FISH:
        return fish_script(s, prog, out);
    default:
        return ARGS_E_SPEC;
    }
}
