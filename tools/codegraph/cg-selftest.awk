function ok(m) { print "ok   " m > "/dev/stderr" }
function bad(m) { print "FAIL " m > "/dev/stderr"; FAILS++ }
function check(name, got, want) { if (got "" == want "") ok(name); else bad(name ": got [" got "] want [" want "]") }
function put(p, s) { printf "%s", s > p; if (close(p) != 0) die("cannot write " p) }
function slurp(p,    save, s, r) {
    save = RS; RS = "^$"; s = ""
    r = (getline s < p)
    close(p)
    RS = save
    return r > 0 ? s : ""
}

function fixtures(    s, i) {
    mkdirs(FX "/sub dir"); mkdirs(FX "/inc"); mkdirs(ST "/nl/d")
    put(FX "/sp ace.c", "static int helper_s(void) { return 1; }\nint sp_fn(void) { return helper_s(); }\n")
    put(FX "/q\"uo,te'.c", "int shared(void) { return 7; }\nint quote_fn(void) { return shared(); }\n")
    put(FX "/-dash\\b.c", "int uniq_ext(void);\nstatic int helper_s(void) { return 2; }\nint dash_fn(void) { return helper_s() + uniq_ext(); }\n")
    put(FX "/u\303\261\303\255.c", "int uniq_ext(void) { const char *s = \"a<b&c\\\"q\\\" ,x\\\\\303\251\"; return s != 0; }\n")
    put(FX "/empty.c", "")
    s = "char big[] = \""
    for (i = 0; i < 300000; i++) printf "%s", (i == 0 ? s : "") "abcdefg" > (FX "/huge.c")
    printf "\"; int huge[] = {" > (FX "/huge.c")
    for (i = 0; i < 3000; i++) printf "1," > (FX "/huge.c")
    printf "1};\nint after_huge(void) { return 0; }\n" > (FX "/huge.c")
    close(FX "/huge.c")
    put(FX "/latin1.c", "int latin1(void) { return 1; } /* caf\351 */\nint after_latin1(void) { return \"\351\"[0]; }\n")
    put(FX "/macro.c", "#define CALL_IT(x) target_m(x)\n#define MULTI(a) do { \\\n    target_m(a); } while (0)\nint target_m(int x) { return x; }\nint use_m(void) { CALL_IT(1); MULTI(2); return 0; }\n")
    put(FX "/knr.c", "int knr(a, b) int a; char *b; { return a; }\n")
    put(FX "/nested.c", "int outer(void) { int inner(int z) { return z; } return inner(1); }\n")
    put(FX "/bad.c", "int broken(void) { if (x { return 3;\nchar *s = \"unterminated;\n")
    put(FX "/inc/h.h", "static inline int hdr_fn(void) { return 1; }\n")
    put(FX "/sub dir/user.c", "#include \"../inc/h.h\"\nint user(void) { char d[8]; memcpy(d, \"a,b\", sizeof(d)); return hdr_fn(); }\n")
    put(FX "/amb1.c", "int amb(void) { return 1; }\n")
    put(FX "/amb2.c", "int amb(void) { return 2; }\n")
    put(FX "/caller.c", "int call_amb(int *p) { for (;;) { while (*p) { p++; } } return amb(); }\n")
    put(ST "/nl/d/a\nb.c", "int x;\n")
}

function driver(args, logf) { return sh("gawk -f " q(HERE "/cg-graph.awk") " -- " args " > " q(logf) " 2>&1") }

function tree_check(S,    l, F, pre, post, dep, idx, n, m, e, kids, last, f) {
    f = S "/node_Ast.csv"; n = 0; e = 0; m = 0
    getline l < f
    while ((getline l < f) > 0) {
        split(l, F, ",")
        pre[F[1]] = F[4] + 0; post[F[1]] = F[5] + 0; dep[F[1]] = F[6] + 0; idx[F[1]] = F[8] + 0; n++
        if (post[F[1]] < pre[F[1]]) e++
    }
    close(f)
    f = S "/rel_CHILD@Ast@Ast.csv"
    getline l < f
    while ((getline l < f) > 0) {
        split(l, F, ",")
        m++
        if (!(F[1] in pre) || !(F[2] in pre)) { e++; continue }
        if (!(pre[F[1]] < pre[F[2]] && post[F[2]] <= post[F[1]] && dep[F[2]] == dep[F[1]] + 1)) e++
        if (idx[F[2]] != kids[F[1]]++) e++
        if ((F[1] in last) && pre[F[2]] <= last[F[1]]) e++
        last[F[1]] = post[F[2]]
    }
    close(f)
    return (n > 100 && m > 100) ? e + 0 : "empty"
}

