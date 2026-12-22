// covers: c:src/modules/sys/sys-spawn.c
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_spawn_fdlimit");
import { Spawn } from "dyna:sys";

import { pipeRead, pipeWriter } from "../lib/pipes.js";
let n = 0, fails = 0;
function eq(a, b, m) {
    n++;
    if (!Object.is(a, b)) { fails++; print("FAIL: " + m + " (got " + a + ", want " + b + ")"); }
}
async function readAll(src, cap) {
    let s = "", total = 0;
    for (;;) {
        const b = new Uint8Array(256);
        const k = await pipeRead(src, b);
        if (k === 0) break;
        s += new TextDecoder().decode(b.subarray(0, k));
        total += k;
        if (total > cap) throw new Error("read past the cap");
    }
    return s;
}

await __kitS.section("printf ok", async () => {
for (let i = 0; i < 40; i++) {
    const p = new Spawn("sh", ["-c", "printf ok"]);
    eq((await readAll(p.stdout, 64)), "ok", "cycle " + i + " output");
    const r = await p.wait();
    eq(r.code, 0, "cycle " + i + " exit code");
}
for (let i = 0; i < 20; i++) {
    const p = new Spawn("cat", [], { stdin: "pipe" });
    const o = readAll(p.stdout, 64);
    await pipeWriter(p).write("x");
    await pipeWriter(p).ready;
    pipeWriter(p).close();
    eq((await o), "x", "stdin cycle " + i + " echo");
    await p.wait();
}
});
__kitS.end();

print("test_spawn_fdlimit: " + (n - fails) + "/" + n + " assertions, " + fails + " failures");
if (fails > 0) throw new Error("test_spawn_fdlimit failed");
