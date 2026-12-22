// covers: c:src/core/args/args-spec.c c:src/core/args/args-parse.c c:src/core/args/args-val.c c:src/core/args/args-text.c c:src/core/args/args-man.c c:src/core/args/args-comp.c -- core/args C API: spec validation, limits, sources, callbacks, text, determinism
// Usage: test_args_core (no arguments; DYN_FUZZ_SEED/DYN_FUZZ_ITERS drive the seeded sections).
#include "args-model.h"

static int fails, checks;

#define CHECK(c, ...)                                  \
    do {                                               \
        checks++;                                      \
        if (!(c)) {                                    \
            fails++;                                   \
            printf("FAIL line %d: ", __LINE__);        \
            printf(__VA_ARGS__);                       \
            printf("\n");                              \
        }                                              \
    } while (0)

static args_spec* root_spec(args_cmd** rootp)
{
    args_spec* s = args_spec_new();
    args_status st;
    args_cmd_def d = { .name = "p" };
    CHECK(s && !args_cmd_set(args_spec_root(s), &d, &st), "root");
    if (rootp)
        *rootp = args_spec_root(s);
    return s;
}

static int opt_code(args_opt_def d)
{
    args_cmd* r;
    args_spec* s = root_spec(&r);
    args_status st = { 0, "" };
    int rc = args_opt_add(r, &d, &st);
    if (!rc)
        rc = args_spec_finalize(s, &st);
    args_spec_free(s);
    return rc;
}

static int pos_code(const args_pos_def* defs, size_t n)
{
    args_cmd* r;
    args_spec* s = root_spec(&r);
    args_status st = { 0, "" };
    size_t i;
    int rc = 0;
    for (i = 0; i < n && !rc; i++)
        rc = args_pos_add(r, &defs[i], &st);
    if (!rc)
        rc = args_spec_finalize(s, &st);
    args_spec_free(s);
    return rc;
}

static int cmd_code(args_cmd_def d)
{
    args_status st = { 0, "" };
    args_spec* s = args_spec_new();
    int rc = args_cmd_set(args_spec_root(s), &d, &st);
    args_spec_free(s);
    return rc;
}

#define OPT(lbl, want, ...) CHECK(opt_code((args_opt_def){ __VA_ARGS__ }) == (want), "opt %s", lbl)

static void spec_validation(void)
{
    static const char* const two[] = { "a", "b" };
    static const char* const ws[] = { "a b" };
    static const char* const none[] = { "zz" };
    char longname[200];
    memset(longname, 'a', sizeof longname);
    longname[199] = 0;
    OPT("plain ok", ARGS_E_OK, .name = "x");
    OPT("empty name", ARGS_E_SPEC, .name = "");
    OPT("leading dash", ARGS_E_SPEC, .name = "-x");
    OPT("space in name", ARGS_E_SPEC, .name = "a b");
    OPT("equals in name", ARGS_E_SPEC, .name = "a=b");
    OPT("name too long", ARGS_E_SPEC, .name = longname);
    longname[128] = 0;
    OPT("128 byte name ok", ARGS_E_OK, .name = longname);
    longname[128] = 'a';
    longname[129] = 0;
    OPT("129 byte name", ARGS_E_SPEC, .name = longname);
    OPT("short two letters", ARGS_E_SPEC, .name = "x", .short_name = "xy");
    OPT("short dash", ARGS_E_SPEC, .name = "x", .short_name = "-");
    OPT("short digit ok", ARGS_E_OK, .name = "x", .short_name = "7");
    OPT("short non ascii", ARGS_E_SPEC, .name = "x", .short_name = "\xc3\xa9");
    OPT("a user --help replaces the built in one", ARGS_E_OK, .name = "help");
    OPT("a user --version replaces the built in one", ARGS_E_OK, .name = "version", .short_name = "V");
    OPT("negatable on string", ARGS_E_SPEC, .name = "x", .type = ARGS_T_STRING, .flags = ARGS_F_NEGATABLE);
    OPT("negatable on bool ok", ARGS_E_OK, .name = "x", .type = ARGS_T_BOOL, .flags = ARGS_F_NEGATABLE);
    OPT("implicit on bool", ARGS_E_SPEC, .name = "x", .type = ARGS_T_BOOL, .implicit = "1");
    OPT("implicit on count", ARGS_E_SPEC, .name = "x", .type = ARGS_T_COUNT, .implicit = "1");
    OPT("implicit invalid for int", ARGS_E_SPEC, .name = "x", .type = ARGS_T_INT, .implicit = "abc");
    OPT("required with default", ARGS_E_SPEC, .name = "x", .flags = ARGS_F_REQUIRED, .defaults = two, .n_defaults = 1);
    OPT("required bool", ARGS_E_SPEC, .name = "x", .type = ARGS_T_BOOL, .flags = ARGS_F_REQUIRED);
    OPT("required count", ARGS_E_SPEC, .name = "x", .type = ARGS_T_COUNT, .flags = ARGS_F_REQUIRED);
    OPT("required string ok", ARGS_E_OK, .name = "x", .type = ARGS_T_STRING, .flags = ARGS_F_REQUIRED);
    OPT("required global", ARGS_E_SPEC, .name = "x", .flags = ARGS_F_REQUIRED | ARGS_F_GLOBAL);
    OPT("enum without choices", ARGS_E_SPEC, .name = "x", .type = ARGS_T_ENUM);
    OPT("choices on string", ARGS_E_SPEC, .name = "x", .type = ARGS_T_STRING, .choices = two, .n_choices = 2);
    OPT("choice with whitespace", ARGS_E_SPEC, .name = "x", .type = ARGS_T_ENUM, .choices = ws, .n_choices = 1);
    OPT("default outside choices", ARGS_E_SPEC, .name = "x", .type = ARGS_T_ENUM, .choices = two, .n_choices = 2, .defaults = none, .n_defaults = 1);
    OPT("range on string", ARGS_E_SPEC, .name = "x", .type = ARGS_T_STRING, .has_range = ARGS_R_MIN, .imin = 1);
    OPT("min above max", ARGS_E_SPEC, .name = "x", .type = ARGS_T_INT, .has_range = ARGS_R_MIN | ARGS_R_MAX, .imin = 5, .imax = 4);
    OPT("float range ok", ARGS_E_OK, .name = "x", .type = ARGS_T_FLOAT, .has_range = ARGS_R_MIN | ARGS_R_MAX, .fmin = -1.5, .fmax = 2.5);
    OPT("float nan bound", ARGS_E_SPEC, .name = "x", .type = ARGS_T_FLOAT, .has_range = ARGS_R_MIN, .fmin = NAN);
    OPT("delimiter on string", ARGS_E_SPEC, .name = "x", .type = ARGS_T_STRING, .delimiter = ',');
    OPT("delimiter dash", ARGS_E_SPEC, .name = "x", .type = ARGS_T_LIST, .item_type = ARGS_T_STRING, .delimiter = '-');
    OPT("delimiter letter", ARGS_E_SPEC, .name = "x", .type = ARGS_T_LIST, .item_type = ARGS_T_STRING, .delimiter = 'a');
    OPT("list of lists", ARGS_E_SPEC, .name = "x", .type = ARGS_T_LIST, .item_type = ARGS_T_LIST);
    OPT("list of bool", ARGS_E_SPEC, .name = "x", .type = ARGS_T_LIST, .item_type = ARGS_T_BOOL);
    OPT("list of int ok", ARGS_E_OK, .name = "x", .type = ARGS_T_LIST, .item_type = ARGS_T_INT, .delimiter = ';');
    OPT("bad env name", ARGS_E_SPEC, .name = "x", .env = "A-B");
    OPT("env digit first", ARGS_E_SPEC, .name = "x", .env = "1A");
    OPT("env ok", ARGS_E_OK, .name = "x", .env = "A_B1");
    OPT("conflicts unknown", ARGS_E_SPEC, .name = "x", .conflicts = none, .n_conflicts = 1);
    OPT("requires itself", ARGS_E_SPEC, .name = "x", .requires_ = (const char* const[]) { "x" }, .n_requires = 1);
    OPT("bad type", ARGS_E_SPEC, .name = "x", .type = 99);
    OPT("control byte in text", ARGS_E_SPEC, .name = "x", .description = "a\x01" "b");
    OPT("lf in text ok", ARGS_E_OK, .name = "x", .description = "a\nb");
    OPT("invalid utf8 in text", ARGS_E_SPEC, .name = "x", .description = "a\xff");
    OPT("deprecated text ok", ARGS_E_OK, .name = "x", .deprecated = "use y");
    CHECK(cmd_code((args_cmd_def){ .name = "a b" }) == ARGS_E_SPEC, "command name space");
    CHECK(cmd_code((args_cmd_def){ .name = "ok", .version = "1" }) == ARGS_E_OK, "command ok");
}