function resolver(S,    l, F, nm, fl, un, np, ls, e, sf, r, f) {
    f = S "/node_Symbol.csv"
    getline l < f
    while ((getline l < f) > 0) {
        split(l, F, ",")
        nm[F[1]] = F[4]; fl[F[1]] = F[6]; un[F[4]] = F[46]; np[F[4]] = F[18]; ls[F[4]] = F[8]
    }
    close(f)
    f = S "/rel_CALLS@Symbol@Symbol.csv"
    getline l < f
    while ((getline l < f) > 0) {
        split(l, F, ",")
        e[nm[F[1]] ">" nm[F[2]]] = F[3]; sf[nm[F[1]] ">" nm[F[2]]] = (fl[F[1]] == fl[F[2]])
    }
    close(f)
    r = (sf["\"sp_fn\">\"helper_s\""] == 1 ? "A" : "a")
    r = r (sf["\"dash_fn\">\"helper_s\""] == 1 ? "B" : "b")
    r = r (("\"dash_fn\">\"uniq_ext\"") in e ? "C" : "c")
    r = r (("\"user\">\"hdr_fn\"") in e ? "D" : "d")
    r = r (e["\"use_m\">\"target_m\""] == 2 ? "E" : "e")
    r = r (("\"call_amb\">\"amb\"") in e ? "f" : "F")
    r = r (un["\"call_amb\""] == 1 ? "G" : "g")
    r = r (np["\"knr\""] == 2 ? "H" : "h")
    r = r (ls["\"after_huge\""] == 2 ? "I" : "i")
    r = r (("\"outer\"" in np) ? "J" : "j")
    r = r (("\"after_latin1\"" in np) ? "K" : "k")
    return r
}

function matching_lines(p, re,    l, n) {
    n = 0
    while ((getline l < p) > 0) if (l ~ re) n++
    close(p)
    return n
}

function cfg_check(S,    l, F, L, f, fid, kind, ex, out_, inn, cross) {
    f = S "/node_Symbol.csv"
    getline l < f
    while ((getline l < f) > 0) { split(l, F, ","); if (F[4] == "\"call_amb\"") fid = F[1] }
    close(f)
    f = S "/node_Ast.csv"
    getline l < f
    while ((getline l < f) > 0) { split(l, F, ","); if (F[3] == fid) { split(F[2], L, ";"); kind[F[1]] = L[2] } }
    close(f)
    f = S "/rel_FLOW@Ast@Exit.csv"
    getline l < f
    while ((getline l < f) > 0) { split(l, F, ","); if (F[1] in kind) ex[kind[F[1]]]++ }
    close(f)
    f = S "/rel_FLOW@Ast@Ast.csv"
    getline l < f
    while ((getline l < f) > 0) {
        split(l, F, ",")
        if (F[1] in kind) out_[kind[F[1]]]++
        if (F[2] in kind) inn[kind[F[2]]]++
        if ((F[1] in kind) != (F[2] in kind)) cross++
    }
    close(f)
    return "for_out=" (out_["For"] + 0) " while_out=" (out_["While"] + 0) " ret_in=" (inn["Return"] + 0) " ret_exit=" (ex["Return"] + 0) " cross=" (cross + 0)
}

function sorted_text(A, n,    i, s) {
    asort(A, A, "@val_str_asc")
    s = ""
    for (i = 1; i <= n; i++) s = s A[i] "\n"
    return s
}

function csv_values(S,    cmd, n, A, i) {
    cmd = "cd " q(S) " && gawk --csv 'FNR == 1 { for (i = 1; i <= NF; i++) { h = $i; sub(/:[^:]*$/, \"\", h); C[h] = i } next } FILENAME ~ /node_File/ { print $(C[\"path\"]) } FILENAME ~ /node_Ast/ && index($2, \"StrLit\") { print $(C[\"name\"]) } FILENAME ~ /node_Memop/ { print $(C[\"Src\"]) \"|\" $(C[\"SizeArg\"]) }' node_File.csv node_Ast.csv node_Memop.csv"
    n = lines(cmd, A)
    return sorted_text(A, n)
}

