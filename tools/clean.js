// clean.js -- lists (default) or removes (--apply) what builds, tests and agents leave behind. Never touches a tracked file.
//   ./dynajs tools/clean.js              dry run: every candidate with its size, nothing is removed
//   ./dynajs tools/clean.js --apply      remove the candidates
//   ./dynajs tools/clean.js --build      also include the build outputs (.obj*, dynajs, libdynajs.a): the next build is a full one and every ledger keyed on the binary goes stale
// Categories: stray (.DS_Store, __pycache__, coverage and profile files, core dumps, editor leftovers, one-off files in the repo root),
// scratch (.agent-work/gcc-mac, rt, batch leftovers, .obj/analyzer), merged (.agent-work/work-NAME once merges.tsv names NAME).
import * as sys from "dyna:sys";
import * as file from "dyna:file";

const A = scriptArgs.slice(1);
const APPLY = A.includes("--apply"), BUILD = A.includes("--build");
if (A.includes("--help") || A.some((a) => !["--apply", "--build", "--help"].includes(a))) {
    print("usage: ./dynajs tools/clean.js [--apply] [--build]");
    sys.exit(A.includes("--help") ? 0 : 2);
}
const ROOT = sys.cwd();
if (!file.exists("VERSION") || !file.exists("build.sh") || !file.exists(".git")) {
    print("clean: run from the repository root");
    sys.exit(2);
}

const run = (cmd, args) => sys.exec(cmd, args, { encoding: "utf8" });
const tracked = (p) => String(run("git", ["ls-files", "--", p]).stdout).trim() !== "";
const kb = (p) => Number(String(run("du", ["-sk", "--", p]).stdout).split(/\s/)[0]) || 0;
const human = (k) => (k >= 1048576 ? (k / 1048576).toFixed(1) + " GB" : k >= 1024 ? (k / 1024).toFixed(1) + " MB" : k + " KB");

const PROTECTED = [".git", ".agent-work/ISSUES.md", ".agent-work/merges.tsv", ".agent-work/bugs.tsv", ".agent-work/test.log",
    ".agent-work/push-summary.txt", ".agent-work/PERF-PLAYBOOK.md", ".agent-work/manual-run", ".agent-work/static",
    ".agent-work/fuzz", ".agent-work/reports-archive", ".agent-work/test-slots", ".agent-work/gate", "README.md", "CLAUDE.md"];

const found = [];
const add = (cat, path, why) => {
    if (found.some((f) => f.path === path)) return;
    try { file.lstat(path); } catch (e) { return; }
    found.push({ cat, path, why });
};

