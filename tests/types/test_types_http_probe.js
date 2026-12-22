// covers: contract dyna:http.*
// Each check pairs with a line of tests/types/http/http_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_http_probe");
import * as http from "dyna:http";
import * as file from "dyna:file";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
ok(JSON.stringify(http.contentTypeParse('text/html; Charset="UTF-8"; Boundary=x').parameters) === '{"charset":"UTF-8","boundary":"x"}', "http contentTypeParse lowercases parameter names");
{
    const dir = file.makeTempDir("types3up");
    const app = new http.App({ port: 0 });
    let mode = "obj";
    app.upload("/upsync", { dir: new file.Path(dir), maxFileSize: 4096, allow: ["text/plain"] }, (saved, meta) => mode === "promise" ? Promise.resolve({ p: 1 }) : mode === "obj" ? { ok: 1, size: meta.size, tags: ["a"] } : mode === "arr" ? [1, 2] : undefined);
    app.start();
    try {
        const post = async (p) => (await fetch("http://127.0.0.1:" + app.port + p, { method: "POST", headers: { "content-type": "text/plain" }, body: "hello" })).text();
        for (const [m, want] of [["obj", '{"ok":1,"size":5,"tags":["a"]}'], ["arr", "[1,2]"], ["promise", '{"p":1}']]) { mode = m; const got = await post("/upsync"); ok(got === want, "http upload handler returning " + m + " replies " + got); }
        mode = "none"; ok(/^\{"ok":true,"id":"[^"]+"\}$/.test(await post("/upsync")), "http upload handler returning undefined replies {ok,id}");
    } finally { app.close(); file.removeAll(dir); }
}
// ml predict shapes
print("test_types_http_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