static int two_opts(args_opt_def a, args_opt_def b)
{
    args_cmd* r;
    args_spec* s = root_spec(&r);
    args_status st = { 0, "" };
    int rc = args_opt_add(r, &a, &st);
    if (!rc)
        rc = args_opt_add(r, &b, &st);
    if (!rc)
        rc = args_spec_finalize(s, &st);
    args_spec_free(s);
    return rc;
}

static int child_opts(args_opt_def parent, args_opt_def child)
{
    args_cmd *r, *k;
    args_spec* s = root_spec(&r);
    args_status st = { 0, "" };
    args_cmd_def kd = { .name = "k" };
    int rc;
    parent.flags |= ARGS_F_GLOBAL;
    rc = args_opt_add(r, &parent, &st);
    k = args_cmd_add(r, &kd, &st);
    if (!rc && k)
        rc = args_opt_add(k, &child, &st);
    if (!rc)
        rc = args_spec_finalize(s, &st);
    args_spec_free(s);
    return rc;
}

static void duplicate_validation(void)
{
    static const char* const al[] = { "b" };
    static const char* const al2[] = { "a" };
    CHECK(two_opts((args_opt_def) { .name = "a" }, (args_opt_def) { .name = "b" }) == ARGS_E_OK, "two distinct options");
    CHECK(two_opts((args_opt_def) { .name = "a" }, (args_opt_def) { .name = "a" }) == ARGS_E_SPEC, "duplicate long name");
    CHECK(two_opts((args_opt_def) { .name = "a", .short_name = "x" }, (args_opt_def) { .name = "b", .short_name = "x" }) == ARGS_E_SPEC, "duplicate short name");
    CHECK(two_opts((args_opt_def) { .name = "a" }, (args_opt_def) { .name = "c", .aliases = al, .n_aliases = 1 }) == ARGS_E_OK, "alias of a free name");
    CHECK(two_opts((args_opt_def) { .name = "b" }, (args_opt_def) { .name = "c", .aliases = al, .n_aliases = 1 }) == ARGS_E_SPEC, "alias equal to another option's name");
    CHECK(two_opts((args_opt_def) { .name = "a", .aliases = al2, .n_aliases = 1 }, (args_opt_def) { .name = "c" }) == ARGS_E_SPEC, "alias equal to its own option's name");
    CHECK(two_opts((args_opt_def) { .name = "a", .short_name = "h" }, (args_opt_def) { .name = "c" }) == ARGS_E_OK, "a user -h replaces the built in one");
    CHECK(child_opts((args_opt_def) { .name = "g" }, (args_opt_def) { .name = "h2" }) == ARGS_E_OK, "global and child options with different names");
    CHECK(child_opts((args_opt_def) { .name = "g" }, (args_opt_def) { .name = "g" }) == ARGS_E_SPEC, "child option named like an ancestor's global");
    CHECK(child_opts((args_opt_def) { .name = "g", .short_name = "q" }, (args_opt_def) { .name = "h2", .short_name = "q" }) == ARGS_E_SPEC, "child short named like an ancestor's global");
}

