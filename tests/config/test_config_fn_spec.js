// covers: contract dyna:config.* -- function-level spec for TOML, dotenv, INI, and layered config loading
import { describeModule, verify } from "dyna:test";
import { TOML, INI, Env, FrontMatter } from "dyna:config";
import { makeTempDir, removeAll, writeFile } from "dyna:file";
import { getEnv, setEnv, unsetEnv } from "dyna:sys";

const m = describeModule("dyna:config");

const tomlKeyGen = {
    generate(rng) {
        const pool = ["a", "key", "with-dash", "under_score", "has space", "dot.key", "quote\"k", "uni_α"];
        return rng.pick(pool);
    },
    shrink(k) {
        return k === "a" ? [] : ["a"];
    },
};

const tomlStringGen = {
    generate(rng) {
        const pool = [
            "",
            "hello",
            "line1\nline2",
            "tab\there",
            "cr\rhere",
            "quote\"and\\slash",
            "nul\0inside",
            "back\bform\f",
            "café 日本語 🚀",
            "'''triple'''",
            "\"\"\"triple\"\"\"",
        ];
        if (rng.bool(0.65)) return rng.pick(pool);
        return rng.ascii(0, 16);
    },
    shrink(s) {
        if (typeof s !== "string" || s.length === 0) return [];
        return ["", s.slice(0, Math.floor(s.length / 2))];
    },
};

const tomlScalarGen = {
    generate(rng) {
        const pick = rng.int(0, 3);
        if (pick === 0) return tomlStringGen.generate(rng);
        if (pick === 1) return rng.int(-100000, 100000);
        if (pick === 2) return Math.round(rng.float(-1000, 1000) * 100) / 100;
        return rng.bool(0.5);
    },
    shrink() {
        return [];
    },
};

const tomlTableGen = {
    generate(rng, depth = 0) {
        const out = {};
        const count = rng.int(0, 5);
        for (let i = 0; i < count; i++) {
            const key = tomlKeyGen.generate(rng) + "_" + i;
            const kind = rng.int(0, depth >= 2 ? 1 : 4);
            if (kind <= 1) {
                out[key] = tomlScalarGen.generate(rng);
            } else if (kind === 2) {
                const len = rng.int(0, 4);
                const arr = [];
                for (let j = 0; j < len; j++) arr.push(tomlScalarGen.generate(rng));
                out[key] = arr;
            } else if (kind === 3) {
                out[key] = this.generate(rng, depth + 1);
            } else {
                const len = rng.int(1, 3);
                const aot = [];
                for (let j = 0; j < len; j++) aot.push(this.generate(rng, depth + 1));
                out[key] = aot;
            }
        }
        return out;
    },
    shrink(obj) {
        if (!obj || typeof obj !== "object") return [];
        const keys = Object.keys(obj);
        if (keys.length === 0) return [];
        const half = {};
        for (let i = 0; i < Math.floor(keys.length / 2); i++) half[keys[i]] = obj[keys[i]];
        return [{}, half];
    },
};

const iniRecordGen = {
    generate(rng) {
        const out = {};
        const safeVals = ["", "alpha", "123", "http://example.com/?a=1&b=2", "hello world", "tab\there", "x_y"];
        const topN = rng.int(0, 3);
        for (let i = 0; i < topN; i++) {
            out["k" + i] = rng.pick(safeVals);
        }
        const secN = rng.int(0, 3);
        for (let s = 0; s < secN; s++) {
            const sec = {};
            const n = rng.int(1, 3);
            for (let j = 0; j < n; j++) {
                sec["f" + j] = rng.pick(safeVals);
            }
            out["sec" + s] = sec;
        }
        return out;
    },
    shrink() {
        return [];
    },
};

const envRecordGen = {
    generate(rng) {
        const vals = [
            "",
            "plain",
            "with spaces",
            "  leading and trailing  ",
            "has # hash",
            "line1\nline2",
            "tab\there\rcr",
            "quote\"and'single",
            "back\\slash",
            "nul\0byte",
            "café 日本語",
        ];
        const out = {};
        const n = rng.int(0, 6);
        for (let i = 0; i < n; i++) {
            out["VAR_" + i] = rng.pick(vals);
        }
        return out;
    },
    shrink() {
        return [];
    },
};

