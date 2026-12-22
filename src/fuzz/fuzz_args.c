#include "../../tests/args/args-model.h"

#include <sanitizer/allocator_interface.h>

#define MAXIN 4096

static const char* cur_what = "";

static void die(const char* m)
{
    fprintf(stderr, "oracle: %s (%s)\n", m, cur_what);
    abort();
}

static args_spec* fixed;

typedef struct {
    const uint8_t* p;
    size_t n;
} rd_t;

static unsigned rd8(rd_t* r)
{
    unsigned v = r->n ? r->p[0] : 0;
    if (r->n) {
        r->p++;
        r->n--;
    }
    return v;
}

static void line_widths(const char* s, size_t n, size_t w)
{
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && s[j] != '\n')
            j++;
        if (j - i > w)
            die("help line wider than the requested width");
        i = j + 1;
    }
}

static void text_mode(rd_t* r)
{
    unsigned w = (rd8(r) << 8) | rd8(r);
    size_t eff = w < ARGS_WIDTH_MIN ? ARGS_WIDTH_MIN : w > ARGS_WIDTH_MAX ? ARGS_WIDTH_MAX : w;
    dyn_sb_t a, b;
    int sh;
    cur_what = "text";
    dyn_sb_init(&a);
    dyn_sb_init(&b);
    if (args_help(args_spec_root(fixed), w, &a) || args_help(args_spec_root(fixed), w, &b))
        die("help failed");
    if (a.n != b.n || memcmp(a.p, b.p, a.n))
        die("help is not deterministic");
    line_widths(a.p, a.n, eff);
    dyn_sb_free(&a);
    dyn_sb_free(&b);
    dyn_sb_init(&a);
    if (args_usage(args_spec_root(fixed), w, &a) || !a.n)
        die("usage failed");
    dyn_sb_free(&a);
    dyn_sb_init(&a);
    if (args_man(args_spec_root(fixed), "2026", &a) || !a.n)
        die("man failed");
    dyn_sb_free(&a);
    for (sh = 0; sh < 3; sh++) {
        dyn_sb_init(&a);
        if (args_completion(fixed, (uint32_t)sh, "prog", &a) || !a.n)
            die("completion failed");
        dyn_sb_free(&a);
    }
}

static const char* const nm[] = { "a", "b", "ab", "abc", "x-y", "q.z", "n1" };
static const char* const sh_[] = { "a", "b", "c", "1", "-", "ab" };
static const char* const vals[] = { "1", "x", "red", "-3", "2.5", "", "a,b", "yes" };
static const char* const chs[] = { "red", "green", "blue", "x" };

