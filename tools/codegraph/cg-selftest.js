// library: imported by tools/codegraph/cg-graph.js when it runs with --selftest
import * as csv from "dyna:csv";
import * as file from "dyna:file";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";
import * as time from "dyna:time";
import { createContext, order_by, qs } from "./cg-lib.js";

function writeStderr(s) { posix.write(2, s); }

let FAILS = 0;
function ok(m) { writeStderr("ok   " + m + "\n"); }
function bad(m) { writeStderr("FAIL " + m + "\n"); FAILS++; }
function check(name, got, want) {
    if (String(got) === String(want)) ok(name);
    else bad(`${name}: got [${got}] want [${want}]`);
}
function put(p, s) { file.writeFile(p, s); }
function slurp(p) { return file.exists(p) ? file.readFile(p) : ""; }

function mkdirs(p) { file.makeDir(p, { recursive: true }); }

function copyDir(src, dst) {
    mkdirs(dst);
    for (const e of file.readDir(src)) {
        const sp = src + "/" + e.name;
        const dp = dst + "/" + e.name;
        if (e.isDir && !e.isSymlink) copyDir(sp, dp);
        else file.copyFile(sp, dp, { overwrite: true });
    }
}

function listFiles(dir) {
    const out = [];
    const stack = [dir];
    while (stack.length > 0) {
        const d = stack.pop();
        for (const e of file.readDir(d)) {
            const p = d + "/" + e.name;
            if (e.isDir && !e.isSymlink) stack.push(p);
            else if (e.isFile) out.push(p);
        }
    }
    return out;
}

function sortedText(arr) {
    const copy = arr.slice().sort();
    return copy.length ? copy.join("\n") + "\n" : "";
}

function sortedFile(p) {
    const text = slurp(p);
    if (!text) return "";
    const lines = text.split("\n");
    if (lines.length > 0 && lines[lines.length - 1] === "") lines.pop();
    return sortedText(lines);
}

function countLines(p) {
    const text = slurp(p);
    if (!text) return 0;
    const lines = text.split("\n");
    if (lines.length > 0 && lines[lines.length - 1] === "") lines.pop();
    return lines.length;
}

function matchingLines(p, sub) {
    const lines = slurp(p).split("\n");
    let n = 0;
    for (let i = 0; i < lines.length; i++) if (lines[i].includes(sub)) n++;
    return n;
}

function runCmd(bin, args, logf, cwd) {
    const opts = { maxBuffer: 32 << 20 };
    if (cwd) opts.cwd = cwd;
    const res = sys.Exec(bin, args, opts);
    file.writeFile(logf, (res.stdout || "") + (res.stderr || ""));
    return res.code === null ? 137 : res.code;
}

function fixtures(ST, FX) {
    mkdirs(FX + "/sub dir");
    mkdirs(FX + "/inc");
    mkdirs(ST + "/nl/d");
    put(FX + "/sp ace.c", "static int helper_s(void) { return 1; }\nint sp_fn(void) { return helper_s(); }\n");
    put(FX + "/q\"uo,te'.c", "int shared(void) { return 7; }\nint quote_fn(void) { return shared(); }\n");
    put(FX + "/-dash\\b.c", "int uniq_ext(void);\nstatic int helper_s(void) { return 2; }\nint dash_fn(void) { return helper_s() + uniq_ext(); }\n");
    put(FX + "/u\u00f1\u00ed.c", "int uniq_ext(void) { const char *s = \"a<b&c\\\"q\\\" ,x\\\\\u00e9\"; return s != 0; }\n");
    put(FX + "/empty.c", "");
    {
        const w = new file.FileWriter(FX + "/huge.c", { bufferSize: 262144 });
        w.write('char big[] = "');
        const chunk = "abcdefg".repeat(1000);
        for (let i = 0; i < 300; i++) w.write(chunk);
        w.write('"; int huge[] = {');
        w.write("1,".repeat(3000));
        w.write("1};\nint after_huge(void) { return 0; }\n");
        w.close();
    }
    {
        // latin1.c with raw 0xE9 bytes
        const part1 = "int latin1(void) { return 1; } /* caf";
        const part2 = " */\nint after_latin1(void) { return \"";
        const part3 = "\"[0]; }\n";
        const bytes = new Uint8Array(part1.length + 1 + part2.length + 1 + part3.length);
        let o = 0;
        for (let i = 0; i < part1.length; i++) bytes[o++] = part1.charCodeAt(i);
        bytes[o++] = 0xe9;
        for (let i = 0; i < part2.length; i++) bytes[o++] = part2.charCodeAt(i);
        bytes[o++] = 0xe9;
        for (let i = 0; i < part3.length; i++) bytes[o++] = part3.charCodeAt(i);
        file.writeFile(FX + "/latin1.c", bytes);
    }
    put(FX + "/macro.c", "#define CALL_IT(x) target_m(x)\n#define MULTI(a) do { \\\n    target_m(a); } while (0)\nint target_m(int x) { return x; }\nint use_m(void) { CALL_IT(1); MULTI(2); return 0; }\n");
    put(FX + "/knr.c", "int knr(a, b) int a; char *b; { return a; }\n");
    put(FX + "/nested.c", "int outer(void) { int inner(int z) { return z; } return inner(1); }\n");
    put(FX + "/bad.c", "int broken(void) { if (x { return 3;\nchar *s = \"unterminated;\n");
    put(FX + "/inc/h.h", "static inline int hdr_fn(void) { return 1; }\n");
    put(FX + "/sub dir/user.c", "#include \"../inc/h.h\"\nint user(void) { char d[8]; memcpy(d, \"a,b\", sizeof(d)); return hdr_fn(); }\n");
    put(FX + "/amb1.c", "int amb(void) { return 1; }\n");
    put(FX + "/amb2.c", "int amb(void) { return 2; }\n");
    put(FX + "/caller.c", "int call_amb(int *p) { for (;;) { while (*p) { p++; } } return amb(); }\n");
    put(ST + "/nl/d/a\nb.c", "int x;\n");
}

