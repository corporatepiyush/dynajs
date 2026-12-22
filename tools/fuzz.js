// tools/fuzz.js [--secs N] --only a,b [--jobs J] [--build] [--fresh] -- runs the libFuzzer targets in .obj-fuzz/bin,
// J at a time (default: CPU count), each with its own corpus .agent-work/fuzz/corpus/<t> and log .agent-work/fuzz/logs/<t>.log.
// Resumable: .agent-work/fuzz/ledger.tsv (date, target, secs, rc, cov, ft, corp, execs, exec/s, rss, crash, why, key) skips a target
// whose last row is clean for the same key (sha of the target binary + budget + SAN_ENV, the full-strength sanitizer options, + the LSan suppressions file); --fresh or FUZZ_FRESH=1 reruns all.
// Rebuilds (./build.sh fuzz) when tests/lib/tree-hash.sh of src differs from .obj-fuzz/tree.stamp, so stale binaries never count as cached.
// LSan needs symbolized stacks to match tests/asan_suppressions.txt: only darwin's default symbolizer (atos) names libdyld
// frames (llvm-symbolizer cannot). A symbolizer warning alone is a note, never a CRASH: a run is a CRASH only on an ASan/UBSan/libFuzzer
// ERROR, deadly signal, timeout, OOM, non-zero exit, or a leak with a frame in our code; a leak made only of sanitizer/system frames is WARN
// (not cached as clean). --selftest checks the classifier on planted logs.
import * as sys from "dyna:sys";
import { exec } from "dyna:sys";
import * as file from "dyna:file";
import { readOrNull } from "../tests/lib/sysio.js";

const args = scriptArgs.slice(1);
const opt = (k, d) => {
    const i = args.indexOf(k);
    return i >= 0 && i + 1 < args.length ? args[i + 1] : d;
};
const secs = +(opt("--secs", sys.getEnv("FUZZ_SECS") ?? "20"));
const only = opt("--only", "").split(",").filter(Boolean);
if (!args.includes("--selftest") && (!only.length || only.includes("all"))) { console.error("fuzz: name the targets with --only a,b; there is no run-everything mode"); sys.exit(2); }
const fresh = args.includes("--fresh") || !!sys.getEnv("FUZZ_FRESH");
const bin = ".obj-fuzz/bin";
const work = ".agent-work/fuzz";
const sh = (c) => exec("bash", ["-c", c], { maxBuffer: 256 << 20 });
const ncpu = +String(sh("sysctl -n hw.ncpu 2>/dev/null || nproc").stdout).trim() || 4;
const jobs = Math.max(1, +(opt("--jobs", sys.getEnv("FUZZ_JOBS") ?? String(ncpu))));
const ts = () => new Date().toTimeString().slice(0, 8);
const DYNA_LOG = sys.getEnv("DYNA_LOG") || ".agent-work/test.log";
const dlog = (...f) => { const d = new Date(), p = (n, w = 2) => String(n).padStart(w, "0"); try { file.writeFile(DYNA_LOG, `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}.${p(d.getMilliseconds(), 3)}\tfuzz\t` + f.join("\t") + "\n", { append: true }); } catch (e) {} };
const LIMITS = { default: { rss: 2048, malloc: 64 }, fuzz_dataframe: { rss: 2048, malloc: 256 }, fuzz_parsers: { rss: 2048, malloc: 256 }, fuzz_lineedit: { rss: 4096, malloc: 64 } };

