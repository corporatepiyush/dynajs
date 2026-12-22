// covers: c:src/parser/parser.inc.c c:src/serialize/bc_write.inc.c
// A direct eval in bytecode loaded from the .qbc cache finds parameter bindings through the stored variable table, not
// through the parser: the matrix of test_parser_param_body_binding.js, written as literal source, run cold and cached.
import { args, exec } from "dyna:sys";
import { writeFile, makeTempDir, removeAll, exists, stat } from "dyna:file";
import { suite } from "../lib/kit.js";
import { matrix, fixed, wanted } from "./param_binding_cases.js";

const BIN = args()[0];
const t = suite("parser-param-binding-bytecode");
const dir = makeTempDir("qbc-param-");
t.after(() => removeAll(dir));

const env = { PATH: "/usr/bin:/bin", DYNAJS_BYTECODE_CACHE: "1", HOME: String(dir) };
const CACHE = String(dir) + "/.cache/dynajs/qbc";
const entries = () => (exists(CACHE) ? String(exec("ls", ["-A", CACHE]).stdout).split("\n").filter((x) => x) : []);

const rows = [];
for (const group of matrix()) for (const r of group.rows) rows.push([r.src, r.want]);
for (const list of Object.values(fixed)) for (const [src, want] of list) if (want !== "SyntaxError") rows.push([src, wanted(want)]);

const program = "const rows = [\n"
    + rows.map(([src, want]) => `[() => ${src.startsWith("{") ? "(" + src + ")" : src}, ${JSON.stringify(want)}],`).join("\n")
    + `\n];
(async () => {
    let bad = 0;
    for (let i = 0; i < rows.length; i++) {
        let got;
        try { got = JSON.stringify(await rows[i][0]()); }
        catch (e) { got = "throw " + e.constructor.name; }
        if (got !== rows[i][1] && ++bad <= 5) print("row " + i + " got " + got + " want " + rows[i][1] + " " + rows[i][0]);
    }
    print(rows.length + " rows, " + bad + " wrong");
})();
`;

t.test("cold and cached runs agree with the specification", (a) => {
    const file = String(dir.join("matrix.js"));
    writeFile(file, program);
    const run = () => {
        const r = exec(BIN, [file], { env, timeoutMs: 120000 });
        return { code: r.code, out: String(r.stdout).trim(), err: String(r.stderr).trim().slice(0, 300) };
    };
    const cold = run();
    a.eq(cold.code, 0, "cold run " + cold.err);
    a.eq(cold.out, rows.length + " rows, 0 wrong", "cold run output");
    const made = entries();
    a.eq(made.length, 1, "one cache entry written");
    const qbc = CACHE + "/" + made[0];
    a.eq(exec("touch", ["-t", "200001010000", qbc]).code, 0, "backdate the cache");
    const stamp = stat(qbc).mtimeMs;
    const cached = run();
    a.eq(cached.code, 0, "cached run " + cached.err);
    a.eq(cached.out, rows.length + " rows, 0 wrong", "cached run output");
    a.eq(stat(qbc).mtimeMs, stamp, "the cached bytecode was loaded, not rewritten");
});

await t.run();
