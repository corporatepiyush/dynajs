// covers: integration c:tools/api-inventory.js c:tools/modules.tsv -- the inventory lists every built-in module the shipped d.ts declares
// ORACLE: the `declare module "dyna:X"` blocks of dynajs.d.ts, minus the opt-in modules this build leaves out.
import { suite } from "../lib/kit.js";
import { Exec, args } from "dyna:sys";
import * as file from "dyna:file";

const t = suite("test_api_inventory");
const OPT_IN = ["ui", "sdl", "raylib", "uring"];

t.test("every declared module that this build loads is inventoried", (a) => {
    const declared = [...file.readFile("dynajs.d.ts").matchAll(/^declare module "dyna:([a-z0-9-]+)"/gm)].map((m) => m[1]);
    a.ok(declared.length > 40, "the d.ts declares the modules: " + declared.length);
    const r = Exec(args()[0], ["tools/api-inventory.js", "--json"], { timeoutMs: 90000, encoding: "utf8", maxBuffer: 64 * 1024 * 1024 });
    a.eq(r.code, 0, "api-inventory runs: " + String(r.stderr).slice(0, 300));
    const inv = JSON.parse(String(r.stdout));
    const listed = new Set(inv.entries.map((e) => e.module));
    a.deep(declared.filter((m) => !OPT_IN.includes(m) && !listed.has("dyna:" + m)), [], "modules the inventory misses");
});

await t.run();
