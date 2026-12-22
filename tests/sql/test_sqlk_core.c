// covers: c:src/core/sqlk/sqlk-compile.c -- exact text, limit edges, forced allocation failure and seeded trees (fuzz_sqlk).
#include "core/dyn-sqlk.h"
#include "../lib/dyn-fuzzkit.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);
extern unsigned long sqlk_fuzz_ok, sqlk_fuzz_refused;

static long fail_at, live;

static void* ra(void* ud, void* p, size_t n)
{
    void* q;
    (void)ud;
    if (!n) {
        if (p)
            live--;
        free(p);
        return NULL;
    }
    if (fail_at && --fail_at == 0)
        return NULL;
    q = realloc(p, n);
    if (q && !p)
        live++;
    return q;
}

typedef struct {
    sqlk_node_t n;
    const sqlk_node_t* kid[16];
} box_t;

static box_t boxes[512];
static size_t nbox;

static sqlk_node_t* mk(sqlk_kind_t kind, uint32_t nkid)
{
    box_t* b = &boxes[nbox++];
    memset(b, 0, sizeof(*b));
    b->n.kind = (uint8_t)kind;
    b->n.nkid = nkid;
    b->n.kid = b->kid;
    b->n.text = "";
    return &b->n;
}

static void put(sqlk_node_t* n, uint32_t i, const sqlk_node_t* k)
{
    ((box_t*)(void*)n)->kid[i] = k;
}

static sqlk_node_t* txt(sqlk_kind_t kind, uint32_t nkid, const char* s, size_t len)
{
    sqlk_node_t* n = mk(kind, nkid);
    n->text = s;
    n->len = (uint32_t)len;
    return n;
}

static sqlk_node_t* ident(const char* s)
{
    sqlk_node_t* id = mk(SQLK_ID, 1);
    put(id, 0, txt(SQLK_NAME, 0, s, strlen(s)));
    return id;
}

static sqlk_node_t* binop(sqlk_op_t op, const sqlk_node_t* a, const sqlk_node_t* b)
{
    sqlk_node_t* n = mk(SQLK_BINOP, 2);
    n->op = (uint8_t)op;
    put(n, 0, a);
    put(n, 1, b);
    return n;
}

static sqlk_node_t* select_where(const sqlk_node_t* where)
{
    sqlk_node_t* s = mk(SQLK_SELECT, SQLK_S_N);
    put(s, SQLK_S_COLS, mk(SQLK_LIST, 0));
    put(s, SQLK_S_FROM, ident("t"));
    put(s, SQLK_S_WHERE, where);
    return s;
}

static int compile_is(const sqlk_node_t* root, sqlk_dialect_t d, const char* want)
{
    sqlk_out_t o;
    int rc = sqlk_compile(root, d, ra, NULL, &o);
    int ok = want[0] == '!' ? rc != 0 && strstr(o.err, want + 1) != NULL : rc == 0 && strcmp(o.sql, want) == 0;
    if (!ok)
        fprintf(stderr, "  got %s / %s, wanted %s\n", rc ? "error" : "text", rc ? o.err : o.sql, want);
    sqlk_out_free(&o, ra, NULL);
    return ok && live == 0;
}

