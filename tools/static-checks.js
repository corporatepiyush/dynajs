// tools/static-checks.js --only NAME,... | --list -- the static checks, run in parallel, each timed:
// the defect
// scanner and its selftest, the dod_scan selftest, the code graph (tools/codegraph selftest, src graph, every query rc 0), the no-comments and generated-file checks,
// every bench_*.js smoke-run
// at a tiny size (bench-smoke, so renamed options cannot rot them silently) with its selftest, and the hardening of
// ./dynajs (Mach-O: PIE, stack canary, fortify, PAC, BTI; ELF: RELRO+BIND_NOW, NX stack, canary, fortify).
// Logs land in .agent-work/static/<check>.log; exit status is the number of failed checks (capped at 1).
// Resumable: .agent-work/static/ledger.tsv (check, PASS|FAIL, key, secs, date) skips a check that passed on the same key
// Skips (tools/run-suite.sh --skips convention on each log): a whole-skipped check is SKIP (rerun next time, never a pass);
// skipped parts are counted (ledger column 6, recounted from the log for older rows). STATIC_LOGS=DIR relocates logs+ledger.
// (tests/lib/tree-hash.sh of src tools tests bench examples README.md dynajs.d.ts build.sh, plus the sha of ./dynajs and the defects baseline ref); --fresh or STATIC_FRESH=1 reruns all.
// STATIC_SELFTEST_CMD=<command> adds a check selftest-cmd running it (used by tests/runner-selftest).
import * as sys from "dyna:sys";
import * as file from "dyna:file";
import { Command } from "dyna:args";
import { monotonicNano } from "dyna:time";
import { readOrNull } from "../tests/lib/sysio.js";

const { Path } = file;
const SELF_PATH = new Path(scriptArgs[0]);
const ROOT = (SELF_PATH.isAbsolute ? SELF_PATH : Path.cwd().join(scriptArgs[0])).toString().replace(/\/tools\/static-checks\.js$/, "");
sys.chDir(ROOT);
const LOGS = sys.getEnv("STATIC_LOGS") || ".agent-work/static";
file.makeDir(new Path(LOGS), { recursive: true });

async function drain(pipe) {
    const parts = [];
    for await (const c of pipe) parts.push(c);
    const all = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    parts.reduce((o, p) => (all.set(p, o), o + p.length), 0);
    return new TextDecoder().decode(all);
}
async function sh(argv, env) {
    const p = new sys.Spawn(argv[0], argv.slice(1), { stdin: "ignore", ...(env ? { env, extendEnv: true } : {}) });
    const [out, err] = await Promise.all([drain(p.stdout), drain(p.stderr)]);
    const r = await p.wait();
    p.close();
    return { code: r.code ?? -1, out, err, all: out + err };
}
const ok = (pass, log) => ({ pass, log });
const cmd = (argv, env) => async () => { const r = await sh(argv, env); return ok(r.code === 0, r.all); };