function treeCheck(S) {
    const astIdx = csv.index(new file.Path(S + "/node_Ast.csv"));
    const n = astIdx.rowCount;
    const ids = astIdx.column(0);
    const pres = astIdx.column(3, "i32");
    const posts = astIdx.column(4, "i32");
    const deps = astIdx.column(5, "i32");
    const idxs = astIdx.column(7, "i32");
    const pre = new Map(), post = new Map(), dep = new Map(), idx = new Map();
    let e = 0;
    for (let i = 0; i < n; i++) {
        const id = ids[i];
        pre.set(id, pres[i]);
        post.set(id, posts[i]);
        dep.set(id, deps[i]);
        idx.set(id, idxs[i]);
        if (posts[i] < pres[i]) e++;
    }
    const chIdx = csv.index(new file.Path(S + "/rel_CHILD@Ast@Ast.csv"));
    const m = chIdx.rowCount;
    const c0 = chIdx.column(0), c1 = chIdx.column(1);
    const kids = new Map(), last = new Map();
    for (let i = 0; i < m; i++) {
        const p = c0[i], ch = c1[i];
        if (!pre.has(p) || !pre.has(ch)) { e++; continue; }
        if (!(pre.get(p) < pre.get(ch) && post.get(ch) <= post.get(p) && dep.get(ch) === dep.get(p) + 1)) e++;
        const k = kids.get(p) || 0;
        kids.set(p, k + 1);
        if (idx.get(ch) !== k) e++;
        if (last.has(p) && pre.get(ch) <= last.get(p)) e++;
        last.set(p, post.get(ch));
    }
    return (n > 100 && m > 100) ? e : "empty";
}

function resolver(S) {
    const symIdx = csv.index(new file.Path(S + "/node_Symbol.csv"));
    const nm = new Map(), fl = new Map(), un = new Map(), np = new Map(), ls = new Map();
    const ids = symIdx.column(0), names = symIdx.column(3), fids = symIdx.column(5);
    const lstarts = symIdx.column(7), npars = symIdx.column(17), unres = symIdx.column(45);
    for (let i = 0; i < symIdx.rowCount; i++) {
        nm.set(ids[i], names[i]);
        fl.set(ids[i], fids[i]);
        un.set(names[i], unres[i]);
        np.set(names[i], npars[i]);
        ls.set(names[i], lstarts[i]);
    }
    const cIdx = csv.index(new file.Path(S + "/rel_CALLS@Symbol@Symbol.csv"));
    const e = new Map(), sf = new Map();
    const c0 = cIdx.column(0), c1 = cIdx.column(1), cn = cIdx.column(2);
    for (let i = 0; i < cIdx.rowCount; i++) {
        const k = nm.get(c0[i]) + ">" + nm.get(c1[i]);
        e.set(k, cn[i]);
        sf.set(k, fl.get(c0[i]) === fl.get(c1[i]) ? 1 : 0);
    }
    let r = "";
    r += sf.get("sp_fn>helper_s") === 1 ? "A" : "a";
    r += sf.get("dash_fn>helper_s") === 1 ? "B" : "b";
    r += e.has("dash_fn>uniq_ext") ? "C" : "c";
    r += e.has("user>hdr_fn") ? "D" : "d";
    r += e.get("use_m>target_m") === "2" ? "E" : "e";
    r += e.has("call_amb>amb") ? "f" : "F";
    r += un.get("call_amb") === "1" ? "G" : "g";
    r += np.get("knr") === "2" ? "H" : "h";
    r += ls.get("after_huge") === "2" ? "I" : "i";
    r += np.has("outer") ? "J" : "j";
    r += np.has("after_latin1") ? "K" : "k";
    return r;
}