static void vectors(void)
{
    static char longname[1100];
    static const sqlk_node_t* many[40000];
    sqlk_node_t* param = mk(SQLK_PARAM, 0);
    sqlk_node_t* eq = binop(SQLK_EQ, ident("a\"b`c"), param);
    sqlk_node_t* in;
    sqlk_node_t* list;
    sqlk_node_t* deep;
    size_t i;
    fk_case = "vectors";
    FK_CHECK(compile_is(select_where(eq), SQLK_PG, "SELECT * FROM \"t\" WHERE \"a\"\"b`c\" = $1"), "vector");
    FK_CHECK(compile_is(select_where(eq), SQLK_SQLITE, "SELECT * FROM `t` WHERE `a\"b``c` = ?"), "vector");
    FK_CHECK(compile_is(select_where(eq), SQLK_MYSQL, "SELECT * FROM `t` WHERE `a\"b``c` = ?"), "vector");
    FK_CHECK(compile_is(param, SQLK_PG, "!not a statement"), "vector");
    FK_CHECK(compile_is(NULL, SQLK_PG, "!no statement"), "vector");
    memset(longname, 'n', sizeof(longname));
    for (i = 62; i <= 66; i++) {
        sqlk_node_t* id = mk(SQLK_ID, 1);
        put(id, 0, txt(SQLK_NAME, 0, longname, i));
        sqlk_out_t o;
        FK_CHECK((sqlk_compile(select_where(id), SQLK_PG, ra, NULL, &o) == 0) == (i <= 63), "pg len %zu", i);
        sqlk_out_free(&o, ra, NULL);
        FK_CHECK((sqlk_compile(select_where(id), SQLK_MYSQL, ra, NULL, &o) == 0) == (i <= 64), "mysql len %zu", i);
        sqlk_out_free(&o, ra, NULL);
    }
    for (i = 198; i <= 202; i++) {
        sqlk_out_t o;
        size_t k;
        nbox = 0;
        deep = mk(SQLK_PARAM, 0);
        for (k = 1; k < i; k++) {
            sqlk_node_t* n = mk(SQLK_NOT, 1);
            put(n, 0, deep);
            deep = n;
        }
        FK_CHECK((sqlk_compile(select_where(deep), SQLK_PG, ra, NULL, &o) == 0) == (i <= SQLK_MAX_DEPTH), "depth %zu", i);
        sqlk_out_free(&o, ra, NULL);
    }
    nbox = 0;
    param = mk(SQLK_PARAM, 0);
    for (i = 0; i < 40000; i++)
        many[i] = param;
    list = mk(SQLK_LIST, 0);
    list->kid = many;
    in = binop(SQLK_IN, ident("a"), list);
    for (i = SQLK_MAX_PARAMS_SQLITE - 1; i <= SQLK_MAX_PARAMS_SQLITE + 1; i++) {
        sqlk_out_t o;
        list->nkid = (uint32_t)i;
        FK_CHECK((sqlk_compile(select_where(in), SQLK_SQLITE, ra, NULL, &o) == 0) == (i <= SQLK_MAX_PARAMS_SQLITE), "params %zu", i);
        sqlk_out_free(&o, ra, NULL);
        FK_CHECK(sqlk_compile(select_where(in), SQLK_PG, ra, NULL, &o) == 0 && o.nparam == i, "pg params %zu", i);
        sqlk_out_free(&o, ra, NULL);
    }
    FK_CHECK(live == 0, "leak");
    FK_CHECK(sqlk_op_from_name("not ilike", 9) == SQLK_NOT_ILIKE && sqlk_op_from_name("=", 1) == SQLK_EQ, "op names");
    FK_CHECK(sqlk_op_from_name("= ", 2) == -1 && sqlk_op_from_name("=\0", 2) == -1 && sqlk_op_from_name("", 0) == -1, "op names");
}

static void shared_nodes(void)
{
    static const sqlk_node_t* kids[24][5];
    static sqlk_node_t raw[24];
    sqlk_node_t* empty = txt(SQLK_TEXT, 0, "", 0);
    sqlk_out_t o;
    int i;
    fk_case = "shared";
    for (i = 0; i < 24; i++) {
        const sqlk_node_t* below = i ? &raw[i - 1] : empty;
        kids[i][0] = empty;
        kids[i][1] = i ? below : mk(SQLK_LIST, 0);
        kids[i][2] = empty;
        kids[i][3] = kids[i][1];
        kids[i][4] = empty;
        raw[i] = *mk(SQLK_RAW, 0);
        raw[i].nkid = i ? 5 : 1;
        raw[i].kid = kids[i];
    }
    FK_CHECK(compile_is(select_where(&raw[23]), SQLK_PG, "!too many nodes"), "visit budget");
    FK_CHECK(sqlk_compile(select_where(&raw[10]), SQLK_PG, ra, NULL, &o) == 0, "a small shared tree compiles");
    sqlk_out_free(&o, ra, NULL);
}

static void oom(void)
{
    sqlk_node_t* param;
    sqlk_node_t* list;
    sqlk_node_t* q;
    sqlk_out_t o;
    static const sqlk_node_t* many[300];
    long n, hits = 0;
    size_t i;
    fk_case = "oom";
    nbox = 0;
    param = mk(SQLK_PARAM, 0);
    for (i = 0; i < 300; i++)
        many[i] = param;
    list = mk(SQLK_LIST, 0);
    list->kid = many;
    list->nkid = 300;
    q = select_where(binop(SQLK_IN, ident("a"), list));
    for (n = 1; n < 100; n++) {
        fail_at = n;
        int rc = sqlk_compile(q, SQLK_PG, ra, NULL, &o);
        int reached = fail_at == 0;
        FK_CHECK(reached ? rc == -1 && o.oom : rc == 0, "allocation %ld", n);
        sqlk_out_free(&o, ra, NULL);
        FK_CHECK(live == 0, "leak at %ld", n);
        fail_at = 0;
        if (!reached)
            break;
        hits++;
    }
    FK_CHECK(hits > 5 && n < 100, "allocations failed: %ld", hits);
}