const CHECKS = [
    ...(sys.getEnv("STATIC_SELFTEST_CMD") ? [{ name: "selftest-cmd", run: cmd(sys.getEnv("STATIC_SELFTEST_CMD").split(/\s+/).filter(Boolean)) }] : []),
    { name: "defects-selftest", run: cmd(["./dynajs", "tools/js/test_defects.js"]) },
    { name: "defects-scan", run: cmd(["./dynajs", "tools/js/defects.js", ".", "--gate", "D04,D05,D13,D21,D23,D24,D28,D32,D48,D49,D54", "--baseline-ref", "file:.agent-work/defects-baseline.ref.tsv"]) },
    { name: "sweep-selftest", run: cmd(["./dynajs", "tools/sweep.js", "--selftest"]) },
    { name: "fuzz-selftest", run: cmd(["./dynajs", "tools/fuzz.js", "--selftest"]) },
    { name: "dod_scan-selftest", run: cmd(["./dynajs", "tools/dod_scan.js", "selftest"]) },
    { name: "no-comments", run: cmd(["./dynajs", "tools/js/check-no-comments.js", "."]) },
    { name: "repo-rules-selftest", run: cmd(["./dynajs", "tools/repo-rules.js", "selftest"]) },
    { name: "repo-rules", run: cmd(["./dynajs", "tools/repo-rules.js", "check"]) },
    { name: "script-usage", run: cmd(["./dynajs", "tools/js/check-script-usage.js", "."]) },
    { name: "script-usage-selftest", run: cmd(["./dynajs", "tools/js/check-script-usage.js", "selftest"]) },
    { name: "dts-bundle", run: cmd(["./dynajs", "tools/dts.js", "check"]) },
    { name: "dts-bundle-selftest", run: cmd(["./dynajs", "tools/dts.js", "selftest"]) },
    { name: "dts-tsc", run: cmd(["./dynajs", "tools/dts-tsc.js"]) },
    { name: "error-identifiers", run: cmd(["./dynajs", "tools/js/check-error-identifiers.js", "./dynajs"]) },
    { name: "error-identifiers-selftest", run: cmd(["./dynajs", "tools/js/check-error-identifiers.js", "selftest"]) },
    { name: "generated-selftest", run: cmd(["./dynajs", "tools/js/check-generated.js", "selftest"]) },
    { name: "generated", run: cmd(["./dynajs", "tools/js/check-generated.js"]) },
    { name: "bench-smoke", run: cmd(["./dynajs", "tools/bench-smoke.js"]) },
    { name: "bench-smoke-selftest", run: cmd(["./dynajs", "tools/bench-smoke.js", "selftest"]) },
    { name: "readme-examples", run: cmd(["./dynajs", "tools/check-readme-examples.js", "README.md"]) },
    { name: "readme-examples-selftest", run: cmd(["./dynajs", "tools/check-readme-examples.js", "selftest"]) },
    { name: "android-smoke-selftest", run: cmd(["./dynajs", "tools/android/smoke.js", "selftest"]) },
    { name: "ios-smoke-selftest", run: cmd(["./dynajs", "tools/ios/smoke.js", "selftest"]) },
    { name: "core-purity", run: cmd(["bash", "tools/core-purity.sh"]) },
    { name: "ds-binding-purity", run: cmd(["./dynajs", "tools/js/check-ds-binding-purity.js", "."]) },
    { name: "harden", run: async () => { const g = await sh(["./dynajs", "tools/harden.js", "groups"]); if (g.code !== 0) return ok(false, g.all); return cmd(["./dynajs", "tools/harden.js", "check", ...g.out.split("\n").filter(Boolean).map((l) => l.split("\t")[0])])(); } },
    { name: "harden-selftest", run: cmd(["./dynajs", "tools/harden.js", "selftest"]) },
    { name: "hardening", run: async () => (sys.platform() === "darwin" ? machHardening() : elfHardening()) },
    { name: "cparse-selftest", run: cmd(["./dynajs", "tools/cparse-selftest.js", "--iters", "100"]) },
    { name: "codegraph", run: codeGraph },
];

async function codeGraph() {
    const flags = await sh(["bash", "-c", ". .obj/release/flags.env && printf '%s ' $CF"]);
    if (flags.code !== 0) return ok(false, `no .obj/release/flags.env: build first\n${flags.all}`);
    const dir = ".agent-work/codegraph", st = `${dir}/gate-selftest`, run = `${dir}/gate`, tool = "tools/codegraph/cg-graph.js";
    await sh(["rm", "-rf", st, run]);
    const a = await sh(["./dynajs", tool, "--selftest", "-o", st]);
    if (a.code !== 0) return ok(false, `selftest rc=${a.code}\n${a.all}`);
    const b = await sh(["./dynajs", tool, "-m", "run", "-o", run, "--cflags", flags.out.trim(), "src"]);
    const rows = (readOrNull(`${run}/results.tsv`) ?? "").split("\n").slice(1).filter(Boolean).map(l => l.split("\t"));
    const want = (readOrNull("tools/codegraph/cg-queries.tsv") ?? "").split("\n").slice(1).filter(Boolean).length;
    const bad = rows.filter(r => r[1] !== "0").map(r => r[0]);
    const pass = b.code === 0 && want > 0 && rows.length === want && bad.length === 0;
    return ok(pass, `${a.all}\n${b.all}\nqueries: ${rows.length} of ${want} ran, ${rows.length - bad.length} rc 0${bad.length ? `, failed: ${bad.join(" ")}` : ""}; results ${run}/results.tsv\n`);
}

