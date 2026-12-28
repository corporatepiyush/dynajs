// One module's hostile calls, or one part of them, run in child processes so a crash or hang is pinned to its case.
import { sanScale } from "../lib/parametric.js";
import { plan } from "./cases.js";
import * as F from "dyna:file";
import * as sys from "dyna:sys";

const here = String(F.realPath("tests/anything")), exe = String(F.realPath(String(sys.args()[0])));
const STEP = 200, MAX_FAULTS = 40;
sys.setEnv("DYNA_ROOT", String(F.realPath(".")));
export async function sweep(t, module, part = 0, parts = 1) {
    // anything a call writes by a relative name lands here
    const scratch = String(F.makeTempDir("dyna-anything-"));
    t.after(() => F.removeAll(scratch));
    t.test(module + ": every hostile call returns or throws an Error", async (a) => {
        const D = await plan(module), cases = sanScale(D.cases.length, Math.ceil(D.cases.length / 4));
        const first = Math.floor((cases * part) / parts), total = Math.floor((cases * (part + 1)) / parts);
        const describe = (i) => { const [k, mode, self, ...args] = D.cases[i]; return D.targets[k].path.join(".") + (mode ? " new" : "") + " case " + i + " values [" + [self, ...args].join() + "]"; };
        let faults = 0;
        const childAsan = (sys.getEnv("ASAN_OPTIONS") || "").split(":").filter((s) => s && !s.startsWith("detect_leaks=")).concat("detect_leaks=0").join(":");
        const run = (from, to, timeoutMs, ...flags) => sys.exec(exe, ["--native-memory-limit", "536870912", ...flags, here + "/child.js", module, String(from), String(to)], { timeoutMs, stdin: "ignore", cwd: scratch, env: { ASAN_OPTIONS: childAsan }, extendEnv: true });
        for (let from = first; from < total && faults < MAX_FAULTS; ) {
            const to = Math.min(from + STEP, total);
            const r = run(from, to, sanScale(20000, 60000));
            const out = String(r.stdout), err = String(r.stderr);
            for (const line of out.match(/^BAD .*$/gm) ?? []) a.ok(false, describe(Number(line.split(" ")[1])) + ": " + line.split(" ").slice(2).join(" "));
            const at = out.match(/^AT \d+$/gm);
            if (out.endsWith("DONE\n") && !/runtime error:|Sanitizer/.test(err)) { a.ok(true); from = to; continue; }
            if (!at) { a.ok(false, "the runner did not start: " + err.slice(0, 300)); break; }
            const last = Number(at.at(-1).slice(3));
            // the limit covers a whole batch: only a call that also overruns it on its own counts as a hang
            if (r.timedOut && !run(last, last + 1, sanScale(10000, 30000)).timedOut) { from = last + 1; continue; }
            // a call can be as long as the length it is given; it hangs only when the engine's deadline cannot stop it
            if (r.timedOut && /InternalError: interrupted/.test(String(run(last, last + 1, sanScale(20000, 60000), "--timeout-ms", String(sanScale(2000, 8000))).stderr))) {
                a.ok(true);
                from = last + 1;
                continue;
            }
            const why = r.timedOut ? "hung" : (/runtime error: [^\n]*|ERROR: \w+Sanitizer: [^\n]*/.exec(err)?.[0] ?? "died, status " + (r.signal ?? r.status ?? r.code));
            a.ok(false, describe(last) + ": " + why);
            faults++;
            from = out.endsWith("DONE\n") ? to : last + 1;
        }
    });
    await t.run();
}
