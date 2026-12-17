// covers: c:src/core/args/args-parse.c c:src/core/args/args-spec.c -- differential test of core/args against the C library getopt_long (permuting and POSIX modes, abbreviations) over seeded random argv
// Known deviations from getopt_long, none exercised here: BSD getopt_long reads -a-d as -a --d (a single dash cluster continuing with a long option), core/args reports an unknown option '-' as GNU does; negative numbers are positionals (getopt reads -5 as option 5); -h/--help and -V/--version are built in unless the spec disables them; bool options take --x=yes.
// Usage: test_args_getopt (DYN_FUZZ_SEED=<n> replays, DYN_FUZZ_ITERS=<k> scales the 30000 argv per mode).
#include <getopt.h>

#include "../lib/dyn-fuzzkit.h"
#include "args-model.h"

enum { GA, GB, GC, GALPHA, GBETA, GGAMMA, GDELTA, GN };

static const struct option lopts[] = {
    { "alpha", no_argument, NULL, 'a' }, { "beta", required_argument, NULL, 'b' }, { "gamma", required_argument, NULL, 'g' },
    { "delta", no_argument, NULL, 'd' }, { "cee", no_argument, NULL, 'c' }, { NULL, 0, NULL, 0 },
};

static void abort_if(int rc)
{
    if (rc)
        abort();
}

static args_spec* make_spec(void)
{
    args_spec* s = args_spec_new();
    args_status st;
    args_cmd_def cd = { .name = "g", .flags = ARGS_F_NO_HELP };
    if (args_cmd_set(args_spec_root(s), &cd, &st))
        abort();
#define NOARG(nm, sh) abort_if(args_opt_add(args_spec_root(s), &(args_opt_def) { .name = nm, .short_name = sh, .type = ARGS_T_COUNT }, &st))
#define ARG(nm, sh) abort_if(args_opt_add(args_spec_root(s), &(args_opt_def) { .name = nm, .short_name = sh, .type = ARGS_T_LIST, .item_type = ARGS_T_STRING }, &st))
    NOARG("alpha", "a");
    ARG("beta", "b");
    ARG("gamma", NULL);
    NOARG("delta", NULL);
    NOARG("cee", "c");
    abort_if(args_pos_add(args_spec_root(s), &(args_pos_def) { .name = "rest", .flags = ARGS_F_VARIADIC }, &st));
    abort_if(args_spec_finalize(s, &st));
    return s;
}

static const char* const vocab[] = {
    "-a", "-b", "-c", "-ab", "-abc", "-ba", "-bX", "-b5", "-cb", "-ac", "-bab", "--alpha", "--beta", "--gamma", "--delta", "--cee", "--beta=1", "--gamma=", "--gamma=a=b", "--alpha=1", "--delta=",
    "--al", "--be", "--ga", "--de", "--ce", "--a", "--b", "--g", "--d", "--c", "--x", "-x", "-", "--", "x", "y", "z", "", "--beta=", "-b=", "--no-alpha", "--alp", "--alphabet", "-ax", "-xa",
    "--beta=--", "--gamma=-", "x=y", "-bb", "-cc", "--cee=", "-b--",
};

static void ref_run(int posix, int argc, char** argv, char* out, size_t cap)
{
    long cnt[3] = { 0, 0, 0 };
    char list[2][512];
    const char* order = "";
    int c, bad = 0;
    char pos[512] = "";
    list[0][0] = list[1][0] = 0;
    (void)order;
#if defined(__GLIBC__)
    optind = 0;
#else
    optind = 1;
    optreset = 1;
#endif
    opterr = 0;
    {
        long ndelta = 0, nb = 0, ng = 0;
        while (!bad && (c = getopt_long(argc, argv, posix ? "+ab:c" : "ab:c", lopts, NULL)) != -1) {
            switch (c) {
            case 'a':
                cnt[0]++;
                break;
            case 'c':
                cnt[1]++;
                break;
            case 'd':
                ndelta++;
                break;
            case 'b':
                if (nb++)
                    strcat(list[0], "|");
                strcat(list[0], optarg);
                break;
            case 'g':
                if (ng++)
                    strcat(list[1], "|");
                strcat(list[1], optarg);
                break;
            default:
                bad = 1;
            }
        }
        if (bad) {
            snprintf(out, cap, "ERR");
            return;
        }
        {
            int i;
            for (i = optind; i < argc; i++) {
                if (i > optind)
                    strcat(pos, "|");
                strcat(pos, argv[i]);
            }
        }
        snprintf(out, cap, "alpha=%ld cee=%ld delta=%ld beta=[%s] gamma=[%s] rest=[%s]", cnt[0], cnt[1], ndelta, list[0], list[1], pos);
    }
}