static void positional_validation(void)
{
    args_pos_def a = { .name = "a" }, b = { .name = "b", .flags = ARGS_F_REQUIRED }, v = { .name = "v", .flags = ARGS_F_VARIADIC }, c = { .name = "c" };
    args_pos_def ab[] = { a, b }, bv[] = { b, v }, vc[] = { v, c }, dup[] = { a, a };
    args_pos_def many[ARGS_MAX_POS + 1u];
    char names[ARGS_MAX_POS + 1u][8];
    uint32_t i;
    CHECK(pos_code(&a, 1) == ARGS_E_OK, "single optional");
    CHECK(pos_code(ab, 2) == ARGS_E_SPEC, "required after optional");
    CHECK(pos_code(bv, 2) == ARGS_E_OK, "required then variadic");
    CHECK(pos_code(vc, 2) == ARGS_E_SPEC, "positional after variadic");
    CHECK(pos_code(dup, 2) == ARGS_E_SPEC, "duplicate positional name");
    for (i = 0; i <= ARGS_MAX_POS; i++) {
        snprintf(names[i], sizeof names[i], "p%u", i);
        many[i] = (args_pos_def) { .name = names[i] };
    }
    CHECK(pos_code(many, ARGS_MAX_POS) == ARGS_E_OK, "256 positionals");
    CHECK(pos_code(many, ARGS_MAX_POS + 1u) == ARGS_E_LIMIT, "257 positionals");
}

static void structure_validation(void)
{
    args_status st;
    args_cmd *r, *k;
    args_spec* s = root_spec(&r);
    args_cmd_def sub = { .name = "sub" };
    args_pos_def pd = { .name = "x" };
    uint32_t depth;
    CHECK((k = args_cmd_add(r, &sub, &st)) != NULL, "add sub");
    CHECK(args_cmd_add(r, &(args_cmd_def){ .name = "" }, &st) == NULL && st.code == ARGS_E_SPEC, "empty subcommand name");
    CHECK(args_pos_add(r, &pd, &st) == ARGS_E_SPEC, "positional on a command with subcommands");
    CHECK(args_cmd_add(r, &sub, &st) != NULL || st.code == ARGS_E_SPEC, "second subcommand of the same name");
    CHECK(args_spec_finalize(s, &st) == ARGS_E_SPEC, "duplicate subcommand fails finalize: %s", st.msg);
    args_spec_free(s);
    s = root_spec(&r);
    CHECK(args_pos_add(r, &pd, &st) == 0, "positional");
    CHECK(args_cmd_add(r, &sub, &st) == NULL && st.code == ARGS_E_SPEC, "subcommand on a command with positionals");
    args_spec_free(s);
    s = root_spec(&r);
    k = r;
    for (depth = 1; depth <= ARGS_MAX_DEPTH + 1u; depth++) {
        char nm[16];
        args_cmd_def d;
        memset(&d, 0, sizeof d);
        snprintf(nm, sizeof nm, "c%u", depth);
        d.name = nm;
        k = args_cmd_add(k, &d, &st);
        if (depth < ARGS_MAX_DEPTH)
            CHECK(k != NULL, "depth %u", depth);
        if (depth == ARGS_MAX_DEPTH + 1u)
            CHECK(k == NULL && st.code == ARGS_E_LIMIT, "depth past the limit is a LIMIT error");
        if (!k)
            break;
    }
    args_spec_free(s);
}

static void count_limits(void)
{
    args_cmd* r;
    args_spec* s = root_spec(&r);
    args_status st;
    uint32_t i, ok = 0;
    char nm[24];
    int rc = 0;
    for (i = 0; i <= ARGS_MAX_OPTS + 2u; i++) {
        args_opt_def d;
        memset(&d, 0, sizeof d);
        snprintf(nm, sizeof nm, "o%u", i);
        d.name = nm;
        rc = args_opt_add(r, &d, &st);
        if (rc)
            break;
        ok++;
    }
    CHECK(rc == ARGS_E_LIMIT && ok >= ARGS_MAX_OPTS - 2u && ok <= ARGS_MAX_OPTS, "option count limit: %u accepted, rc %d", ok, rc);
    args_spec_free(s);
    {
        char* names = am_must(calloc((size_t)ARGS_MAX_CHOICES + 2u, 8u));
        const char** ch = am_must(calloc((size_t)ARGS_MAX_CHOICES + 2u, sizeof(char*)));
        for (i = 0; i < ARGS_MAX_CHOICES + 2u; i++) {
            snprintf(names + (size_t)i * 8u, 8, "c%u", i);
            ch[i] = names + (size_t)i * 8u;
        }
        CHECK(opt_code((args_opt_def) { .name = "e", .type = ARGS_T_ENUM, .choices = ch, .n_choices = ARGS_MAX_CHOICES }) == ARGS_E_OK, "4096 choices");
        CHECK(opt_code((args_opt_def) { .name = "e", .type = ARGS_T_ENUM, .choices = ch, .n_choices = ARGS_MAX_CHOICES + 1u }) == ARGS_E_LIMIT, "4097 choices");
        free(names);
        free(ch);
    }
    {
        char* big = am_must(malloc(ARGS_MAX_TEXT + 2u));
        memset(big, 'a', ARGS_MAX_TEXT + 1u);
        big[ARGS_MAX_TEXT] = 0;
        CHECK(opt_code((args_opt_def) { .name = "t", .description = big }) == ARGS_E_OK, "64 KiB text");
        big[ARGS_MAX_TEXT] = 'a';
        big[ARGS_MAX_TEXT + 1u] = 0;
        CHECK(opt_code((args_opt_def) { .name = "t", .description = big }) == ARGS_E_SPEC, "64 KiB + 1 text");
        free(big);
    }
}

static args_result* parse_n(const args_spec* s, uint32_t argc, const char* const* argv, const args_parse_opts* po)
{
    args_result* r = args_parse(s, po, argc, argv);
    CHECK(r != NULL, "parse returned NULL");
    return r;
}

static int poll_calls;

static int poll_stop(void* ud)
{
    (void)ud;
    poll_calls++;
    return poll_calls >= 2;
}

static int poll_never(void* ud)
{
    (void)ud;
    poll_calls++;
    return 0;
}

