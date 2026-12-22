// covers: integration c:tools/coverage-map.js c:tools/js/fnkey.js c:tools/js/fnrec.js -- selector and keys are one pipeline
// timeout: 180
// tools/coverage-map.js selects the suites a change affects; a selector or key that misses a suite lets a red change
// through. The selftest drives the real pipeline on C fixtures (clang coverage, SIGKILLed and _exit()ing processes keep
// their executed functions) and plants one edit per input kind: only the keys of suites that execute it may move.
import { args, cwd, exec, which } from "dyna:sys";
import { suite } from "../lib/kit.js";
import { timeScale } from "../lib/perf.js";

const BIN = args()[0].startsWith("/") ? args()[0] : cwd() + "/" + args()[0];
const t = suite("tool_coverage_map");

t.test("selftest passes", (a) => {
    if (!which("clang")) { a.skip("no clang"); }
    const r = exec(BIN, [cwd() + "/tools/coverage-map.js", "selftest"], { cwd: cwd(), timeoutMs: 150000 * timeScale });
    const out = String(r.stdout) + String(r.stderr);
    a.eq(r.code, 0, out.slice(-2000));
    a.ok(/coverage-map selftest: all passed/.test(out), out.slice(-600));
    a.ok(!/FAIL/.test(out), out.slice(-600));
});

t.test("a generated file selects nothing; no changed FILE is a usage error", (a) => {
    const g = exec(BIN, [cwd() + "/tools/coverage-map.js", "select", "dynajs.d.ts"], { cwd: cwd(), timeoutMs: 30000 });
    a.eq(g.code, 0, String(g.stderr));
    a.eq(String(g.stdout), "");
    const r = exec(BIN, [cwd() + "/tools/coverage-map.js", "select"], { cwd: cwd(), timeoutMs: 30000 });
    a.eq(r.code, 2, String(r.stdout) + String(r.stderr));
    a.ok(/needs changed FILE/.test(String(r.stderr)), String(r.stderr));
    const m = exec(BIN, [cwd() + "/tools/coverage-map.js", "select", "src/modules/semver/semver-parze.c"], { cwd: cwd(), timeoutMs: 30000 });
    a.eq(m.code, 2, String(m.stdout) + String(m.stderr));
    a.ok(/no such file: src\/modules\/semver\/semver-parze\.c/.test(String(m.stderr)), String(m.stderr));
});

await t.run();
