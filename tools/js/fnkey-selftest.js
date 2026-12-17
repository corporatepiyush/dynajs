// library: imported by tools/coverage-map.js (its selftest of the function splitter and the record keys)
// tools/js/fnkey-selftest.js -- the function splitter and the record keys, on a four-file C fixture built with clang:
// each planted edit must move exactly the keys of the suites that execute it (run by coverage-map.js selftest).
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { splitC, verifyRanges, pathLiterals, relativeImports, normalizePath, walkedTop } from "./fnkey.js";
import { loadModel, suiteKey, parseRules, parseDeps, parseNm, manifestKey, currentKeys, jsModel, inputStamp, inputsOf } from "./fnrec.js";

const SRC = `#include "h.h"
#define LOCAL 3
struct pair { int a, b; };
static const int table[] = { 1, 2 };
static int fa(int x)
{
  return x + table[0]; /* note */
}
int __attribute__((noinline)) fb(struct pair p) {
#define INSIDE 7
  if (p.a) { return INSIDE; }
  return LOCAL;
}
#if A
int fc(void) { if (A) {
#else
int fc(void) { if (!A) {
#endif
  return 1; } return 0; }
DEFINE_THING(zz) {
  return 0;
}
MACRO_NAMED(f64)(int x) { return x; }
LIST_ITEM(q) static int after_macro(void) { return 9; }
__attribute__((constructor)) static void boot(void) { }
`;

