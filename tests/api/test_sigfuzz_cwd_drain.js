// covers: c:tests/lib/sigfuzz.js
// F-SIGFUZZ-CWD selftest: fuzzModule runs a sweep with SCRATCH as cwd so a hostile relative path lands there, but a call
// that outlived its budget kept running after the finally restored the cwd, so a late relative open landed in the tree.
// fuzzModule now waits (bounded) for every promise the sweep started before it restores the cwd, and records a failure
// for any still pending. Planted: a contract with one stat() whose call settles after the 2x budget and then writes
// the relative "late.txt"; the file must not appear in the caller's cwd. Mutation: drainInflight skipped -> red.
import { suite } from "../lib/kit.js";
import { fuzzModule, useContract, scratchCleanup } from "../lib/sigfuzz.js";
import { CALL } from "../lib/sigfuzz_baselines.js";
import { makeTempDir, readDir, removeAll, writeFile } from "dyna:file";
import { cwd, chDir, getEnv } from "dyna:sys";

const t = suite("test_sigfuzz_cwd_drain");
const BUDGET = +(getEnv("DYNAJS_BUDGET_MS") || 2000);
const LATE = "late.txt";
const PLANTED = `declare module "dyna:file" {\n    function stat(path: string): number;\n}\n`;

t.test("a call that settles after its budget writes inside SCRATCH, not in the caller's cwd", async (a) => {
    const home = makeTempDir("sigfuzz-home-");
    const back = cwd();
    let late = null, calls = 0;
    CALL.file = () => {
        if (calls++) return 0;
        late = new Promise((res) => setTimeout(() => { writeFile(LATE, "x"); res(1); }, BUDGET * 2 + 300));
        return late;
    };
    chDir(home.toString());
    const print0 = globalThis.print;
    globalThis.print = (...xs) => print0(...xs.map((x) => String(x).replace(/^FAIL: /, "expected (planted slow call): ")));
    try {
        useContract(PLANTED);
        const r = await fuzzModule("file", { labels: ["stat"] });
        a.ok(late !== null, "the planted call ran");
        await late;
        a.eq(readDir(home).map((e) => e.name).join(","), "", "the late write did not land in the caller's cwd");
        a.ok(r.fails.some((f) => /did not settle/.test(f)), "the slow call is still reported: " + r.fails.join("; "));
        a.ok(!r.fails.some((f) => /still in flight/.test(f)), "it settled inside the drain window: " + r.fails.join("; "));
    } finally {
        globalThis.print = print0;
        delete CALL.file;
        chDir(back);
        removeAll(home);
        scratchCleanup();
    }
});

await t.run();