const SKIP = [".git", ".obj", ".obj-san", ".obj-gcc", ".obj-fuzz", ".obj-fuzz-nc", ".obj-tsan", ".obj-dts-tsc", ".agent-work", "third_party", "test262", "node_modules"];
const pruneArgs = SKIP.flatMap((n, i) => (i ? ["-o", "-name", n] : ["-name", n]));
const names = [".DS_Store", "__pycache__", "*.gcno", "*.gcda", "*.dSYM", "*.profraw", "*.profdata", "core.[0-9]*", "*.orig", "*.rej", "*.swp", "*~"];
const nameArgs = names.flatMap((n, i) => (i ? ["-o", "-name", n] : ["-name", n]));
const f = run("find", [".", "(", ...pruneArgs, ")", "-prune", "-o", "(", ...nameArgs, ")", "-print"]);
for (const line of String(f.stdout).split("\n")) if (line) add("stray", line.replace(/^\.\//, ""), "build or tool leftover");

for (const n of ["e.gcno", "tmp", "tmp_audit", "scratch", "progress.log", "microbench-new.txt", "pgo-data", "pgo.profdata", "test-tls",
    "test-aio-tls", "run-test262", "docker/.dbg.sh", "libdynajs-nat.fuzz.a", "tests/bjson.so", "examples/hello", "examples/hello_module",
    "examples/test_fib"]) add("stray", n, "one-off output");
if (file.exists("heartbeat") && file.stat("heartbeat").size === 0) add("stray", "heartbeat", "empty one-off file");
const poolBusy = String(run("pgrep", ["-f", "run-tests-parallel|run-suite|run2.sh"]).stdout).trim() !== "";
if (poolBusy) print("skip: .prepush (a test run is active)");
else add("stray", ".prepush", "test pool slots and old gate logs");
for (const e of file.readDir(".")) if (e.isFile && /^fuzz_[a-z0-9_]+$/.test(e.name)) add("stray", e.name, "fuzz binary in the repo root (they build into .obj-fuzz/bin)");

for (const n of ["gcc-mac", "gcc-an", "clang-rel", "rt", "xtools"]) add("scratch", ".agent-work/" + n, "regenerable scratch");
if (file.exists(".agent-work/batch")) {
    for (const e of file.readDir(".agent-work/batch")) if (/\.(new|good|bak)$/.test(e.name) || e.name === "gccprobe") add("scratch", ".agent-work/batch/" + e.name, "script scratch");
}
add("scratch", ".obj/analyzer", "gcc-analyzer.sh output");

const mergedNames = new Set();
if (file.exists(".agent-work/merges.tsv")) {
    for (const line of file.readFile(".agent-work/merges.tsv").split("\n")) {
        for (const piece of (line.split("\t")[1] || "").toLowerCase().split(/[+,]/)) mergedNames.add(piece.trim().replace(/\.patch$/, ""));
    }
}
const kept = [];
for (const e of file.readDir(".agent-work")) {
    const m = /^work-(.+)$/.exec(e.name);
    if (!e.isDir || !m) continue;
    if (mergedNames.has(m[1].toLowerCase())) add("merged", ".agent-work/" + e.name, "merges.tsv has a row for " + m[1]);
    else kept.push(e.name);
}

if (BUILD) for (const n of [".obj", ".obj-san", ".obj-gcc", ".obj-fuzz", ".obj-fuzz-nc", ".obj-tsan", ".obj-dts-tsc", "dynajs", "libdynajs.a"]) add("build", n, "build output");

const norm = (p) => p.replace(/^\.\//, "");
const safe = found.filter((c) => {
    const p = norm(c.path);
    if (p.startsWith("/") || p.split("/").includes("..")) return false;
    if (PROTECTED.some((x) => p === x || p.startsWith(x + "/") || x.startsWith(p + "/"))) return false;
    return !tracked(p);
});
for (const c of found) if (!safe.includes(c)) print("skip (tracked or protected): " + c.path);

let total = 0;
for (const c of safe) { c.kb = kb(c.path); total += c.kb; }
safe.sort((a, b) => a.cat.localeCompare(b.cat) || b.kb - a.kb);
const groups = new Map();
for (const c of safe) {
    const base = c.path.split("/").pop();
    if (base !== "__pycache__" && base !== ".DS_Store") { print(c.cat.padEnd(8) + human(c.kb).padStart(10) + "  " + c.path + "  (" + c.why + ")"); continue; }
    const g = groups.get(base) || { n: 0, kb: 0 };
    g.n++; g.kb += c.kb; groups.set(base, g);
}
for (const [base, g] of groups) print("stray".padEnd(8) + human(g.kb).padStart(10) + "  " + g.n + " x " + base + "  (anywhere outside the build and vendor directories)");
print("candidates: " + safe.length + ", " + human(total));
if (kept.length) print("kept (not named in merges.tsv, may hold unmerged work): " + kept.join(", "));

const old = [];
const cutoff = Date.now() - 7 * 86400000;
for (const e of file.readDir(".agent-work")) {
    if (!e.isDir || /^work-/.test(e.name)) continue;
    const p = ".agent-work/" + e.name;
    if (PROTECTED.includes(p) || safe.some((c) => c.path === p)) continue;
    const st = file.stat(p);
    if ((st.mtimeMs ?? 0) && st.mtimeMs < cutoff) old.push(e.name);
}
if (old.length) print("older than 7 days, not touched (review by hand): " + old.join(", "));
for (const n of ["tests/agent", "tests/corpus", "src/fuzz", "bench"]) {
    if (!file.exists(n)) continue;
    const ign = String(run("git", ["ls-files", "-o", "-i", "--exclude-standard", "--", n]).stdout).split("\n").filter(Boolean).length;
    if (ign) print("review only, never removed: " + n + " holds " + ign + " ignored files (" + human(kb(n)) + " in all): agent experiments, fuzz corpora or fetched test data");
}

if (!APPLY) {
    print("dry run: nothing removed. Pass --apply to remove the candidates above.");
    sys.exit(0);
}
let freed = 0, failed = 0;
for (const c of safe) {
    try { file.removeAll(c.path); freed += c.kb; } catch (e) { failed++; print("FAILED " + c.path + ": " + (e.message || e)); }
}
print("removed " + (safe.length - failed) + " of " + safe.length + ", freed about " + human(freed));
sys.exit(failed ? 1 : 0);
