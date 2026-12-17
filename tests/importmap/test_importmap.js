// covers: integration c:src/core/importmap/importmap.c c:src/dyna-cli.c -- WHATWG HTML import maps CLI and resolution
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const t = suite("test_importmap");
const BIN = sys.getEnv("DYNAJS") || "./dynajs";
const dec = new TextDecoder();

function runSub(args) {
    const r = sys.Exec(BIN, args, { encoding: "bytes", timeoutMs: 30000 });
    return {
        code: r.code,
        out: dec.decode(r.stdout).trim(),
        err: dec.decode(r.stderr).trim(),
    };
}

t.test("importmap: bare specifier, trailing-slash prefix, longest match, dyna:* passthrough", (a) => {
    const dir = file.makeTempDir("imap-basic-");
    try {
        file.makeDir(`${dir}/lib/pkg`, { recursive: true });
        file.makeDir(`${dir}/lib/pkg-sub`, { recursive: true });
        file.writeFile(`${dir}/lib/a.js`, 'export const A = "from-a";\n');
        file.writeFile(`${dir}/lib/pkg/index.js`, 'export const P = "pkg-index";\n');
        file.writeFile(`${dir}/lib/pkg-sub/x.js`, 'export const X = "sub-x";\n');
        file.writeFile(`${dir}/importmap.json`, JSON.stringify({
            imports: {
                "alpha": "./lib/a.js",
                "pkg/": "./lib/pkg/",
                "pkg/sub/": "./lib/pkg-sub/",
            },
        }));
        file.writeFile(`${dir}/main.js`, [
            'import { A } from "alpha";',
            'import { P } from "pkg/index.js";',
            'import { X } from "pkg/sub/x.js";',
            'import * as hash from "dyna:hash";',
            'console.log(JSON.stringify({ A, P, X, hasHash: typeof hash.SHA256Hex === "function" }));',
        ].join("\n"));

        const r = runSub(["--import-map", `${dir}/importmap.json`, `${dir}/main.js`]);
        a.eq(r.code, 0, `stderr=${r.err}`);
        const res = JSON.parse(r.out);
        a.eq(res.A, "from-a");
        a.eq(res.P, "pkg-index");
        a.eq(res.X, "sub-x");
        a.eq(res.hasHash, true);
    } finally {
        file.removeAll(dir);
    }
});

t.test("importmap: scopes override top-level imports and most-specific scope wins", (a) => {
    const dir = file.makeTempDir("imap-scope-");
    try {
        file.makeDir(`${dir}/sub/deep`, { recursive: true });
        file.writeFile(`${dir}/v1.js`, 'export const V = 1;\n');
        file.writeFile(`${dir}/v2.js`, 'export const V = 2;\n');
        file.writeFile(`${dir}/v3.js`, 'export const V = 3;\n');
        file.writeFile(`${dir}/sub/a.js`, 'import { V } from "dep"; export const subV = V;\n');
        file.writeFile(`${dir}/sub/deep/b.js`, 'import { V } from "dep"; export const deepV = V;\n');
        file.writeFile(`${dir}/importmap.json`, JSON.stringify({
            imports: { "dep": "./v1.js" },
            scopes: {
                "./sub/": { "dep": "./v2.js" },
                "./sub/deep/": { "dep": "./v3.js" },
            },
        }));
        file.writeFile(`${dir}/main.js`, [
            'import { V } from "dep";',
            'import { subV } from "./sub/a.js";',
            'import { deepV } from "./sub/deep/b.js";',
            'console.log(JSON.stringify({ V, subV, deepV }));',
        ].join("\n"));

        const r = runSub([`--import-map=${dir}/importmap.json`, `${dir}/main.js`]);
        a.eq(r.code, 0, `stderr=${r.err}`);
        const res = JSON.parse(r.out);
        a.eq(res.V, 1);
        a.eq(res.subV, 2);
        a.eq(res.deepV, 3);
    } finally {
        file.removeAll(dir);
    }
});

t.test("importmap: unmapped bare specifier, backtracking, and null block throw TypeError", (a) => {
    const dir = file.makeTempDir("imap-err-");
    try {
        file.makeDir(`${dir}/pkg`, { recursive: true });
        file.writeFile(`${dir}/secret.js`, 'export const S = 1;\n');
        file.writeFile(`${dir}/pkg/ok.js`, 'export const OK = 1;\n');
        file.writeFile(`${dir}/importmap.json`, JSON.stringify({
            imports: {
                "pkg/": "./pkg/",
                "blocked": null,
                "badslash/": "./pkg/ok.js",
            },
        }));
        file.writeFile(`${dir}/t_unmapped.js`, 'import "no-such-bare-pkg";\n');
        file.writeFile(`${dir}/t_backtrack.js`, 'import "pkg/../secret.js";\n');
        file.writeFile(`${dir}/t_blocked.js`, 'import "blocked";\n');
        file.writeFile(`${dir}/t_badslash.js`, 'import "badslash/x.js";\n');

        for (const f of ["t_unmapped.js", "t_backtrack.js", "t_blocked.js", "t_badslash.js"]) {
            const r = runSub(["--import-map", `${dir}/importmap.json`, `${dir}/${f}`]);
            a.ok(r.code !== 0, `${f} must fail`);
            a.ok(r.err.includes("TypeError"), `${f} must throw TypeError, got: ${r.err}`);
        }
    } finally {
        file.removeAll(dir);
    }
});

t.test("importmap: multiple --import-map flags merge per WHATWG rules", (a) => {
    const dir = file.makeTempDir("imap-merge-");
    try {
        file.writeFile(`${dir}/a1.js`, 'export const A = 1;\n');
        file.writeFile(`${dir}/a2.js`, 'export const A = 2;\n');
        file.writeFile(`${dir}/b.js`, 'export const B = 9;\n');
        file.writeFile(`${dir}/m1.json`, JSON.stringify({ imports: { "a": "./a1.js" } }));
        file.writeFile(`${dir}/m2.json`, JSON.stringify({ imports: { "a": "./a2.js", "b": "./b.js" } }));
        file.writeFile(`${dir}/main.js`, 'import { A } from "a"; import { B } from "b"; console.log(JSON.stringify({ A, B }));\n');

        const r = runSub(["--import-map", `${dir}/m1.json`, "--import-map", `${dir}/m2.json`, `${dir}/main.js`]);
        a.eq(r.code, 0, `stderr=${r.err}`);
        const res = JSON.parse(r.out);
        a.eq(res.A, 1);
        a.eq(res.B, 9);
    } finally {
        file.removeAll(dir);
    }
});

await t.run();