static void parse_limits(void)
{
    args_spec* s = am_spec();
    args_result* r;
    args_parse_opts po;
    uint32_t n = ARGS_MAX_ARGC + 1u, i;
    const char** argv = am_must(calloc((size_t)n, sizeof(char*)));
    char* big = am_must(malloc(ARGS_MAX_ARG_BYTES + 2u));
    memset(&po, 0, sizeof po);
    for (i = 0; i < n; i++)
        argv[i] = "x";
    r = parse_n(s, ARGS_MAX_ARGC, argv, &po);
    CHECK(r && args_res_code(r) == ARGS_E_OK, "2^21 arguments are accepted");
    if (r) {
        uint32_t cnt, src;
        const args_val* v;
        uint32_t k;
        for (k = 0; k < args_res_npos(r); k++) {
            const args_pos* p = args_res_pos(r, k, &src, &cnt, &v);
            if (args_pos_flags(p) & ARGS_F_VARIADIC)
                CHECK(cnt == ARGS_MAX_ARGC - 1u, "variadic holds every remaining value (%u)", cnt);
        }
    }
    args_result_free(r);
    r = parse_n(s, n, argv, &po);
    CHECK(r && args_res_code(r) == ARGS_E_LIMIT, "2^21 + 1 arguments are a LIMIT error");
    args_result_free(r);
    memset(big, 'a', ARGS_MAX_ARG_BYTES + 1u);
    big[ARGS_MAX_ARG_BYTES] = 0;
    argv[0] = big;
    r = parse_n(s, 1, argv, &po);
    CHECK(r && args_res_code(r) == ARGS_E_OK, "a 1 MiB argument is accepted");
    args_result_free(r);
    big[ARGS_MAX_ARG_BYTES] = 'a';
    big[ARGS_MAX_ARG_BYTES + 1u] = 0;
    r = parse_n(s, 1, argv, &po);
    CHECK(r && args_res_code(r) == ARGS_E_LIMIT, "a 1 MiB + 1 argument is a LIMIT error");
    args_result_free(r);
    argv[0] = "--name";
    argv[1] = big;
    big[ARGS_MAX_ARG_BYTES] = 0;
    r = parse_n(s, 2, argv, &po);
    CHECK(r && args_res_code(r) == ARGS_E_MISSING_ARGUMENT, "a 1 MiB option value is accepted");
    args_result_free(r);
    big[ARGS_MAX_ARG_BYTES] = 'a';
    r = parse_n(s, 2, argv, &po);
    CHECK(r && args_res_code(r) == ARGS_E_LIMIT, "a 1 MiB + 1 option value is a LIMIT error");
    args_result_free(r);
    for (i = 0; i < n; i++)
        argv[i] = "x";
    po.poll = poll_stop;
    poll_calls = 0;
    r = parse_n(s, 3u * ARGS_POLL_EVERY, argv, &po);
    CHECK(r && args_res_code(r) == ARGS_E_HOST && poll_calls == 2, "the poll callback ends a long parse (calls %d)", poll_calls);
    args_result_free(r);
    po.poll = poll_never;
    poll_calls = 0;
    r = parse_n(s, 10u * ARGS_POLL_EVERY, argv, &po);
    CHECK(r && args_res_code(r) == ARGS_E_OK && poll_calls >= 9 && poll_calls <= 11, "poll cadence: %d calls for 10 blocks", poll_calls);
    args_result_free(r);
    po.poll = poll_stop;
    poll_calls = 0;
    r = parse_n(s, 100, argv, &po);
    CHECK(r && args_res_code(r) == ARGS_E_OK && poll_calls == 0, "a short parse never polls");
    args_result_free(r);
    free(argv);
    free(big);
    args_spec_free(s);
}

typedef struct {
    const char* name;
    const char* val;
} kv_t;

static int env_lookup(void* ud, const char* name, const char** value)
{
    const kv_t* t = ud;
    for (; t->name; t++)
        if (!strcmp(t->name, name)) {
            if (!strcmp(t->val, "FAIL"))
                return -1;
            *value = t->val;
            return 1;
        }
    return 0;
}

static int cfg_lookup(void* ud, const char* const* path, uint32_t depth, const char* name, args_sink* out)
{
    const kv_t* t = ud;
    char key[128] = "";
    uint32_t i;
    for (i = 0; i < depth; i++) {
        strcat(key, path[i]);
        strcat(key, ".");
    }
    strcat(key, name);
    for (; t->name; t++)
        if (!strcmp(t->name, key)) {
            const char* v = t->val;
            const char* c;
            if (!strcmp(v, "FAIL"))
                return -1;
            while ((c = strchr(v, ',')) != NULL) {
                if (args_sink_push(out, v, (size_t)(c - v)))
                    return -1;
                v = c + 1;
            }
            return args_sink_push(out, v, strlen(v)) ? -1 : 1;
        }
    return 0;
}

static args_spec* rich(void)
{
    static const char* const lv[] = { "debug", "info", "warn" };
    static const char* const dl[] = { "info" };
    static const char* const d4[] = { "4" };
    static const char* const dt[] = { "on" };
    static const char* const xq[] = { "quiet" };
    static const char* const gq[] = { "quiet", "verbose" };
    args_status st;
    args_spec* s = args_spec_new();
    args_cmd* r = args_spec_root(s);
    args_cmd *b, *u, *h;
    args_cmd_def rd = { .name = "tool", .version = "2.1", .description = "A tool." };
    args_cmd_def bd = { .name = "build", .description = "Build things." };
    args_cmd_def ud = { .name = "util", .flags = ARGS_F_SUB_OPTIONAL };
    args_cmd_def hd = { .name = "hash" };
    int rc = args_cmd_set(r, &rd, &st);
    rc |= args_opt_add(r, &(args_opt_def) { .name = "verbose", .short_name = "v", .type = ARGS_T_COUNT, .flags = ARGS_F_GLOBAL, .env = "TOOL_VERBOSE" }, &st);
    rc |= args_opt_add(r, &(args_opt_def) { .name = "quiet", .short_name = "q", .type = ARGS_T_BOOL }, &st);
    rc |= args_opt_add(r, &(args_opt_def) { .name = "level", .type = ARGS_T_ENUM, .choices = lv, .n_choices = 3, .defaults = dl, .n_defaults = 1, .env = "TOOL_LEVEL" }, &st);
    rc |= args_opt_add(r, &(args_opt_def) { .name = "jobs", .short_name = "j", .type = ARGS_T_INT, .has_range = ARGS_R_MIN | ARGS_R_MAX, .imin = 1, .imax = 64, .defaults = d4, .n_defaults = 1, .env = "TOOL_JOBS" }, &st);
    rc |= args_opt_add(r, &(args_opt_def) { .name = "tag", .type = ARGS_T_LIST, .item_type = ARGS_T_STRING, .delimiter = ',' }, &st);
    rc |= args_opt_add(r, &(args_opt_def) { .name = "color", .type = ARGS_T_BOOL, .flags = ARGS_F_NEGATABLE, .defaults = dt, .n_defaults = 1 }, &st);
    rc |= args_opt_add(r, &(args_opt_def) { .name = "json", .type = ARGS_T_BOOL, .conflicts = xq, .n_conflicts = 1 }, &st);
    rc |= args_opt_add(r, &(args_opt_def) { .name = "pretty", .type = ARGS_T_BOOL, .requires_ = (const char* const[]) { "json" }, .n_requires = 1 }, &st);
    rc |= args_group_add(r, &(args_group_def) { .options = gq, .n_options = 2, .flags = ARGS_F_EXCLUSIVE }, &st);
    b = args_cmd_add(r, &bd, &st);
    u = args_cmd_add(r, &ud, &st);
    h = u ? args_cmd_add(u, &hd, &st) : NULL;
    rc |= !b || !u || !h;
    rc |= args_opt_add(b, &(args_opt_def) { .name = "target", .type = ARGS_T_ENUM, .choices = lv, .n_choices = 3, .flags = ARGS_F_REQUIRED }, &st);
    rc |= args_pos_add(b, &(args_pos_def) { .name = "pkg", .flags = ARGS_F_REQUIRED | ARGS_F_VARIADIC }, &st);
    rc |= args_opt_add(h, &(args_opt_def) { .name = "algo", .type = ARGS_T_STRING, .defaults = (const char* const[]) { "sha" }, .n_defaults = 1 }, &st);
    rc |= args_spec_finalize(s, &st);
    if (rc)
        printf("rich spec failed: %s\n", st.msg);
    CHECK(!rc, "rich spec builds");
    return s;
}