async function machHardening() {
    const [h, u, d] = await Promise.all([sh(["otool", "-hv", "./dynajs"]), sh(["nm", "-u", "./dynajs"]), sh(["otool", "-tV", "./dynajs"])]);
    const chk = u.out.split("\n").filter(l => /_chk$/.test(l)).length;
    const pac = (d.out.match(/pacia(sp|z)?\b/g) || []).length;
    const bti = (d.out.match(/\bbti\b/g) || []).length;
    const pie = / PIE/.test(h.out), canary = u.out.includes("___stack_chk_fail");
    return ok(pie && canary && chk >= 1 && pac > 0 && bti > 0, `pie=${pie} canary=${canary} chk=${chk} pac=${pac} bti=${bti}`);
}

async function elfHardening() {
    const [l, d, s] = await Promise.all([sh(["readelf", "-lW", "./dynajs"]), sh(["readelf", "-dW", "./dynajs"]), sh(["readelf", "-sW", "--dyn-syms", "./dynajs"])]);
    const relro = l.out.includes("GNU_RELRO"), now = /BIND_NOW|FLAGS.*NOW/.test(d.out);
    const nx = !l.out.split("\n").some(x => x.includes("GNU_STACK") && x.includes("RWE"));
    const canary = s.out.includes("__stack_chk_fail");
    const fortify = s.out.split("\n").some(x => /__[a-z0-9]+_chk/.test(x) && !x.includes("__stack_chk"));
    return ok(relro && now && nx && canary && fortify, `relro=${relro} bind_now=${now} nx_stack=${nx} canary=${canary} fortify=${fortify}`);
}

const cli = new Command({ name: "static-checks", description: "run the static checks in parallel", options: [
    { name: "only", type: "string", placeholder: "names", description: "comma-separated checks to run" },
    { name: "list", description: "print the check names" },
    { name: "fresh", description: "ignore the ledger and rerun checks that already passed" },
] });
const parsed = cli.parse();
if (parsed.action === "help") { print(cli.help()); sys.exit(0); }
const opts = parsed.options;
if (opts.list) { for (const c of CHECKS) print(c.name); sys.exit(0); }
if (!opts.only || opts.only === "all") { print("static-checks: name the checks with --only NAME,... (--list shows them); there is no run-everything mode"); sys.exit(2); }
const want = new Set(opts.only.split(","));
if (want) for (const n of want) if (!CHECKS.some(c => c.name === n)) { print(`static-checks: unknown check ${n} (--list)`); sys.exit(2); }
const picked = CHECKS.filter(c => !want || want.has(c.name));

