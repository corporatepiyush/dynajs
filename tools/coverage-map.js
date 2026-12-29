// tools/coverage-map.js -- MEASURE which source files each test suite executes, and pick the suites a change affects.
//
//   ./dynajs tools/coverage-map.js build  [--out DIR]          coverage engine DIR/dynajs (never ./dynajs)
//   ./dynajs tools/coverage-map.js run    [--out DIR] [-j N] [SUITE...]   run suites, one profile each
//   ./dynajs tools/coverage-map.js map    [--out DIR]          DIR/map.tsv: src file -> suite, one pair a line
//   ./dynajs tools/coverage-map.js all    [--out DIR] [-j N]   build + run (every suite) + map
//   ./dynajs tools/coverage-map.js select [--out DIR] [--why] [--touched] [--deps] [--fallback] FILE...   suites for changed files
//   ./dynajs tools/coverage-map.js fresh  [--out DIR] [--days N]   exit 0 and say why when the map can drive select
//   ./dynajs tools/coverage-map.js stats  [--out DIR]          one-file selection sizes vs the module fallback
//   ./dynajs tools/coverage-map.js adopt  [--out DIR] [--records R] [SUITE...]   records from the last measurement
//   ./dynajs tools/coverage-map.js record [--out DIR] [--records R] SUITE...      build, measure, adopt, rewrite the map
//   ./dynajs tools/coverage-map.js keys   [--records R] [SUITE...]   "suite<TAB>key|-<TAB>ok|stale|none|fallback"
//   (for tests/ctest: covered PROFDIR OUT = executed function names; ckeys < "target<TAB>manifest<TAB>names" = k3 keys)
//   ./dynajs tools/coverage-map.js selftest                   the whole pipeline on a two-file C fixture
//   (covfiles ROOT < export.json: the worker's filter, files with an executed line, relative to ROOT)
//
// DIR defaults to .obj/cov (git-ignored); records (--records) to .agent-work/manual-run/fnrec. run2.sh drives both.
//
// build: needs a release build first (./build.sh release). It reuses that build's recorded compiler, flags and
// rules (.obj/release/flags.env, rules.mk, objs.list), adds clang source coverage (-fprofile-instr-generate
// -fcoverage-mapping) and compiles every object into DIR, so ./dynajs and .obj/release are never touched.
//
// run: every suite (tests/suites.sh) runs once under the coverage engine, with the suite's own `// flags:` and
// `// timeout:` header (bound x3: instrumented code is slower) and LLVM_PROFILE_FILE=DIR/raw/<suite>/%p.profraw,
// so child processes count toward their suite. Suites run from DIR/root, a mirror of the repo top level whose
// ./dynajs is the coverage engine, so a suite that spawns ./dynajs measures its children too. Each suite's
// profiles are merged and reduced to the list of source files with at least one executed line (DIR/cov/).
// A suite that fails under the coverage engine still contributes what it executed; DIR/status.tsv lists them.
// An empty script is measured the same way (the startup baseline): a pair is marked x when the suite runs
// more lines of the file than startup does, s when it only runs what every process runs at startup.
//
// select: a generated file (dynajs.d.ts) selects nothing. With records, each changed file selects the suites that depend
// on it (tools/js/fndeps.js): they run a function of it, or import, name or walk it, or name it in `// covers:`; a file
// no record runs falls back to its module, its callers, its directory, then every suite; engine-core files, runner
// scripts and build.sh select every suite. The file-level map only drops suites that run a file at startup alone
// (--touched keeps them) and speaks for suites without a record. Of those, a suite whose record key is current is dropped
// (nothing it runs or reads changed), unless the build is older than the sources; --deps keeps every dependent suite.
// Without records the map decides: (a) the suites that run the file beyond startup (every suite that runs it when none
// does, or with --touched) and (b) the `// covers:` headers that name it; a file the map never saw falls back to its
// module's suites, and with no module, every suite. --fallback ignores map and records. --why prints "suite<TAB>reason".
// A path that is neither in the tree nor tracked by git is an error.
//
// fresh: the map can drive select when it exists and is at most --days old (default 14). Edits to existing files keep
// it fresh: their measured suites still run them and the covers floor is read live. A source file added since the
// build has no map row, so select gives that file alone the module fallback; a removed file only leaves dead rows.
// (A whole-map fallback on any added file selected ~2250 suites for one module change.) A map written before
// srcset= existed is fresh only on the exact source tree (src=).
// The fingerprints and the age are those of the source tree the coverage engine was built from (DIR/build.meta).
//
// Records: adopt joins each measured suite's executed functions (llvm-profdata show --covered, continuous-mode
// profiles %c so a killed or _exit'ed process still counts) with the release build's sources. A suite that failed or
// wrote no profile gets none. Changed C files are checked against the compiler's function ranges (llvm-cov export); a
// file the splitter cuts differently is keyed whole (R/demoted.txt). A measurement is stamped with the sources the
// engine was built from and with the suite and every file it reads; adopt skips one whose stamp no longer matches.
// A child started without LLVM_PROFILE_FILE writes DIR/stray; suites that replace a child's environment run one at a
// time and take those profiles. run, adopt, record and all hold DIR/record.lock and R/lock. run waves follow run2.sh:
// exclusive suites one at a time, DB suites (private PostgreSQL/Redis on a port slot, DYNA_TEST_SERVICES_REQUIRED=1) and net suites at P/2, the
// rest at P; --resume skips suites that already have DIR/fn/<suite>.txt.
import * as sys from "dyna:sys";
import { mapCompile, selftest as rulesSelftest } from "./js/rules-mk.js";
import { splitSelftest, keySelftest, manifestSelftest } from "./js/fnkey-selftest.js";
import { splitC, verifyRanges, bareName } from "./js/fnkey.js";
import { depIndex, depSelect } from "./js/fndeps.js";
import { loadModel, loadRecords, saveRecords, setRecord, suiteKey, currentKeys, manifestKey, jsModel, inputStamp, inputsOf, RUNNER_FILES } from "./js/fnrec.js";
import { sha1Hex } from "dyna:hash";
import * as file_ from "dyna:file";
import { readDirNames, readFdText, readOrNull, statOk, writeErr } from "../tests/lib/sysio.js";
import * as posix from "dyna:posix";

const ROOT = sys.cwd();
const say = (s) => print("coverage-map: " + s);
const die = (s) => { writeErr("coverage-map: " + s + "\n"); sys.exit(2); };

