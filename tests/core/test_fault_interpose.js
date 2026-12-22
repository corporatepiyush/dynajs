// covers: integration c:tools/fault-interpose.c -- the libc allocation fault interposer and its JS helper tests/lib/faultalloc.js
// timeout: 120
// Contract: a window opened by getEnv("##FAULT-ARM##") counts only the calls inside it; DYN_FAULT_NTH=n fails exactly the nth counted call
// (errno ENOMEM) and no other; SKIP shifts the index; STICKY keeps failing from n on; ONLY restricts the counted functions; a count run
// (NTH 0) never fails anything and is deterministic; the report line is stripped from stderr. Workload: sys.Exec calls, each one malloc,
// one calloc and one strdup of libc in the parent (the first one may add a one-time allocation that depends on the environment size, so
// counts are pinned by the difference between 6 and 3 calls, never absolutely); a failing call makes that Exec throw out of memory.
// A forked child continues the counters of its parent (a fault in the fork-to-exec gap kills that child, not the parent).
import { suite } from "../lib/kit.js";
import { available, run, sweep } from "../lib/faultalloc.js";
import * as sys from "dyna:sys";

const t = suite("fault_interpose");
const why = available();
const CHILD = "tests/core/fault_interpose_child.js";
const res = (r) => { const m = /^RESULT (.*)$/m.exec(r.stdout); return m ? JSON.parse(m[1]) : null; };
const clean = (a, r, msg) => { a.eq(r.signal, null, msg + ": no signal"); a.eq(r.code, 0, msg + ": exit 0 " + r.stderr.slice(0, 200)); a.ok(r.reported, msg + ": the report line was emitted"); };
const per = (n, only) => run(CHILD, { only, args: [String(n)] }).calls;
const FNS = ["malloc", "calloc", "realloc", "strdup", "strndup", "posix_memalign", "aligned_alloc"];
const PREF = ["strdup", "calloc", "malloc", "realloc", "strndup", "posix_memalign", "aligned_alloc"];
const DARWIN = /darwin/i.test(String(sys.platform()));