function cfgCheck(S) {
    const symIdx = csv.index(new file.Path(S + "/node_Symbol.csv"));
    let fid = "";
    const sIds = symIdx.column(0), sNames = symIdx.column(3);
    for (let i = 0; i < symIdx.rowCount; i++) if (sNames[i] === "call_amb") fid = sIds[i];

    const astIdx = csv.index(new file.Path(S + "/node_Ast.csv"));
    const kind = new Map();
    const aIds = astIdx.column(0), aLabs = astIdx.column(1), aFids = astIdx.column(2);
    for (let i = 0; i < astIdx.rowCount; i++) {
        if (aFids[i] === fid) kind.set(aIds[i], aLabs[i].split(";")[1]);
    }
    const ex = new Map(), out = new Map(), inn = new Map();
    let cross = 0;
    const fxIdx = csv.index(new file.Path(S + "/rel_FLOW@Ast@Exit.csv"));
    const fx0 = fxIdx.column(0);
    for (let i = 0; i < fxIdx.rowCount; i++) {
        const k = kind.get(fx0[i]);
        if (k) ex.set(k, (ex.get(k) || 0) + 1);
    }
    const faIdx = csv.index(new file.Path(S + "/rel_FLOW@Ast@Ast.csv"));
    const fa0 = faIdx.column(0), fa1 = faIdx.column(1);
    for (let i = 0; i < faIdx.rowCount; i++) {
        const k0 = kind.get(fa0[i]), k1 = kind.get(fa1[i]);
        if (k0) out.set(k0, (out.get(k0) || 0) + 1);
        if (k1) inn.set(k1, (inn.get(k1) || 0) + 1);
        if (Boolean(k0) !== Boolean(k1)) cross++;
    }
    return `for_out=${out.get("For") || 0} while_out=${out.get("While") || 0} ret_in=${inn.get("Return") || 0} ret_exit=${ex.get("Return") || 0} cross=${cross}`;
}

function csvValues(S) {
    const A = [];
    const fIdx = csv.index(new file.Path(S + "/node_File.csv"));
    const paths = fIdx.column("path");
    for (let i = 0; i < paths.length; i++) A.push(paths[i]);

    const aIdx = csv.index(new file.Path(S + "/node_Ast.csv"));
    const labs = aIdx.column(1), names = aIdx.column("name");
    for (let i = 0; i < labs.length; i++) if (labs[i].includes("StrLit")) A.push(names[i]);

    const mIdx = csv.index(new file.Path(S + "/node_Memop.csv"));
    const srcs = mIdx.column("Src"), szs = mIdx.column("SizeArg");
    for (let i = 0; i < srcs.length; i++) A.push(srcs[i] + "|" + szs[i]);

    return sortedText(A);
}

function roundtripCheck(ST, FX, S) {
    const W = listFiles(FX);
    W.push("../inc/h.h");
    W.push("?");
    W.push("a,b");
    W.push("a<b&c\\\"q\\\" ,x\\\\\u00e9");
    W.push('"a,b"|sizeof(d)');
    let big = "";
    while (big.length < 4096) big += "abcdefg";
    W.push(big.slice(0, 4096));
    const want = sortedText(W);
    const got = csvValues(S);
    check("CSV round trip (paths, strings, commas, quotes, backslashes, UTF-8)", got === want ? "same" : "differs", "same");
    if (got !== want) { put(ST + "/rt.got", got); put(ST + "/rt.want", want); }
}

