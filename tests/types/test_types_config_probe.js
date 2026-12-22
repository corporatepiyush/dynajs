// covers: contract dyna:config.*
// Each check pairs with a line of tests/types/config/config_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_config_probe");
import * as cfg from "dyna:config";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
await throws("toml null", () => cfg.TOML.stringify({ a: null }), TypeError);
await throws("toml undefined", () => cfg.TOML.stringify({ a: undefined }), TypeError);
await throws("toml symbol", () => cfg.TOML.stringify({ a: Symbol("s") }), TypeError);
await throws("toml array root", () => cfg.TOML.stringify([1]), TypeError);
await throws("toml string root", () => cfg.TOML.stringify("x"), TypeError);
ok(cfg.TOML.stringify({ big: 1n, arr: [{ x: 1 }, { x: 2 }], nested: { n: [[1], [2]] } }) === "\nbig = 1\narr = [{x = 1}, {x = 2}]\nnested = {n = [[1], [2]]}", "toml stringify bigint/array of tables/nested arrays");
for (const [l, v] of [["null", null], ["array", [1]], ["nested", { k: { z: 1 } }], ["bigint", 1n], ["undefined", undefined]]) await throws("ini value " + l, () => cfg.INI.stringify({ a: v }), TypeError);
await throws("ini string root", () => cfg.INI.stringify("x"), TypeError);
await throws("ini nested two levels", () => cfg.INI.stringify({ s: { k: { z: 1 } } }), TypeError);
ok(cfg.INI.stringify({ a: 1, b: "x", c: true, s: { k: "v", n: 2 } }) === "a = 1\nb = x\nc = true\n\n[s]\nk = v\nn = 2\n", "ini stringify scalars and one section level");
ok(cfg.Env.parse(cfg.Env.stringify({ A: "1", B: "x y" })).B === "x y", "env round trip is string -> string");
// csv
ok(JSON.stringify(cfg.Env.parse("A=1\nB='x y'")) === '{"A":"1","B":"x y"}', "env parse string map");
// http upload handler return
print("test_types_config_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
