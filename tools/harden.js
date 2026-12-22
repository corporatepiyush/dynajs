// tools/harden.js census|check|shrink GROUP... | groups | selftest -- the HARDEN-2 per-module warning gate (no default: a missing mode or GROUP exits 2).
// GROUP is a module (vm), a core kit (core/logk) or a source file, as printed by `harden.js groups`; only the sources of the named groups are compiled and checked.
// H1 is the warning set build.sh probes (flags.env H1=); tools/harden.tsv lists the hardened modules (module, tier T1|T3, path prefixes)
// whose objects build.sh compiles with H1 under -Werror. census compiles every source of .obj/release/rules.mk with -fsyntax-only + H1
// (warnings only) and counts unique warnings per group (src/modules/<m> -> m, src/core/<kit>/ -> core/<kit>, else the file).
// check: a hardened path has 0 warnings, and every other group is <= its row in tools/harden-baseline.tsv (shrink-only, seeded by the first shrink; a row above the
// census is stale and fails until `harden.js shrink` lowers it). selftest: planted narrowing / unlocked guarded access / ignored
// DYN_MUST_USE result must each fail an H1 -Werror compile, a clean use of src/core/dyn-harden.h must compile and run, groups map right.
import * as sys from "dyna:sys";
import * as file from "dyna:file";
import { pmap } from "dyna:async";
import { monotonicNano } from "dyna:time";

const { Path } = file;
const RULES = ".obj/release/rules.mk", ENVF = ".obj/release/flags.env";
const TSV = "tools/harden.tsv", BASE = "tools/harden-baseline.tsv";
const t0 = monotonicNano();
const secs = () => (Number(monotonicNano() - t0) / 1e9).toFixed(1);
const die = (msg, code = 2) => { print(`harden: ${msg}`); sys.exit(code); };

function envVar(name) {
    const r = sys.exec("bash", ["-c", `. ${ENVF} && printf %s "$${name}"`]);
    if (r.code !== 0) die(`cannot read ${name} from ${ENVF} (run ./build.sh release)`);
    return String(r.stdout);
}