function queryFixtures(QFX) {
    const qput = (rel, s) => {
        const full = QFX + "/" + rel;
        const slash = full.lastIndexOf("/");
        mkdirs(full.slice(0, slash));
        put(full, s);
    };
    qput("src/a/a.h", "#ifndef A_H\n#define A_H\n#include \"b.h\"\n#include \"c.h\"\nstatic inline int a_inl(int x) { return x; }\nstatic inline int a_inl2(void) { return 2; }\nint a_pub(int v);\nint a_gone(void);\n#endif\n");
    qput("src/a/b.h", "#include \"a.h\"\nint decl_b(int);\n");
    qput("src/a/c.h", "#ifndef C_H\n#define C_H\n#include \"b.h\"\n#endif\n");
    qput("src/a/lonely.h", "#ifndef L_H\n#define L_H\nstatic int lonely_fn(void) { return 1; }\n#endif\n");
    qput("src/a/a.c", "#include \"a.h\"\n#include \"lonely.h\"\n#include <stdlib.h>\n#ifdef CONFIG_X\n#endif\n#ifdef CONFIG_X\n#endif\n" +
        "int g_count;\nstatic int s_uninit;\nchar *g_ptr = 0;\nstatic const int k_const = 1;\n" +
        "void d_one(void); void d_two(void); void d_three(void);\n" +
        "int a_pub(int v) { return v; }\n" +
        "void a_open_bad(const char *p) { int fd = open(p, O_RDONLY | O_NONBLOCK); }\n" +
        "void a_open_ok(const char *p) { int fd = open(p, O_RDONLY | O_CLOEXEC); }\n" +
        "void a_open_plain(const char *p) { int fd = open(p, 0); }\n" +
        "void a_sock(void) { socket(1, 2, 3); }\n" +
        "void a_sock_ptr(int (*accept)(int)) { accept(1); }\n" +
        "void a_misc(char *d, const char *p, size_t n) { char *t = alloca(n); localtime(0); qsort(d, n, 1, 0); strncpy(d, p, sizeof(d)); strncpy(d, p, n); }\n" +
        "void a_loops(char *s, int n, int m) {\n" +
        "    for (int i = 0; i < strlen(s); i++) {\n" +
        "        char *q = malloc(n);\n" +
        "        printf(\"%d\", i % 8);\n" +
        "        read(0, q, 1);\n" +
        "        pthread_mutex_lock(&mx);\n" +
        "        n = n / m;\n" +
        "        n = n / BIG_CONST;\n" +
        "        n = n % m;\n" +
        "        n %= sizeof(int);\n" +
        "        pthread_mutex_unlock(&mx);\n" +
        "        free(q);\n" +
        "    }\n" +
        "    while (n) { for (;;) { break; } char *z = malloc(1); }\n" +
        "}\n" +
        "struct node { struct node *next; };\n" +
        "void a_chase(struct node *p) { while (p) { p = p->next; } }\n" +
        "void a_nochase(struct node *p, struct node *r) { while (p) { p = r->next; } }\n" +
        "void a_goto(int n) { again: if (n--) goto again; if (n) goto out; if (n) goto out; if (n) goto out; out: return; }\n" +
        "void a_sync(int fd) { fsync(fd); fdatasync(fd); }\n" +
        "void a_fullsync(int fd) { fcntl(fd, F_FULLFSYNC); fsync(fd); }\n" +
        "double a_loc(const char *s) { double d; int i; sscanf(s, \"%lf\", &d); sscanf(s, \"%d\", &i); return strtod(s, 0); }\n" +
        "int a_leak_lock(int n) { pthread_mutex_lock(&mx); if (n) return 1; pthread_mutex_unlock(&mx); return 0; }\n" +
        "int a_good_lock(int n) { pthread_mutex_lock(&mx); n++; pthread_mutex_unlock(&mx); return n; }\n" +
        "char *a_grow(char *p, size_t n) { p = realloc(p, n); return p; }\n" +
        "char *a_grow_ok(char *p, size_t n) { char *q; q = realloc(p, n); return q; }\n" +
        "int a_dup(const char *s) { char *p = malloc(strlen(s)); char *q = malloc(strlen(s) + 1); char *r = malloc(sizeof(int)); return 0; }\n" +
        "int a_esc(void) { char *p = malloc(len_of(\"a\\\\b\\\"c\")); return 0; }\n" +
        "int a_thread(char *s) { pthread_mutex_lock(&m1); strtok(s, \",\"); ctime(0); int v = atoi(s); write(1, s, 1); pthread_mutex_unlock(&m1); return v; }\n" +
        "void a_order1(void) { pthread_mutex_lock(&la);\n pthread_mutex_lock(&lb); }\n" +
        "void a_order2(void) { pthread_mutex_lock(&lb);\n pthread_mutex_lock(&la); }\n" +
        "int a_ret(void) { return 5; }\n" +
        "void a_discard(void) { a_ret(); a_ret(); system(\"ls\"); fopen(\"x\", \"r\"); g_count = 1; g_ptr = 0; }\n" +
        "static void a_taken(void) {}\nstatic void a_dead(void) {}\n" +
        "static void a_table(void) {}\nvoid (*tab[])(void) = { a_table };\n" +
        "void a_use_ptr(void) { void (*f)(void) = a_taken; f(); epoll_wait(0, 0, 0, 0); }\n" +
        "void a_secret(void) { const char *password = \"hunter2hunter2\"; const char *api_key = \"AKIAABCDEFGHIJKLMNOP\"; set_password(\"s3cr3tpassw0rd\"); }\n" +
        "int a_errno(int fd) { if (read(fd, 0, 1) < 0 && errno == 5) return -1; return errno; }\n" +
        "void a_var(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }\n" +
        "void a_copy(char *dst, const char *src) { char buf[8], other[16]; memcpy(buf, src, sizeof(other)); memcpy(buf, src, n * 2); }\n" +
        "void a_restrict(char *x, char *y) { *x = *y; }\n" +
        "int a_ping(int n) { return n ? a_pong(n - 1) : 0; }\nint a_pong(int n) { return a_ping(n); }\n" +
        "void a_allocs(void) { malloc(1); malloc(2); malloc(3); malloc(4); malloc(5); malloc(6); malloc(7); malloc(8); js_malloc(9); cfree(0); }\n" +
        "void a_locals(void) { int x, y, z; int w = 0; }\n" +
        "int wrap_one(int v) { return a_pub(v); }\n" +
        "int w_user1(void) { return wrap_one(1) + a_inl(1); }\nint w_user2(void) { return wrap_one(2) + a_inl(2); }\nint w_user3(void) { return wrap_one(3) + a_inl(3); }\n" +
        "int fam_a(void) { return 0; }\nint fam_b(void) { return 0; }\nint fam_c(void) { return 0; }\nint oth_a(void) { return 0; }\n" +
        "int a_envy(void) { return b_1() + b_2() + b_3() + b_4(); }\n" +
        "int a_couple(void) { return b_1() + b_2() + b_3() + b_4(); }\n" +
        "int a_back(void) { return 1; }\n" +
        "int clash(int x) { return x; }\n" +
        "int g_fd1 = open(\"a\", O_RDONLY);\nint g_fd2 = open(\"b\", O_RDONLY | O_CLOEXEC);\n" +
        "void deep1(void) { a_allocs(); }\nvoid deep2(void) { deep1(); }\nvoid deep3(void) { deep2(); }\nvoid deep4(void) { deep3(); }\n");
    qput("src/b/b.c", "#include \"../a/a.h\"\nint b_1(void) { return a_back(); }\nint b_2(void) { return 2; }\nint b_3(void) { return 3; }\nint b_4(void) { return 4; }\n" +
        "int b_couple(void) { return b_1() + b_2() + b_3() + b_4(); }\n" +
        "static int clash(char *x) { return 0; }\n");
    for (let i = 1; i <= 8; i++) {
        qput(`src/m${i}/m.c`, `int common(void);\nint m${i}_call(void) { return common(); }\n`);
    }
    qput("src/c/common.c", "int common(void) { return 0; }\n");
    let body = "";
    for (let j = 0; j < 30; j++) body += `    if (v > ${j}) v--;\n`;
    for (let j = 0; j < 280; j++) body += `    v += ${j};\n`;
    qput("src/d/god.c", `int god_fn(int v) {\n${body}    return v;\n}\n`);
    body = "";
    for (let j = 0; j < 20; j++) body += (j < 3 ? "    if (v) v--;\n" : `    v += ${j};\n`);
    qput("src/e/clone1.c", `int clone_one(int v) {\n${body}    return v;\n}\n`);
    qput("src/f/clone2.c", `int clone_two(int v) {\n${body}    return v;\n}\n`);
    qput("tests/t.c", "int t_only(void) { return a_pub(1) + wrap_one(1); }\n");
}