function roundtrip_check(S,    paths, np, i, p, W_, nw, big, got, want) {
    np = lines("find " q(FX) " -type f", paths)
    nw = 0
    for (i = 1; i <= np; i++) W_[++nw] = paths[i]
    W_[++nw] = "../inc/h.h"
    W_[++nw] = "?"
    W_[++nw] = "a,b"
    W_[++nw] = "a<b&c\\\"q\\\" ,x\\\\\303\251"
    W_[++nw] = "\"a,b\"|sizeof(d)"
    big = ""
    while (length(big) < 4096) big = big "abcdefg"
    W_[++nw] = substr(big, 1, 4096)
    want = sorted_text(W_, nw)
    got = csv_values(S)
    check("CSV round trip (paths, strings, commas, quotes, backslashes, UTF-8)", got == want ? "same" : "differs", "same")
    if (got != want) { put(ST "/rt.got", got); put(ST "/rt.want", want) }
}

function qput(rel, s,    d) { d = QFX "/" rel; sub(/\/[^\/]*$/, "", d); mkdirs(d); put(QFX "/" rel, s) }

function query_fixtures(    s, i, j, body, d) {
    qput("src/a/a.h", "#ifndef A_H\n#define A_H\n#include \"b.h\"\n#include \"c.h\"\nstatic inline int a_inl(int x) { return x; }\nstatic inline int a_inl2(void) { return 2; }\nint a_pub(int v);\nint a_gone(void);\n#endif\n")
    qput("src/a/b.h", "#include \"a.h\"\nint decl_b(int);\n")
    qput("src/a/c.h", "#ifndef C_H\n#define C_H\n#include \"b.h\"\n#endif\n")
    qput("src/a/lonely.h", "#ifndef L_H\n#define L_H\nstatic int lonely_fn(void) { return 1; }\n#endif\n")
    qput("src/a/a.c", "#include \"a.h\"\n#include \"lonely.h\"\n#include <stdlib.h>\n#ifdef CONFIG_X\n#endif\n#ifdef CONFIG_X\n#endif\n" \
        "int g_count;\nstatic int s_uninit;\nchar *g_ptr = 0;\nstatic const int k_const = 1;\n" \
        "void d_one(void); void d_two(void); void d_three(void);\n" \
        "int a_pub(int v) { return v; }\n" \
        "void a_open_bad(const char *p) { int fd = open(p, O_RDONLY | O_NONBLOCK); }\n" \
        "void a_open_ok(const char *p) { int fd = open(p, O_RDONLY | O_CLOEXEC); }\n" \
        "void a_open_plain(const char *p) { int fd = open(p, 0); }\n" \
        "void a_sock(void) { socket(1, 2, 3); }\n" \
        "void a_sock_ptr(int (*accept)(int)) { accept(1); }\n" \
        "void a_misc(char *d, const char *p, size_t n) { char *t = alloca(n); localtime(0); qsort(d, n, 1, 0); strncpy(d, p, sizeof(d)); strncpy(d, p, n); }\n" \
        "void a_loops(char *s, int n, int m) {\n" \
        "    for (int i = 0; i < strlen(s); i++) {\n" \
        "        char *q = malloc(n);\n" \
        "        printf(\"%d\", i % 8);\n" \
        "        read(0, q, 1);\n" \
        "        pthread_mutex_lock(&mx);\n" \
        "        n = n / m;\n" \
        "        n = n / BIG_CONST;\n" \
        "        n = n % m;\n" \
        "        n %= sizeof(int);\n" \
        "        pthread_mutex_unlock(&mx);\n" \
        "        free(q);\n" \
        "    }\n" \
        "    while (n) { for (;;) { break; } char *z = malloc(1); }\n" \
        "}\n" \
        "struct node { struct node *next; };\n" \
        "void a_chase(struct node *p) { while (p) { p = p->next; } }\n" \
        "void a_nochase(struct node *p, struct node *r) { while (p) { p = r->next; } }\n" \
        "void a_goto(int n) { again: if (n--) goto again; if (n) goto out; if (n) goto out; if (n) goto out; out: return; }\n" \
        "void a_sync(int fd) { fsync(fd); fdatasync(fd); }\n" \
        "void a_fullsync(int fd) { fcntl(fd, F_FULLFSYNC); fsync(fd); }\n" \
        "double a_loc(const char *s) { double d; int i; sscanf(s, \"%lf\", &d); sscanf(s, \"%d\", &i); return strtod(s, 0); }\n" \
        "int a_leak_lock(int n) { pthread_mutex_lock(&mx); if (n) return 1; pthread_mutex_unlock(&mx); return 0; }\n" \
        "int a_good_lock(int n) { pthread_mutex_lock(&mx); n++; pthread_mutex_unlock(&mx); return n; }\n" \
        "char *a_grow(char *p, size_t n) { p = realloc(p, n); return p; }\n" \
        "char *a_grow_ok(char *p, size_t n) { char *q; q = realloc(p, n); return q; }\n" \
        "int a_dup(const char *s) { char *p = malloc(strlen(s)); char *q = malloc(strlen(s) + 1); char *r = malloc(sizeof(int)); return 0; }\n" \
        "int a_esc(void) { char *p = malloc(len_of(\"a\\\\b\\\"c\")); return 0; }\n" \
        "int a_thread(char *s) { pthread_mutex_lock(&m1); strtok(s, \",\"); ctime(0); int v = atoi(s); write(1, s, 1); pthread_mutex_unlock(&m1); return v; }\n" \
        "void a_order1(void) { pthread_mutex_lock(&la);\n pthread_mutex_lock(&lb); }\n" \
        "void a_order2(void) { pthread_mutex_lock(&lb);\n pthread_mutex_lock(&la); }\n" \
        "int a_ret(void) { return 5; }\n" \
        "void a_discard(void) { a_ret(); a_ret(); system(\"ls\"); fopen(\"x\", \"r\"); g_count = 1; g_ptr = 0; }\n" \
        "static void a_taken(void) {}\nstatic void a_dead(void) {}\n" \
        "static void a_table(void) {}\nvoid (*tab[])(void) = { a_table };\n" \
        "void a_use_ptr(void) { void (*f)(void) = a_taken; f(); epoll_wait(0, 0, 0, 0); }\n" \
        "void a_secret(void) { const char *password = \"hunter2hunter2\"; const char *api_key = \"AKIAABCDEFGHIJKLMNOP\"; set_password(\"s3cr3tpassw0rd\"); }\n" \
        "int a_errno(int fd) { if (read(fd, 0, 1) < 0 && errno == 5) return -1; return errno; }\n" \
        "void a_var(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }\n" \
        "void a_copy(char *dst, const char *src) { char buf[8], other[16]; memcpy(buf, src, sizeof(other)); memcpy(buf, src, n * 2); }\n" \
        "void a_restrict(char *x, char *y) { *x = *y; }\n" \
        "int a_ping(int n) { return n ? a_pong(n - 1) : 0; }\nint a_pong(int n) { return a_ping(n); }\n" \
        "void a_allocs(void) { malloc(1); malloc(2); malloc(3); malloc(4); malloc(5); malloc(6); malloc(7); malloc(8); js_malloc(9); cfree(0); }\n" \
        "void a_locals(void) { int x, y, z; int w = 0; }\n" \
        "int wrap_one(int v) { return a_pub(v); }\n" \
        "int w_user1(void) { return wrap_one(1) + a_inl(1); }\nint w_user2(void) { return wrap_one(2) + a_inl(2); }\nint w_user3(void) { return wrap_one(3) + a_inl(3); }\n" \
        "int fam_a(void) { return 0; }\nint fam_b(void) { return 0; }\nint fam_c(void) { return 0; }\nint oth_a(void) { return 0; }\n" \
        "int a_envy(void) { return b_1() + b_2() + b_3() + b_4(); }\n" \
        "int a_couple(void) { return b_1() + b_2() + b_3() + b_4(); }\n" \
        "int a_back(void) { return 1; }\n" \
        "int clash(int x) { return x; }\n" \
        "int g_fd1 = open(\"a\", O_RDONLY);\nint g_fd2 = open(\"b\", O_RDONLY | O_CLOEXEC);\n" \
        "void deep1(void) { a_allocs(); }\nvoid deep2(void) { deep1(); }\nvoid deep3(void) { deep2(); }\nvoid deep4(void) { deep3(); }\n")
    qput("src/b/b.c", "#include \"../a/a.h\"\nint b_1(void) { return a_back(); }\nint b_2(void) { return 2; }\nint b_3(void) { return 3; }\nint b_4(void) { return 4; }\n" \
        "int b_couple(void) { return b_1() + b_2() + b_3() + b_4(); }\n" \
        "static int clash(char *x) { return 0; }\n")
    for (i = 1; i <= 8; i++) {
        s = "int common(void);\nint m" i "_call(void) { return common(); }\n"
        qput("src/m" i "/m.c", s)
    }
    qput("src/c/common.c", "int common(void) { return 0; }\n")
    body = ""
    for (j = 0; j < 30; j++) body = body "    if (v > " j ") v--;\n"
    for (j = 0; j < 280; j++) body = body "    v += " j ";\n"
    qput("src/d/god.c", "int god_fn(int v) {\n" body "    return v;\n}\n")
    body = ""
    for (j = 0; j < 20; j++) body = body (j < 3 ? "    if (v) v--;\n" : "    v += " j ";\n")
    qput("src/e/clone1.c", "int clone_one(int v) {\n" body "    return v;\n}\n")
    qput("src/f/clone2.c", "int clone_two(int v) {\n" body "    return v;\n}\n")
    qput("tests/t.c", "int t_only(void) { return a_pub(1) + wrap_one(1); }\n")
}