static int has(const dyn_sb_t* b, const char* w)
{
    return b->p && memmem(b->p, b->n, w, strlen(w)) != NULL;
}

static void dump_any(const args_result* r, char* out, size_t cap)
{
    uint32_t i, j, n, src;
    const args_val* v;
    static const char* const sn[] = { "none", "cli", "env", "config", "default" };
    out[0] = 0;
    if (args_res_code(r)) {
        am_put(out, cap, "ERR %s", args_res_error_name(args_res_code(r)));
        return;
    }
    am_put(out, cap, "%s", args_res_action(r) == ARGS_ACT_HELP ? "help" : args_res_action(r) == ARGS_ACT_VERSION ? "version" : "run");
    for (i = 0; i < args_res_depth(r); i++)
        am_put(out, cap, " %s", args_cmd_name(args_res_cmd(r, i)));
    for (i = 0; i < args_res_nopts(r); i++) {
        const args_opt* o = args_res_opt(r, i, &src, &n, &v);
        if (src == ARGS_SRC_DEFAULT && (args_opt_type(o) == ARGS_T_BOOL || args_opt_type(o) == ARGS_T_COUNT) && n == 1 && v[0].i == 0)
            continue;
        am_put(out, cap, " %s=", args_opt_name(o));
        for (j = 0; j < n; j++) {
            uint32_t t = j == 0 || args_opt_type(o) != ARGS_T_LIST ? args_opt_type(o) : args_opt_item_type(o);
            if (args_opt_type(o) == ARGS_T_LIST)
                t = args_opt_item_type(o);
            if (j)
                am_put(out, cap, ",");
            if (t == ARGS_T_INT || t == ARGS_T_COUNT)
                am_put(out, cap, "%lld", (long long)v[j].i);
            else if (t == ARGS_T_BOOL)
                am_put(out, cap, "%s", v[j].i ? "true" : "false");
            else if (t == ARGS_T_FLOAT)
                am_put(out, cap, "%g", v[j].d);
            else
                am_cat(out, cap, v[j].s, v[j].n);
        }
        am_put(out, cap, "(%s)", sn[src]);
    }
    for (i = 0; i < args_res_npos(r); i++) {
        const args_pos* p = args_res_pos(r, i, &src, &n, &v);
        am_put(out, cap, " <%s>=", args_pos_name(p));
        for (j = 0; j < n; j++) {
            if (j)
                am_put(out, cap, ",");
            am_cat(out, cap, v[j].s, v[j].n);
        }
    }
    if (args_res_dashdash(r) >= 0)
        am_put(out, cap, " dd=%lld", (long long)args_res_dashdash(r));
}

static void run_case(const args_spec* s, const args_parse_opts* po, const char* line, const char* want)
{
    char* copy = strdup(line);
    const char* argv[64];
    uint32_t argc = 0;
    char out[2048];
    char* p;
    args_result* r;
    for (p = strtok(copy, " "); p && argc < 64; p = strtok(NULL, " "))
        argv[argc++] = !strcmp(p, "''") ? "" : p;
    r = args_parse(s, po, argc, argv);
    if (!r) {
        CHECK(0, "NULL for [%s]", line);
        free(copy);
        return;
    }
    dump_any(r, out, sizeof out);
    CHECK(!strcmp(out, want), "[%s]\n  want: %s\n  got:  %s", line, want, out);
    args_result_free(r);
    free(copy);
}