function goldActual(outDir) {
    const entries = file.readDir(outDir + "/q").map((e) => e.name).sort();
    let s = "";
    for (let i = 0; i < entries.length; i++) {
        const name = entries[i];
        if (!name.endsWith(".out")) continue;
        const id = name.slice(0, -4);
        const l = sortedFile(outDir + "/q/" + name);
        if (!l) continue;
        const lines = l.split("\n");
        if (lines[lines.length - 1] === "") lines.pop();
        for (let j = 0; j < lines.length; j++) s += id + "\t" + lines[j] + "\n";
    }
    return s;
}

function unitCheck() {
    const ctx = createContext();
    ctx.QHDR = "k";
    ctx.r2(qs('a\\b"c'), 7);
    const K1 = { 1: 2, 2: 3, 3: 3, 4: 1 };
    const K2 = { 1: "a", 2: "b", 3: "c", 4: "d" };
    const rDesc = order_by(K1, -1, K2, -1, -1).join("");
    const rAsc = order_by(K1, 1, K2, 1, 2).join("");
    const got = ctx.outBuf.join("\n") + "\n" + rDesc + "\n" + rAsc + "\n";
    check("lib: output header, string quoting, ORDER BY desc/asc with ties and LIMIT", got, 'k\n["a\\b\\"c", 7]\n3214\n41\n');
}

