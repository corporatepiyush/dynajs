// covers: c:src/parser/parser.inc.c -- module relink after failed linking
// A module graph whose linking failed is linked again by the next import of it: that must neither keep the bindings of the
// failed attempt (the engine aborts at exit on a leaked one) nor lose the modules already loaded.
import { suite } from "../lib/kit.js";
import * as file from "dyna:file";

const t = suite("module_relink");
const dir = String(file.makeTempDir("relink_"));
const files = {
    "dep.mjs": "export const a = 1;\nexport function f() { return a; }\nexport class C {}\n",
    "named.mjs": "import { a, f, C, nope } from './dep.mjs';\nexport const b = a;\n",
    "star.mjs": "import * as ns from './dep.mjs';\nimport { a } from './dep.mjs';\nexport * as re from './dep.mjs';\nimport { re as again } from './star.mjs';\nimport { nope } from './dep.mjs';\nexport const b = ns.a + a;\n",
    "cyc-a.mjs": "import { b } from './cyc-b.mjs';\nimport { a } from './dep.mjs';\nexport function g() { return a + b; }\n",
    "cyc-b.mjs": "import { g } from './cyc-a.mjs';\nimport { a, nope } from './dep.mjs';\nexport const b = 2;\n",
};
for (const name in files)
    file.writeFile(dir + "/" + name, files[name]);

t.test("repeated failed module links do not leak bindings", async (a) => {
    for (const bad of ["named.mjs", "star.mjs", "cyc-a.mjs", "cyc-b.mjs"]) {
        for (let i = 0; i < 4; i++) {
            let err = null;
            try { await import(dir + "/" + bad); } catch (e) { err = e; }
            a.eq(err && err.name, "SyntaxError", bad + " attempt " + i);
        }
    }
});

t.test("failed cycle with missing module recovers once dependency exists", async (a) => {
    file.writeFile(dir + "/x.mjs", "import './y.mjs';\nimport './not-there.mjs';\nexport const x = 1;\n");
    file.writeFile(dir + "/y.mjs", "import { x } from './x.mjs';\nexport const y = 2;\n");
    for (const bad of ["x.mjs", "y.mjs", "y.mjs", "x.mjs"]) {
        let err = null;
        try { await import(dir + "/" + bad); } catch (e) { err = e; }
        a.eq(err && err.name, "ReferenceError", bad);
    }
    file.writeFile(dir + "/not-there.mjs", "export const here = 1;\n");
    a.eq((await import(dir + "/y.mjs")).y, 2, "cycle once missing module exists");
    const dep = await import(dir + "/dep.mjs");
    a.eq(dep.f(), 1, "shared dependency");
});

t.after(() => file.removeAll(dir));
await t.run();