static void sources_and_semantics(void)
{
    args_spec* s = rich();
    static const args_parse_opts bool_none;
    run_case(s, &bool_none, "--json=yes util", "run tool util level=info(default) jobs=4(default) color=true(default) json=true(cli)");
    run_case(s, &bool_none, "--json=off util", "run tool util level=info(default) jobs=4(default) color=true(default) json=false(cli)");
    run_case(s, &bool_none, "--color=false util", "run tool util level=info(default) jobs=4(default) color=false(cli)");
    run_case(s, &bool_none, "--json=maybe util", "ERR invalid-value");
    {
        static const kv_t cfg_bool[] = { { "json", "yes" }, { "color", "off" }, { NULL, NULL } };
        args_parse_opts pb = bool_none;
        pb.config = cfg_lookup;
        pb.ud = (void*)cfg_bool;
        run_case(s, &pb, "util", "run tool util level=info(default) jobs=4(default) color=false(config) json=true(config)");
    }
    static const kv_t env1[] = { { "TOOL_JOBS", "8" }, { "TOOL_LEVEL", "warn" }, { "TOOL_VERBOSE", "2" }, { NULL, NULL } };
    static const kv_t env2[] = { { "TOOL_JOBS", "" }, { "TOOL_LEVEL", "" }, { NULL, NULL } };
    static const kv_t env4[] = { { "TOOL_LEVEL", "loud" }, { NULL, NULL } };
    static const kv_t env5[] = { { "TOOL_JOBS", "999" }, { NULL, NULL } };
    static const kv_t env6[] = { { "TOOL_VERBOSE", "-1" }, { NULL, NULL } };
    static const kv_t env3[] = { { "TOOL_JOBS", "FAIL" }, { NULL, NULL } };
    static const kv_t cfg1[] = { { "jobs", "16" }, { "tag", "a,b,c" }, { "level", "debug" }, { "build.target", "warn" }, { "util.hash.algo", "md5" }, { NULL, NULL } };
    static const kv_t both[] = { { "TOOL_JOBS", "8" }, { "TOOL_LEVEL", "warn" }, { "TOOL_VERBOSE", "2" }, { "jobs", "16" }, { "tag", "a,b,c" }, { "level", "debug" }, { NULL, NULL } };
    static const kv_t cfg2[] = { { "jobs", "FAIL" }, { NULL, NULL } };
    static const kv_t cfg3[] = { { "jobs", "7,8" }, { NULL, NULL } };
    args_parse_opts none, pe, pc, pec, pe2, pe3, pc2, pc3, pe4, pe5, pe6;
    memset(&none, 0, sizeof none);
    pe = none;
    pe.env = env_lookup;
    pe.ud = (void*)env1;
    pc = none;
    pc.config = cfg_lookup;
    pc.ud = (void*)cfg1;
    pec = pe;
    pec.config = cfg_lookup;
    pec.ud = (void*)both;
    pe2 = none;
    pe2.env = env_lookup;
    pe2.ud = (void*)env2;
    pe3 = none;
    pe3.env = env_lookup;
    pe3.ud = (void*)env3;
    pe4 = none;
    pe4.env = env_lookup;
    pe4.ud = (void*)env4;
    pe5 = none;
    pe5.env = env_lookup;
    pe5.ud = (void*)env5;
    pe6 = none;
    pe6.env = env_lookup;
    pe6.ud = (void*)env6;
    pc2 = none;
    pc2.config = cfg_lookup;
    pc2.ud = (void*)cfg2;
    pc3 = none;
    pc3.config = cfg_lookup;
    pc3.ud = (void*)cfg3;
    run_case(s, &none, "util", "run tool util level=info(default) jobs=4(default) color=true(default)");
    run_case(s, &none, "-v util -vv", "run tool util verbose=3(cli) level=info(default) jobs=4(default) color=true(default)");
    run_case(s, &none, "--jobs 3 util", "run tool util level=info(default) jobs=3(cli) color=true(default)");
    run_case(s, &none, "--jobs=0 util", "ERR out-of-range");
    run_case(s, &none, "--jobs=65 util", "ERR out-of-range");
    run_case(s, &none, "--no-color util", "run tool util level=info(default) jobs=4(default) color=false(cli)");
    run_case(s, &pe, "util", "run tool util verbose=2(env) level=warn(env) jobs=8(env) color=true(default)");
    run_case(s, &pe, "--jobs 3 --level=info util", "run tool util verbose=2(env) level=info(cli) jobs=3(cli) color=true(default)");
    run_case(s, &pe2, "util", "run tool util level=info(default) jobs=4(default) color=true(default)");
    run_case(s, &pe3, "util", "ERR host-error");
    run_case(s, &pc, "util", "run tool util level=debug(config) jobs=16(config) tag=a,b,c(config) color=true(default)");
    run_case(s, &pec, "util", "run tool util verbose=2(env) level=warn(env) jobs=8(env) tag=a,b,c(config) color=true(default)");
    run_case(s, &pec, "--jobs 5 util", "run tool util verbose=2(env) level=warn(env) jobs=5(cli) tag=a,b,c(config) color=true(default)");
    run_case(s, &pc2, "util", "ERR host-error");
    run_case(s, &pc3, "util", "ERR invalid-value");
    run_case(s, &pe4, "util", "ERR invalid-choice");
    run_case(s, &pe5, "util", "ERR out-of-range");
    run_case(s, &pe6, "util", "ERR out-of-range");
    run_case(s, &none, "build pkg1 pkg2", "ERR missing-option");
    run_case(s, &pc, "build pkg1 pkg2", "run tool build level=debug(config) jobs=16(config) tag=a,b,c(config) color=true(default) target=warn(config) <pkg>=pkg1,pkg2");
    run_case(s, &pc, "build --target debug pkg1 pkg2", "run tool build level=debug(config) jobs=16(config) tag=a,b,c(config) color=true(default) target=debug(cli) <pkg>=pkg1,pkg2");
    run_case(s, &none, "build --target=debug", "ERR missing-argument");
    run_case(s, &none, "build --target debug -- -x", "run tool build level=info(default) jobs=4(default) color=true(default) target=debug(cli) <pkg>=-x dd=0");
    run_case(s, &none, "", "ERR missing-command");
    run_case(s, &none, "bogus", "ERR unknown-command");
    run_case(s, &none, "util hash", "run tool util hash level=info(default) jobs=4(default) color=true(default) algo=sha(default)");
    run_case(s, &pc, "util hash", "run tool util hash level=debug(config) jobs=16(config) tag=a,b,c(config) color=true(default) algo=md5(config)");
    run_case(s, &none, "util hash --algo x -vv", "run tool util hash verbose=2(cli) level=info(default) jobs=4(default) color=true(default) algo=x(cli)");
    run_case(s, &none, "-q -v util", "ERR group");
    run_case(s, &none, "--json -q util", "ERR conflict");
    run_case(s, &none, "--pretty util", "ERR requires");
    run_case(s, &none, "--pretty --json util", "run tool util level=info(default) jobs=4(default) color=true(default) json=true(cli) pretty=true(cli)");
    run_case(s, &none, "-- build", "ERR unexpected-argument");
    run_case(s, &none, "-- help", "ERR unexpected-argument");
    run_case(s, &none, "-- bogus", "ERR unexpected-argument");
    run_case(s, &none, "--help", "help tool");
    run_case(s, &none, "build --help", "help tool build");
    run_case(s, &none, "util hash -h", "help tool util hash");
    run_case(s, &none, "--version", "version tool");
    run_case(s, &none, "build -V", "ERR unknown-option");
    run_case(s, &none, "help build", "help tool build");
    run_case(s, &none, "help util hash", "help tool util hash");
    run_case(s, &none, "help nope", "ERR unknown-command");
    run_case(s, &none, "help", "help tool");
    run_case(s, &none, "--vers", "ERR unknown-option");
    args_spec_free(s);
}

