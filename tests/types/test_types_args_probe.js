// covers: contract dyna:args.*
// Each check pairs with a line of tests/types/args/args_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_args_probe");
import * as args from "dyna:args";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const kinds = (r) => r.map((x) => x === null ? "null" : x && x.constructor ? x.constructor.name : typeof x).join();
{
    const c = new args.Command({ name: "t", options: [{ name: "bool", short: "b" }, { name: "str", short: "s", type: "string" }, { name: "num", short: "n", type: "int" }, { name: "vs", short: "v", type: "list" }], positionals: [{ name: "f" }] });
    const r = c.parse(["-b", "-s", "x", "-n", "3", "-v", "a", "-v", "b", "file"]);
    ok(r.options.bool === true && r.options.str === "x" && r.options.num === 3 && JSON.stringify(r.options.vs) === '["a","b"]' && r.positionals.f === "file" && r.action === "run", "args option value kinds " + JSON.stringify(r));
    await throws("args unknown option", () => c.parse(["--zzz"]), args.ArgsError);
    await throws("args spec not an object", () => new args.Command("t"), TypeError);
}
// config
print("test_types_args_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
