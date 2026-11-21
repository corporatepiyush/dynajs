// timeout: 600
// covers: c:src/modules/vec/vec-module.c -- a deadline ends a long add or searchBatch through the job's stop check, on the pool and inline
// ORACLE: without the poll the loop outlives the watchdog grace and the child ends with 113 ("terminating"); with it the script fails with exit 1.
// Mutants killed: the poll removed from the add loop; the poll removed from the search loop.
import { suite } from "../lib/kit.js";
import { Exec, args } from "dyna:sys";

const t = suite("test_vec_interrupt");

const PRE = `import { VectorIndex } from "dyna:vec";
const fill = (n) => { const x = new Float32Array(n); for (let i = 0; i < Math.min(n, 4093); i++) x[i] = (i * 37 % 101) / 101; for (let m = 4093; m < n; m *= 2) x.copyWithin(m, 0, Math.min(m, n - m)); return x; };
const ids = (n) => Uint32Array.from({ length: n }, (_, i) => i);
`;
const CASES = [
    ["hnsw add", `const v = new VectorIndex({ dims: 64 });
await v.add(ids(200000), fill(12800000));`],
    ["flat searchBatch", `const v = new VectorIndex({ dims: 128, index: "flat" });
await v.add(ids(100000), fill(12800000));
await v.searchBatch(fill(128 * 50000), 1);`],
];

for (const [name, body] of CASES)
    for (const flags of [[], ["--io-threads", "0"]])
        t.test(name + " " + (flags.join(" ") || "on the pool") + ": --timeout-ms ends it", (a) => {
            const r = Exec(args()[0], [...flags, "--timeout-ms", "1500", "-m", "-e", PRE + body + '\nconsole.log("done");'], { timeoutMs: 240000, encoding: "utf8" });
            const err = String(r.stderr);
            a.eq(r.signal, null);
            a.eq(r.code, 1, "stopped by the script, not the watchdog: " + r.code + " " + err.slice(0, 300));
            a.ok(!String(r.stdout).includes("done"), "the call did not finish first");
            a.ok(err.includes("interrupted") && !err.includes("terminating"), err.slice(0, 300));
        }, { timeoutMs: 600000 });

await t.run();