function sorted_file(p,    A, n, l) {
    n = 0
    while ((getline l < p) > 0) A[++n] = l
    close(p)
    return sorted_text(A, n)
}

function gold_actual(out_,    n, i, all, id, l, s) {
    n = lines("ls " q(out_ "/q"), all)
    s = ""
    for (i = 1; i <= n; i++) {
        if (!sub(/\.out$/, "", all[i])) continue
        id = all[i]
        l = sorted_file(out_ "/q/" id ".out")
        gsub(/\n/, "\n" id "\t", l)
        sub(/\n[^\n]*$/, "\n", l)
        if (l != "") s = s id "\t" l
    }
    return s
}

function unit_check(    p, got) {
    p = ST "/unit.awk"
    put(p, "BEGIN {\n QHDR = \"k\"; QOUT = \"/dev/stdout\"\n r2(qs(\"a\\\\b\\\"c\"), 7)\n" \
        " K1[1] = 2; K1[2] = 3; K1[3] = 3; K1[4] = 1; K2[1] = \"a\"; K2[2] = \"b\"; K2[3] = \"c\"; K2[4] = \"d\"\n" \
        " n = order_by(K1, -1, K2, -1, -1, R); s = \"\"; for (i = 1; i <= n; i++) s = s R[i]; print s\n" \
        " n = order_by(K1, 1, K2, 1, 2, R); s = \"\"; for (i = 1; i <= n; i++) s = s R[i]; print s\n}\n")
    got = ""
    sh("gawk --csv -f " q(HERE "/cg-lib.awk") " -f " q(p) " < /dev/null > " q(ST "/unit.out") " 2>&1")
    got = slurp(ST "/unit.out")
    check("lib: output header, string quoting, ORDER BY desc/asc with ties and LIMIT", got, "k\n[\"a\\b\\\"c\", 7]\n3214\n41\n")
}