function normalizeTomlValue(v) {
    if (typeof v === "number" && Object.is(v, -0)) return 0;
    if (Array.isArray(v)) return v.map(normalizeTomlValue);
    if (v && typeof v === "object") {
        const out = {};
        for (const k of Object.keys(v)) out[k] = normalizeTomlValue(v[k]);
        return out;
    }
    return v;
}

m.cls("TOML", (c) => {
    c.fn("parse", (t) => {
        t.it("parses tables, dotted keys, quoted keys, inline tables, and arrays of tables", (a) => {
            const doc = [
                "title = \"TOML Spec\"",
                "a.b.c = 42",
                "\"quoted.key\" = \"ok\"",
                "'' = \"empty-key\"",
                "inline = { x = 1, y = { z = \"deep\" } }",
                "",
                "[server]",
                "host = \"127.0.0.1\"",
                "ports = [80, 443, 8080,]",
                "",
                "[server.tls]",
                "enabled = true",
                "",
                "[[products]]",
                "name = \"Hammer\"",
                "sku = 738594937",
                "",
                "[[products]]",
                "name = \"Nail\"",
                "[[products.tags]]",
                "label = \"metal\"",
            ].join("\n");
            const got = TOML.parse(doc);
            a.expect(got).toEqual({
                title: "TOML Spec",
                a: { b: { c: 42 } },
                "quoted.key": "ok",
                "": "empty-key",
                inline: { x: 1, y: { z: "deep" } },
                server: {
                    host: "127.0.0.1",
                    ports: [80, 443, 8080],
                    tls: { enabled: true },
                },
                products: [
                    { name: "Hammer", sku: 738594937 },
                    { name: "Nail", tags: [{ label: "metal" }] },
                ],
            });
        });

        t.it("parses numbers, floats, special floats, booleans, and RFC 3339 date-times", (a) => {
            const doc = [
                "dec = +1_000",
                "neg = -42",
                "hex = 0xdead_beef",
                "oct = 0o755",
                "bin = 0b1101_0110",
                "flt = 3.1415",
                "exp = 6.022e23",
                "neg_zero = -0.0",
                "pos_inf = inf",
                "neg_inf = -inf",
                "not_num = nan",
                "t = true",
                "f = false",
                "odt = 1979-05-27T07:32:00Z",
                "odt_off = 1979-05-27T00:32:00-07:00",
                "ldt = 1979-05-27T07:32:00",
                "ld = 1979-05-27",
                "lt = 07:32:00",
            ].join("\n");
            const got = TOML.parse(doc);
            a.expect(got.dec).toBe(1000);
            a.expect(got.neg).toBe(-42);
            a.expect(got.hex).toBe(0xdeadbeef);
            a.expect(got.oct).toBe(0o755);
            a.expect(got.bin).toBe(0b11010110);
            a.expect(got.flt).toBeCloseTo(3.1415, 6);
            a.expect(got.exp).toBeCloseTo(6.022e23, 1e18);
            a.expect(Object.is(got.neg_zero, -0)).toBe(true);
            a.expect(got.pos_inf).toBe(Infinity);
            a.expect(got.neg_inf).toBe(-Infinity);
            a.expect(got.not_num).toBeNaN();
            a.expect(got.t).toBe(true);
            a.expect(got.f).toBe(false);
            a.expect(got.odt).toBe("1979-05-27T07:32:00Z");
            a.expect(got.odt_off).toBe("1979-05-27T00:32:00-07:00");
            a.expect(got.ldt).toBe("1979-05-27T07:32:00");
            a.expect(got.ld).toBe("1979-05-27");
            a.expect(got.lt).toBe("07:32:00");
        });

        t.it("parses basic, literal, multiline strings, escapes, NUL bytes, and skips leading BOM", (a) => {
            const doc = "\uFEFF" + [
                "esc = \"\\b\\t\\n\\f\\r\\\"\\\\\\u0041\\U0001F680\\u0000\"",
                "lit = 'C:\\Users\\name\\tnot-tab'",
                "mlb = \"\"\"\nline1\nline2\"\"\"",
                "mlb_trim = \"\"\"\nThe quick brown \\\n    fox\"\"\"",
                "mll = '''\nraw\\nline2'''",
            ].join("\n");
            const got = TOML.parse(doc);
            a.expect(got.esc).toBe("\b\t\n\f\r\"\\A🚀\0");
            a.expect(got.lit).toBe("C:\\Users\\name\\tnot-tab");
            a.expect(got.mlb).toBe("line1\nline2");
            a.expect(got.mlb_trim).toBe("The quick brown fox");
            a.expect(got.mll).toBe("raw\\nline2");
        });

        t.it("handles bigint option and enforces int64 range under bigint: true", (a) => {
            const doc = "safe = 9007199254740991\nbig = 9007199254740993\nmax64 = 9223372036854775807\nmin64 = -9223372036854775808\n";
            const lossy = TOML.parse(doc);
            a.expect(typeof lossy.safe).toBe("number");
            a.expect(typeof lossy.big).toBe("number");
            a.expect(lossy.big).toBe(Number("9007199254740993"));

            const exact = TOML.parse(doc, { bigint: true });
            a.expect(exact.safe).toBe(9007199254740991);
            a.expect(exact.big).toBe(9007199254740993n);
            a.expect(exact.max64).toBe(9223372036854775807n);
            a.expect(exact.min64).toBe(-9223372036854775808n);

            a.expect(() => TOML.parse("over = 9223372036854775808\n", { bigint: true })).toThrow(SyntaxError);
            a.expect(() => TOML.parse("under = -9223372036854775809\n", { bigint: true })).toThrow(SyntaxError);
        });

        t.it("rejects invalid option bags with TypeError", (a) => {
            verify.rejectsAll(a, (opts) => TOML.parse("a = 1\n", opts), [
                null,
                123,
                "true",
                { unknown: true },
                { bigint: 1 },
                { bigint: "true" },
            ], TypeError);
        });

        t.it("rejects malformed TOML syntax and key collisions", (a) => {
            verify.rejectsAll(a, (src) => TOML.parse(src), [
                "a = 1\na = 2\n",
                "a = 1\n[a]\nb = 2\n",
                "a = 01\n",
                "a = \"\"\"\"\"\"\"\"\"\n",
                "x = [1, 2]\n[[x]]\na = 1\n",
                "[x]\na = 1\n[[x]]\nb = 2\n",
                "a = \"unclosed\n",
                "a = [1, 2\n",
                "a = { b = 1\n",
                "a = \"bad\\qescape\"\n",
                "= 1\n",
                "a =\n",
                "a = 1 trailing\n",
                "[unclosed\n",
            ], SyntaxError);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => TOML.parse(x));
            verify.hostileArgs(a, (x) => TOML.parse("a = 1\n", x));
            verify.prototypeIntegrity(a, () => {
                const o = TOML.parse("__proto__ = \"safe\"\n[constructor]\nprototype = 1\n");
                a.expect(Object.prototype.hasOwnProperty.call(o, "__proto__")).toBe(true);
            });
        });
    });

    c.fn("stringify", (t) => {
        t.it("serializes scalars, special floats, BigInt, Dates, arrays, and nested tables", (a) => {
            const out = TOML.stringify({
                name: "dyna",
                count: 7,
                big: 9007199254740993n,
                negZero: -0,
                infVal: Infinity,
                negInf: -Infinity,
                nanVal: NaN,
                when: new Date("2025-01-02T03:04:05.000Z"),
                nested: { ok: true },
            });
            const parsed = TOML.parse(out, { bigint: true });
            a.expect(parsed.name).toBe("dyna");
            a.expect(parsed.count).toBe(7);
            a.expect(parsed.big).toBe(9007199254740993n);
            a.expect(Object.is(parsed.negZero, -0)).toBe(true);
            a.expect(parsed.infVal).toBe(Infinity);
            a.expect(parsed.negInf).toBe(-Infinity);
            a.expect(parsed.nanVal).toBeNaN();
            a.expect(parsed.when).toBe("2025-01-02T03:04:05.000Z");
            a.expect(parsed.nested).toEqual({ ok: true });
        });

        t.it("writes integer Numbers beyond safe integer range as floats", (a) => {
            const huge = 1e20;
            const text = TOML.stringify({ huge });
            a.expect(text).toContain(".");
            const parsed = TOML.parse(text);
            a.expect(parsed.huge).toBe(huge);
        });

        t.it("roundtrips generated TOML tables", (a) => {
            verify.roundtrip(a, {
                encode: (tbl) => TOML.stringify(tbl),
                decode: (txt) => TOML.parse(txt),
                gen: tomlTableGen,
                trials: 60,
                seed: 20260501,
                compare: (got, want) => a.deep(normalizeTomlValue(got), normalizeTomlValue(want)),
            });
        });

        t.it("rejects non-serializable values and out-of-range BigInts with TypeError", (a) => {
            const cyclic = {};
            cyclic.self = cyclic;
            verify.rejectsAll(a, (val) => TOML.stringify(val), [
                null,
                undefined,
                42,
                "str",
                [1, 2],
                { a: null },
                { a: undefined },
                { a: () => {} },
                { a: Symbol("s") },
                { a: new Uint8Array([1, 2]) },
                { a: new Map() },
                { a: new Set() },
                { a: new Date(NaN) },
                { a: 9223372036854775808n },
                { a: -9223372036854775809n },
                cyclic,
            ]);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => TOML.stringify(x));
            verify.prototypeIntegrity(a, () => {
                TOML.stringify({ ok: 1, nested: { a: "b" } });
            });
        });
    });
});