function copySuite(HERE, dst) {
    file.removeAll(dst);
    mkdirs(dst);
    for (const e of file.readDir(HERE)) {
        if (e.name.endsWith(".js") || e.name.endsWith(".tsv")) {
            file.copyFile(HERE + "/" + e.name, dst + "/" + e.name, { overwrite: true });
        }
    }
}

export async function cg_selftest(cfg) {
    const { HERE, DYNAJS, OUTABS, freshDir, log_, tailErr } = cfg;
    const ST = OUTABS + "/selftest";
    const FX = ST + "/fx";
    const QFX = ST + "/qfx";
    FAILS = 0;
    freshDir(ST);
    fixtures(ST, FX);

    const driver = (args, logf, cwd) => runCmd(DYNAJS, [HERE + "/cg-graph.js", ...args], logf, cwd);

    const rcNl = driver(["-o", ST + "/nlout", "-m", "csv", ST + "/nl"], ST + "/nl.log");
    if (rcNl === 0) bad("newline file name accepted");
    else if (/newline or a tab/.test(slurp(ST + "/nl.log"))) ok("newline file name rejected");
    else bad("newline rejection message");

    if (driver(["-o", ST + "/out", "-m", "csv", "-j", "3", FX], ST + "/csv.log") === 0) ok("csv stage on hostile fixtures");
    else { tailErr(ST + "/csv.log", 40); bad("csv stage"); }

    const S = ST + "/out";
    const nfx = listFiles(FX).length;
    check("file count", countLines(S + "/node_File.csv") - 1, nfx);
    check("tree containment (pre/post/depth/i on every CHILD)", treeCheck(S), 0);
    check("resolver", resolver(S), "ABCDEFGHIJK");
    check("inner loop label", matchingLines(S + "/node_Ast.csv", "Ast;While;Stmt;Loop;Inner") + "," + matchingLines(S + "/node_Ast.csv", "Ast;For;Stmt;Loop,"), "1,1");
    check("statement CFG (for without condition, while, unreachable return, exit)", cfgCheck(S), "for_out=1 while_out=2 ret_in=0 ret_exit=1 cross=0");
    roundtripCheck(ST, FX, S);
    unitCheck();

    if (driver(["-o", ST + "/hostile-q", "-m", "queries"], ST + "/hq0.log") !== 0 && !file.exists(ST + "/hostile-q/node_Ast.csv")) {
        ok("queries without CSV files rejected");
    } else {
        bad("queries without CSV files accepted");
    }
    check("every query runs on the hostile fixtures", driver(["-o", S, "-m", "queries"], ST + "/hq.log"), 0);

    queryFixtures(QFX);
    check("query fixtures: parse and run (zero-CSV binary store)", driver(["-o", ST + "/qout", "-m", "run", "src", "tests"], ST + "/qrun.log", QFX), 0);
    const qoutCsvs = file.readDir(ST + "/qout").filter((e) => e.name.endsWith(".csv")).length;
    check("default -m run writes 0 CSV files", qoutCsvs, 0);
    const got = goldActual(ST + "/qout");
    const want = slurp(HERE + "/cg-gold.tsv");
    put(ST + "/gold.got", got);
    check("query results (binary store) equal cg-gold.tsv", got === want ? "same" : `differs (diff ${ST}/gold.got ${HERE}/cg-gold.tsv)`, "same");
    if (got !== want) {
        const diff = sys.Exec("diff", [HERE + "/cg-gold.tsv", ST + "/gold.got"]);
        writeStderr((diff.stdout || "").split("\n").slice(0, 30).join("\n") + "\n");
    }

    // Explicit --csv export with -m run
    check("query fixtures: -m run --csv exports CSVs and runs", driver(["-o", ST + "/qcsv", "-m", "run", "--csv", "src", "tests"], ST + "/qcsv.log", QFX), 0);
    check("--csv produces cg.manifest and CSV files", file.exists(ST + "/qcsv/cg.manifest") && file.exists(ST + "/qcsv/node_Ast.csv") ? 1 : 0, 1);

    // Determinism: -j 1 vs -j 4 (both CSV export and binary store query results)
    const rcJ1 = driver(["-o", ST + "/j1out", "-m", "csv", "-j", "1", "src", "tests"], ST + "/j1.log", QFX);
    const rcJ4 = driver(["-o", ST + "/j4out", "-m", "csv", "-j", "4", "src", "tests"], ST + "/j4.log", QFX);
    let detOk = rcJ1 === 0 && rcJ4 === 0;
    if (detOk) {
        for (const e of file.readDir(ST + "/j4out")) {
            if (!e.name.endsWith(".csv")) continue;
            const b1 = file.readBytes(ST + "/j4out/" + e.name);
            const b2 = file.readBytes(ST + "/j1out/" + e.name);
            if (b1.length !== b2.length) { detOk = false; break; }
            for (let i = 0; i < b1.length; i++) if (b1[i] !== b2[i]) { detOk = false; break; }
            if (!detOk) break;
        }
    }
    check("the CSV bytes do not depend on -j", detOk ? 0 : 1, 0);

    // -m queries on CSV-only directory equals cg-gold.tsv
    check("-m queries on CSV-only directory", driver(["-o", ST + "/j4out", "-m", "queries"], ST + "/csvq.log"), 0);
    check("CSV-mode query results equal cg-gold.tsv", goldActual(ST + "/j4out") === want ? "same" : "differs", "same");

    // --per-query
    file.removeAll(ST + "/pq");
    copyDir(ST + "/qout", ST + "/pq");
    check("per-query processes run", driver(["-o", ST + "/pq", "-m", "queries", "--per-query", "-j", "4"], ST + "/pq.log"), 0);
    check("per-query results equal group results", goldActual(ST + "/pq") === got ? "same" : "differs", "same");

    // failing_runner_check
    {
        const M = ST + "/mut";
        copySuite(HERE, M);
        const qLines = slurp(HERE + "/cg-queries.tsv").split("\n");
        const mutLines = [];
        for (let i = 0; i < qLines.length; i++) {
            mutLines.push(qLines[i]);
            if (qLines[i].startsWith("mM16\t")) mutLines.push("mM2\tsym\t");
        }
        put(M + "/cg-queries.tsv", mutLines.join("\n"));
        file.removeAll(ST + "/mutout");
        copyDir(ST + "/qout", ST + "/mutout");
        const rc = runCmd(DYNAJS, [M + "/cg-graph.js", "-o", ST + "/mutout", "-m", "queries"], ST + "/mut.log");
        let failed = "", nrows = 0;
        const seen = {};
        for (const l of slurp(ST + "/mutout/results.tsv").split("\n").filter(Boolean)) {
            const P = l.split("\t");
            if (P[0] !== "query") nrows++;
            if (P[0] === "mM1" || P[0] === "qQ74") seen[P[0]] = P[1];
            if (P[1] === "1") failed += P[0];
        }
        check("a failing query: non-zero exit, only it is rc 1, the rest of its group resumes", `${rc !== 0 ? 1 : 0} ${seen.mM1} ${seen.qQ74} ${failed} ${nrows}`, "1 0 0 mM2 95");
    }

    // incomplete_check (CSV manifest and binary store manifest)
    const manifestCase = (name, srcDir, damageFn, pattern) => {
        const D = ST + "/manifest";
        file.removeAll(D);
        copyDir(srcDir, D);
        damageFn(D);
        const rc = driver(["-o", D, "-m", "queries"], ST + "/man.log");
        check(name, `${rc !== 0 ? 1 : 0} ${pattern.test(slurp(ST + "/man.log")) ? 1 : 0}`, "1 1");
    };
    manifestCase("queries on an unfinished csv stage (no manifest) rejected", ST + "/j4out", (D) => file.remove(D + "/cg.manifest"), /did not finish/);
    manifestCase("a deleted CSV table rejected", ST + "/j4out", (D) => file.remove(D + "/node_Symbol.csv"), /node_Symbol\.csv is missing/);
    manifestCase("a truncated CSV table rejected", ST + "/j4out", (D) => file.writeFile(D + "/node_File.csv", "x", { append: true }), /node_File\.csv has [0-9]+ bytes/);
    manifestCase("queries on an unfinished store (no store/manifest.bin) rejected", ST + "/qout", (D) => file.remove(D + "/store/manifest.bin"), /did not finish/);
    manifestCase("a deleted store table rejected", ST + "/qout", (D) => file.remove(D + "/store/t_Symbol.bin"), /t_Symbol\.bin is missing/);
    manifestCase("a truncated store table rejected", ST + "/qout", (D) => file.writeFile(D + "/store/t_File.bin", "x", { append: true }), /t_File\.bin has [0-9]+ bytes/);

    // timeout_check
    {
        const M = ST + "/hang";
        copySuite(HERE, M);
        const libText = slurp(HERE + "/cg-lib.js");
        const mutLib = libText.replace("        await fn(ctx);", '        if (id === "mM1") { for (;;) {} }\n        await fn(ctx);');
        put(M + "/cg-lib.js", mutLib);
        file.removeAll(ST + "/hangout");
        copyDir(ST + "/qout", ST + "/hangout");
        const t0 = time.nowSec();
        const rc = runCmd(DYNAJS, [M + "/cg-graph.js", "-o", ST + "/hangout", "-m", "queries", "-t", "2"], ST + "/hang.log");
        let failed = "", nrows = 0;
        for (const l of slurp(ST + "/hangout/results.tsv").split("\n").filter(Boolean)) {
            const P = l.split("\t");
            if (P[0] !== "query") nrows++;
            if (P[1] === "1") failed += P[0];
        }
        const okTime = (time.nowSec() - t0 < 30) ? 1 : 0;
        const okMsg = /timed out after 2s/.test(slurp(ST + "/hang.log")) ? 1 : 0;
        check("a hung query is killed by the timeout, only it is rc 1, the rest resume", `${rc !== 0 ? 1 : 0} ${failed} ${nrows} ${okMsg} ${okTime}`, "1 mM1 94 1 1");
    }

    // clique_check
    {
        const D = ST + "/clique";
        mkdirs(D + "/src/k");
        for (let i = 1; i <= 12; i++) {
            let s = "";
            for (let j = 1; j <= 12; j++) if (i !== j) s += `#include "h${j}.h"\n`;
            put(D + `/src/k/h${i}.h`, s);
        }
        const t0 = time.nowSec();
        const rc = driver(["-o", ST + "/cliqueout", "-m", "run", "src"], ST + "/clique.log", D);
        const gotC = sortedFile(ST + "/cliqueout/q/qQ39.out").replace(/\n/g, " ");
        check("dense include cycle: every length 2..8, found without enumerating all trails", `${rc} ${gotC}${time.nowSec() - t0 < 20 ? "fast" : "slow"}`, "0 [2] [3] [4] [5] [6] [7] [8] k fast");
    }

    // absent_tables_check
    {
        const D = ST + "/bare";
        mkdirs(D + "/src");
        put(D + "/src/e.c", "");
        const rc = driver(["-o", ST + "/bareout", "-m", "run", "src"], ST + "/bare.log", D);
        let n = 0;
        for (const l of slurp(ST + "/bareout/results.tsv").split("\n")) if (/\t0\t[0-9]+\t/.test(l)) n++;
        check("a tree with no symbols (absent tables): every query runs", `${rc} ${n}`, "0 94");
    }

    // sloc_check
    {
        const D = ST + "/sloc";
        mkdirs(D + "/src");
        put(D + "/src/s.c", "int f(void) {\n#define M 1\n\n    /* c */\n    return M +\n        2;\n}\n");
        const rc = driver(["-o", ST + "/slocout", "-m", "csv", "src"], ST + "/sloc.log", D);
        const symIdx = csv.index(new file.Path(ST + "/slocout/node_Symbol.csv"));
        let gotS = "";
        const names = symIdx.column("Name"), slocs = symIdx.column("Sloc:long");
        for (let i = 0; i < symIdx.rowCount; i++) if (names[i] === "f") gotS += slocs[i];
        check("SLOC counts every line that carries code, not directive, blank or comment lines", `${rc} ${gotS}`, "0 4");
    }

    if (FAILS) { log_("selftest FAILED (" + FAILS + ")"); sys.exit(1); }
    log_("selftest passed");
}