static void diff_and_sha_tests(void)
{
    char hex[65], hex2[65], hex3[65];
    const char* up1[] = { "CREATE TABLE a (id INT)", "CREATE TABLE b (id INT)" };
    const char* dn1[] = { "DROP TABLE b", "DROP TABLE a" };
    sqlk_col_t t0_cols[] = { { "id", "INTEGER", 0, 1, 0, 0, NULL, NULL, NULL, NULL, NULL } };
    sqlk_col_t t1_cols[] = {
        { "id", "INTEGER", 0, 1, 0, 0, NULL, NULL, NULL, NULL, NULL },
        { "a_id", "INTEGER", 0, 0, 0, 0, NULL, "a", "id", "CASCADE", NULL },
    };
    const char* fk_cols[] = { "a_id" };
    const char* ref_cols[] = { "id" };
    sqlk_fk_t t1_fks[] = { { NULL, fk_cols, 1, "a", ref_cols, 1, "CASCADE", NULL } };
    sqlk_table_t tabs[2];
    sqlk_schema_t from_s = { NULL, NULL, 0 }, to_s = { NULL, tabs, 2 };
    sqlk_diff_opts_t opts = { SQLK_SQLITE, 0 };
    sqlk_diff_t diff;
    long n, hits = 0;

    fk_case = "sha256_vector";
    sqlk_sha256_hex(up1, 2, dn1, 2, hex);
    sqlk_sha256_hex(up1, 2, dn1, 2, hex2);
    sqlk_sha256_hex(up1, 2, NULL, 0, hex3);
    FK_CHECK(strlen(hex) == 64, "64 hex chars");
    FK_CHECK(strcmp(hex, hex2) == 0, "deterministic sha256");
    FK_CHECK(strcmp(hex, hex3) != 0, "sensitive to down statements");

    fk_case = "diff_topo_and_oom";
    memset(tabs, 0, sizeof tabs);
    tabs[0].name = "b";
    tabs[0].cols = t1_cols;
    tabs[0].ncols = 2;
    tabs[0].fks = t1_fks;
    tabs[0].nfks = 1;
    tabs[1].name = "a";
    tabs[1].cols = t0_cols;
    tabs[1].ncols = 1;

    FK_CHECK(sqlk_schema_diff(&from_s, &to_s, &opts, ra, NULL, &diff) == 0, "topo diff ok");
    FK_CHECK(diff.nops == 2 && strcmp(diff.ops[0].table, "a") == 0 && strcmp(diff.ops[1].table, "b") == 0, "parent a before child b");
    sqlk_diff_free(&diff, ra, NULL);
    FK_CHECK(live == 0, "diff leak 0");

    for (n = 1; n < 200; n++) {
        fail_at = n;
        int rc = sqlk_schema_diff(&from_s, &to_s, &opts, ra, NULL, &diff);
        int reached = fail_at == 0;
        FK_CHECK(reached ? (rc != 0 && diff.oom) : (rc == 0), "diff oom at %ld", n);
        sqlk_diff_free(&diff, ra, NULL);
        FK_CHECK(live == 0, "diff oom leak at %ld", n);
        fail_at = 0;
        if (!reached)
            break;
        hits++;
    }
    FK_CHECK(hits > 3 && n < 200, "diff oom sweeps: %ld", hits);
}

int main(void)
{
    unsigned long i, iters;
    static uint8_t buf[2048];
    fk_init("sqlk_core");
    vectors();
    shared_nodes();
    oom();
    diff_and_sha_tests();
    fk_case = "trees";
    fk_rng_t r = fk_stream("trees");
    iters = fk_iters(20000);
    for (i = 0; i < iters; i++) {
        size_t len = fk_size(&r, sizeof(buf));
        fk_bytes(&r, buf, len);
        LLVMFuzzerTestOneInput(buf, len);
    }
    printf("  trees: %lu compiled, %lu refused\n", sqlk_fuzz_ok, sqlk_fuzz_refused);
    FK_CHECK(sqlk_fuzz_ok > iters / 2 && sqlk_fuzz_refused > iters / 20, "generator balance");
    return fk_done("sqlk_core");
}