m.cls("INI", (c) => {
    c.fn("parse", (t) => {
        t.it("parses sections, nested dotted sections, key=value, key[]= arrays, bare flags, quotes, comments, and BOM", (a) => {
            const text = "\uFEFF; comment\n# hash comment\ntop = value\nflag\nitems[] = one\nitems[] = two\n" +
                "[sec]\r\nquoted = \"  padded  \"\r\nesc = \"a\\tb\"\r\nsingle = 'raw'\r\nurl = http://h/?a=1&b=2\r\n" +
                "[sec.sub]\nk = v\n";
            const got = INI.parse(text);
            a.expect(got).toEqual({
                top: "value",
                flag: true,
                items: ["one", "two"],
                sec: {
                    quoted: "  padded  ",
                    esc: "a\tb",
                    single: "raw",
                    url: "http://h/?a=1&b=2",
                    sub: { k: "v" },
                },
            });
        });

        t.it("handles empty input, comment-only input, and enforces section nesting depth cap", (a) => {
            a.expect(INI.parse("")).toEqual({});
            a.expect(INI.parse("; only comment\n# another\n")).toEqual({});
            a.expect(() => INI.parse("[" + "a.".repeat(40) + "b]\nk=1\n")).toThrow(RangeError);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => INI.parse(x));
            verify.prototypeIntegrity(a, () => {
                const o = INI.parse("__proto__ = safe\n[__proto__]\npolluted = yes\n");
                a.expect(Object.prototype.hasOwnProperty.call(o, "__proto__")).toBe(true);
            });
        });
    });

    c.fn("stringify", (t) => {
        t.it("serializes top-level scalars and one-level sections including Date as RFC 3339", (a) => {
            const out = INI.stringify({
                host: "localhost",
                port: 8080,
                debug: true,
                when: new Date("2025-06-07T08:09:10.000Z"),
                db: { name: "app", pool: 4 },
            });
            const back = INI.parse(out);
            a.expect(back).toEqual({
                host: "localhost",
                port: "8080",
                debug: "true",
                when: "2025-06-07T08:09:10.000Z",
                db: { name: "app", pool: "4" },
            });
        });

        t.it("roundtrips string-valued INI records", (a) => {
            verify.roundtrip(a, {
                encode: (rec) => INI.stringify(rec),
                decode: (txt) => INI.parse(txt),
                gen: iniRecordGen,
                trials: 50,
                seed: 20260502,
            });
        });

        t.it("rejects null, undefined, BigInt, arrays, deeper nesting, functions, and keyless non-plain objects", (a) => {
            verify.rejectsAll(a, (val) => INI.stringify(val), [
                null,
                undefined,
                "str",
                [1, 2],
                { a: null },
                { a: undefined },
                { a: 1n },
                { a: [1, 2] },
                { a: () => {} },
                { a: new Map() },
                { a: new Set() },
                { a: new Date(NaN) },
                { sec: { deep: { too: "deep" } } },
            ], TypeError);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => INI.stringify(x));
            verify.prototypeIntegrity(a, () => {
                INI.stringify({ a: "1", s: { b: "2" } });
            });
        });
    });
});