static void rand_spec(rd_t* r)
{
    args_spec* s = args_spec_new();
    args_status st;
    args_cmd_def cd;
    args_cmd *root, *sub = NULL;
    unsigned nopt = rd8(r) % 10u, npos = rd8(r) % 3u, i, nsub = rd8(r) % 3u;
    cur_what = "randspec";
    if (!s)
        return;
    memset(&cd, 0, sizeof cd);
    cd.name = "p";
    cd.flags = (rd8(r) & 1u ? ARGS_F_ALLOW_UNKNOWN : 0u) | (rd8(r) & 1u ? ARGS_F_POSIX : 0u);
    root = args_spec_root(s);
    if (args_cmd_set(root, &cd, &st))
        goto done;
    for (i = 0; i < nsub; i++) {
        args_cmd_def sd;
        memset(&sd, 0, sizeof sd);
        sd.name = nm[rd8(r) % 7u];
        sub = args_cmd_add(root, &sd, &st);
    }
    for (i = 0; i < nopt + npos; i++) {
        args_cmd* tgt = (sub && (rd8(r) & 3u) == 0) ? sub : root;
        if (i < nopt) {
            args_opt_def d;
            const char* dv[2];
            const char* rq[1];
            memset(&d, 0, sizeof d);
            d.name = nm[rd8(r) % 7u];
            d.short_name = (rd8(r) & 1u) ? sh_[rd8(r) % 6u] : NULL;
            d.type = rd8(r) % 8u;
            d.item_type = rd8(r) % 8u;
            d.flags = rd8(r) & (ARGS_F_REQUIRED | ARGS_F_HIDDEN | ARGS_F_GLOBAL | ARGS_F_NEGATABLE | ARGS_F_NO_CONFIG | ARGS_F_REPEAT_ERROR);
            if (d.type == ARGS_T_ENUM || d.item_type == ARGS_T_ENUM) {
                d.choices = chs;
                d.n_choices = 1u + rd8(r) % 4u;
            }
            if (rd8(r) & 1u) {
                d.has_range = rd8(r) & 3u;
                d.imin = (int64_t)rd8(r) - 100;
                d.imax = d.imin + (int64_t)rd8(r);
                d.fmin = (double)d.imin;
                d.fmax = (double)d.imax;
            }
            if (rd8(r) % 3u == 0) {
                dv[0] = vals[rd8(r) % 8u];
                dv[1] = vals[rd8(r) % 8u];
                d.defaults = dv;
                d.n_defaults = 1u + rd8(r) % 2u;
            }
            if (rd8(r) % 4u == 0)
                d.implicit = vals[rd8(r) % 8u];
            if (rd8(r) % 4u == 0)
                d.delimiter = ",;"[rd8(r) & 1u];
            if (rd8(r) % 4u == 0) {
                rq[0] = nm[rd8(r) % 7u];
                d.requires_ = rq;
                d.n_requires = 1;
            }
            if (rd8(r) % 4u == 0)
                d.env = "FZ_ENV";
            (void)args_opt_add(tgt, &d, &st);
        } else {
            args_pos_def p;
            const char* dv[1];
            memset(&p, 0, sizeof p);
            p.name = nm[rd8(r) % 7u];
            p.type = rd8(r) % 8u;
            p.flags = rd8(r) & (ARGS_F_REQUIRED | ARGS_F_VARIADIC | ARGS_F_HIDDEN);
            if (p.type == ARGS_T_ENUM) {
                p.choices = chs;
                p.n_choices = 1u + rd8(r) % 4u;
            }
            if (rd8(r) % 3u == 0) {
                dv[0] = vals[rd8(r) % 8u];
                p.defaults = dv;
                p.n_defaults = 1;
            }
            (void)args_pos_add(tgt, &p, &st);
        }
    }
    if (args_spec_finalize(s, &st)) {
        if (!st.code || !st.msg[0])
            die("finalize failed without a status");
        goto done;
    }
    {
        char* copy = malloc(r->n + 2);
        const char** av = calloc(r->n + 2, sizeof(char*));
        size_t argc = 0;
        args_result* res;
        args_parse_opts po;
        dyn_sb_t sb;
        int sh;
        if (!copy || !av) {
            free(copy);
            free(av);
            goto done;
        }
        memcpy(copy, r->p, r->n);
        copy[r->n] = 0;
        {
            char* p = copy;
            char* e = copy + r->n;
            while (p < e) {
                av[argc++] = p;
                p += strlen(p) + 1;
            }
        }
        memset(&po, 0, sizeof po);
        po.flags = rd8(r) & 3u;
        res = args_parse(s, &po, (uint32_t)argc, av);
        if (res) {
            if (args_res_code(res) && !args_res_message(res)[0])
                die("error without a message");
            dyn_sb_init(&sb);
            (void)args_error_text(res, 40, &sb);
            dyn_sb_free(&sb);
            dyn_sb_init(&sb);
            if (args_help(args_res_cmd(res, args_res_depth(res) - 1u), 60, &sb))
                die("help failed on a valid spec");
            dyn_sb_free(&sb);
            args_result_free(res);
        }
        dyn_sb_init(&sb);
        if (args_man(root, "", &sb))
            die("man failed on a valid spec");
        dyn_sb_free(&sb);
        for (sh = 0; sh < 3; sh++) {
            dyn_sb_init(&sb);
            if (args_completion(s, (uint32_t)sh, "p", &sb))
                die("completion failed on a valid spec");
            dyn_sb_free(&sb);
        }
        free(copy);
        free(av);
    }
done:
    args_spec_free(s);
}

static void one(const uint8_t* data, size_t size)
{
    rd_t r;
    if (!fixed)
        fixed = am_spec();
    if (data[0] & 0x80u) {
        r.p = data + 1;
        r.n = size - 1;
        text_mode(&r);
        return;
    }
    if (data[0] & 0x40u) {
        r.p = data + 1;
        r.n = size - 1;
        rand_spec(&r);
        return;
    }
    cur_what = "model";
    if (am_check(fixed, data, size, 0))
        die("real parser disagrees with the reference model");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    size_t before;
    if (size < 1 || size > MAXIN)
        return 0;
    if (!fixed) {
        static const size_t digits[] = { 1, 5, 20, 60, 120, 250, 500 };
        uint8_t warm[1200];
        size_t i, n;
        fixed = am_spec();
        for (i = 0; i < sizeof digits / sizeof digits[0]; i++) {
            n = 0;
            warm[n++] = 0;
            memcpy(warm + n, "--ratio=0.", 10);
            n += 10;
            memset(warm + n, '7', digits[i]);
            n += digits[i];
            warm[n++] = 0;
            memcpy(warm + n, "--num=7\000--list=a,b\000s", 21);
            n += 21;
            (void)am_check(fixed, warm, n, 0);
        }
        {
            static const char* const fl[] = { ".5", "0.1", "1e5", "1e-5", "1e300", "1e-300", "123456789.125", "99.9999999999999", "-0.25", "2.5e1", "7.5", "1e22", "4.9e-324" };
            for (i = 0; i < sizeof fl / sizeof fl[0]; i++) {
                n = 0;
                warm[n++] = 0;
                memcpy(warm + n, "--ratio=", 8);
                n += 8;
                memcpy(warm + n, fl[i], strlen(fl[i]));
                n += strlen(fl[i]);
                warm[n++] = 0;
                warm[n++] = 's';
                (void)am_check(fixed, warm, n, 0);
            }
        }
    }
    before = __sanitizer_get_current_allocated_bytes();
    one(data, size);
    if (__sanitizer_get_current_allocated_bytes() != before)
        die("leak");
    return 0;
}
