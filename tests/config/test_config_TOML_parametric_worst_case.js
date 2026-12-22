// covers: contract dyna:config.TOML -- malformed and hostile TOML, INI and .env input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import { TOML, INI, Env, FrontMatter } from "dyna:config";

const t = suite("config-worst-case-TOML");

t.test("TOML syntax violations are SyntaxError", (a) => {
    for (const s of ["a", "a=", "=1", "a = 1 b = 2", "a=1\na=2", "[t]\n[t]", "[t\n", "a = [1", "a = {b=1,}", "a = \"x", "a = 'x\ny'", "a = tru", "a = 1.", "a = .5",
        "a = 0X1", "a = -0x1", "a = +0o7", "a = -0b1", "a.b=1\na=2", "a = \"\\q\"", "a = \"\u0001\"", "[[x]]\n[x]", "x = []\n[[x]]", "a = 2024-13-01", "a = 25:00:00"]) {
        a.throws(() => TOML.parse(s), SyntaxError, JSON.stringify(s));
    }
});

t.test("TOML.stringify refuses values TOML cannot hold", (a) => {
    const cyc = {};
    cyc.c = cyc;
    for (const [n, v] of [["null", { a: null }], ["undefined", { a: undefined }], ["function", { a() {} }], ["symbol", { a: Symbol() }], ["typed", { a: new Uint8Array(1) }],
        ["map", { a: new Map() }], ["set", { a: new Set() }], ["bad date", { a: new Date(NaN) }], ["int64", { a: 1n << 63n }], ["cycle", cyc], ["root array", [1]], ["root null", null]]) {
        a.throws(() => TOML.stringify(v), undefined, n);
    }
});

t.test("__proto__ and constructor keys never reach a prototype", (a) => {
    for (const parse of [() => TOML.parse('__proto__ = 1\n[constructor]\nx = 1'), () => INI.parse("__proto__=1\n[constructor]\nx=1\n[__proto__]\npolluted=1"),
        () => Env.parse("__proto__=1\nconstructor=2")]) {
        returnsOrThrowsError(a, parse, "parse");
        a.eq(({}).polluted, undefined);
        a.eq(typeof Object.prototype.constructor, "function");
        a.eq(Object.prototype.x, undefined);
    }
});

t.test("deep and huge documents", (a) => {
    for (const n of [200, sanScale(100000, 10000)]) {
        returnsOrThrowsError(a, () => TOML.parse("a = " + "[".repeat(n) + "]".repeat(n)), "deep array " + n);
        returnsOrThrowsError(a, () => TOML.parse("a = " + "{b=".repeat(n) + "1" + "}".repeat(n)), "deep table " + n);
        returnsOrThrowsError(a, () => TOML.parse("[" + "a.".repeat(n) + "a]\n"), "deep header " + n);
    }
    const keys = Array.from({ length: sanScale(50000, 5000) }, (_, i) => "k" + i + "=" + i).join("\n");
    a.eq(Object.keys(TOML.parse(keys)).length, keys.split("\n").length);
    a.eq(Object.keys(INI.parse(keys)).length, keys.split("\n").length);
});

await t.run();