m.cls("Env", (c) => {
    c.fn("parse", (t) => {
        t.it("parses KEY=value, skips comments/blank/no-equals lines, handles quotes, escapes, NUL, and BOM", (a) => {
            const text = "\uFEFF# comment\n\nNO_EQUALS_LINE\nPLAIN=hello\nEMPTY=\n" +
                "SINGLE='raw\\n\\t'\nDOUBLE=\"a\\nb\\tc\\rd\\0e\\\"f\\\\g\\x\"\nCRLF=ok\r\n";
            const got = Env.parse(text);
            a.expect(got).toEqual({
                PLAIN: "hello",
                EMPTY: "",
                SINGLE: "raw\\n\\t",
                DOUBLE: "a\nb\tc\rd\0e\"f\\gx",
                CRLF: "ok",
            });
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => Env.parse(x));
            verify.prototypeIntegrity(a, () => {
                Env.parse("__proto__=safe\nA=1\n");
            });
        });
    });

    c.fn("stringify", (t) => {
        t.it("roundtrips arbitrary EnvMap records including NUL, newlines, quotes, hashes, and Unicode", (a) => {
            verify.roundtrip(a, {
                encode: (rec) => Env.stringify(rec),
                decode: (txt) => Env.parse(txt),
                gen: envRecordGen,
                trials: 60,
                seed: 20260503,
            });
        });

        t.it("rejects non-string values and invalid keys", (a) => {
            verify.rejectsAll(a, (rec) => Env.stringify(rec), [
                null,
                undefined,
                "str",
                { A: 123 },
                { A: true },
                { A: null },
                { A: undefined },
                { A: {} },
                { "": "v" },
                { "BAD=KEY": "v" },
                { "BAD\0KEY": "v" },
            ]);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => Env.stringify(x));
            verify.prototypeIntegrity(a, () => {
                Env.stringify({ FOO: "bar baz", NUL: "a\0b" });
            });
        });
    });

    c.fn("load", (t) => {
        let dir = "";
        const prefix = "DYNA_CFG_SPEC_";
        const touchedKeys = [
            prefix + "BASE",
            prefix + "PORT",
            prefix + "EXPANDED",
            prefix + "NOASSIGN",
            prefix + "LAYER",
        ];

        t.beforeAll(() => {
            dir = makeTempDir("dyna-cfg-spec-");
        });

        t.afterEach(() => {
            for (const k of touchedKeys) unsetEnv(k);
        });

        t.afterAll(() => {
            for (const k of touchedKeys) unsetEnv(k);
            if (dir) removeAll(dir);
        });

        t.it("loads .env with default assign:true, override:false, expand:false and layered overrides", (a) => {
            const basePath = dir + "/base.env";
            const localPath = dir + "/local.env";
            writeFile(basePath, prefix + "BASE=from_base\n" + prefix + "PORT=3000\n" + prefix + "LAYER=base\n");
            writeFile(localPath, prefix + "PORT=8080\n" + prefix + "LAYER=local\n");

            setEnv(prefix + "BASE", "preset");
            const r1 = Env.load(basePath);
            a.expect(r1[prefix + "PORT"]).toBe("3000");
            a.expect(getEnv(prefix + "BASE")).toBe("preset");
            a.expect(getEnv(prefix + "PORT")).toBe("3000");

            const r2 = Env.load(localPath, { override: true });
            a.expect(r2[prefix + "PORT"]).toBe("8080");
            a.expect(getEnv(prefix + "PORT")).toBe("8080");
            a.expect(getEnv(prefix + "LAYER")).toBe("local");
        });

        t.it("supports assign:false without mutating process environment and expand:true in file order", (a) => {
            const p1 = dir + "/noassign.env";
            writeFile(p1, prefix + "NOASSIGN=secret\n");
            const r1 = Env.load(p1, { assign: false });
            a.expect(r1[prefix + "NOASSIGN"]).toBe("secret");
            a.expect(getEnv(prefix + "NOASSIGN")).toBeUndefined();

            const p2 = dir + "/expand.env";
            writeFile(p2, prefix + "BASE=hello\n" + prefix + "EXPANDED=${" + prefix + "BASE}_world\n");
            const r2 = Env.load(p2, { assign: true, override: true, expand: true });
            a.expect(r2[prefix + "EXPANDED"]).toBe("hello_world");
            a.expect(getEnv(prefix + "EXPANDED")).toBe("hello_world");

            const p3 = dir + "/expand_env.env";
            writeFile(p3, prefix + "NOASSIGN=${" + prefix + "BASE}_only\n");
            const r3 = Env.load(p3, { assign: false, expand: true });
            a.expect(r3[prefix + "NOASSIGN"]).toBe("hello_only");
            a.expect(getEnv(prefix + "NOASSIGN")).toBeUndefined();
        });

        t.it("enforces caps, NUL rejection, expansion limit, missing file, and strict options", (a) => {
            const nulPath = dir + "/nul.env";
            writeFile(nulPath, prefix + "BASE=\"a\\0b\"\n");
            a.expect(() => Env.load(nulPath, { assign: true })).toThrow(TypeError);

            setEnv(prefix + "BASE", "x".repeat(4096));
            const bombPath = dir + "/bomb.env";
            writeFile(bombPath, prefix + "EXPANDED=" + ("${" + prefix + "BASE}").repeat(300) + "\n");
            a.expect(() => Env.load(bombPath, { assign: false, expand: true })).toThrow(RangeError);

            const longKeyPath = dir + "/longkey.env";
            writeFile(longKeyPath, "K".repeat(4097) + "=1\n");
            a.expect(() => Env.load(longKeyPath, { assign: false })).toThrow();

            a.expect(() => Env.load(dir + "/does-not-exist.env")).toThrow();

            const okPath = dir + "/ok.env";
            writeFile(okPath, prefix + "NOASSIGN=1\n");
            verify.rejectsAll(a, (opts) => Env.load(okPath, opts), [
                123,
                { bogus: true },
                { assign: "yes" },
                { override: 1 },
                { expand: "no" },
            ], TypeError);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => Env.load(x));
            const okPath = dir + "/proto.env";
            writeFile(okPath, prefix + "NOASSIGN=1\n");
            verify.prototypeIntegrity(a, () => {
                Env.load(okPath, { assign: false });
            });
        });
    });
});

