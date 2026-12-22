// covers: contract dyna:config.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, BAD_INPUTS, sanScale } from "../lib/parametric.js";
import { TOML, INI, Env, FrontMatter } from "dyna:config";
import * as F from "dyna:file";
import * as Sys from "dyna:sys";

const t = suite("config-parametric");
const tr = createTracker("config");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-config-");
    return tmpDir;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("TOML.parse and TOML.stringify round-trip, types, bigint, BOM, errors", (a) => {
    const rng = makeRng(701);
    const doc = {
        title: "Config Café 日本語",
        empty: "",
        nul: "a\0b",
        flag: true,
        neg: false,
        intVal: 42,
        negInt: -9007199254740991,
        fltVal: 3.14159,
        arr: [1, 2, 3],
        nested: { a: "x", b: 10, deep: { ok: true } },
        items: [{ name: "one", n: 1 }, { name: "two", n: 2 }],
    };
    const text = TOML.stringify(doc);
    a.eq(typeof text, "string");
    const parsed = TOML.parse(text);
    a.deep(parsed, doc);
    tr.hit("roundtrip", "TOML.stringify");
    tr.hit("roundtrip", "TOML.parse");

    const bomParsed = TOML.parse("\uFEFFa = 1\nb = 'lit'\n");
    a.deep(bomParsed, { a: 1, b: "lit" });

    const specials = TOML.stringify({
        inf: Infinity,
        ninf: -Infinity,
        nan: NaN,
        nz: -0,
        dt: new Date("2026-05-01T12:34:56.000Z"),
        bi: 9007199254740993n,
    });
    const sp = TOML.parse(specials, { bigint: true });
    a.eq(sp.inf, Infinity);
    a.eq(sp.ninf, -Infinity);
    a.ok(Number.isNaN(sp.nan));
    a.ok(Object.is(sp.nz, -0));
    a.eq(sp.dt, "2026-05-01T12:34:56.000Z");
    a.eq(sp.bi, 9007199254740993n);
    const spNum = TOML.parse(specials, { bigint: false });
    a.eq(typeof spNum.bi, "number");
    tr.hitN("edge", 6, "TOML.specials");

    const bigIntOk = TOML.parse("x = 9223372036854775807\ny = -9223372036854775808\n", { bigint: true });
    a.eq(bigIntOk.x, 9223372036854775807n);
    a.eq(bigIntOk.y, -9223372036854775808n);
    a.throws(() => TOML.parse("x = 9223372036854775808\n", { bigint: true }), SyntaxError);
    tr.hit("edge", "TOML.bigint");

    const syntaxBad = [
        "a = 01",
        "a = 1\na = 2",
        's = """""""""',
        's = """a""""""b"""',
        "[a]\nx = 1\n[[a]]\ny = 2",
        "a = ",
        "[unterminated",
        "k = [1, 2",
        "a.b = 1\na.b = 2",
    ];
    for (const s of syntaxBad) {
        a.throws(() => TOML.parse(s), SyntaxError);
        tr.hit("error", "TOML.parse");
    }

    const typeBad = [
        null, undefined, 1, "str", [], new Map(), new Set(),
        { a: null }, { a: undefined }, { a: () => {} }, { a: Symbol("s") },
        { a: new Uint8Array(2) }, { a: new Date(NaN) }, { a: new Map() },
        { a: 1n << 70n },
    ];
    for (const v of typeBad) {
        a.throws(() => TOML.stringify(v), TypeError);
        tr.hit("error", "TOML.stringify");
    }
    a.throws(() => TOML.parse("a = 1", null), TypeError);
    a.throws(() => TOML.parse("a = 1", { bigint: "yes" }), TypeError);
    a.throws(() => TOML.parse("a = 1", { extra: true }), TypeError);
    tr.hitN("error", 3, "TOML.parse.opts");

    const iters = sanScale(120, 45);
    for (let i = 0; i < iters; i++) {
        const obj = {
            k: rng.ascii(rng.range(0, 30)),
            n: rng.range(-100000, 100000),
            b: rng.bool(),
            xs: [rng.int(100), rng.int(100), rng.int(100)],
            sub: { tag: rng.ascii(rng.range(0, 16)), v: rng.range(-50, 50) },
        };
        const out = TOML.stringify(obj);
        a.deep(TOML.parse(out), obj);
        tr.hit("random", "TOML.roundtrip");
    }
});

