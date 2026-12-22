// covers: integration c:src/dyna-arg.c -- dyna:*: every Nth libc allocation failing, per pure module
// solo: builds the fault interposer
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { available, sweep } from "../lib/faultalloc.js";

const t = suite("modules-fault-worst-case");
const why = available();

for (const name of ["bytes", "encoding", "csv", "yaml", "xml", "semver", "hash", "compress", "config", "time", "json"]) {
    t.test(name + ": a failed allocation is a clean error and the module still works", async (a) => {
        if (why) return a.ok(true, console.log("SKIP " + name + ": " + why));
        const s = await sweep("tests/memory/parametric_fault_child.js", { args: [name], maxN: sanScale(150, 40) });
        a.ok(s.calls > 0, "vacuous: no libc allocation in the window");
        a.deep(s.bad.map((b) => "n=" + b.n + " " + b.why), [], name + " of " + s.calls + " calls");
    });
}

await t.run();