static void our_run(const args_spec* s, int posix, int abbrev, int argc, const char* const* argv, char* out, size_t cap)
{
    args_parse_opts po;
    args_result* r;
    uint32_t i, j, n, src;
    const args_val* v;
    long alpha = 0, cee = 0, delta = 0;
    char b[512] = "", g[512] = "", rest[512] = "";
    memset(&po, 0, sizeof po);
    po.flags = (posix ? ARGS_P_POSIX : 0u) | (abbrev ? ARGS_P_ABBREV : 0u);
    r = args_parse(s, &po, (uint32_t)argc, argv);
    if (args_res_code(r)) {
        snprintf(out, cap, "ERR");
        args_result_free(r);
        return;
    }
    for (i = 0; i < args_res_nopts(r); i++) {
        const args_opt* o = args_res_opt(r, i, &src, &n, &v);
        const char* nm = args_opt_name(o);
        if (!strcmp(nm, "alpha"))
            alpha = (long)v[0].i;
        else if (!strcmp(nm, "cee"))
            cee = (long)v[0].i;
        else if (!strcmp(nm, "delta"))
            delta = (long)v[0].i;
        else {
            char* t = !strcmp(nm, "beta") ? b : g;
            for (j = 0; j < n; j++) {
                if (j)
                    strcat(t, "|");
                strncat(t, v[j].s, v[j].n);
            }
        }
    }
    for (i = 0; i < args_res_npos(r); i++) {
        const args_pos* p = args_res_pos(r, i, &src, &n, &v);
        (void)p;
        for (j = 0; j < n; j++) {
            if (j)
                strcat(rest, "|");
            strncat(rest, v[j].s, v[j].n);
        }
    }
    snprintf(out, cap, "alpha=%ld cee=%ld delta=%ld beta=[%s] gamma=[%s] rest=[%s]", alpha, cee, delta, b, g, rest);
    args_result_free(r);
}

int main(void)
{
    args_spec* s = make_spec();
    unsigned long it, iters, bad = 0, agree_err = 0, agree_ok = 0;
    fk_rng_t r;
    int mode;
    fk_init("test_args_getopt");
    r = fk_stream("getopt");
    iters = fk_iters(30000);
    for (it = 0; it < iters * 2u && bad < 5; it++) {
        char store[1024];
        char* argv[16];
        const char* cargv[16];
        int argc = 1, k, nt = (int)fk_below(&r, 10);
        char want[2048], got[2048];
        size_t o = 0;
        mode = (int)(it & 1u);
        argv[0] = (char*)"g";
        for (k = 0; k < nt; k++) {
            const char* t;
            char rnd[8];
            if (fk_chance(&r, 85))
                t = vocab[fk_below(&r, (uint32_t)(sizeof vocab / sizeof vocab[0]))];
            else {
                size_t l = fk_below(&r, 6), j;
                for (j = 0; j < l; j++)
                    rnd[j] = "-=abcgdexyz"[fk_below(&r, 11)];
                rnd[l] = 0;
                t = rnd;
                if (rnd[0] == '-' && rnd[1] != '-' && strchr(rnd + 1, '-'))
                    t = "-a";
            }
            if (o + strlen(t) + 1 >= sizeof store)
                break;
            argv[argc++] = store + o;
            memcpy(store + o, t, strlen(t) + 1);
            o += strlen(t) + 1;
        }
        argv[argc] = NULL;
        for (k = 0; k < argc; k++)
            cargv[k] = argv[k];
        ref_run(mode & 1, argc, argv, want, sizeof want);
        our_run(s, mode & 1, 1, argc - 1, cargv + 1, got, sizeof got);
        if (strcmp(want, got)) {
            bad++;
            printf("MISMATCH posix=%d argv:", mode & 1);
            for (k = 1; k < argc; k++)
                printf(" [%s]", argv[k]);
            printf("\n  getopt_long: %s\n  core/args:   %s\n", want, got);
        } else if (!strcmp(want, "ERR"))
            agree_err++;
        else
            agree_ok++;
    }
    printf("test_args_getopt: %lu argv, %lu agreed on success, %lu agreed on failure, %lu differ\n", it, agree_ok, agree_err, bad);
    FK_CHECK(bad == 0, "core/args differs from getopt_long in %lu cases", bad);
    FK_CHECK(agree_ok > it / 10 && agree_err > it / 10, "the generator must reach both outcomes");
    args_spec_free(s);
    return fk_done("test_args_getopt");
}