function failing_runner_check(    M, rc, l, P, failed, seen, nrows) {
    M = ST "/mut"
    must("rm -rf -- " q(M) " && mkdir -p -- " q(M) " && cp -- " q(HERE) "/*.awk " q(HERE) "/*.tsv " q(M), "cannot copy")
    while ((getline l < (HERE "/cg-queries.tsv")) > 0) {
        print l > (M "/cg-queries.tsv")
        if (l ~ /^mM16\t/) print "mM2\tsym\t" > (M "/cg-queries.tsv")
    }
    close(HERE "/cg-queries.tsv")
    close(M "/cg-queries.tsv")
    must("rm -rf -- " q(ST "/mutout") " && cp -R -- " q(ST "/qout") " " q(ST "/mutout"), "cannot copy")
    rc = sh("gawk -f " q(M "/cg-graph.awk") " -- -o " q(ST "/mutout") " -m queries > " q(ST "/mut.log") " 2>&1")
    failed = ""; nrows = 0
    while ((getline l < (ST "/mutout/results.tsv")) > 0) {
        split(l, P, "\t")
        if (P[1] != "query") nrows++
        if (P[1] == "mM1" || P[1] == "qQ74") seen[P[1]] = P[2]
        if (P[2] == "1") failed = failed P[1]
    }
    close(ST "/mutout/results.tsv")
    check("a failing query: non-zero exit, only it is rc 1, the rest of its group resumes", (rc != 0) " " seen["mM1"] " " seen["qQ74"] " " failed " " nrows, "1 0 0 mM2 95")
}