static void abbrev_and_posix(void)
{
    args_spec* s = rich();
    args_parse_opts ab, px;
    memset(&ab, 0, sizeof ab);
    ab.flags = ARGS_P_ABBREV;
    px = ab;
    px.flags = ARGS_P_POSIX;
    run_case(s, &ab, "--ver util", "ERR ambiguous-option");
    run_case(s, &ab, "--verb util", "run tool util verbose=1(cli) level=info(default) jobs=4(default) color=true(default)");
    run_case(s, &ab, "--vers", "version tool");
    run_case(s, &ab, "--jo=5 util", "run tool util level=info(default) jobs=5(cli) color=true(default)");
    run_case(s, &ab, "--j util", "ERR ambiguous-option");
    run_case(s, &ab, "--zz util", "ERR unknown-option");
    run_case(s, &px, "util hash", "run tool util hash level=info(default) jobs=4(default) color=true(default) algo=sha(default)");
    args_spec_free(s);
}

static void text_checks(void)
{
    args_spec* s = rich();
    dyn_sb_t a, b;
    int sh;
    const char* argv[] = { "--jobs=0", "util" };
    args_result* r;
    args_parse_opts po;
    memset(&po, 0, sizeof po);
    dyn_sb_init(&a);
    CHECK(!args_usage(args_spec_root(s), 80, &a) && a.n && !strncmp(a.p, "Usage: tool", 11), "usage starts with Usage: tool");
    dyn_sb_free(&a);
    r = args_parse(s, &po, 2, argv);
    dyn_sb_init(&a);
    CHECK(r && !args_error_text(r, 80, &a) && a.n, "error text renders");
    CHECK(a.p && !strncmp(a.p, "error: ", 7) && has(&a, "--help"), "error text starts with error: and has a --help hint");
    dyn_sb_free(&a);
    args_result_free(r);
    for (sh = 0; sh < 3; sh++) {
        dyn_sb_init(&a);
        dyn_sb_init(&b);
        CHECK(!args_completion(s, (uint32_t)sh, "tool", &a) && !args_completion(s, (uint32_t)sh, "tool", &b) && a.n && a.n == b.n && !memcmp(a.p, b.p, a.n), "completion %d deterministic", sh);
        CHECK(a.p && memchr(a.p, 0, a.n) == NULL, "completion %d has no NUL", sh);
        dyn_sb_free(&a);
        dyn_sb_free(&b);
    }
    CHECK(args_completion(s, 9, "tool", &a) != ARGS_E_OK, "unknown shell is refused");
    dyn_sb_free(&a);
    dyn_sb_init(&a);
    dyn_sb_init(&b);
    CHECK(!args_man(args_spec_root(s), "2026-01-01", &a) && !args_man(args_spec_root(s), "2026-01-01", &b) && a.n == b.n && !memcmp(a.p, b.p, a.n), "man deterministic");
    CHECK(has(&a, ".TH ") && has(&a, "2026\\-01\\-01") && has(&a, "\\fB\\-\\-jobs\\fR"), "man has a .TH line, the date and escaped option names");
    dyn_sb_free(&a);
    dyn_sb_free(&b);
    {
        static const uint32_t lo[] = { 0, 1, 5, 19 }, hi[] = { 1001, 5000, 100000, 4000000000u };
        dyn_sb_t ref, cmp;
        size_t k;
        dyn_sb_init(&ref);
        CHECK(!args_help(args_spec_root(s), 20, &ref) && ref.n, "help at the minimum width");
        for (k = 0; k < sizeof lo / sizeof lo[0]; k++) {
            dyn_sb_init(&cmp);
            CHECK(!args_help(args_spec_root(s), lo[k], &cmp) && cmp.n == ref.n && !memcmp(cmp.p, ref.p, ref.n), "width %u is clamped to 20", lo[k]);
            dyn_sb_free(&cmp);
        }
        dyn_sb_free(&ref);
        dyn_sb_init(&ref);
        CHECK(!args_help(args_spec_root(s), 1000, &ref) && ref.n, "help at the maximum width");
        for (k = 0; k < sizeof hi / sizeof hi[0]; k++) {
            dyn_sb_init(&cmp);
            CHECK(!args_help(args_spec_root(s), hi[k], &cmp) && cmp.n == ref.n && !memcmp(cmp.p, ref.p, ref.n), "width %u is clamped to 1000", hi[k]);
            dyn_sb_free(&cmp);
        }
        dyn_sb_free(&ref);
    }
    args_spec_free(s);
}

static void error_names(void)
{
    int c;
    const char* seen[32];
    for (c = 0; c <= ARGS_E_GROUP; c++) {
        const char* n = args_res_error_name(c);
        int k;
        CHECK(n && n[0], "error code %d has a name", c);
        for (k = 0; k < c; k++)
            CHECK(strcmp(seen[k], n), "error names are unique (%s)", n);
        seen[c] = n;
    }
    CHECK(!strcmp(args_res_error_name(ARGS_E_UNKNOWN_OPTION), "unknown-option") && !strcmp(args_res_error_name(ARGS_E_GROUP), "group"), "kebab names");
}