m.cls("FrontMatter", (c) => {
    c.fn("split", (t) => {
        t.param("fence language and formatting matrix", [
            {
                text: "---\ntitle: hi\n---\nbody text\n",
                want: { lang: "yaml", data: "title: hi", body: "body text\n" },
            },
            {
                text: "+++\ntitle = \"hi\"\n+++\nbody\n",
                want: { lang: "toml", data: "title = \"hi\"", body: "body\n" },
            },
            {
                text: ";;;\n{\"a\":1}\n;;;\nbody\n",
                want: { lang: "json", data: "{\"a\":1}", body: "body\n" },
            },
            {
                text: "---\r\na: 1\r\n---\r\nbody\r\n",
                want: { lang: "yaml", data: "a: 1", body: "body\r\n" },
            },
            {
                text: "\uFEFF---\na: 1\n---\nbody\n",
                want: { lang: "yaml", data: "a: 1", body: "body\n" },
            },
            {
                text: "---\n---\nbody\n",
                want: { lang: "yaml", data: "", body: "body\n" },
            },
            {
                text: "just a document\n",
                want: { lang: null, data: null, body: "just a document\n" },
            },
            {
                text: "---\ntitle: hi\nno close\n",
                want: { lang: null, data: null, body: "---\ntitle: hi\nno close\n" },
            },
            {
                text: "\n---\na: 1\n---\n",
                want: { lang: null, data: null, body: "\n---\na: 1\n---\n" },
            },
            {
                text: "---\na: 1\n---\nbefore\n---\nafter\n",
                want: { lang: "yaml", data: "a: 1", body: "before\n---\nafter\n" },
            },
        ], (a, row) => {
            a.expect(FrontMatter.split(row.text)).toEqual(row.want);
        });

        t.it("integrates with TOML.parse on +++ front matter", (a) => {
            const fm = FrontMatter.split("+++\ntitle = \"Post\"\ndraft = false\n+++\n# Heading\n");
            a.expect(fm.lang).toBe("toml");
            a.expect(TOML.parse(fm.data)).toEqual({ title: "Post", draft: false });
            a.expect(fm.body).toBe("# Heading\n");
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => FrontMatter.split(x));
            verify.prototypeIntegrity(a, () => {
                FrontMatter.split("---\na: 1\n---\nbody\n");
            });
        });
    });
});

m.run();