function manifest_case(name, damage, pattern,    D, rc) {
    D = ST "/manifest"
    must("rm -rf -- " q(D) " && cp -R -- " q(ST "/qout") " " q(D) " && cd " q(D) " && " damage, "cannot prepare " D)
    rc = driver("-o " q(D) " -m queries", ST "/man.log")
    check(name, (rc != 0) " " (slurp(ST "/man.log") ~ pattern), "1 1")
}

function incomplete_check() {
    manifest_case("queries on an unfinished csv stage (no manifest) rejected", "rm -f cg.manifest", "did not finish")
    manifest_case("a deleted CSV table rejected", "rm -f node_Symbol.csv", "node_Symbol\\.csv is missing")
    manifest_case("a truncated CSV table rejected", "printf x >> node_File.csv", "node_File\\.csv has [0-9]+ bytes")
}

function timeout_check(    M, l, P, failed, nrows, rc, t0) {
    M = ST "/hang"
    must("rm -rf -- " q(M) " && mkdir -p -- " q(M) " && cp -- " q(HERE) "/*.awk " q(HERE) "/*.tsv " q(M), "cannot copy")
    must("gawk '$0 == \"        @fn()\" { print \"        while (id == \\\"mM1\\\") fflush(\\\"\\\")\" } { print }' " q(HERE "/cg-lib.awk") " > " q(M "/cg-lib.awk"), "cannot mutate")
    must("rm -rf -- " q(ST "/hangout") " && cp -R -- " q(ST "/qout") " " q(ST "/hangout"), "cannot copy")
    t0 = systime()
    rc = sh("gawk -f " q(M "/cg-graph.awk") " -- -o " q(ST "/hangout") " -m queries -t 2 > " q(ST "/hang.log") " 2>&1")
    failed = ""; nrows = 0
    while ((getline l < (ST "/hangout/results.tsv")) > 0) {
        split(l, P, "\t")
        if (P[1] != "query") nrows++
        if (P[2] == "1") failed = failed P[1]
    }
    close(ST "/hangout/results.tsv")
    check("a hung query is killed by the timeout, only it is rc 1, the rest resume", (rc != 0) " " failed " " nrows " " (slurp(ST "/hang.log") ~ /timed out after 2s/) " " (systime() - t0 < 30), "1 mM1 94 1 1")
}

function absent_tables_check(    D, rc, n, l) {
    D = ST "/bare"
    mkdirs(D "/src")
    put(D "/src/e.c", "")
    rc = sh("cd " q(D) " && gawk -f " q(HERE "/cg-graph.awk") " -- -o " q(ST "/bareout") " -m run src > " q(ST "/bare.log") " 2>&1")
    n = 0
    while ((getline l < (ST "/bareout/results.tsv")) > 0) if (l ~ /\t0\t[0-9]+\t/) n++
    close(ST "/bareout/results.tsv")
    check("a tree with no symbols (absent tables): every query runs", rc " " n, "0 94")
}

function clique_check(    D, i, j, s, t0, rc, got) {
    D = ST "/clique"
    mkdirs(D "/src/k")
    for (i = 1; i <= 12; i++) {
        s = ""
        for (j = 1; j <= 12; j++) if (i != j) s = s "#include \"h" j ".h\"\n"
        put(D "/src/k/h" i ".h", s)
    }
    t0 = systime()
    rc = sh("cd " q(D) " && gawk -f " q(HERE "/cg-graph.awk") " -- -o " q(ST "/cliqueout") " -m run src > " q(ST "/clique.log") " 2>&1")
    got = sorted_file(ST "/cliqueout/q/qQ39.out")
    gsub(/\n/, " ", got)
    check("dense include cycle: every length 2..8, found without enumerating all trails", rc " " got (systime() - t0 < 20 ? "fast" : "slow"), "0 [2] [3] [4] [5] [6] [7] [8] k fast")
}

