// covers: contract dyna:log.*
// Each check pairs with a line of tests/types/log/log_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_log_probe");
import * as log from "dyna:log";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const kinds = (r) => r.map((x) => x === null ? "null" : x && x.constructor ? x.constructor.name : typeof x).join();
{
    const lines = [];
    const lg = new log.Logger({ dest: (l) => lines.push(l), timestamp: false, base: { svc: "a", n: 1, tags: ["x"], nested: { ok: true, none: null }, f: () => 1, big: 1n } });
    lg.info("m");
    ok(lines[0] === '{"level":"info","svc":"a","n":1,"tags":["x"],"nested":{"ok":true,"none":null},"f":null,"big":null,"msg":"m"}\n', "log base JSON kinds " + lines[0]);
    lines.length = 0;
    new log.Logger({ dest: (l) => lines.push(l), timestamp: false, base: { when: new Date(0) } }).info("m");
    ok(lines[0] === '{"level":"info","when":{},"msg":"m"}\n', "log Date field prints {} (not ISO)");
    lines.length = 0;
    const ch = lg.child({ id: 1, tags: ["a"] }, { level: "warn" });
    ch.info("dropped"); ch.warn("w");
    ok(lines.length === 1 && lines[0].includes("\"id\":1") && lines[0].includes("\"tags\":[\"a\"]"), "log child fields and level " + lines[0]);
    await throws("log unknown level", () => new log.Logger({ level: "loud" }), RangeError);
    await throws("log ctor unknown key", () => new log.Logger({ nope: 1 }), TypeError);
    await throws("log child unknown option", () => lg.child({}, { fields: 1 }), TypeError);
    lg.close?.();
}
// dataframe
print("test_types_log_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