function run(cmd, args, opts) {
    const r = sys.exec(cmd, args, { maxBuffer: 256 << 20, ...(opts || {}) });
    return { code: r.code, out: String(r.stdout), err: String(r.stderr) };
}
function must(cmd, args, opts) {
    const r = run(cmd, args, opts);
    if (r.code !== 0) throw new Error(cmd + " " + args.join(" ") + " -> " + r.code + ": " + (r.err || r.out).slice(-1500));
    return r.out;
}
const sh = (script, opts) => run("/bin/bash", ["-c", script], opts);
const exists = (p) => statOk(p);
const isDir = (p) => { try { return (file_.stat(p).mode & posix.S_IFMT) === posix.S_IFDIR; } catch (e) { return false; } };
function read(p) { const s = readOrNull(p); return s === null ? null : s; }
function write(p, s) { try { file_.writeFile(p, s); } catch (e) { throw new Error("cannot write " + p); } }
function mkdirp(p) { must("/bin/mkdir", ["-p", p]); }
function listDir(p) { return readDirNames(p).filter((n) => n !== "." && n !== ".."); }
const now = () => Date.now();
const secs = (t0) => ((Date.now() - t0) / 1000).toFixed(1) + "s";
const q = (s) => "'" + String(s).replace(/'/g, "'\\''") + "'";

function llvmTool(name, cc) {
    const c = sys.which(cc || "clang");
    if (c) {
        const dir = must("/bin/bash", ["-c", "cd \"$(dirname \"$(readlink -f " + q(c) + ")\")\" && pwd"]).trim();
        if (exists(dir + "/" + name)) return dir + "/" + name;
    }
    const w = sys.which(name);
    if (w) return w;
    if (exists("/usr/bin/xcrun")) {
        const x = run("/usr/bin/xcrun", ["-f", name]);
        if (x.code === 0 && x.out.trim()) return x.out.trim();
    }
    die(name + " not found next to " + (cc || "clang") + " or via xcrun: the profile tools must come from the compiler's own toolchain");
}

function parseArgs(argv) {
    const o = { out: ".obj/cov", jobs: 0, why: false, touched: false, fallback: false, deps: false, days: 14, rest: [], records: ".agent-work/manual-run/fnrec", resume: false };
    for (let i = 0; i < argv.length; i++) {
        const a = argv[i];
        if (a === "--out") o.out = argv[++i];
        else if (a === "-j") o.jobs = +argv[++i];
        else if (a === "--why") o.why = true;
        else if (a === "--touched") o.touched = true;
        else if (a === "--fallback") o.fallback = true;
        else if (a === "--deps") o.deps = true;
        else if (a === "--records") o.records = argv[++i];
        else if (a === "--resume") o.resume = true;
        else if (a === "--days") o.days = +argv[++i];
        else if (a.startsWith("-")) die("unknown option " + a);
        else o.rest.push(a);
    }
    if (!o.out) die("--out needs a directory");
    if (!o.records) die("--records needs a directory");
    o.outAbs = o.out.startsWith("/") ? o.out : ROOT + "/" + o.out;
    if (!(o.days >= 0)) die("--days needs a number");
    if (!o.jobs) {
        let n = 4;
        try { n = +run("/usr/sbin/sysctl", ["-n", "hw.ncpu"]).out.trim() || 4; }
        catch { try { n = +run("nproc", []).out.trim() || 4; } catch { n = 4; } }
        o.jobs = Math.max(1, n - 2);
    }
    return o;
}

export function readEnvFile(text) {
    const env = {};
    for (const line of text.split("\n")) {
        const m = /^([A-Z_]+)=(.*)$/.exec(line);
        if (m) env[m[1]] = must("/bin/bash", ["-c", "printf %s " + m[2]]);
    }
    return env;
}

const COV_RELOC = sys.platform() === "linux" ? " -mllvm -runtime-counter-relocation" : "";
export const COV_FLAGS = "-fprofile-instr-generate -fcoverage-mapping" + COV_RELOC;

export function covFlags(stray) {
    return stray ? "-fprofile-instr-generate=" + stray + "/%c%p.profraw -fcoverage-mapping" + COV_RELOC : COV_FLAGS;
}

export function coverageRules(rulesText, outRel, stray) {
    const moved = rulesText.split(".obj/release/").join(outRel + "/").split(".obj/release ").join(outRel + " ");
    return mapCompile(moved, (r) => r.cmd + " " + covFlags(stray));
}

function build(o) {
    mkdirp(o.outAbs);
    return new file_.FileLock(o.outAbs + "/build.lock", { retry: 12000, retryMs: 100 }).withLock(() => buildLocked(o));
}

function buildLocked(o) {
    const rel = ".obj/release";
    for (const f of ["flags.env", "rules.mk", "objs.list"]) if (!exists(rel + "/" + f)) die("needs " + rel + "/" + f + ": run ./build.sh release first");
    if (!exists(".obj/repl_src.inc")) die("needs .obj/repl_src.inc: run ./build.sh release first");
    const env = readEnvFile(read(rel + "/flags.env"));
    const outRel = o.out.replace(/\/+$/, "");
    const stray = o.outAbs + "/stray";
    mkdirp(stray);
    const { text, rules } = coverageRules(read(rel + "/rules.mk"), outRel, stray);
    if (rules < 100) die("rules.mk has only " + rules + " compile rules; the release rule format changed");
    write(o.outAbs + "/rules.mk", text);
    const t0 = now();
    const jobs = String(o.jobs + 2);
    const msrc = measureFingerprint();
    const force = read(o.outAbs + "/cov.flags") === covFlags(stray) ? [] : ["-B"];
    const mk = run("/usr/bin/make", ["-s", ...force, "-j" + jobs, "-f", outRel + "/rules.mk", "all"]);
    if (mk.code !== 0) throw new Error("coverage compile failed:\n" + (mk.err + mk.out).slice(-3000));
    write(o.outAbs + "/cov.flags", covFlags(stray));
    const cc = env.CC, ldf = env.LDF + " " + covFlags(stray);
    const objs = read(rel + "/objs.list").trim().split(/\s+/).map((p) => p.replace(".obj/release/", outRel + "/"));
    must("/bin/bash", ["-c", `${cc} ${ldf} -o ${q(outRel + "/dynajs.new")} ${q(outRel + "/src/dyna-cli.o")} ${q(outRel + "/src/dyna-repl.o")} ${objs.map(q).join(" ")} ${env.LIBS}`]);
    file_.rename(o.outAbs + "/dynajs.new", o.outAbs + "/dynajs");
    const sym = run("/usr/bin/nm", [outRel + "/dynajs"]).out;
    if (!sym.includes("__llvm_profile_runtime")) die(outRel + "/dynajs is not coverage-instrumented");
    const probe = run(outRel + "/dynajs", ["-e", 'import("dyna:csv").then(() => print("ok"))'], { env: { LLVM_PROFILE_FILE: "/dev/null", PATH: "/usr/bin:/bin" } });
    if (!probe.out.includes("ok")) die("coverage engine cannot run: " + (probe.err || probe.out).slice(0, 400));
    write(o.outAbs + "/flags.env", read(rel + "/flags.env").replace(/^(CF=.*)$/m, "$1\\ -fprofile-instr-generate\\ -fcoverage-mapping" + COV_RELOC.replace(/ /g, "\\ ")).replace(/^(LDF=)(.*)$/m, (m, a, b) => a + (b === "''" ? "" : b + "\\ ") + "-fprofile-instr-generate"));
    write(o.outAbs + "/objs.list", objs.join(" ") + "\n");
    const mrows = read(".agent-work/merges.tsv");
    write(o.outAbs + "/build.meta", `src=${srcFingerprint()}\tsrcset=${srcSetFingerprint()}\tbuilt=${Math.floor(Date.now() / 1000)}\tmsrc=${measureFingerprint() === msrc ? msrc : "moved"}${mrows === null ? "" : "\tmerges=" + mergeRows(mrows)}\n`);
    say(`build: ${rules} objects + repl -> ${outRel}/dynajs in ${secs(t0)}`);
    return (now() - t0) / 1000;
}

export function covFiles(json, root) {
    const d = JSON.parse(json);
    const out = [];
    const pre = root.endsWith("/") ? root : root + "/";
    for (const unit of d.data || []) for (const f of unit.files || []) {
        const s = f.summary && f.summary.lines;
        if (!s || !(s.covered > 0)) continue;
        out.push([f.filename.startsWith(pre) ? f.filename.slice(pre.length) : f.filename, s.covered]);
    }
    return out.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
}

export function suiteHeader(text) {
    const lines = text.split("\n").slice(0, 3);
    let flags = [], timeout = 120;
    for (const l of lines) {
        let m = /^\/\/\s*flags:(.*)$/.exec(l);
        if (m) flags = m[1].trim().split(/\s+/).filter(Boolean);
        m = /^\/\/\s*timeout:\s*(\d+)/.exec(l);
        if (m) timeout = +m[1];
    }
    return { flags, timeout };
}

export const SOLO_RE = /(PostgreSQL|Redis|SQLite|TCPServer|HTTPServer|HTTPServerAsync|DNSServer|test_http_params|test_http_pentest|test_net_pentest|test_http_proxy|test_http_hardening|test_client_tls|test_onconnect_hook)/;

export const EXCL_RE = /(test_http_pentest|test_net_pentest|test_http_hardening|^\/\/[ \t]*solo:)/m;
export const DB_RE = /(ensure(Postgres|Redis)|services_hold)/;

export function suiteId(path) { return path.replace(/\//g, "__"); }

function suiteList() {
    return must("/bin/bash", ["tests/suites.sh"]).trim().split("\n").filter(Boolean);
}

function makeRoot(outAbs) {
    const root = outAbs + "/root";
    mkdirp(root);
    for (const n of listDir(ROOT)) {
        if (n === "dynajs" || n === ".obj" || n === ".git") continue;
        const dst = root + "/" + n;
        if (!exists(dst)) file_.symlink(ROOT + "/" + n, dst);
    }
    if (!exists(root + "/dynajs")) file_.symlink(outAbs + "/dynajs", root + "/dynajs");
    if (!exists(root + "/.obj")) file_.symlink(ROOT + "/.obj", root + "/.obj");
    return root;
}

function workerScript(o, profdata, cov) {
    return `#!/bin/bash
set -u
f=$1; flags=$2; tmo=$3
[ "$flags" = - ] && flags=""
OUT=${q(o.outAbs)}; ROOT=${q(ROOT)}
id=$(printf '%s' "$f" | sed 's|/|__|g')
raw="$OUT/raw/$id"; mkdir -p "$raw" "$OUT/tmp"; rm -f "$raw"/*.profraw "$raw"/m.profdata
t=$(mktemp -d "$OUT/tmp/t.XXXXXX")
t0=$("$ROOT/dynajs" -e 'print((Date.now() / 1000).toFixed(3))')
k=""; penv=""
[ -n "\${STRAY:-}" ] && rm -f "$OUT"/stray/*.profraw
SLOTS=\${RUN2_SLOT_DIR:-$ROOT/.agent-work/test-slots}; mkdir -p "$SLOTS"
if grep -qE '(ensure(Postgres|Redis)|services_hold)' "$ROOT/$f" 2>/dev/null; then
  while :; do
    for ((j = 0; j < 24; j++)); do
      if ( set -C; echo $$ > "$SLOTS/$j" ) 2>/dev/null; then k=$j; break 2; fi
      o=$(cat "$SLOTS/$j" 2>/dev/null)
      if [ -n "$o" ] && ! kill -0 "$o" 2>/dev/null; then
        if ( set -C; echo $$ > "$SLOTS/.reclaim.$j" ) 2>/dev/null; then
          [ "$(cat "$SLOTS/$j" 2>/dev/null)" = "$o" ] && ! kill -0 "$o" 2>/dev/null && rm -rf "$SLOTS/$j"
          rm -f "$SLOTS/.reclaim.$j"
        fi
      fi
    done
    sleep 0.05
  done
  penv="DYNA_TEST_PG_PORT=$((55500 + k)) DYNA_TEST_REDIS_PORT=$((56500 + k))"
fi
cd "$OUT/root" && env TMPDIR=$t $penv DYNA_TEST_SERVICES_REQUIRED=1 DYN_PROBE_FILE="$OUT/probe/$id.txt" LLVM_PROFILE_FILE="$raw/%c%p.profraw" "$ROOT/tools/bounded-run.sh" "$tmo" $((tmo * 1000)) "$f" -- ./dynajs $flags "$f" </dev/null >"$OUT/log/$id.log" 2>&1; rc=$?
t1=$("$ROOT/dynajs" -e 'print((Date.now() / 1000).toFixed(3))')
if [ -n "$k" ]; then
  for p in $((55500 + k)) $((56500 + k)); do pids=$(lsof -nP -tiTCP:$p -sTCP:LISTEN 2>/dev/null); [ -n "$pids" ] && { kill $pids 2>/dev/null; sleep 0.2; kill -9 $pids 2>/dev/null; }; done
  rm -rf "$SLOTS/$k"
fi
find "$t" -depth -delete 2>/dev/null
if [ -n "\${STRAY:-}" ]; then for s in "$OUT"/stray/*.profraw; do [ -e "$s" ] && mv "$s" "$raw/stray-\${s##*/}"; done; fi
n=$(ls "$raw" | grep -c profraw)
if [ "$n" -gt 0 ]; then
  ${q(profdata)} merge -sparse -o "$raw/m.profdata" "$raw"/*.profraw 2>>"$OUT/log/$id.log" && \\
  ${q(cov)} export -summary-only -instr-profile "$raw/m.profdata" "$OUT/dynajs" 2>>"$OUT/log/$id.log" | "$ROOT/dynajs" "$ROOT/tools/coverage-map.js" covfiles "$ROOT" > "$OUT/cov/$id.tsv.tmp" && mv "$OUT/cov/$id.tsv.tmp" "$OUT/cov/$id.tsv"
  ${q(profdata)} show --covered "$raw/m.profdata" > "$OUT/fn/$id.txt.tmp" 2>>"$OUT/log/$id.log" && mv "$OUT/fn/$id.txt.tmp" "$OUT/fn/$id.txt"
  case $f in */baseline.js) cp "$raw/m.profdata" "$OUT/baseline.profdata" ;; esac
  rm -f "$raw"/*.profraw "$raw/m.profdata"
else
  : > "$OUT/fn/$id.txt"
fi
printf '%s\\t%s\\t%s\\t%s\\n' "$f" "$rc" "$(echo "$t1 - $t0" | bc)" "$n" >> "$OUT/status.tsv"
`;
}

function measureFingerprint() {
    return must("/bin/bash", ["-c", "git ls-files -co --exclude-standard src repl.js | while read -r f; do [ -f \"$f\" ] && printf '%s\\n' \"$f\"; done | git hash-object --stdin-paths | git hash-object --stdin"]).trim();
}

function suiteStamps(suites) {
    const m = jsModel(ROOT);
    return new Map(suites.filter((s) => s.startsWith("tests/")).map((s) => [s, inputStamp(m, s)]));
}

function runSuites(o) {
    if (!exists(o.outAbs + "/dynajs")) die("no " + o.out + "/dynajs: run build first");
    const profdata = llvmTool("llvm-profdata"), cov = llvmTool("llvm-cov");
    const base = o.outAbs + "/baseline.js";
    write(base, "\n");
    let suites = [base, ...(o.rest.length ? o.rest : suiteList())];
    mkdirp(o.outAbs + "/raw"); mkdirp(o.outAbs + "/cov"); mkdirp(o.outAbs + "/log"); mkdirp(o.outAbs + "/fn"); mkdirp(o.outAbs + "/probe"); mkdirp(o.outAbs + "/tmp");
    if (o.resume) suites = suites.filter((f) => !exists(o.outAbs + "/fn/" + suiteId(f) + ".txt"));
    makeRoot(o.outAbs);
    write(o.outAbs + "/worker.sh", workerScript(o, profdata, cov));
    const status = o.outAbs + "/status.tsv";
    if (!o.rest.length && !o.resume) write(status, "");
    else if (o.resume) {}
    else {
        const keep = (read(status) || "").split("\n").filter((l) => l && !suites.includes(l.split("\t")[0]) && /^tests\//.test(l));
        write(status, keep.map((l) => l + "\n").join(""));
    }
    const fp = measureFingerprint();
    const meta = read(o.outAbs + "/build.meta");
    const current = meta !== null && metaField("\t" + meta.trim(), "msrc") === fp;
    if (!current) say("run: the coverage engine was built from other sources: nothing from this run can be adopted (run build)");
    const stamps = current ? suiteStamps(suites) : new Map();
    for (const f of suites) sh("rm -f " + q(o.outAbs + "/fn/" + suiteId(f) + ".src"));
    mkdirp(o.outAbs + "/stray");
    const jm = jsModel(ROOT);
    const par = [], net = [], solo = [];
    for (const f of suites) {
        const text = read(f);
        if (text === null) die("no such suite " + f);
        const h = suiteHeader(text);
        const row = [f, h.flags.join(" ") || "-", String(h.timeout * 3)].join("\t");
        (EXCL_RE.test(text) || (f.startsWith("tests/") && inputsOf(jm, f).env) ? solo : DB_RE.test(text) || SOLO_RE.test(text) ? net : par).push(row);
    }
    write(o.outAbs + "/jobs.tsv", par.join("\n") + "\n");
    write(o.outAbs + "/jobs-net.tsv", net.join("\n") + "\n");
    write(o.outAbs + "/jobs-solo.tsv", solo.join("\n") + "\n");
    const pnet = Math.max(1, (o.jobs + 1) >> 1);
    say(`run: ${suites.length} suites, ${par.length} on ${o.jobs} workers, ${net.length} net/db on ${pnet} (private server per DB suite), then ${solo.length} one at a time (as run2.sh)`);
    const t0 = now();
    const wave = (list, p, stray) => sh(`cd ${q(ROOT)} && grep -v '^$' ${q(list)} | tr '\\t\\n' '\\0\\0' | STRAY=${stray || ""} xargs -0 -n3 -P ${p} bash ${q(o.outAbs + "/worker.sh")}`, { timeoutMs: 6 * 3600 * 1000 });
    const r = wave(o.outAbs + "/jobs.tsv", o.jobs);
    if (net.length) wave(o.outAbs + "/jobs-net.tsv", pnet);
    if (solo.length) wave(o.outAbs + "/jobs-solo.tsv", 1, 1);
    if (measureFingerprint() === fp) {
        const after = suiteStamps([...stamps.keys()]);
        for (const [f, x] of stamps) if (after.get(f) === x) write(o.outAbs + "/fn/" + suiteId(f) + ".src", fp + " " + x);
    }
    const st = (read(status) || "").trim().split("\n").filter(Boolean).map((l) => l.split("\t"));
    const failed = st.filter((s) => s[1] !== "0").length, noprof = st.filter((s) => s[3] === "0").length;
    say(`run: ${st.length} suites in ${secs(t0)} (xargs rc ${r.code}); ${failed} exited non-zero under the coverage engine, ${noprof} wrote no profile (listed in ${o.out}/status.tsv)`);
    return (now() - t0) / 1000;
}

export function mapRows(covs, base) {
    const pairs = [];
    const files = new Set(), suites = new Set();
    let beyond = 0;
    for (const [suite, rows] of covs) {
        suites.add(suite);
        for (const [f, n] of rows) {
            if (!f || f.startsWith("/")) continue;
            const x = n > (base.get(f) || 0);
            if (x) beyond++;
            pairs.push(f + "\t" + suite + "\t" + (x ? "x" : "s"));
            files.add(f);
        }
    }
    pairs.sort();
    return { pairs, files, suites, beyond };
}

function readCov(p) {
    return read(p).split("\n").filter(Boolean).map((l) => { const [f, n] = l.split("\t"); return [f, +n]; });
}

function buildMap(o) {
    const covDir = o.outAbs + "/cov";
    const baseId = suiteId(o.outAbs + "/baseline.js") + ".tsv";
    if (!exists(covDir + "/" + baseId)) die("no startup baseline profile (" + covDir + "/" + baseId + "): run `run` again");
    const base = new Map(readCov(covDir + "/" + baseId));
    const covs = [];
    for (const n of listDir(covDir).sort()) {
        if (!n.endsWith(".tsv") || n === baseId || !n.startsWith("tests__")) continue;
        covs.push([n.slice(0, -4).replace(/__/g, "/"), readCov(covDir + "/" + n)]);
    }
    const { pairs, files, suites, beyond } = mapRows(covs, base);
    const head = git(["rev-parse", "HEAD"]).trim();
    const bm = read(o.outAbs + "/build.meta");
    if (bm === null) die("no " + o.out + "/build.meta (the source fingerprints of the measured engine): run build again");
    const bmeta = "\t" + bm.trim();
    write(o.outAbs + "/map.tsv", `# coverage-map v1\thead=${head}\tsrc=${metaField(bmeta, "src")}\tsrcset=${metaField(bmeta, "srcset")}\tbuilt=${metaField(bmeta, "built")}${metaField(bmeta, "merges") === null ? "" : "\tmerges=" + metaField(bmeta, "merges")}\tsuites=${suites.size}\tfiles=${files.size}\tpairs=${pairs.length}\tbeyond_startup=${beyond}\tstartup_files=${base.size}\n` + pairs.join("\n") + "\n");
    say(`map: ${o.out}/map.tsv: ${files.size} source files, ${suites.size} suites, ${pairs.length} pairs (${beyond} beyond what startup executes; startup alone runs ${base.size} files)`);
    return { files: files.size, suites: suites.size, pairs: pairs.length };
}

function git(args) { return must("/usr/bin/git", args); }
function srcFingerprint() {
    return must("/bin/bash", ["-c", "git ls-files src repl.js | git hash-object --stdin-paths | git hash-object --stdin"]).trim().slice(0, 12);
}

function srcSetFingerprint() {
    return must("/bin/bash", ["-c", "git ls-files src repl.js | git hash-object --stdin"]).trim().slice(0, 12);
}

export function mergeRows(tsv) {
    return tsv.split("\n").filter((l) => /^\d{4}-\d\d-\d\d\t/.test(l)).length;
}

export function metaField(meta, k) {
    const m = new RegExp("\\t" + k + "=([^\\t]*)").exec(meta);
    return m ? m[1] : null;
}

export function freshness(meta, nowSec, days, cur) {
    if (!/^# coverage-map v1\t/.test(meta)) return { fresh: false, why: "not a coverage-map v1 header" };
    const built = +metaField(meta, "built"), set = metaField(meta, "srcset"), src = metaField(meta, "src");
    if (set === null) return src === cur.src ? { fresh: true, why: "older map, measured on this exact source tree" } : { fresh: false, why: "older map without srcset=, measured on another source tree (src " + src + ")" };
    const age = (nowSec - built) / 86400;
    if (!(age <= days)) return { fresh: false, why: "built " + age.toFixed(1) + " days ago (limit " + days + ")" };
    if (set !== cur.srcset) return { fresh: true, why: "built " + age.toFixed(1) + " days ago; source files were added or removed since, so files new to the map select by module" };
    return { fresh: true, why: "built " + age.toFixed(1) + " days ago on the same source file set" + (src === cur.src ? ", same contents" : ", contents edited since") };
}

function fresh(o) {
    const t = read(o.outAbs + "/map.tsv");
    if (t === null) { print("stale: no " + o.out + "/map.tsv"); sys.exit(1); }
    const r = freshness(t.split("\n")[0], Date.now() / 1000, o.days, { src: srcFingerprint(), srcset: srcSetFingerprint() });
    print((r.fresh ? "fresh: " : "stale: ") + o.out + "/map.tsv " + r.why);
    if (!r.fresh) sys.exit(1);
}

export function loadMap(text) {
    const byFile = new Map(), byFileX = new Map();
    let meta = "";
    for (const line of text.split("\n")) {
        if (!line) continue;
        if (line.startsWith("#")) { meta = line; continue; }
        const [f, s, k] = line.split("\t");
        if (!byFile.has(f)) byFile.set(f, new Set());
        byFile.get(f).add(s);
        if (k !== "s") {
            if (!byFileX.has(f)) byFileX.set(f, new Set());
            byFileX.get(f).add(s);
        }
    }
    return { byFile, byFileX, meta };
}

export function coversOf(text) {
    const lines = text.split("\n").slice(0, 3);
    for (const l of lines) {
        const m = /^\/\/\s*covers:\s*(.*)$/.exec(l);
        if (m) {
            const body = m[1].split(" -- ")[0];
            return body.split(/\s+/).filter((w) => w && w !== "integration" && w !== "blackbox" && w !== "example" && w !== "contract");
        }
    }
    return [];
}

export function moduleOf(file) {
    let m = /^src\/modules\/([a-z0-9]+)\//.exec(file);
    if (m) return m[1];
    m = /^src\/dyna-([a-z0-9]+)(?:-[a-z0-9-]+)?\.[ch]$/.exec(file);
    if (m && isDir("tests/" + m[1])) return m[1];
    return null;
}

function coversIndex(suites) {
    const idx = [];
    for (const s of suites) {
        const t = read(s);
        if (t !== null) idx.push([s, coversOf(t)]);
    }
    return idx;
}

export function selectSuites(changed, map, covers, allSuites, touched) {
    const why = new Map();
    const add = (s, r) => { if (!why.has(s)) why.set(s, r); };
    let fellBack = [];
    for (const f of changed) {
        const all = map.byFile.get(f), x = map.byFileX.get(f);
        const measured = touched ? all : x && x.size ? x : all;
        if (measured) for (const s of measured) add(s, (measured === x ? "measured " : "executes ") + f);
        for (const [s, cv] of covers) if (cv.includes("c:" + f)) add(s, "covers c:" + f);
        if (!measured) {
            const mod = moduleOf(f);
            fellBack.push(f);
            if (mod) {
                for (const s of allSuites) if (s.startsWith("tests/" + mod + "/")) add(s, "module tests/" + mod + "/ for " + f);
                for (const [s, cv] of covers) if (cv.some((c) => c === "dyna:" + mod || c.startsWith("dyna:" + mod + "."))) add(s, "module dyna:" + mod + " for " + f);
            } else {
                for (const s of allSuites) add(s, "no map entry and no module for " + f);
            }
        }
    }
    return { why, fellBack };
}

export function moduleFallback(f, covers, allSuites) {
    const mod = moduleOf(f);
    if (!mod) return allSuites.length;
    const set = new Set();
    for (const s of allSuites) if (s.startsWith("tests/" + mod + "/")) set.add(s);
    for (const [s, cv] of covers) if (cv.some((c) => c === "dyna:" + mod || c.startsWith("dyna:" + mod + "."))) set.add(s);
    return set.size;
}

function loadMapFile(o) {
    const t = read(o.outAbs + "/map.tsv");
    if (t === null) die("no " + o.out + "/map.tsv: run `tools/coverage-map.js all` first");
    const map = loadMap(t);
    const fp = /src=(\w+)/.exec(map.meta);
    if (fp && fp[1] !== srcFingerprint()) writeErr("coverage-map: note: sources changed since the map was measured (src fingerprint " + fp[1] + "); call paths added since are not in it, the covers floor is read live\n");
    return map;
}

export function exportRanges(json, root) {
    const d = JSON.parse(json);
    const pre = root.endsWith("/") ? root : root + "/";
    const out = [];
    for (const unit of d.data || []) for (const fn of unit.functions || []) {
        const f = (fn.filenames || [])[0];
        if (!f) continue;
        let lo = Infinity, hi = -Infinity;
        for (const r of fn.regions || []) if (r[5] === 0) { if (r[0] < lo) lo = r[0]; if (r[2] > hi) hi = r[2]; }
        if (lo !== Infinity) out.push({ name: fn.name.slice(fn.name.lastIndexOf(":") + 1), file: f.startsWith(pre) ? f.slice(pre.length) : f, start: lo, end: hi });
    }
    return out;
}

const GENERATED = new Set(["dynajs.d.ts"]);

function verifySplits(o, model, store) {
    const path = store.dir + "/verified.tsv";
    const seen = new Map((read(path) || "").split("\n").filter(Boolean).map((l) => { const [f, h, v] = l.split("\t"); return [f, [h, v]]; }));
    const files = [...new Set([...model.tus.values()].flatMap((t) => t.deps))].filter((f) => /\.(c|h|inc)$/.test(f)).sort();
    const due = [];
    for (const f of files) {
        const h = sha1Hex(read(f) || "").slice(0, 20), v = seen.get(f);
        if (!v || v[0] !== h) due.push([f, h]);
    }
    if (due.length) {
        const prof = o.outAbs + "/baseline.profdata", cov = llvmTool("llvm-cov");
        if (!exists(prof)) die("no " + o.out + "/baseline.profdata: run `run` first");
        const by = new Map();
        for (let i = 0; i < due.length; i += 60) {
            const r = run(cov, ["export", "-skip-expansions", "-instr-profile", prof, o.outAbs + "/dynajs", "-sources", ...due.slice(i, i + 60).map((x) => ROOT + "/" + x[0])], { maxBuffer: 1 << 30 });
            if (r.code !== 0) throw new Error("llvm-cov export: " + r.err.slice(0, 800));
            for (const x of exportRanges(r.out, ROOT)) { if (!by.has(x.file)) by.set(x.file, new Map()); by.get(x.file).set(x.name + ":" + x.start + ":" + x.end, x); }
        }
        for (const [f, h] of due) {
            const bad = verifyRanges(splitC(read(f) || ""), [...(by.get(f) || new Map()).values()]);
            if (bad) say("records: " + f + " is keyed whole: " + bad);
            seen.set(f, [h, bad ? "whole" : "ok"]);
        }
        mkdirp(store.dir);
        write(path, [...seen].map(([f, v]) => f + "\t" + v[0] + "\t" + v[1]).join("\n") + "\n");
    }
    return [...seen].filter(([, v]) => v[1] === "whole").map(([f]) => f).sort();
}

function recordModel(demoted) {
    const m = loadModel(ROOT, { demoted });
    if (m.stale) die("no record keys: " + m.stale);
    return m;
}

function adopt(o, suites) {
    const t0 = now();
    const store = loadRecords(o.records);
    let model = recordModel(store.demoted);
    store.demoted = verifySplits(o, model, store);
    model = recordModel(store.demoted);
    const status = new Map((read(o.outAbs + "/status.tsv") || "").split("\n").filter(Boolean).map((l) => { const x = l.split("\t"); return [x[0], x]; }));
    let kept = 0, whole = 0, none = 0, old = 0;
    const fp = measureFingerprint(), jm = jsModel(ROOT);
    for (const s of suites) {
        if (read(o.outAbs + "/fn/" + suiteId(s) + ".src") !== fp + " " + inputStamp(jm, s)) { old++; continue; }
        const st = status.get(s), text = read(o.outAbs + "/fn/" + suiteId(s) + ".txt");
        if (!st || st[1] !== "0" || st[3] === "0" || !text) { store.records.delete(s); none++; continue; }
        const names = text.split("\n").filter(Boolean), k = suiteKey(model, s, names);
        setRecord(store, s, k.key === null ? "-" : k.key, names);
        if (k.key === null) whole++;
        else kept++;
    }
    saveRecords(store);
    say(`records: ${kept} keyed, ${whole} keyed on the whole binary, ${none} without a record (failed or no profile), ${old} left alone (not measured on these sources and inputs), ${store.names.length} functions, in ${secs(t0)}`);
}

function keyStates(o, suites) {
    const store = loadRecords(o.records);
    if (!store.records.size) return null;
    const model = loadModel(ROOT, { demoted: store.demoted });
    if (model.stale) { writeErr("coverage-map: no record keys: " + model.stale + "\n"); return null; }
    return currentKeys(model, store, suites);
}

export function unknownPaths(files, present, tracked) {
    return files.filter((f) => !present(f) && !tracked(f));
}

export function unbuiltSources(files, deps, present) {
    return files.filter((f) => /^src\/.*\.(c|h|inc)$/.test(f) && present(f) && !deps.has(f));
}

export function dropCurrent(why, states) {
    for (const [s, k] of states) if (k.state === "ok" && !why.get(s).startsWith("beside ")) why.delete(s);
    return why;
}

const tracked = (f) => run("/usr/bin/git", ["ls-files", "--error-unmatch", "--", f]).code === 0 || run("/usr/bin/git", ["cat-file", "-e", "HEAD:" + f]).code === 0;

function keys(o) {
    const suites = o.rest.length ? o.rest : suiteList();
    const st = keyStates(o, suites);
    if (st === null) sys.exit(1);
    print(suites.map((s) => { const k = st.get(s); return s + "\t" + (k.key || "-") + "\t" + k.state; }).join("\n"));
}

function record(o) {
    if (!o.rest.length) die("record needs SUITE arguments");
    const suites = o.rest;
    for (const s of suites) sh("rm -f " + q(o.outAbs + "/fn/" + suiteId(s) + ".txt"));
    build({ ...o, rest: [] });
    runSuites(o);
    adopt(o, suites);
    buildMap(o);
}

function recordSelect(o, files, all, covers, store) {
    const model = loadModel(ROOT, { demoted: store.demoted, lenient: true });
    if (model.stale) { writeErr("coverage-map: no build records (" + model.stale + "); file-level map only\n"); return null; }
    const map = exists(o.outAbs + "/map.tsv") ? loadMapFile(o) : loadMap("");
    const cache = new Map();
    const inputs = (s) => { let x = cache.get(s); if (x === undefined) cache.set(s, x = new Set(inputsOf(model, s).files)); return x; };
    const readText = (p) => { const t = read(p); if (t !== null) return t; const r = run("/usr/bin/git", ["show", "HEAD:" + p]); return r.code === 0 ? r.out : null; };
    const ix = depIndex(model, store);
    const why = depSelect(ix, files, { suites: all, map, covers, inputs, readText, moduleOf, touched: o.touched, runnerFiles: RUNNER_FILES });
    if (o.deps) return why;
    const unbuilt = unbuiltSources(files, new Set(ix.byDep.keys()), exists);
    const behind = model.old !== null ? model.old : unbuilt.length ? "no object is built from " + unbuilt.join(" ") : null;
    if (behind === null) return dropCurrent(why, currentKeys(model, store, [...why.keys()]));
    writeErr("coverage-map: " + behind + "; suites with current keys are not dropped\n");
    return why;
}

function mapSelect(o, files, all, covers) {
    const map = o.fallback ? loadMap("") : loadMapFile(o);
    const { why, fellBack } = selectSuites(files, map, covers, all, o.touched);
    if (fellBack.length && !o.fallback) writeErr("coverage-map: no measured suites for " + fellBack.join(" ") + "; used the module-level fallback\n");
    return why;
}

function select(o) {
    if (!o.rest.length) die("select needs changed FILE arguments");
    const files = o.rest.filter((f) => !GENERATED.has(f));
    if (!files.length) return;
    const bad = unknownPaths(files, exists, tracked);
    if (bad.length) die("no such file: " + bad.join(" "));
    const all = suiteList();
    const covers = coversIndex(all);
    const store = o.fallback ? null : loadRecords(o.records);
    const why = (store !== null && store.records.size ? recordSelect(o, files, all, covers, store) : null) || mapSelect(o, files, all, covers);
    const out = [...why.keys()].filter((s) => all.includes(s)).sort();
    for (const s of out) print(o.why ? s + "\t" + why.get(s) : s);
}

function stats(o) {
    const map = loadMapFile(o);
    const all = suiteList();
    const covers = coversIndex(all);
    const rows = [];
    for (const f of [...map.byFile.keys()].filter((f) => f.startsWith("src/")).sort()) {
        const { why } = selectSuites([f], map, covers, all);
        rows.push([f, why.size, moduleFallback(f, covers, all), moduleOf(f) || "-"]);
    }
    const pct = (a, p) => { const s = [...a].sort((x, y) => x - y); return s[Math.min(s.length - 1, Math.floor(p * s.length))]; };
    const sel = rows.map((r) => r[1]), fb = rows.map((r) => r[2]);
    const modRows = rows.filter((r) => r[3] !== "-");
    say(`stats: ${rows.length} measured src files, ${all.length} suites`);
    print(`  one-file change, map+covers: median ${pct(sel, 0.5)}, p90 ${pct(sel, 0.9)}, max ${Math.max(...sel)} suites`);
    print(`  module-level fallback:       median ${pct(fb, 0.5)}, p90 ${pct(fb, 0.9)} suites (every suite = ${all.length} when the file has no module)`);
    if (modRows.length) print(`  files with a module (${modRows.length}): map+covers median ${pct(modRows.map((r) => r[1]), 0.5)} vs module fallback median ${pct(modRows.map((r) => r[2]), 0.5)}`);
    const show = ["src/libregexp.c", "src/modules/http/http-app-send.c", "src/core/csvx/csvx-col.c", "src/dyna-csv.c", "src/vm/interpreter.inc.c", "src/core/mmapds/mds-trie.c"];
    for (const f of show) { const r = rows.find((x) => x[0] === f); if (r) print(`  ${f}: ${r[1]} selected vs ${r[2]} module fallback`); }
    write(o.outAbs + "/stats.tsv", "file\tselected\tmodule_fallback\tmodule\n" + rows.map((r) => r.join("\t")).join("\n") + "\n");
}

function selftest() {
    const t0 = now();
    let fails = 0;
    const ok = (c, m) => { if (!c) { fails++; print("FAIL: " + m); } };
    ok(JSON.stringify(suiteHeader("// flags: --test-hooks\n// timeout: 300\n// covers: c:src/x.c\n")) === JSON.stringify({ flags: ["--test-hooks"], timeout: 300 }), "suiteHeader reads flags and timeout");
    ok(JSON.stringify(coversOf("// flags: --test-hooks\n// covers: integration c:src/a.c c:src/b.c -- why\n")) === JSON.stringify(["c:src/a.c", "c:src/b.c"]), "coversOf drops the kind word and the reason");
    ok(JSON.stringify(coversOf("// covers: dyna:csv.parse\n")) === JSON.stringify(["dyna:csv.parse"]), "coversOf keeps a d.ts symbol");
    ok(moduleOf("src/modules/http/http-app-send.c") === "http", "moduleOf a module source");
    ok(moduleOf("src/libregexp.c") === null, "moduleOf a core source is null");
    const cr = coverageRules(".obj/release/src/a.o: src/a.c\n\t@clang -O2 -MMD -MF $@.d -c -o $@ $<\nall: .obj/release/src/a.o\n", ".obj/cov");
    ok(cr.rules === 1 && cr.text.includes(".obj/cov/src/a.o: src/a.c") && cr.text.includes(COV_FLAGS + " -MMD") && !cr.text.includes(".obj/release"), "coverageRules rewrites paths and adds coverage flags");
    const cr2 = coverageRules(".obj/release/src/a.o: src/a.c\n\t@mkdir -p $(@D)\n\t@clang -O2 -I.obj  -MMD -MP -MF $@.d -c -o $@ $<\nall: .obj/release/src/a.o\n", ".obj/cov");
    ok(cr2.rules === 1 && cr2.text.includes("-I.obj " + COV_FLAGS + "  -MMD -MP -MF $@.d -c -o $@ $<"), "coverageRules handles the -MMD -MP rule format");
    const rs = rulesSelftest(exists(".obj/release/rules.mk") ? read(".obj/release/rules.mk") : null);
    for (const b of rs.bad) ok(false, "rules-mk: " + b);
    if (exists(".obj/release/rules.mk")) { const real = coverageRules(read(".obj/release/rules.mk"), ".obj/cov"); ok(real.rules >= 100 && real.text.split(COV_FLAGS).length - 1 === real.rules, "real rules.mk: coverageRules adds the flags to every one of " + real.rules + " compile rules"); }
    else print("note: no .obj/release/rules.mk; the real-file checks were skipped (run ./build.sh release)");
    const map = loadMap("# coverage-map v1\nsrc/a.c\ttests/x/test_a.js\nsrc/a.c\ttests/x/test_b.js\nsrc/b.c\ttests/y/test_c.js\n");
    const all = ["tests/x/test_a.js", "tests/x/test_b.js", "tests/y/test_c.js", "tests/y/test_d.js", "tests/http/test_h.js"];
    const covers = [["tests/y/test_d.js", ["c:src/a.c"]], ["tests/x/test_a.js", ["dyna:x.f"]], ["tests/y/test_c.js", ["dyna:http.App"]]];
    let r = selectSuites(["src/a.c"], map, covers, all);
    ok(JSON.stringify([...r.why.keys()].sort()) === JSON.stringify(["tests/x/test_a.js", "tests/x/test_b.js", "tests/y/test_d.js"]), "measured suites plus the covers floor");
    ok(r.why.get("tests/y/test_d.js") === "covers c:src/a.c" && r.fellBack.length === 0, "the floor names its reason");
    r = selectSuites(["src/modules/http/new.c"], map, covers, all);
    ok(JSON.stringify([...r.why.keys()].sort()) === JSON.stringify(["tests/http/test_h.js", "tests/y/test_c.js"]) && r.fellBack.length === 1, "an unmeasured module file falls back to its module");
    const m2 = loadMap("# v\nsrc/c.c\ttests/x/test_a.js\tx\nsrc/c.c\ttests/x/test_b.js\ts\nsrc/d.c\ttests/x/test_a.js\ts\nsrc/d.c\ttests/x/test_b.js\ts\n");
    r = selectSuites(["src/c.c"], m2, [], all);
    ok(JSON.stringify([...r.why.keys()]) === JSON.stringify(["tests/x/test_a.js"]), "only the suite that runs the file beyond startup");
    r = selectSuites(["src/c.c"], m2, [], all, true);
    ok(r.why.size === 2, "--touched takes every suite that runs the file");
    r = selectSuites(["src/d.c"], m2, [], all);
    ok(r.why.size === 2 && r.why.get("tests/x/test_a.js") === "executes src/d.c", "a startup-only file selects every suite that runs it");
    const mr = mapRows([["tests/x/test_a.js", [["src/a.c", 10], ["src/b.c", 3]]], ["tests/x/test_b.js", [["src/a.c", 4]]]], new Map([["src/a.c", 4], ["src/b.c", 3]]));
    ok(mr.pairs.join("|") === "src/a.c\ttests/x/test_a.js\tx|src/a.c\ttests/x/test_b.js\ts|src/b.c\ttests/x/test_a.js\ts" && mr.beyond === 1, "mapRows marks lines beyond the startup baseline, got " + JSON.stringify(mr.pairs));
    r = selectSuites(["src/unmapped-core.c"], map, covers, all);
    ok(r.why.size === all.length, "an unmeasured non-module file selects every suite");
    r = selectSuites(["src/a.c"], loadMap(""), covers, all);
    ok(r.why.size === all.length && r.fellBack.length === 1, "--fallback: a measured file without a module selects every suite");
    r = selectSuites(["src/modules/http/a.c"], loadMap(""), [["tests/x/test_b.js", ["c:src/modules/http/a.c"]], ...covers], all);
    ok(JSON.stringify([...r.why.keys()].sort()) === JSON.stringify(["tests/http/test_h.js", "tests/x/test_b.js", "tests/y/test_c.js"]), "--fallback: the covers floor plus the module level");
    ok(mergeRows("date\tpatch\n2026-11-28\ta\tgreen\n2026-11-01\tb\tgreen\nfree note\n") === 2 && mergeRows("") === 0, "merges= counts dated merges.tsv rows only");
    const hdr = (extra) => "# coverage-map v1\thead=h\tsrc=S1" + extra + "\tsuites=1";
    const cur = { src: "S2", srcset: "F1" };
    ok(freshness(hdr("\tsrcset=F1\tbuilt=1000"), 1000 + 86400, 14, cur).fresh, "fresh: same file set, contents edited, one day old");
    {
        const fr = freshness(hdr("\tsrcset=F0\tbuilt=1000"), 1000, 14, cur);
        ok(fr.fresh && /select by module/.test(fr.why), "fresh: a source file added or removed (new files fall back one by one), got " + JSON.stringify(fr));
    }
    ok(!freshness(hdr("\tsrcset=F0\tbuilt=1000"), 1000 + 15 * 86400, 14, cur).fresh, "stale: file set changed and older than --days");
    r = selectSuites(["src/a.c", "src/modules/http/new.c"], map, covers, all);
    ok(r.fellBack.join() === "src/modules/http/new.c" && r.why.has("tests/http/test_h.js") && [...r.why.values()].some((v) => /^(?:measured|executes) src\/a\.c/.test(v)), "a file new to the map falls back alone; a mapped file keeps its measured suites, got " + JSON.stringify([...r.why.keys()]));
    ok(!freshness(hdr("\tsrcset=F1\tbuilt=1000"), 1000 + 15 * 86400, 14, cur).fresh, "stale: older than --days");
    ok(!freshness(hdr(""), 0, 14, cur).fresh && freshness(hdr(""), 0, 14, { src: "S1", srcset: "x" }).fresh, "an older map without srcset= is fresh only on the same tree");
    ok(!freshness("# v\tsrc=S2", 0, 14, cur).fresh, "stale: not a v1 header");
    ok(metaField(hdr("\tsrcset=F1"), "srcset") === "F1" && metaField(hdr(""), "srcset") === null, "metaField reads one header field");

    splitSelftest(ok);
    manifestSelftest(ok);
    ok(unknownPaths(["a", "b", "c"], (f) => f === "a", (f) => f === "b").join() === "c", "unknownPaths: in the tree or tracked is known");
    ok(unbuiltSources(["src/a.c", "src/new.c", "src/gone.c", "tests/x.c", "src/m.d.ts"], new Set(["src/a.c"]), (f) => f !== "src/gone.c").join() === "src/new.c", "unbuiltSources: a present src file no object was built from");
    ok([...dropCurrent(new Map([["a", "executes x"], ["b", "beside y"], ["c", "executes x"]]), new Map([["a", { state: "ok" }], ["b", { state: "ok" }], ["c", { state: "stale" }]])).keys()].join() === "b,c", "dropCurrent: current keys go, except a fixture no key covers");
    {
        const tus = new Map(), defs = new Map(), undef = new Map(), data = new Map();
        const text = new Map([["src/core/x/x.h", "#define X 1\n"]]);
        const tu = (name, src, calls) => {
            tus.set(name, { src: "src/core/x/" + src + ".c", deps: ["src/core/x/" + src + ".c", "src/core/x/x.h"] });
            defs.set("api_" + src, [name]);
            undef.set(name, calls || []);
        };
        tu("a.o", "a"); tu("b.o", "b", ["api_n", "tab_a"]); tu("c.o", "c"); tu("n.o", "n", ["api_m"]); tu("m.o", "m");
        data.set("tab_a", "a.o"); defs.set("tab_a", ["a.o"]);
        for (const [n, body] of [["a", "int api_a(void) { return 1; }\n"], ["b", "int api_b(void) { return api_n() + tab_a[0]; }\nint other_b(void) { return 2; }\n"], ["c", "int api_c(void) { return 3; }\n"]]) text.set("src/core/x/" + n + ".c", body);
        defs.set("other_b", ["b.o"]);
        const byBase = new Map([...tus].map(([o, t]) => [t.src.slice(11), [o]]));
        const model = { tus, nm: { defs, undef, data }, objsFor: (p) => { const k = bareName(p); return k.tu !== null ? byBase.get(k.tu) || null : defs.get(k.name) || null; } };
        const names = ["a.c:gone", "api_a", "api_b", "other_b", "api_c"];
        const rec = (...ids) => ({ key: "k", ids: ids.map(String) });
        const store = { names, records: new Map([["tests/p/a.js", rec(1)], ["tests/p/b.js", rec(2)], ["tests/p/o.js", rec(3)], ["tests/p/g.js", rec(0)], ["tests/q/c.js", rec(4)]]) };
        const suites = [...store.records.keys(), "tests/p/new.js", "tests/r/new.js", "tests/http/h.js"];
        const reads = new Map([["tests/q/c.js", ["tests/q/c.js", "tests/lib/h.js", "tests/q/data"]]]);
        const dctx = (extra) => ({ suites, map: loadMap(""), covers: [["tests/r/new.js", ["c:src/core/x/c.c"]]], inputs: (s) => new Set(reads.get(s) || [s]), readText: (p) => text.get(p) ?? null, moduleOf: (f) => (f.startsWith("src/modules/http/") ? "http" : null), touched: false, runnerFiles: ["tools/run-suite.sh"], ...extra });
        const ix = depIndex(model, store);
        const pick = (f, extra) => [...depSelect(ix, [f], dctx(extra)).keys()].sort().join(" ");
        const is = (f, want, m, extra) => { const got = pick(f, extra); ok(got === want, "depSelect " + m + ": " + f + " -> " + got); };
        is("src/core/x/c.c", "tests/q/c.js tests/r/new.js", "own functions plus the covers floor");
        is("src/core/x/a.c", "tests/p/a.js tests/p/b.js tests/p/g.js tests/p/new.js", "static, removed static, data user, never measured in a selected dir");
        is("src/core/x/x.h", "tests/p/a.js tests/p/b.js tests/p/g.js tests/p/new.js tests/p/o.js tests/q/c.js", "a header runs every including object");
        is("src/core/x/n.c", "tests/p/b.js tests/p/new.js", "an unrecorded file selects the callers that name its symbol");
        is("src/core/x/m.c", "tests/p/b.js tests/p/new.js", "the caller closure goes through unrecorded objects");
        text.set("src/core/x/z.c", "int z(void) { return 0; }\n");
        is("src/core/x/z.c", "tests/p/a.js tests/p/b.js tests/p/g.js tests/p/new.js tests/p/o.js tests/q/c.js", "an unlinked file selects its directory");
        text.set("src/core/y/z.c", "int z(void) { return 0; }\n");
        ok(pick("src/core/y/z.c").split(" ").length === suites.length, "nothing known selects every suite");
        ok(pick("src/vm/new.c").split(" ").length === suites.length && pick("tools/run-suite.sh").split(" ").length === suites.length, "engine core and runner inputs select every suite");
        is("src/modules/http/new.c", "tests/http/h.js", "a new module file selects its module");
        is("src/modules/http/http.d.ts", "tests/http/h.js", "a d.ts selects its module");
        is("tests/lib/h.js", "tests/q/c.js", "an imported helper selects its importers");
        is("tests/q/data/f.bin", "tests/q/c.js", "a walked directory selects its walker");
        is("tests/q/loose.bin", "tests/q/c.js", "a fixture nobody names selects its directory");
        is("tests/p/o.js", "tests/p/o.js", "a changed suite selects itself");
        is("src/fuzz/f.c", "", "a fuzz harness no suite reads selects nothing");
        const rows = loadMap("# v\nsrc/core/x/a.c\ttests/p/a.js\ts\nsrc/core/x/a.c\ttests/p/g.js\tx\n");
        is("src/core/x/a.c", "tests/p/b.js tests/p/g.js tests/p/new.js", "a startup-only map row drops the suite, no row keeps it", { map: rows });
        const unrec = loadMap("# v\nsrc/core/x/a.c\ttests/w/u.js\tx\n");
        is("src/core/x/x.h", "tests/p/a.js tests/p/b.js tests/p/g.js tests/p/new.js tests/p/o.js tests/q/c.js tests/w/u.js", "a header takes unrecorded suites from the rows of the sources including it", { map: unrec, suites: [...suites, "tests/w/u.js"] });
        is("src/core/x/x.h", "tests/p/b.js tests/p/g.js tests/p/new.js tests/p/o.js tests/q/c.js", "a header takes the startup rows of the sources including it", { map: rows });
        is("src/core/x/a.c", "tests/p/a.js tests/p/b.js tests/p/g.js tests/p/new.js", "--touched keeps it", { map: rows, touched: true });
        const gone = loadMap("# v\nsrc/core/x/c.c\ttests/z/gone.js\tx\nsrc/core/x/c.c\ttests/q/c.js\ts\n");
        is("src/core/x/c.c", "tests/q/c.js tests/r/new.js", "a startup filter that would leave no runner keeps them all", { map: gone });
    }
    const dir = ROOT + "/.obj/cov-selftest";
    sh("[ -d " + q(dir) + " ] && find " + q(dir) + " -depth -delete");
    mkdirp(dir);
    write(dir + "/a.c", "int fa(int x) { return x * 2; }\n");
    write(dir + "/b.c", "int fb(int x) { return x + 1; }\n");
    write(dir + "/main.c", '#include <stdlib.h>\n#include <string.h>\nint fa(int); int fb(int);\nint main(int c, char** v) { return c > 1 && strcmp(v[1], "a") == 0 ? fa(1) - 2 : fb(1) - 2; }\n');
    must("/bin/bash", ["-c", `cd ${q(dir)} && clang ${COV_FLAGS} -O1 -o prog a.c b.c main.c`]);
    const profdata = llvmTool("llvm-profdata"), cov = llvmTool("llvm-cov");
    const files = {};
    for (const arg of ["a", "b"]) {
        must("/bin/bash", ["-c", `cd ${q(dir)} && LLVM_PROFILE_FILE=${arg}-%p.profraw ./prog ${arg}`]);
        must("/bin/bash", ["-c", `cd ${q(dir)} && ${q(profdata)} merge -sparse -o ${arg}.profdata ${arg}-*.profraw`]);
        const rep = must("/bin/bash", ["-c", `cd ${q(dir)} && ${q(cov)} export -summary-only -instr-profile ${arg}.profdata ./prog`]);
        files[arg] = covFiles(rep, dir).map((x) => x[0]);
    }
    ok(JSON.stringify(files.a) === JSON.stringify(["a.c", "main.c"]), "run 'a' executes a.c and main.c, got " + JSON.stringify(files.a));
    ok(JSON.stringify(files.b) === JSON.stringify(["b.c", "main.c"]), "run 'b' executes b.c and main.c, got " + JSON.stringify(files.b));
    {
        write(dir + "/f.c", "#include <signal.h>\n#include <unistd.h>\nint f1(int x)\n{\n  return x * 2;\n}\nint f2(int x)\n{\n  return x + 1;\n}\nint f3(int x)\n{\n  return x - 1;\n}\nint main(int c, char** v)\n{\n  (void)v;\n  int r = f1(c);\n  if (c > 2) kill(getpid(), 9);\n  if (c > 1) _exit(f2(c) - 3 + r - r);\n  return f3(c) - 0;\n}\n");
        must("/bin/bash", ["-c", `cd ${q(dir)} && clang ${COV_FLAGS} -O1 -o fprog f.c`]);
        const fnsOf = {};
        for (const [tag, args] of [["k", "x y"], ["e", "x"], ["n", ""]]) {
            sh(`cd ${q(dir)} && LLVM_PROFILE_FILE=${tag}-%c%p.profraw ./fprog ${args}`);
            must("/bin/bash", ["-c", `cd ${q(dir)} && ${q(profdata)} merge -sparse -o ${tag}.profdata ${tag}-*.profraw`]);
            fnsOf[tag] = must(profdata, ["show", "--covered", dir + "/" + tag + ".profdata"]).trim().split("\n").sort();
        }
        ok(fnsOf.k.join() === "f1,main", "a process killed by SIGKILL keeps its executed functions (continuous mode %c), got " + fnsOf.k);
        ok(fnsOf.e.join() === "f1,f2,main", "a process that _exit()s keeps its executed functions, got " + fnsOf.e);
        ok(fnsOf.n.join() === "f1,f3,main", "a normal exit, got " + fnsOf.n);
        const rg = exportRanges(must(cov, ["export", "-skip-expansions", "-instr-profile", dir + "/n.profdata", dir + "/fprog"]), dir);
        const f2 = rg.find((r) => r.name === "f2");
        ok(f2 && f2.file === "f.c" && f2.start === 8 && f2.end === 10, "export gives f2 the body lines 8-10 of f.c, got " + JSON.stringify(f2));
        ok(verifyRanges(splitC(read(dir + "/f.c")), rg.filter((r) => r.file === "f.c")) === null, "the splitter agrees with the compiler on f.c");
        keySelftest(ok, dir + "/keys");
        mkdirp(dir + "/stray");
        write(dir + "/s.c", "int main(void) { return 0; }\n");
        must("/bin/bash", ["-c", `cd ${q(dir)} && clang ${covFlags(dir + "/stray")} -o sprog s.c && /usr/bin/env -i ./sprog`]);
        ok(listDir(dir + "/stray").filter((n) => n.endsWith(".profraw")).length === 1, "a process without LLVM_PROFILE_FILE writes the stray directory");
        sh(`cd ${q(dir)} && LLVM_PROFILE_FILE=named.profraw ./sprog`);
        ok(exists(dir + "/named.profraw") && listDir(dir + "/stray").length === 1, "LLVM_PROFILE_FILE still wins over the stray default");
        write(dir + "/lw.js", `import { loadRecords, saveRecords, setRecord } from ${JSON.stringify(ROOT + "/tools/js/fnrec.js")};\nimport * as file from "dyna:file";\nimport * as sys from "dyna:sys";\nconst [d, name] = scriptArgs.slice(1);\nnew file.FileLock(d + "/lock", { retry: 600, retryMs: 20 }).withLock(() => { const s = loadRecords(d); sys.exec("/bin/sleep", ["0.5"]); setRecord(s, name, "k", [name]); saveRecords(s); });\n`);
        mkdirp(dir + "/rec");
        sh(`cd ${q(dir)} && ${q(ROOT + "/dynajs")} lw.js rec one & cd ${q(dir)} && ${q(ROOT + "/dynajs")} lw.js rec two; wait`);
        ok((read(dir + "/rec/records.tsv") || "").split("\n").filter(Boolean).length === 2, "two writers under the records lock keep both records");
    }
    const wtext = workerScript({ outAbs: "/X" }, "/p", "/c");
    ok(wtext.includes("export -summary-only") && wtext.includes("coverage-map.js\" covfiles") && wtext.includes("LLVM_PROFILE_FILE=\"$raw/%c%p.profraw\"") && wtext.includes("show --covered") && wtext.includes("DYNA_TEST_SERVICES_REQUIRED=1") && wtext.includes("RUN2_SLOT_DIR:-$ROOT/.agent-work/test-slots"), "the worker uses the same report filter, a continuous per-process profile, keeps covered functions, isolates DB suites");
    sh("[ -d " + q(dir) + " ] && find " + q(dir) + " -depth -delete");
    print(`coverage-map selftest: ${fails ? fails + " failed" : "all passed"} in ${secs(t0)}`);
    if (fails) sys.exit(1);
}

function covered(dir, out) {
    const raws = listDir(dir).filter((n) => n.endsWith(".profraw")).map((n) => dir + "/" + n);
    if (!raws.length) die("no profile in " + dir);
    const profdata = llvmTool("llvm-profdata");
    must(profdata, ["merge", "-sparse", "-o", dir + "/m.profdata", ...raws]);
    const names = [...new Set(must(profdata, ["show", "--covered", dir + "/m.profdata"], { maxBuffer: 1 << 28 }).split("\n").filter(Boolean))].sort();
    if (!names.length) die("no executed function in " + dir);
    write(out, names.join("\n") + "\n");
}

function ckeys() {
    const o = parseArgs([]);
    const store = loadRecords(o.records), demoted = new Set(store.demoted), cache = new Map();
    for (const line of readFdText(0).split("\n")) {
        if (!line) continue;
        const [target, manifest, names] = line.split("\t");
        print(target + "\t" + manifestKey(read(manifest), read(names), (p) => read(p), demoted, cache));
    }
}

export function locked(paths, fn) {
    if (!paths.length) return fn();
    return new file_.FileLock(paths[0], { retry: 216000, retryMs: 100 }).withLock(() => locked(paths.slice(1), fn));
}

function exclusive(o, fn) {
    mkdirp(o.outAbs);
    mkdirp(o.records);
    return locked([o.outAbs + "/record.lock", o.records + "/lock"], fn);
}

function main() {
    const [cmd, ...rest] = scriptArgs.slice(1);
    if (cmd === "selftest") return selftest();
    if (cmd === "covered") return covered(rest[0], rest[1]);
    if (cmd === "ckeys") return ckeys();
    if (cmd === "units") { for (const f of rest) for (const n of splitC(read(f) || "").units.keys()) print(n); return; }
    if (cmd === "covfiles") { for (const [f, n] of covFiles(readFdText(0), rest[0] || ROOT)) print(f + "\t" + n); return; }
    const o = parseArgs(rest);
    if (cmd === "build") build(o);
    else if (cmd === "run") exclusive(o, () => runSuites(o));
    else if (cmd === "map") buildMap(o);
    else if (cmd === "adopt") exclusive(o, () => adopt(o, o.rest.length ? o.rest : suiteList()));
    else if (cmd === "record") exclusive(o, () => record(o));
    else if (cmd === "keys") keys(o);
    else if (cmd === "all") exclusive(o, () => { const b = build(o); const r = runSuites(o); const m = buildMap(o); adopt(o, o.rest.length ? o.rest : suiteList()); say(`all: build ${b.toFixed(0)}s, corpus ${r.toFixed(0)}s, map ${m.files} files x ${m.suites} suites = ${m.pairs} pairs`); });
    else if (cmd === "select") select(o);
    else if (cmd === "stats") stats(o);
    else if (cmd === "fresh") fresh(o);
    else die("usage: build|run|map|adopt|record|keys|all|select|fresh|stats|selftest (see the header of tools/coverage-map.js)");
}
main();