static void big_spec(void)
{
    args_cmd* r;
    args_spec* s = root_spec(&r);
    args_status st;
    uint32_t i, n = 10000;
    char(*names)[16] = am_must(calloc(n, 16u));
    const char** argv = am_must(calloc(n, sizeof(char*)));
    char** vals = am_must(calloc(n, sizeof(char*)));
    args_result* res;
    args_parse_opts po;
    dyn_sb_t sb;
    int bad = 0;
    memset(&po, 0, sizeof po);
    for (i = 0; i < n; i++) {
        args_opt_def d;
        memset(&d, 0, sizeof d);
        snprintf(names[i], 16, "opt%u", i);
        d.name = names[i];
        d.type = ARGS_T_INT;
        bad |= args_opt_add(r, &d, &st);
        vals[i] = am_must(malloc(40));
        snprintf(vals[i], 40, "--opt%u=%u", i, i * 3u);
        argv[i] = vals[i];
    }
    bad |= args_spec_finalize(s, &st);
    CHECK(!bad, "10K options build and finalize");
    res = args_parse(s, &po, n, argv);
    CHECK(res && args_res_code(res) == ARGS_E_OK && args_res_nopts(res) == n, "10K options parse");
    if (res) {
        uint32_t src, cnt;
        const args_val* v;
        int wrong = 0;
        for (i = 0; i < n; i++) {
            const args_opt* o = args_res_opt(res, i, &src, &cnt, &v);
            if (!o || cnt != 1 || v[0].i != (int64_t)i * 3)
                wrong++;
        }
        CHECK(!wrong, "10K option values round trip (%d wrong)", wrong);
    }
    args_result_free(res);
    dyn_sb_init(&sb);
    CHECK(!args_help(r, 80, &sb) && sb.n > n * 10u, "10K options render help");
    dyn_sb_free(&sb);
    dyn_sb_init(&sb);
    CHECK(!args_completion(s, ARGS_SH_BASH, "p", &sb) && sb.n > n * 10u, "10K options render bash completion");
    dyn_sb_free(&sb);
    for (i = 0; i < n; i++)
        free(vals[i]);
    free(vals);
    free(argv);
    free(names);
    args_spec_free(s);
}

static void int_edges(void)
{
    static const struct {
        const char* v;
        const char* want;
    } t[] = {
        { "9223372036854775807", "run p i=9223372036854775807(cli)" },
        { "9223372036854775808", "ERR out-of-range" },
        { "-9223372036854775808", "run p i=-9223372036854775808(cli)" },
        { "-9223372036854775809", "ERR out-of-range" },
        { "9223372036854775806", "run p i=9223372036854775806(cli)" },
        { "8999999999999999999", "run p i=8999999999999999999(cli)" },
        { "922337203685477580", "run p i=922337203685477580(cli)" },
        { "99999999999999999999", "ERR out-of-range" },
        { "0000000000000000000000000000009", "run p i=9(cli)" },
        { "+0007", "run p i=7(cli)" },
        { "-0", "run p i=0(cli)" },
        { "1_000", "ERR invalid-value" },
        { "٣", "ERR invalid-value" },
        { "+", "ERR invalid-value" },
        { "-", "ERR invalid-value" },
        { "--5", "ERR invalid-value" },
    };
    args_cmd* r;
    args_spec* s = root_spec(&r);
    args_status st;
    size_t i;
    CHECK(!args_opt_add(r, &(args_opt_def) { .name = "i", .type = ARGS_T_INT }, &st) && !args_spec_finalize(s, &st), "int spec");
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        char tok[64];
        const char* argv[1];
        args_parse_opts po;
        args_result* res;
        char out[256];
        memset(&po, 0, sizeof po);
        snprintf(tok, sizeof tok, "--i=%s", t[i].v);
        argv[0] = tok;
        res = args_parse(s, &po, 1, argv);
        dump_any(res, out, sizeof out);
        CHECK(!strcmp(out, t[i].want), "int %s: got [%s] want [%s]", t[i].v, out, t[i].want);
        args_result_free(res);
    }
    args_spec_free(s);
}

static void number_like(void)
{
    static const struct {
        const char* t;
        int want;
    } v[] = { { "-5", 1 }, { "-.5", 1 }, { "-5.", 1 }, { "-1e5", 1 }, { "-1.5E-3", 1 }, { "-5e", 0 }, { "-+5", 0 }, { "--5", 0 }, { "-", 0 }, { "-a", 0 }, { "-5a", 0 }, { "-.", 0 }, { "5", 0 }, { "", 0 } };
    size_t i;
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        args_spec* s = am_spec();
        const char* argv[] = { v[i].t, "z" };
        args_parse_opts po;
        args_result* r;
        char out[512];
        memset(&po, 0, sizeof po);
        if (!v[i].t[0])
            argv[0] = "";
        r = args_parse(s, &po, 2, argv);
        am_dump(r, out, sizeof out);
        CHECK(v[i].want ? !strncmp(out, "OK\nsrc=", 7) : 1, "[%s] negative numbers are positionals: %s", v[i].t, out);
        if (v[i].want)
            CHECK(strstr(out, v[i].t) != NULL, "[%s] kept as a positional", v[i].t);
        else if (v[i].t[0] == '-' && v[i].t[1] && v[i].t[1] != '-' && v[i].t[1] != '.' && !(v[i].t[1] >= '0' && v[i].t[1] <= '9'))
            CHECK(!strncmp(out, "ERR unknown-option", 18) || strstr(out, "OK") != NULL, "[%s] treated as a cluster", v[i].t);
        args_result_free(r);
        args_spec_free(s);
    }
}

uint32_t args_suggest(const char* needle, size_t nlen, const char* const* cands, uint32_t ncands, uint32_t* out, uint32_t max_out);

static void suggest_limits(void)
{
    const char* const c[] = { "verbose", "version", "verify" };
    uint32_t out[8] = { 0 };
    CHECK(args_suggest("verbos", 6, c, 3, out, 0) == 0, "suggest: max_out 0 returns nothing");
    CHECK(args_suggest("verbos", 6, c, 3, out, 9) == 0, "suggest: max_out above 8 refused");
    CHECK(args_suggest("verbos", 6, c, 0, out, 3) == 0, "suggest: no candidates");
    CHECK(args_suggest("verbos", 6, c, 3, out, 1) == 1 && out[0] == 0, "suggest: one best");
}

int main(void)
{
    suggest_limits();
    spec_validation();
    duplicate_validation();
    positional_validation();
    structure_validation();
    count_limits();
    parse_limits();
    sources_and_semantics();
    abbrev_and_posix();
    text_checks();
    error_names();
    number_like();
    int_edges();
    big_spec();
    printf("test_args_core: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