function sloc_check(    D, rc, l, P, n, got) {
    D = ST "/sloc"
    mkdirs(D "/src")
    put(D "/src/s.c", "int f(void) {\n#define M 1\n\n    /* c */\n    return M +\n        2;\n}\n")
    rc = sh("cd " q(D) " && gawk -f " q(HERE "/cg-graph.awk") " -- -o " q(ST "/slocout") " -m csv src > " q(ST "/sloc.log") " 2>&1")
    got = ""
    while ((getline l < (ST "/slocout/node_Symbol.csv")) > 0) {
        split(l, P, ",")
        if (P[1] == "id:ID") { for (n in P) if (P[n] == "Sloc:long") SLOCAT = n + 0 }
        else if (P[4] == "\"f\"") got = got P[SLOCAT]
    }
    close(ST "/slocout/node_Symbol.csv")
    check("SLOC counts every line that carries code, not directive, blank or comment lines", rc " " got, "0 4")
}

function cg_selftest(    S, nfx, A, got, want, rc_) {
    ST = OUTABS "/selftest"
    FX = ST "/fx"
    QFX = ST "/qfx"
    FAILS = 0
    fresh_dir(ST)
    fixtures()

    rc_ = driver("-o " q(ST "/nlout") " -m csv " q(ST "/nl"), ST "/nl.log")
    if (rc_ == 0) bad("newline file name accepted")
    else if (slurp(ST "/nl.log") ~ /newline or a tab/) ok("newline file name rejected")
    else bad("newline rejection message")
    if (driver("-o " q(ST "/out") " -m csv -j 3 " q(FX), ST "/csv.log") == 0) ok("csv stage on hostile fixtures")
    else { tail_err(ST "/csv.log", 40); bad("csv stage") }
    S = ST "/out"
    nfx = lines("find " q(FX) " -type f", A)
    check("file count", count_lines(S "/node_File.csv") - 1, nfx)
    check("tree containment (pre/post/depth/i on every CHILD)", tree_check(S), 0)
    check("resolver", resolver(S), "ABCDEFGHIJK")
    check("inner loop label", matching_lines(S "/node_Ast.csv", "Ast;While;Stmt;Loop;Inner") "," matching_lines(S "/node_Ast.csv", "Ast;For;Stmt;Loop,"), "1,1")
    check("statement CFG (for without condition, while, unreachable return, exit)", cfg_check(S), "for_out=1 while_out=2 ret_in=0 ret_exit=1 cross=0")
    roundtrip_check(S)
    unit_check()
    if (driver("-o " q(ST "/hostile-q") " -m queries", ST "/hq0.log") != 0 && !exists(ST "/hostile-q/node_Ast.csv")) ok("queries without CSV files rejected")
    else bad("queries without CSV files accepted")
    check("every query runs on the hostile fixtures", driver("-o " q(S) " -m queries", ST "/hq.log"), 0)

    query_fixtures()
    check("query fixtures: parse and run", sh("cd " q(QFX) " && gawk -f " q(HERE "/cg-graph.awk") " -- -o " q(ST "/qout") " -m run src tests > " q(ST "/qrun.log") " 2>&1"), 0)
    got = gold_actual(ST "/qout")
    want = slurp(HERE "/cg-gold.tsv")
    put(ST "/gold.got", got)
    check("query results equal cg-gold.tsv", got == want ? "same" : "differs (diff " ST "/gold.got " HERE "/cg-gold.tsv)", "same")
    if (got != want) sh("diff " q(HERE "/cg-gold.tsv") " " q(ST "/gold.got") " | head -30 >&2")
    check("the CSV bytes do not depend on -j", sh("cd " q(QFX) " && gawk -f " q(HERE "/cg-graph.awk") " -- -o " q(ST "/j1out") " -m csv -j 1 src tests > " q(ST "/j1.log") " 2>&1 && for f in " q(ST "/qout") "/*.csv; do cmp -s \"$f\" " q(ST "/j1out") "/\"${f##*/}\" || exit 1; done"), 0)
    must("rm -rf -- " q(ST "/pq") " && cp -R -- " q(ST "/qout") " " q(ST "/pq"), "cannot copy")
    check("per-query processes run", driver("-o " q(ST "/pq") " -m queries --per-query -j 4", ST "/pq.log"), 0)
    check("per-query results equal group results", gold_actual(ST "/pq") == got ? "same" : "differs", "same")
    failing_runner_check()
    incomplete_check()
    timeout_check()
    clique_check()
    absent_tables_check()
    sloc_check()
    if (FAILS) { log_("selftest FAILED (" FAILS ")"); finish(1) }
    log_("selftest passed")
}