const t0 = monotonicNano();
const ts = () => new Date().toTimeString().slice(0, 8);
const DYNA_LOG = sys.getEnv("DYNA_LOG") || ".agent-work/test.log";
const dlog = (...f) => { const d = new Date(), p = (n, w = 2) => String(n).padStart(w, "0"); try { file.writeFile(DYNA_LOG, `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}.${p(d.getMilliseconds(), 3)}\tstatic\t` + f.join("\t") + "\n", { append: true }); } catch (e) {} };
const LEDGER = `${LOGS}/ledger.tsv`;
const fresh = opts.fresh || !!sys.getEnv("STATIC_FRESH");
const KEY = (await sh(["bash", "-c", "{ bash tests/lib/tree-hash.sh src tools tests bench examples README.md dynajs.d.ts build.sh; shasum ./dynajs .agent-work/defects-baseline.ref.tsv 2>/dev/null; } | shasum | cut -c1-16"])).out.trim();
const cached = new Map(fresh ? [] : (readOrNull(LEDGER) ?? "").split("\n").map(l => l.split("\t")).filter(r => r[1] === "PASS" && r[2] === KEY).map(r => [r[0], r[5]]));
const passed = new Set(cached.keys());
async function skipsOf(name) {
    const log = `${LOGS}/${name}.log`;
    if (readOrNull(log) === null) return null;
    const [n, whole] = (await sh(["bash", "tools/run-suite.sh", "--skips", log])).out.trim().split(" ").map(Number);
    return { n, whole: whole === 1 };
}
const partNote = (n) => n === null ? "  skip count unknown" : n ? `  ${n} skipped parts` : "";
print(`static-checks: key ${KEY}, ${picked.filter(c => passed.has(c.name)).length} of ${picked.length} already passed on it${fresh ? " (ignored: --fresh)" : ""}`);
const ledger = { puts: (s) => file.writeFile(LEDGER, s, { append: true }), flush: () => { } };
const done = new Map();
const results = [];
const start = (c) => {
    if (done.has(c.name)) return done.get(c.name);
    const dep = c.after && picked.some(p => p.name === c.after) ? start(picked.find(p => p.name === c.after)) : Promise.resolve({ pass: true });
    const p = dep.then(async (d) => {
        const s = monotonicNano();
        let r;
        if (passed.has(c.name)) {
            const col = cached.get(c.name);
            const n = col !== undefined && col !== "" ? Number(col) : ((await skipsOf(c.name))?.n ?? null);
            print(`${ts()} CACHE ${c.name.padEnd(24)}      -  (passed on key ${KEY})${partNote(n)}`); dlog("CACHE", c.name); results.push({ name: c.name, pass: true, whole: false, skips: n, secs: 0, log: "" }); return ok(true, "");
        }
        print(`${ts()} START ${c.name}`); dlog("START", c.name);
        if (!d.pass) r = ok(false, `skipped: ${c.after} failed`);
        else { try { r = await c.run(); } catch (e) { r = ok(false, String(e && e.stack || e)); } }
        const secs = Number(monotonicNano() - s) / 1e9;
        file.writeFile(new Path(`${LOGS}/${c.name}.log`), `== ${new Date().toISOString()} START ${c.name}\n${r.log}${r.log.endsWith("\n") ? "" : "\n"}`);
        const sk = await skipsOf(c.name);
        const whole = r.pass && !!sk?.whole;
        const status = !r.pass ? "FAIL" : whole ? "SKIP" : "PASS";
        results.push({ name: c.name, pass: r.pass, whole, skips: sk?.n ?? null, secs, log: r.log });
        file.writeFile(new Path(`${LOGS}/${c.name}.log`), `== ${new Date().toISOString()} END ${c.name} ${status} ${secs.toFixed(1)}s\n`, { append: true });
        dlog("END", c.name, status, secs.toFixed(1) + "s");
        ledger.puts([c.name, status, KEY, secs.toFixed(1), new Date().toISOString(), sk?.n ?? ""].join("\t") + "\n"); ledger.flush();
        print(`${ts()} ${status}  ${c.name.padEnd(24)} ${secs.toFixed(1).padStart(6)}s${status === "PASS" ? partNote(sk?.n ?? null) : ""}`);
        if (!r.pass) for (const l of r.log.trimEnd().split("\n").slice(-8)) print("      " + l);
        return r;
    });
    done.set(c.name, p);
    return p;
};
await Promise.all(picked.map(start));
const failed = results.filter(r => !r.pass).length;
const whole = results.filter(r => r.whole);
const parts = results.filter(r => r.pass && !r.whole && r.skips > 0);
const unknown = results.filter(r => r.pass && r.skips === null).length;
for (const r of whole) print(`  SKIP whole  ${r.name}`);
const skipNote = (whole.length ? `, ${whole.length} SKIPPED (not passes)` : "") + (failed ? `, ${failed} failed` : "")
    + (parts.length ? `, ${parts.reduce((a, r) => a + r.skips, 0)} skipped parts in ${parts.length} passed` : "") + (unknown ? `, ${unknown} with skip count unknown` : "");
print(`${ts()} static-checks: ${results.length - failed - whole.length}/${results.length} passed${skipNote} in ${(Number(monotonicNano() - t0) / 1e9).toFixed(1)}s wall; logs in ${LOGS}/`);
sys.exit(failed ? 1 : 0);