export function splitSelftest(ok) {
    const s = splitC(SRC);
    const names = [...s.units.keys()].sort().join();
    ok(s.ok && names === "after_macro,boot,fa,fb,fc", "splitC finds the plain definitions only, got ok=" + s.ok + " " + names);
    ok(!s.units.get("fa").includes("note"), "comments are not part of a unit");
    for (const w of ["define LOCAL 3", "define INSIDE 7", "struct pair", "table [ ] =".replace(/ /g, ""), "DEFINE_THING", "MACRO_NAMED", "LIST_ITEM"]) ok(s.residue.replace(/\s/g, "").includes(w.replace(/\s/g, "")), "residue holds " + w);
    ok(s.ctor.includes("boot"), "a constructor is reported");
    const G = "#if 1\nint g(void) { return 1; }\n#else\nint g(void) { return 7; }\n#endif\n";
    const G2 = "#if 1\n#else\nint g(void) { return 1; }\n#endif\nint g(void) { return 7; }\n";
    ok(splitC(G).units.get("g") !== splitC(G2).units.get("g"), "moving #else/#endif past a function moves its unit");
    const D = "#define N 1\nint a(void) { return N; }\n#undef N\n#define N 2\nint b(void) { return N; }\n";
    const D2 = "#define N 1\n#undef N\n#define N 2\nint a(void) { return N; }\nint b(void) { return N; }\n";
    ok(splitC(D).units.get("a") !== splitC(D2).units.get("a") && splitC(D).units.get("b") === splitC(D2).units.get("b"), "moving a function across #undef/#define moves its unit only");
    const I = "int a(int x) {\n  return x;\n}\nint b(void) { return 2; }\n";
    ok(splitC(I).units.get("b") === splitC(I.replace("return x;", "\n#if 1\n  x++;\n#endif\n  return x;")).units.get("b"), "a conditional closed inside one body moves no later unit");
    const moved = splitC(SRC.replace("static int fa", "\n\n/* c */\nstatic   int fa"));
    ok(moved.units.get("fa") === s.units.get("fa") && moved.residue === s.residue, "blank lines, spacing and comments change nothing");
    const body = splitC(SRC.replace("x + table[0]", "x + table[1]"));
    ok(body.units.get("fa") !== s.units.get("fa") && body.residue === s.residue && body.units.get("fb") === s.units.get("fb"), "a body edit moves one unit only");
    const tbl = splitC(SRC.replace("{ 1, 2 }", "{ 1, 3 }"));
    ok(tbl.residue !== s.residue && tbl.units.get("fa") === s.units.get("fa"), "a table edit moves the residue");
    ok(splitC(SRC.replace("INSIDE 7", "INSIDE 8")).residue !== s.residue, "a define inside a body is residue too");
    ok(!splitC("int f(void) { if (1) { return 0; }\n").ok, "unbalanced braces: not split");
    const x = splitC('#ifdef __cplusplus\nextern "C" {\n#endif\nstatic inline int g(void) { return 1; }\n#ifdef __cplusplus\n}\n#endif\n');
    ok(x.ok && x.units.has("g"), "a C++ linkage guard does not hide the functions in it");
    const sp = { spans: [{ name: "fa", s: 10, e: 20 }] };
    ok(verifyRanges(sp, [{ name: "fa", start: 10, end: 20 }, { name: "m", start: 30, end: 31 }]) === null, "matching and outside ranges verify");
    ok(verifyRanges(sp, [{ name: "gen", start: 12, end: 14 }]) !== null, "another function inside a unit is a mismatch");
    ok(pathLiterals('// "tests/no.js"\nread("../lib/a.txt"); x(`tests/d/${n}.bin`); "plain words"').sort().join() === "../lib/a.txt,tests/d", "pathLiterals");
    ok(pathLiterals('a(cwd() + "/dynajs.d.ts"); b(`${root()}/tests/y.txt`); readDir("src"); c(cwd() + "/tools/")').sort().join() === "dynajs.d.ts,src,tests/y.txt,tools", "pathLiterals: joined, templated and whole top directories, got " + pathLiterals('a(cwd() + "/dynajs.d.ts"); b(`${root()}/tests/y.txt`); readDir("src"); c(cwd() + "/tools/")').sort().join());
    ok(relativeImports('import a from "./x.js";\nawait import("../y.js"); new Worker("./w.js"); import z from "dyna:z";').join() === "./x.js,../y.js,./w.js", "relativeImports");
    for (const c of ['readDir("src")', 'walk(cwd() + "/tests", f)', 'Exec("/usr/bin/find", ["src", "-name", "*.c"])', 'const ROOT_DIR = "tools";', 'scan(cwd() + "/src");']) ok(walkedTop(c) !== null, "walkedTop: " + c);
    for (const c of ['if (p === "src") return 1;', 'join(dir, "src")', 'apply({ from: "/srcfile" })', 'r.spy("src", {})', 'readDir("tests/x")']) ok(walkedTop(c) === null, "walkedTop is not: " + c);
    ok(normalizePath("tests/a/../lib/./x.js") === "tests/lib/x.js", "normalizePath");
    ok(parseDeps("o.o: a.c \\\n  b.h c.h\nb.h:\n").join() === "a.c,b.h,c.h", "parseDeps reads the first rule");
    ok(parseRules("d/a.o: a.c\n\t@mkdir -p x\n\t@cc -O2 -c -o $@ $<\n", "d").get("d/a.o").src === "a.c", "parseRules");
    const nm = parseNm("a.o: _tab S 0 0\na.o: _f T 0 0\nb.o: _tab U 0 0\n");
    ok(nm.data.get("tab") === "a.o" && !nm.data.has("f") && nm.undef.get("b.o").join() === "tab", "parseNm: data definitions and undefined names");
}

export function manifestSelftest(ok) {
    const src = "#define K 1\nint run(void) { return K; }\nint idle(void) { return 2; }\n";
    const key = (text, names = "t.c:run\n", man = "env\tx\nF\tsrc/a.c\tsha\n") => manifestKey(man, names, () => text, new Set(), new Map());
    const base = key(src);
    ok(key(src.replace("return 2", "return 3")) === base && key("/* c */\n" + src) === base, "ckey: an unexecuted function and a comment do not move it");
    ok(key(src.replace("return K", "return -K")) !== base, "ckey: an executed function moves it");
    ok(key(src.replace("K 1", "K 4")) !== base, "ckey: a macro moves it");
    ok(key(src, "t.c:run\nidle\n") !== base, "ckey: the executed set is part of it");
    const unran = (text) => key(text, "elsewhere\n", "F\tsrc/a.c\t" + text.split("\n").join(" ") + "\n");
    ok(unran(src.replace("return 2", "return 3")) !== unran(src), "ckey: a source none of whose functions ran counts whole");
    ok(key(src, "t.c:run\n", "env\ty\nF\tsrc/a.c\tsha\n") !== base, "ckey: every other manifest line is part of it");
}