const SYM_WARN = /WARNING: (?:Can't read from symbolizer|atos failed|Failed to use and restart external symbolizer)/;
const FATAL = /(ERROR: (?!LeakSanitizer)[A-Za-z][^\n]{0,90}|runtime error: [^\n]{0,90}|deadly signal|out-of-memory[^\n]{0,40})/;
const PROJECT_FRAME = /^\s+#\d+ 0x[0-9a-f]+ in [^\n]*(?:\.(?:c|h):\d+|\(fuzz_\w+:)/m;
// crash 1: a sanitizer/libFuzzer ERROR, deadly signal, timeout, OOM, non-zero exit, or a leak with a frame in our code.
// crash 2 (WARN): a leak whose frames are all sanitizer/system (not cached as clean: the target stopped early).
// A symbolizer warning alone is a note: the run is judged by its ERROR lines and exit code.
function classify(txt, rc) {
    const notes = SYM_WARN.test(txt) ? ["symbolizer warning"] : [];
    const fatal = txt.match(FATAL);
    if (fatal) return { crash: 1, why: fatal[1], notes };
    const lk = txt.indexOf("ERROR: LeakSanitizer");
    if (lk >= 0) {
        const end = txt.indexOf("SUMMARY:", lk);
        const rep = txt.slice(lk, end < 0 ? txt.length : end);
        return PROJECT_FRAME.test(rep) ? { crash: 1, why: "LeakSanitizer: leak with a project frame", notes } : { crash: 2, why: "sanitizer-internal leak", notes };
    }
    if (rc !== 0) return { crash: 1, why: "exit " + rc, notes };
    return { crash: 0, why: "", notes };
}
if (args.includes("--selftest")) {
    const symWarn = "Done 333371 runs in 21 second(s)\n==17951==WARNING: Can't read from symbolizer at fd 3\n==17951==WARNING: atos failed to symbolize address \"0x104face98\"\n";
    const asan = "==1==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x1\nREAD of size 8\n    #0 0x1 in js_tc_op_make_var_ref_ref tailcall.inc.c:3601\n";
    const leakSys = "==2==ERROR: LeakSanitizer: detected memory leaks\n\nDirect leak of 998 byte(s) in 1 object(s) allocated from:\n    #0 0x1 in realloc+0x78 (libclang_rt.asan_osx_dynamic.dylib:arm64+0x555f0)\n    #8 0x2 in __cxa_demangle+0x4e4 (libc++abi.dylib:arm64e+0x3b80)\n    #10 0x3 in __sanitizer::DlAddrSymbolizer::SymbolizePC(unsigned long, __sanitizer::SymbolizedStack*)+0x58 (libclang_rt.asan_osx_dynamic.dylib:arm64+0x8631c)\n    #16 0x4 in fuzzer::Fuzzer::TryDetectingAMemoryLeak(unsigned char const*, unsigned long, bool) FuzzerLoop.cpp:712\n\nSUMMARY: AddressSanitizer: 998 byte(s) leaked in 1 allocation(s).\n";
    const leakOurs = "==3==ERROR: LeakSanitizer: detected memory leaks\n\nDirect leak of 16 byte(s) in 1 object(s) allocated from:\n    #0 0x1 in malloc+0x78 (libclang_rt.asan_osx_dynamic.dylib:arm64+0x555f0)\n    #1 0x2 in js_malloc dynajs.c:88\n    #2 0x3 in LLVMFuzzerTestOneInput fuzz_x.c:12\n\nSUMMARY: AddressSanitizer: 16 byte(s) leaked in 1 allocation(s).\n";
    const leakUnsym = "==4==ERROR: LeakSanitizer: detected memory leaks\n    #0 0x1 in malloc+0x78 (libclang_rt.asan_osx_dynamic.dylib:arm64+0x555f0)\n    #1 0x2 in foo+0x10 (fuzz_mailk:arm64+0x1234)\n\nSUMMARY: AddressSanitizer: 1 byte(s) leaked in 1 allocation(s).\n";
    const cases = [
        ["symbolizer warning only, rc 0", symWarn, 0, 0],
        ["symbolizer warning, abort rc 134 after Done and no ERROR", symWarn, 134, 1],
        ["real ASan error with symbolizer warning", symWarn + asan, 1, 1],
        ["real ASan error", asan, 1, 1],
        ["UBSan runtime error", "src/x.c:5:3: runtime error: signed integer overflow\n", 0, 1],
        ["libFuzzer timeout", "==5== ERROR: libFuzzer: timeout after 10 seconds\n", 77, 1],
        ["libFuzzer deadly signal", "==5== ERROR: libFuzzer: deadly signal\n", 77, 1],
        ["out of memory", "==5== ERROR: libFuzzer: out-of-memory (used: 3000Mb; limit: 2048Mb)\n", 71, 1],
        ["leak with only sanitizer frames", leakSys, 1, 2],
        ["leak with a project frame", leakOurs, 1, 1],
        ["leak with an unsymbolized project binary frame", leakUnsym, 1, 1],
        ["clean run", "Done 5 runs in 1 second(s)\n", 0, 0],
    ];
    let failed = 0;
    for (const [name, txt, rc, want] of cases) {
        const got = classify(txt, rc).crash;
        if (got !== want) failed++;
        print(`${got === want ? "ok  " : "FAIL"} ${name}: crash=${got} want ${want}`);
    }
    if (!classify(symWarn, 0).notes.length) { failed++; print("FAIL symbolizer warning not noted"); }
    print(failed ? `fuzz selftest: ${failed} FAILED` : `fuzz selftest: ${cases.length} cases ok`);
    sys.exit(failed ? 1 : 0);
}

const srcKey = String(sh("bash tests/lib/tree-hash.sh src build.sh").stdout).trim();
const stamp = readOrNull(".obj-fuzz/tree.stamp")?.trim();
if (stamp !== srcKey) print(`fuzz: sources changed since the last fuzz build (${stamp ?? "none"} -> ${srcKey}): rebuilding`);
if (args.includes("--build") || stamp !== srcKey || sh(`ls ${bin}`).code !== 0) {
    const t = Date.now();
    const b = sh("set -o pipefail; ./build.sh fuzz 2>&1 | grep -v '^  CC'");
    print(String(b.stdout).trim().split("\n").filter((l) => l.startsWith("build:")).join("\n"), `(${((Date.now() - t) / 1000).toFixed(0)}s)`);
    if (b.code === 0) { file.writeFile(".obj-fuzz/tree.stamp", srcKey + "\n"); }
}

const names = String(sh(`ls ${bin} 2>/dev/null`).stdout).trim().split("\n").filter((n) => n && (!only.length || only.some((o) => n.includes(o))));
sh(`mkdir -p ${work}/corpus ${work}/artifacts ${work}/logs`);
const LEDGER = `${work}/ledger.tsv`;
const SAN_ENV = `ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 LSAN_OPTIONS=suppressions=tests/asan_suppressions.txt UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`;
const SUPP = String(sh("shasum tests/asan_suppressions.txt | cut -c1-12").stdout).trim();
const keyOf = (n) => String(sh(`shasum ${bin}/${n} | cut -c1-16`).stdout).trim() + `/${secs}/${SAN_ENV}/${SUPP}`;
const last = new Map();
for (const l of (readOrNull(LEDGER) ?? "").split("\n")) { const r = l.split("\t"); if (r.length >= 13) last.set(r[1], r); }
const todo = [], rows = [];
for (const n of names) {
    const key = keyOf(n), r = last.get(n);
    if (!fresh && r && r[12] === key && r[10] === "0") print(`${ts()} ${n.padEnd(26)} CACHE clean on key ${key} (--fresh reruns)`);
    else todo.push({ n, key });
}
print(`fuzz: ${names.length} targets, ${names.length - todo.length} cached, ${todo.length} to run, ${jobs} at a time, ${secs}s budget each`);

async function drain(pipe) {
    for await (const c of pipe) void c;
}
async function runOne({ n, key }) {
    const short = n.replace(/^fuzz_/, "");
    const corpus = `${work}/corpus/${n}`;
    const seeds = sh(`ls -d src/fuzz/corpus_${short} 2>/dev/null`).stdout.trim();
    const dict = sh(`ls src/fuzz/${n}.dict 2>/dev/null || ls src/fuzz/fuzz.dict 2>/dev/null`).stdout.trim().split("\n")[0];
    sh(`mkdir -p ${corpus}`);
    const log = `${work}/logs/${n}.log`;
    const lim = { ...LIMITS.default, ...(LIMITS[n] ?? {}) };
    const cmd = [`${bin}/${n}`, `-max_total_time=${secs}`, "-timeout=10", `-rss_limit_mb=${lim.rss}`, `-malloc_limit_mb=${lim.malloc}`, "-print_final_stats=1",
        `-artifact_prefix=${work}/artifacts/${n}-`, ...(dict ? [`-dict=${dict}`] : []), corpus, ...(seeds ? [seeds] : [])];
    print(`${ts()} START ${n}`); dlog("START", n);
    const t = Date.now();
    const p = new sys.Spawn("bash", ["-c", `${SAN_ENV} ${cmd.join(" ")} > ${log} 2>&1`], { stdin: "ignore" });
    await Promise.all([drain(p.stdout), drain(p.stderr)]);
    const rc = (await p.wait()).code ?? -1;
    p.close();
    const txt = readOrNull(log) ?? "";
    const lastLine = txt.split("\n").filter((l) => /^#\d+/.test(l)).pop() ?? "";
    const num = (re, s = lastLine) => +((s.match(re) ?? [])[1] ?? 0);
    const { crash, why, notes } = classify(txt, rc);
    const row = { n, secs: ((Date.now() - t) / 1000).toFixed(0), rc, cov: num(/cov: (\d+)/), ft: num(/ft: (\d+)/), corp: num(/corp: (\d+)/),
        execs: num(/stat::number_of_executed_units: (\d+)/, txt), eps: num(/exec\/s: (\d+)/), rss: num(/stat::peak_rss_mb: (\d+)/, txt), crash, why, notes };
    rows.push(row);
    dlog("END", n, row.crash === 1 ? "CRASH " + row.why : row.crash === 2 ? "WARN " + row.why : "PASS", row.secs + "s", `cov ${row.cov} exec/s ${row.eps}`);
    print(`${ts()} ${n.padEnd(26)} ${row.crash === 1 ? "CRASH" : row.crash === 2 ? "WARN " : "ok   "} cov ${String(row.cov).padStart(6)} ft ${String(row.ft).padStart(6)} corp ${String(row.corp).padStart(5)} exec/s ${String(row.eps).padStart(7)} rss ${String(row.rss).padStart(5)}MB ${row.secs}s ${row.why}${row.notes.length ? " [" + row.notes.join(", ") + "]" : ""}`);
    file.writeFile(LEDGER, [new Date().toISOString(), n, secs, rc, row.cov, row.ft, row.corp, row.execs, row.eps, row.rss, row.crash, row.why.replace(/\t/g, " "), key].join("\t") + "\n", { append: true });
}

const T0 = Date.now();
let next = 0;
await Promise.all(Array.from({ length: Math.min(jobs, todo.length) }, async () => { while (next < todo.length) await runOne(todo[next++]); }));
const bad = rows.filter((r) => r.crash === 1), warned = rows.filter((r) => r.crash === 2);
print(`${ts()} fuzz: ${rows.length} run, ${names.length - todo.length} cached, ${bad.length} crashed, ${warned.length} WARN (sanitizer-internal leak, rerun next time), ${secs}s budget each, ${jobs} jobs, ${((Date.now() - T0) / 1000).toFixed(0)}s wall; logs ${work}/logs, reproducers ${work}/artifacts`);
sys.exit(bad.length ? 1 : 0);