export function group(p) {
    p = p.replace(/^(\.\/)+/, "").replace(/(^|\/)[^/]+\/\.\.\//g, "$1").replace(/(^|\/)[^/]+\/\.\.\//g, "$1");
    let m;
    if ((m = /^src\/modules\/([^/]+)\//.exec(p))) return m[1];
    if ((m = /^src\/core\/([^/]+)\//.exec(p))) return "core/" + m[1];
    if ((m = /^src\/core\/([^/]+)\.[ch]$/.exec(p))) return "core/" + m[1];
    return p;
}
const norm = (p) => p.replace(/^(\.\/)+/, "").replace(/(^|\/)[^/]+\/\.\.\//g, "$1").replace(/(^|\/)[^/]+\/\.\.\//g, "$1");

function hardenRows() {
    if (!file.exists(TSV)) return [];
    return file.readFile(TSV).split("\n").map(l => l.split("\t")).filter(r => r[0] && r[0] !== "module" && !r[0].startsWith("#"))
        .map(([module, tier, paths]) => ({ module, tier, paths: (paths || "").split(/\s+/).filter(Boolean) }));
}

function readBase() {
    const m = new Map();
    if (!file.exists(BASE)) return null;
    for (const l of file.readFile(BASE).split("\n")) { const [g, n] = l.split("\t"); if (g && g !== "group") m.set(g, Number(n)); }
    return m;
}

function ruleJobs() {
    if (!file.exists(RULES)) die(`${RULES} missing: run ./build.sh release first`);
    const jobs = [];
    let src = null;
    for (const line of file.readFile(RULES).split("\n")) {
        let m;
        if ((m = /^\.obj\/release\/\S+\.o: (\S+)/.exec(line))) src = m[1];
        else if (src && (m = /^\t@(.*) -MMD -MP -MF \$@\.d -c -o \$@ \$<$/.exec(line))) { jobs.push({ src, cmd: m[1] }); src = null; }
    }
    if (jobs.length === 0) die(`no compile rules parsed from ${RULES}`);
    return jobs;
}

async function census(targets) {
    const h1 = envVar("H1");
    if (!/-Wsign-conversion/.test(h1)) { print(`harden: SKIP (H1 has no clang warnings: ${h1 || "empty"}; the gate needs clang) ALL-SKIP`); sys.exit(0); }
    const jobs = ruleJobs().filter(j => targets.has(group(j.src)));
    if (jobs.length === 0) die(`no source in the named groups: ${[...targets].join(" ")} (see harden.js groups)`);
    const tmp = file.makeTempDir("harden.");
    const threads = sys.cpuInfo().threads || 8;
    const fails = [];
    await pmap(jobs, async (j, i) => {
        const out = `${tmp}/${i}.txt`;
        const p = new sys.Spawn("bash", ["-c", `${j.cmd} -Wno-error ${h1} -fsyntax-only ${j.src} 2> ${out}`], { stdin: "ignore", stdout: "ignore", stderr: "ignore" });
        const r = await p.wait();
        p.close();
        if (r.code !== 0) fails.push(j.src);
    }, { concurrency: threads });
    const seen = new Set();
    for (let i = 0; i < jobs.length; i++) {
        for (const l of file.readFile(`${tmp}/${i}.txt`).split("\n")) {
            const m = /^(\S+?):(\d+):(\d+): warning: .*\[(-W[^\],]+)[^\]]*\]$/.exec(l);
            if (m) seen.add([norm(m[1]), m[2], m[3], m[4]].join("\t"));
        }
    }
    file.removeAll(tmp);
    if (fails.length) die(`${fails.length} sources failed to compile under H1: ${fails.slice(0, 5).join(" ")}`);
    const warns = [...seen].map(s => { const [f, line, col, flag] = s.split("\t"); return { f, line, col, flag, g: group(f) }; });
    const per = new Map();
    for (const w of warns) per.set(w.g, (per.get(w.g) || 0) + 1);
    return { warns, per, files: jobs.length };
}

function report(c) {
    const rows = [...c.per].sort((a, b) => a[1] - b[1] || (a[0] < b[0] ? -1 : 1));
    print(`harden: ${c.files} sources, ${c.warns.length} unique H1 warnings in ${rows.length} groups (${secs()}s)`);
    print(rows.map(([g, n]) => `${g}:${n}`).join("  "));
}

async function check(shrink, targets) {
    const rows = hardenRows().filter(r => targets.has(r.module)), c = await census(targets), all = readBase() ?? new Map();
    const base = new Map(all);
    if (shrink && !all.size) for (const [g, n] of c.per) base.set(g, n);
    report(c);
    const bad = [];
    for (const r of rows) {
        const hit = c.warns.filter(w => r.paths.some(p => w.f.startsWith(p)));
        for (const w of hit.slice(0, 20)) bad.push(`hardened ${r.module}: ${w.f}:${w.line}:${w.col} ${w.flag}`);
        if (hit.length) bad.push(`hardened ${r.module}: ${hit.length} H1 warnings (must be 0)`);
    }
    const next = new Map();
    for (const [g, n] of c.per) {
        const b = base.get(g) ?? 0;
        if (n > b) bad.push(`grew ${g}: ${n} > baseline ${b}`);
        next.set(g, Math.min(n, b));
    }
    const stale = [...base].filter(([g, b]) => (targets.has(g) || c.per.has(g)) && (c.per.get(g) ?? 0) < b).map(([g, b]) => `${g}: baseline ${b} > census ${c.per.get(g) ?? 0}`);
    if (shrink) {
        for (const [g, n] of all) if (!targets.has(g) && !c.per.has(g)) next.set(g, n);
        const out = ["group\tcount", ...[...next].filter(([, n]) => n > 0).sort((a, b) => a[1] - b[1] || (a[0] < b[0] ? -1 : 1)).map(([g, n]) => `${g}\t${n}`)];
        file.writeFile(BASE, out.join("\n") + "\n");
        print(`harden: baseline rewritten (${out.length - 1} groups, ${stale.length} rows lowered)`);
    } else for (const s of stale) bad.push(`stale ${s} (run ./dynajs tools/harden.js shrink)`);
    for (const b of bad) print("  " + b);
    print(`harden: ${rows.length} hardened modules (${rows.map(r => r.module).join(" ") || "none"}); ${bad.length ? "FAIL" : "PASS"} (${secs()}s)`);
    sys.exit(bad.length ? 1 : 0);
}

function selftest() {
    const h1 = envVar("H1"), cc = envVar("CC");
    if (!/-Wsign-conversion/.test(h1)) { print(`harden selftest: SKIP (H1 has no clang warnings: ${h1 || "empty"}) ALL-SKIP`); sys.exit(0); }
    const tmp = file.makeTempDir("harden-self.");
    const head = `#include "core/dyn-harden.h"\n#include <stdio.h>\n#include <string.h>\n`;
    const body = `typedef struct Buf { DynMutex lock; int n DYN_GUARDED_BY(lock); size_t len; int a[] DYN_COUNTED_BY(len); } Buf;
static DynMutex g_lock = DYN_MUTEX_INIT;
static int g_count DYN_GUARDED_BY(g_lock);
DYN_MUST_USE static int may_fail(int x) { return x < 0 ? -1 : 0; }
static int bump(Buf* b) DYN_REQUIRES(b->lock);
static int bump(Buf* b) { return ++b->n; }
int main(void) {
    Buf* b = calloc(1, sizeof(Buf) + 4 * sizeof(int));
    if (!b) return 2;
    b->len = 4; b->a[3] = 7;
    pthread_mutex_init(&b->lock.m, NULL);
    dyn_mutex_lock(&b->lock); int k = bump(b); dyn_mutex_unlock(&b->lock);
    dyn_mutex_lock(&g_lock); g_count += k; int gc = g_count; dyn_mutex_unlock(&g_lock);
    size_t s; int ov = DYN_CKD_MUL(&s, (size_t)SIZE_MAX, (size_t)2); int ov2 = DYN_CKD_ADD(&s, (size_t)40, (size_t)2);
    if (may_fail(1) != 0 || gc != 1 || !ov || ov2 || s != 42 || b->a[3] != 7) return 3;
    pthread_mutex_destroy(&b->lock.m); free(b);
    { _Alignas(8) static char raw[16]; if (dyn_aligned(raw, 8) != raw || dyn_aligned(raw + 4, 4) != raw + 4 || dyn_aligned(raw + 4, 8) || dyn_aligned(raw + 1, 2)) return 4; }
    puts("ok"); return 0;
}
`;
    const cases = [
        { name: "clean", src: body, want: 0, run: true },
        { name: "narrowing", src: body + "int narrow(long x);\nint narrow(long x) { return x; }\n", want: 1, diag: /-Wshorten-64-to-32/ },
        { name: "unlocked-guarded", src: body + "int peek(void);\nint peek(void) { return g_count; }\n", want: 1, diag: /-Wthread-safety-analysis/ },
        { name: "unlocked-member", src: body + "int peek2(Buf* b);\nint peek2(Buf* b) { return b->n; }\n", want: 1, diag: /-Wthread-safety-analysis/ },
        { name: "ignored-must-use", src: body + "void drop(void);\nvoid drop(void) { may_fail(-1); }\n", want: 1, diag: /-Wunused-result/ },
        { name: "sign-conversion", src: body + "unsigned sc(int x);\nunsigned sc(int x) { return x; }\n", want: 1, diag: /-Wsign-conversion/ },
    ];
    const bad = [];
    for (const c of cases) {
        const f = `${tmp}/${c.name}.c`, exe = `${tmp}/${c.name}`;
        file.writeFile(f, head + c.src);
        const r = sys.exec("bash", ["-c", `${cc} -std=gnu17 -Wall -Wextra -Werror ${h1} -Isrc -o ${exe} ${f} -lpthread`]);
        const err = String(r.stderr);
        let okc = c.want === 0 ? r.code === 0 : (r.code !== 0 && c.diag.test(err));
        if (okc && c.run) { const x = sys.exec(exe, []); okc = x.code === 0 && String(x.stdout).trim() === "ok"; }
        print(`  ${okc ? "ok  " : "FAIL"} ${c.name} (rc=${r.code})`);
        if (!okc) bad.push(c.name + "\n" + err.split("\n").slice(0, 6).join("\n"));
    }
    const g = [["src/modules/uuid/uuid-codec.c", "uuid"], ["./src/core/logk/logk.h", "core/logk"], ["src/core/dyn-sb.h", "core/dyn-sb"],
        ["src/modules/wireguard/../../dynajs.h", "src/dynajs.h"], ["src/core/mailk/../idna/idna-tables.h", "core/idna"], ["src/cutils.h", "src/cutils.h"]];
    for (const [p, want] of g) if (group(p) !== want) bad.push(`group(${p}) = ${group(p)}, want ${want}`);
    file.removeAll(tmp);
    for (const b of bad) print("  " + b);
    print(`harden selftest: ${bad.length ? "FAIL" : "PASS"} (${cases.length} compile cases, ${g.length} group cases, ${secs()}s)`);
    sys.exit(bad.length ? 1 : 0);
}

const [mode, ...names] = scriptArgs.slice(1);
const usage = () => { print("usage: harden.js census|check|shrink GROUP... | groups | selftest"); sys.exit(2); };
if (mode === "census" || mode === "check" || mode === "shrink") {
    if (names.length === 0) usage();
    const targets = new Set(names);
    if (mode === "census") report(await census(targets));
    else await check(mode === "shrink", targets);
} else if (mode === "groups" && names.length === 0) print([...new Set(ruleJobs().map(j => group(j.src)))].sort().join("\n"));
else if (mode === "selftest" && names.length === 0) selftest();
else usage();