if (why) t.skip("fault interposer", why);
else {
    t.test("count run: deterministic, nothing fails, the report line is stripped", (a) => {
        const r1 = run(CHILD), r2 = run(CHILD);
        clean(a, r1, "run 1");
        a.deep(res(r1), [0, 0, 0], "three Exec calls succeed");
        a.eq(r1.injected, 0, "a count run injects nothing");
        a.eq(r1.calls, r2.calls, "the count is deterministic");
        a.ok(!/FAULTPROBE/.test(r1.stderr), "report line stripped from stderr");
        const dAll = per(6) - per(3);
        a.ok(dAll > 0 && dAll % 3 === 0, "three more Exec calls add a positive multiple of 3 libc calls: " + dAll);
        if (DARWIN) a.eq(dAll, 9, "macOS: 3 x (malloc + calloc + strdup)");
    });
    t.test("ONLY counts just the named functions", (a) => {
        const d = {};
        for (const f of FNS.concat(["nosuchfn"])) d[f] = per(6, f) - per(3, f);
        a.eq(FNS.reduce((s, f) => s + d[f], 0), per(6) - per(3), "the per-function counts add up to the all-function count");
        a.eq(d.nosuchfn, 0, "an unknown name counts nothing");
        if (DARWIN) a.deep(d, { malloc: 3, calloc: 3, realloc: 0, strdup: 3, strndup: 0, posix_memalign: 0, aligned_alloc: 0, nosuchfn: 0 }, "macOS per-function difference of 3 Exec calls");
        a.eq(per(6, "malloc,strdup") - per(3, "malloc,strdup"), d.malloc + d.strdup, "a comma list adds the functions");
        a.eq(run(CHILD, { only: "nosuchfn" }).calls, 0, "an unknown name counts nothing");
    });
    t.test("NTH fails exactly the nth counted call, SKIP shifts it, past the end nothing fails", (a) => {
        const total = run(CHILD).calls;
        const failedExecs = (r) => (res(r) || []).filter((x) => typeof x === "string").length;
        for (let n = 1; n <= total; n++) {
            const r = run(CHILD, { nth: n });
            a.eq(r.signal, null, "nth " + n + ": the parent survives");
            a.eq(r.injected, 1, "nth " + n + ": exactly one injection");
            a.ok(failedExecs(r) <= 1, "nth " + n + ": at most one Exec failed in the parent");
        }
        a.eq(run(CHILD, { nth: total + 1 }).injected, 0, "nth past the last call injects nothing");
        a.eq(run(CHILD, { nth: 1, skip: total - 1 }).injected, 1, "skip total-1, nth 1 hits the last call");
        a.eq(run(CHILD, { nth: 1, skip: total }).injected, 0, "skip total, nth 1 is past the end");
        for (const [k, s] of [[1, 1], [2, 3], [1, total - 1], [3, total - 3]]) {
            const x = run(CHILD, { nth: k, skip: s }), y = run(CHILD, { nth: k + s });
            a.deep([x.injected, x.code, res(x)], [y.injected, y.code, res(y)], "nth " + k + " skip " + s + " fails the same call as nth " + (k + s));
        }
        if (DARWIN) a.ok(JSON.stringify(res(run(CHILD, { nth: 1, skip: total - 1 }))) !== JSON.stringify(res(run(CHILD, { nth: 1 }))), "skip moves the failure to another Exec");
        if (DARWIN) {
            a.eq((res(run(CHILD, { nth: 1 })) || [])[0], "E:out of memory", "the 1st call belongs to the 1st Exec");
            a.eq(typeof (res(run(CHILD, { nth: total })) || [])[2], "string", "the last call belongs to the 3rd Exec");
        }
    });
    t.test("STICKY fails the nth call and every counted call after it", (a) => {
        const f = PREF.find((x) => per(3, x) > 0);
        const r = run(CHILD, { nth: 1, sticky: true, only: f });
        a.eq(r.signal, null, "no signal");
        a.eq(r.injected, r.calls, "every counted " + f + " call failed");
        const total = per(3, f);
        a.eq(run(CHILD, { nth: 1, skip: total - 1, sticky: true, only: f }).injected, 1, "sticky with skip fails only the counted calls after the skip");
        if (DARWIN) a.deep(res(r), ["E:out of memory", "E:out of memory", "E:out of memory"], "every Exec failed");
    });
    t.test("the window keeps start-up allocations out of the count", (a) => {
        const win = run(CHILD, { window: true });
        a.ok(win.calls >= 3 && win.calls < 100, "windowed count is just the three Exec calls: " + win.calls);
        const open = run(CHILD, { window: false, args: ["3", "noarm"] });
        a.ok(open.calls > 100, "armed from load, never re-armed: start-up allocations are counted: " + open.calls);
        a.eq(run(CHILD, { window: true, args: ["3", "noarm"] }).calls, 0, "windowed and never armed: nothing counted");
        a.eq(run(CHILD, { window: true, args: ["0"] }).calls, 0, "an empty window counts nothing");
    });
    t.test("sweep helper: one run per counted call, all clean, parallel", async (a) => {
        const F = PREF.find((x) => per(3, x) > 0);
        const s = await sweep(CHILD, { only: FNS.join(","), accept: [0] });
        a.ok(s.calls >= 3, "count " + s.calls);
        a.eq(s.runs.length, s.calls, "one run per call");
        a.deep(s.bad, [], "no violation");
        a.ok(s.runs.every((r) => r.injected === 1), "each run injected once");
        const bad = await sweep(CHILD, { only: F, check: (r, n) => (n === 2 ? "planted" : null) });
        a.deep(bad.bad.map((b) => [b.n, b.why]), [[2, "planted"]], "a check violation is reported with its n");
        const capped = await sweep(CHILD, { only: F, maxN: 2 });
        a.eq(capped.runs.length, 2, "maxN caps the runs");
    });
}
await t.run();