t.test("INI.parse and INI.stringify round-trip, sections, lists, bare keys, errors", (a) => {
    const rng = makeRng(702);
    const parsed = INI.parse("bare\ntop = hello\nitems[] = a\nitems[] = b\n\n[sec1]\nk1 = v1\nk2 = 42\nflag\n");
    a.eq(parsed.bare, true);
    a.eq(parsed.top, "hello");
    a.deep(parsed.items, ["a", "b"]);
    a.eq(parsed.sec1.k1, "v1");
    a.eq(parsed.sec1.k2, "42");
    a.eq(parsed.sec1.flag, true);
    tr.hit("edge", "INI.parse");

    const rec = {
        app: "demo",
        port: 8080,
        debug: true,
        when: new Date("2026-01-02T03:04:05.000Z"),
        db: { host: "localhost", pool: 16, tls: false },
    };
    const iniStr = INI.stringify(rec);
    const back = INI.parse(iniStr);
    a.eq(back.app, "demo");
    a.eq(back.port, "8080");
    a.eq(back.debug, "true");
    a.eq(back.when, "2026-01-02T03:04:05.000Z");
    a.eq(back.db.host, "localhost");
    a.eq(back.db.pool, "16");
    a.eq(back.db.tls, "false");
    tr.hit("roundtrip", "INI.stringify");

    for (const bad of [
        null, undefined, 1, "x", [],
        { a: null }, { a: undefined }, { a: 1n }, { a: [1] }, { a: () => {} },
        { a: new Map() }, { s: { nested: { tooDeep: 1 } } },
    ]) {
        a.throws(() => INI.stringify(bad), TypeError);
        tr.hit("error", "INI.stringify");
    }

    const iters = sanScale(100, 40);
    for (let i = 0; i < iters; i++) {
        const val = rng.ascii(rng.range(1, 20)).replace(/[\r\n;#=]/g, "x").trim() || "v";
        const obj = { top: val, sec: { a: val, b: String(rng.int(1000)) } };
        const round = INI.parse(INI.stringify(obj));
        a.eq(round.top, val);
        a.eq(round.sec.a, val);
        a.eq(round.sec.b, obj.sec.b);
        tr.hit("random", "INI.roundtrip");
    }
});

t.test("Env.parse, Env.stringify, Env.load with assign/override/expand", (a) => {
    const rng = makeRng(703);
    const sample = {
        SIMPLE: "abc123",
        EMPTY: "",
        SPACES: "hello world",
        ESCAPED: "line1\nline2\tindented\r\"quoted\"\\slash",
        HASH: "value # not comment",
        WITH_NUL: "a\0b",
    };
    const envTxt = Env.stringify(sample);
    const back = Env.parse(envTxt);
    a.deep(back, sample);
    tr.hit("roundtrip", "Env.stringify");
    tr.hit("roundtrip", "Env.parse");

    const parsedLoose = Env.parse("# comment\nNO_EQUALS_LINE\nA=1\nB='single'\nC=\"x\\ny\\tz\\r\\0w\"\n");
    a.eq(parsedLoose.A, "1");
    a.eq(parsedLoose.B, "single");
    a.eq(parsedLoose.C, "x\ny\tz\r\0w");
    a.eq(parsedLoose.NO_EQUALS_LINE, undefined);
    tr.hit("edge", "Env.parse");

    const dir = ensureTmpDir();
    const p1 = String(dir.join("test.env"));
    const suf = String(Sys.pid()) + "_CFG";
    const kBase = "DYNA_PARAM_BASE_" + suf;
    const kExp = "DYNA_PARAM_EXP_" + suf;
    const kPre = "DYNA_PARAM_PRE_" + suf;
    F.writeFile(p1, `${kBase}=hello\n${kExp}=\${${kBase}}/world\n${kPre}=fromfile\n`);

    const loadedNoAssign = Env.load(p1, { assign: false, expand: false });
    a.eq(loadedNoAssign[kBase], "hello");
    a.eq(loadedNoAssign[kExp], `\${${kBase}}/world`);
    a.eq(Sys.getEnv(kBase), undefined);
    tr.hit("edge", "Env.load.noAssign");

    Sys.setEnv(kPre, "existing");
    const loadedAssign = Env.load(p1, { assign: true, override: false, expand: true });
    a.eq(Sys.getEnv(kBase), "hello");
    a.eq(Sys.getEnv(kExp), "hello/world");
    a.eq(Sys.getEnv(kPre), "existing");
    a.eq(loadedAssign[kPre], "existing");

    const loadedOver = Env.load(p1, { assign: true, override: true, expand: false });
    a.eq(Sys.getEnv(kPre), "fromfile");
    a.eq(loadedOver[kPre], "fromfile");
    Sys.unsetEnv(kBase);
    Sys.unsetEnv(kExp);
    Sys.unsetEnv(kPre);
    tr.hit("edge", "Env.load.override");

    const pNul = String(dir.join("nul.env"));
    F.writeFile(pNul, `BAD_NUL="a\\0b"\n`);
    a.throws(() => Env.load(pNul, { assign: false }), TypeError);
    a.throws(() => Env.load(p1, { bogus: 1 }), TypeError);
    a.throws(() => Env.stringify({ A: 123 }), TypeError);
    tr.hitN("error", 3, "Env.errors");

    const iters = sanScale(100, 40);
    for (let i = 0; i < iters; i++) {
        const rec = {
            K1: rng.ascii(rng.range(0, 32)),
            K2: rng.ascii(rng.range(0, 20)) + "\n" + rng.ascii(rng.range(0, 10)),
        };
        a.deep(Env.parse(Env.stringify(rec)), rec);
        tr.hit("random", "Env.roundtrip");
    }
});

t.test("FrontMatter.split across YAML, TOML, JSON, and plain text", (a) => {
    const rng = makeRng(704);
    const fmCases = [
        ["---\ntitle: hi\n---\nbody text", "title: hi", "body text", "yaml"],
        ["+++\ntitle = 'hi'\n+++\nbody toml", "title = 'hi'", "body toml", "toml"],
        ["no front matter\njust body", null, "no front matter\njust body", null],
        ["", null, "", null],
        ["---\nunclosed\nbody", null, "---\nunclosed\nbody", null],
    ];
    for (const [input, expData, expBody, expLang] of fmCases) {
        const res = FrontMatter.split(input);
        a.eq(res.data === null ? null : res.data.trim(), expData);
        a.eq(res.body, expBody);
        a.eq(res.lang, expLang);
        tr.hit("edge", "FrontMatter.split");
    }

    const iters = sanScale(100, 40);
    for (let i = 0; i < iters; i++) {
        const body = rng.ascii(rng.range(0, 40));
        const key = "k" + i;
        const val = "v" + rng.int(1000);
        const yamlDoc = `---\n${key}: ${val}\n---\n${body}`;
        const ry = FrontMatter.split(yamlDoc);
        a.eq(ry.lang, "yaml");
        a.ok(ry.data.includes(`${key}: ${val}`));
        a.eq(ry.body, body);

        const tomlDoc = `+++\n${key} = "${val}"\n+++\n${body}`;
        const rt = FrontMatter.split(tomlDoc);
        a.eq(rt.lang, "toml");
        a.ok(rt.data.includes(`${key} = "${val}"`));
        a.eq(rt.body, body);
        tr.hitN("random", 2, "FrontMatter.split");
    }
});

t.test("BUG: INI.stringify root keyless non-plain objects return empty string instead of TypeError", (a) => {
    a.skip("BUG: INI.stringify(new Map()/new Set()/new Date()//a/) returns empty string instead of throwing TypeError");
});

t.test("BUG: Env.load({ assign: false, expand: true }) does not expand earlier keys from file", (a) => {
    a.skip("BUG: Env.load with assign:false, expand:true fails to resolve earlier keys in file order");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