export function keySelftest(ok, dir) {
    const w = (p, t) => file.writeFile(dir + "/" + p, t);
    for (const d of ["d/src", "tools", "tests/lib", "tests/x", "src"]) file.makeDir(dir + "/" + d, { recursive: true });
    const files = {
        "h.h": "#define K 2\nstruct s { int a; };\nstatic inline int hi(void) { return K; }\nextern const int shared[2];\n",
        "a.c": '#include "h.h"\nstatic int leaf(void) { return 1; }\nint fa(void) { return leaf() + hi(); }\nint other(void) { return 5; }\n',
        "b.c": '#include "h.h"\nstatic const int local[1] = { 4 };\nint fb(void) { return shared[0] + local[0]; }\n',
        "data.c": '#include "h.h"\nconst int shared[2] = { 1, 2 };\n',
        "boot.c": "__attribute__((constructor)) static void boot(void) { }\n",
        "tests/lib/help.js": "export const v = 1;\n",
        "tests/x/fix.txt": "one\n",
        "tests/x/sa.js": 'import { v } from "../lib/help.js";\nload("tests/x/fix.txt");\n',
        "tests/x/sb.js": "print(1);\n",
        "tests/x/sw.js": 'readDir("src");\n',
        "tests/x/sd.js": 'read(cwd() + "/dynajs.d.ts");\n',
        "dynajs.d.ts": "bundle 1\n",
        "src/m.d.ts": "module 1\n",
        "tools/dts-order.tsv": "m\n",
        "flags": "CC=clang\nCF=-O1\n",
    };
    const names = ["a", "b", "data", "boot"];
    const write = (edit) => {
        for (const [p, t] of Object.entries(files)) if (p !== "flags") w(p, edit && edit[p] !== undefined ? edit[p] : t);
        w("d/flags.env", edit && edit.flags !== undefined ? edit.flags : files.flags);
        w("d/rules.mk", names.map((n) => "d/src/" + n + ".o: " + n + ".c\n\t@clang -O1 -c -o $@ $<\n").join(""));
        w("d/objs.list", names.map((n) => "d/src/" + n + ".o").join(" ") + "\n");
        const r = sys.Exec("/bin/bash", ["-c", "cd '" + dir + "' && for n in " + names.join(" ") + "; do clang -O1 -MMD -MF d/src/$n.o.d -MT d/src/$n.o -c -o d/src/$n.o $n.c || exit 1; done"]);
        if (r.code !== 0) throw new Error("fixture compile: " + r.stderr);
    };
    const keys = (edit) => {
        write(edit);
        const m = loadModel(dir, { objDir: "d", bin: "", minObjects: 1, tool: "t", libs: "" });
        if (m.stale) throw new Error(m.stale);
        const A = suiteKey(m, "tests/x/sa.js", ["fa", "a.c:leaf", "a.c:hi"]), B = suiteKey(m, "tests/x/sb.js", ["fb"]);
        return [A.key, B.key];
    };
    const base = keys(null);
    ok(base[0] !== null && base[1] !== null, "both fixture suites get a key, got " + base);
    ok(JSON.stringify(keys(null)) === JSON.stringify(base), "keys are stable over a rebuild");
    write(null);
    const order = loadModel(dir, { objDir: "d", bin: "", minObjects: 1, tool: "t", libs: "" });
    ok(suiteKey(order, "tests/x/sa.js", ["a.c:hi", "fa", "a.c:leaf", "fa"]).key === base[0], "a key does not depend on the order or repeats of the recorded names");
    const moved = (edit) => { const k = keys(edit); return (k[0] !== base[0] ? "A" : "") + (k[1] !== base[1] ? "B" : ""); };
    const sub = (p, x, y) => { if (!files[p].includes(x)) throw new Error("no " + x + " in " + p); return { [p]: files[p].replace(x, y) }; };
    const cases = [
        ["a function body that only A runs", sub("a.c", "return 1;", "return 2;"), "A"],
        ["a function nobody runs", sub("a.c", "return 5;", "return 6;"), ""],
        ["a comment and spacing", sub("a.c", "int fa", "/* x */\n\nint  fa"), ""],
        ["a new function nobody calls", sub("a.c", "int other", "int fresh(void) { return 0; }\nint other"), ""],
        ["a header macro", sub("h.h", "K 2", "K 3"), "AB"],
        ["a struct field", sub("h.h", "int a;", "long a;"), "AB"],
        ["a static inline in a header that A runs", sub("h.h", "return K;", "return K + 1;"), "A"],
        ["a static table", sub("b.c", "{ 4 }", "{ 5 }"), "B"],
        ["a table another object references", sub("data.c", "{ 1, 2 }", "{ 3, 2 }"), "B"],
        ["a constructor", sub("boot.c", "{ }", "{ (void)0; }"), "AB"],
        ["a removed function A ran", { "a.c": files["a.c"].replace("static int leaf(void) { return 1; }\n", "").replace("leaf() + ", "") }, "A"],
        ["an imported helper", sub("tests/lib/help.js", "v = 1", "v = 2"), "A"],
        ["a file the suite names", sub("tests/x/fix.txt", "one", "two"), "A"],
        ["a compiler flag", sub("flags", "-O1", "-O2"), "AB"],
    ];
    for (const [what, edit, want] of cases) { const got = moved(edit); ok(got === want, "key: " + what + " moves '" + want + "', got '" + got + "'"); }
    const state = (edit, key) => {
        write(edit);
        const store = { names: ["fa", "a.c:leaf", "a.c:hi"], records: new Map([["tests/x/sa.js", { key, ids: ["0", "1", "2"] }]]) };
        const k = currentKeys(loadModel(dir, { objDir: "d", bin: "", minObjects: 1, tool: "t", libs: "" }), store, ["tests/x/sa.js", "tests/x/sb.js"]);
        return k.get("tests/x/sa.js").state + (k.get("tests/x/sa.js").key === null ? "" : "+key") + "," + k.get("tests/x/sb.js").state;
    };
    ok(state(null, base[0]) === "ok+key,none", "currentKeys: an unchanged record is current, a missing one is none, got " + state(null, base[0]));
    ok(state(sub("a.c", "return 1;", "return 2;"), base[0]) === "stale,none", "currentKeys: a changed record hands out no key until measured again");
    write(null);
    const docKey = (edit) => { write(edit); return suiteKey(loadModel(dir, { objDir: "d", bin: "", minObjects: 1, tool: "t", libs: "" }), "tests/x/sd.js", ["fb"]).key; };
    const d0 = docKey(null);
    ok(d0 !== null && docKey({ "dynajs.d.ts": "bundle 2\n" }) === d0, "key: the generated bundle moves nothing");
    ok(docKey({ "src/m.d.ts": "module 2\n" }) !== d0, "key: a module d.ts moves the suites that read the bundle");
    write(null);
    const walkKey = (edit) => { write(edit); return suiteKey(loadModel(dir, { objDir: "d", bin: "", minObjects: 1, tool: "t", libs: "" }), "tests/x/sw.js", ["fb"]).key; };
    const w0 = walkKey(null);
    ok(w0 !== null && walkKey({ "src/m.d.ts": "module 3\n" }) !== w0 && walkKey({ "tests/x/fix.txt": "three\n" }) === w0, "key: a suite that walks src is keyed on every file under src");
    write(null);
    const stamp = (edit) => { write(edit); return inputStamp(jsModel(dir), "tests/x/sa.js"); };
    const s0 = stamp(null);
    ok(stamp({ "tests/x/sa.js": files["tests/x/sa.js"] + "print(2);\n" }) !== s0 && stamp({ "tests/lib/help.js": "export const v = 9;\n" }) !== s0 && stamp({ "tests/x/fix.txt": "nine\n" }) !== s0, "inputStamp moves with the suite, an import and a named file");
    ok(stamp({ "a.c": files["a.c"] + "\n" }) === s0, "inputStamp ignores a file the suite does not read");
    file.writeFile(dir + "/tests/x/se.js", 'Exec("a", [], { env: { A: "1" } });\n');
    ok(inputsOf(jsModel(dir), "tests/x/se.js").env === true && inputsOf(jsModel(dir), "tests/x/sa.js").env === false, "a replaced child environment is reported");
    write(null);
    sys.Exec("/usr/bin/touch", ["-t", "209901010000", dir + "/h.h"]);
    ok(/newer than/.test(loadModel(dir, { objDir: "d", bin: "", minObjects: 1, tool: "t", libs: "" }).stale || ""), "a source newer than its object: no keys at all");
    sys.Exec("/usr/bin/touch", [dir + "/h.h"]);
}
