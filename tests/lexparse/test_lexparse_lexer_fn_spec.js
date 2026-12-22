// covers: contract dyna:lexparse.* -- Lexer against a reference matcher (all match ends of a random pattern AST), plus hostile rules and inputs
import { Lexer } from "dyna:lexparse";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:lexparse");

let seed = 0x1f83d9ab;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const pick = (n) => (rnd() * n) | 0;
const ALPHA = "abc";

// Pattern AST: { t: "lit"|"cls"|"any"|"cat"|"alt"|"star"|"plus"|"opt"|"rep", ... }
function genNode(depth) {
    const r = depth <= 0 ? pick(3) : pick(9);
    switch (r) {
        case 0: return { t: "lit", c: ALPHA[pick(3)] };
        case 1: { const set = new Set(); for (const ch of ALPHA) if (rnd() < 0.5) set.add(ch); if (!set.size) set.add("a"); return { t: "cls", set, neg: rnd() < 0.3 }; }
        case 2: return rnd() < 0.2 ? { t: "any" } : { t: "lit", c: ALPHA[pick(3)] };
        case 3: case 4: return { t: "cat", a: genNode(depth - 1), b: genNode(depth - 1) };
        case 5: return { t: "alt", a: genNode(depth - 1), b: genNode(depth - 1) };
        case 6: return { t: ["star", "plus", "opt"][pick(3)], a: genNode(depth - 1) };
        case 7: { const lo = pick(3); return { t: "rep", a: genNode(depth - 1), lo, hi: rnd() < 0.2 ? -1 : lo + pick(3) }; }
        default: return { t: "cat", a: genNode(depth - 1), b: genNode(depth - 1) };
    }
}
function show(n) {
    switch (n.t) {
        case "lit": return n.c;
        case "any": return ".";
        case "cls": return "[" + (n.neg ? "^" : "") + [...n.set].join("") + "]";
        case "cat": return "(?:" + show(n.a) + show(n.b) + ")";
        case "alt": return "(?:" + show(n.a) + "|" + show(n.b) + ")";
        case "star": return "(?:" + show(n.a) + ")*";
        case "plus": return "(?:" + show(n.a) + ")+";
        case "opt": return "(?:" + show(n.a) + ")?";
        default: return "(?:" + show(n.a) + "){" + n.lo + (n.hi < 0 ? ",}" : n.hi === n.lo ? "}" : "," + n.hi + "}");
    }
}
// Every end position e (>= i) such that s[i..e) matches n.
function ends(n, s, i) {
    const out = new Set();
    switch (n.t) {
        case "lit": if (s[i] === n.c) out.add(i + 1); break;
        case "any": if (i < s.length && s[i] !== "\n") out.add(i + 1); break;
        case "cls": if (i < s.length && n.set.has(s[i]) !== n.neg) out.add(i + 1); break;
        case "cat": for (const e of ends(n.a, s, i)) for (const f of ends(n.b, s, e)) out.add(f); break;
        case "alt": for (const e of ends(n.a, s, i)) out.add(e); for (const e of ends(n.b, s, i)) out.add(e); break;
        case "opt": out.add(i); for (const e of ends(n.a, s, i)) out.add(e); break;
        case "star": case "plus": {
            let cur = new Set([i]);
            const seen = new Set([i]);
            if (n.t === "star") out.add(i);
            while (cur.size) {
                const nx = new Set();
                for (const p of cur) for (const e of ends(n.a, s, p)) { out.add(e); if (!seen.has(e)) { seen.add(e); nx.add(e); } }
                cur = nx;
            }
            if (n.t === "plus") { /* out already holds only >= 1 repetition ends */ }
            break;
        }
        default: {
            let cur = new Set([i]);
            for (let k = 0; k < n.lo; k++) { const nx = new Set(); for (const p of cur) for (const e of ends(n.a, s, p)) nx.add(e); cur = nx; }
            for (const e of cur) out.add(e);
            if (n.hi < 0) {
                const seen = new Set(cur);
                while (cur.size) { const nx = new Set(); for (const p of cur) for (const e of ends(n.a, s, p)) if (!seen.has(e)) { seen.add(e); nx.add(e); out.add(e); } cur = nx; }
            } else {
                for (let k = n.lo; k < n.hi; k++) { const nx = new Set(); for (const p of cur) for (const e of ends(n.a, s, p)) { nx.add(e); out.add(e); } cur = nx; }
            }
        }
    }
    return out;
}
function nullable(n) { return ends(n, "", 0).has(0); }
function refTokens(asts, skips, s) {
    const kinds = [], starts = [], endsA = [];
    let i = 0, errAt = -1;
    while (i < s.length) {
        let best = -1, rule = -1;
        asts.forEach((a, k) => { for (const e of ends(a, s, i)) if (e > i && e > best) { best = e; rule = k; } });
        if (best < 0) { if (errAt < 0) errAt = i; i++; continue; }
        if (errAt >= 0) { kinds.push(65535); starts.push(errAt); endsA.push(i); errAt = -1; }
        if (!skips[rule]) { kinds.push(rule); starts.push(i); endsA.push(best); }
        i = best;
    }
    if (errAt >= 0) { kinds.push(65535); starts.push(errAt); endsA.push(s.length); }
    return { kinds, starts, ends: endsA };
}
const toArr = (t) => ({ kinds: Array.from(t.kinds), starts: Array.from(t.starts), ends: Array.from(t.ends) });

m.cls("Lexer", (c) => {
    c.fn("core", (t) => {
        t.it("tokenizes a small language with maximal munch, priorities, skips and byte offsets", (a) => {
            const lx = new Lexer([
                { name: "ws", pattern: "[ \\t\\r\\n]+", skip: true },
                { name: "kw", pattern: "if|else|while" },
                { name: "id", pattern: "[a-zA-Z_]\\w*" },
                { name: "num", pattern: "\\d+(?:\\.\\d+)?" },
                { name: "str", pattern: "\"(?:[^\"\\\\]|\\\\.)*\"" },
                { name: "op", pattern: "[-+*/=<>!]=?|[(){};,]" },
            ]);
            a.expect(lx.names).toEqual(["ws", "kw", "id", "num", "str", "op"]);
            a.expect(lx.ruleCount).toBe(6);
            const src = "if (x1 >= 3.5) { y = \"a\\\"b\"; } iffy";
            const r = lx.tokenize(src);
            const words = [];
            for (let i = 0; i < r.count; i++) words.push(lx.names[r.kinds[i]] + ":" + src.slice(r.starts[i], r.ends[i]));
            a.expect(words).toEqual(["kw:if", "op:(", "id:x1", "op:>=", "num:3.5", "op:)", "op:{", "id:y", "op:=", "str:\"a\\\"b\"", "op:;", "op:}", "id:iffy"]);
            a.expect(r.errors).toBe(0);
            a.expect(r.kinds.length).toBe(r.count);
        });
        t.it("reports offsets in UTF-8 bytes and matches multi-byte literals as one atom", (a) => {
            const lx = new Lexer([{ name: "e", pattern: "é+" }, { name: "w", pattern: "[a-z]+" }, { name: "sp", pattern: " ", skip: true }]);
            const r = lx.tokenize("ab éé cd");
            a.expect(Array.from(r.starts)).toEqual([0, 3, 8]);
            a.expect(Array.from(r.ends)).toEqual([2, 7, 10]);
            a.expect(Array.from(r.kinds)).toEqual([1, 0, 1]);
            a.expect(Array.from(lx.tokenize(new TextEncoder().encode("é")).ends)).toEqual([2]);
        });
        t.it("groups unmatched bytes into ERROR tokens, and strict mode throws with the offset", (a) => {
            const lx = new Lexer([{ name: "d", pattern: "\\d+" }]);
            const r = lx.tokenize("12??34?");
            a.expect(Array.from(r.kinds)).toEqual([0, Lexer.ERROR, 0, Lexer.ERROR]);
            a.expect(Array.from(r.starts)).toEqual([0, 2, 4, 6]);
            a.expect(r.errors).toBe(2);
            let err = null;
            try { lx.tokenize("12x", { strict: true }); } catch (e) { err = e; }
            a.expect(err instanceof SyntaxError).toBe(true);
            a.expect(err.offset).toBe(2);
            a.expect(lx.tokenize("123", { strict: true }).count).toBe(1);
        });
        t.it("supports ignoreCase, bounded repeats, classes, escapes and nesting", (a) => {
            const lx = new Lexer([
                { name: "kw", pattern: "select", ignoreCase: true },
                { name: "hex", pattern: "0x[0-9a-fA-F]{2,4}" },
                { name: "ip", pattern: "(?:\\d{1,3}\\.){3}\\d{1,3}" },
                { name: "nl", pattern: "\\x0a", skip: true },
                { name: "sp", pattern: " +", skip: true },
                { name: "any", pattern: "[^ \\n]" },
            ]);
            const r = lx.tokenize("SeLeCt 0xAB 0xABCDE 10.0.0.255\nz");
            const got = [];
            for (let i = 0; i < r.count; i++) got.push(lx.names[r.kinds[i]]);
            a.expect(got).toEqual(["kw", "hex", "hex", "any", "ip", "any"]);
        });
        t.it("accepts string, ArrayBuffer, typed-array and empty inputs", (a) => {
            const lx = new Lexer([{ name: "w", pattern: "\\w+" }, { name: "s", pattern: " +", skip: true }]);
            const bytes = new TextEncoder().encode("ab cd");
            for (const x of ["ab cd", bytes, bytes.buffer, new Uint8Array(bytes.buffer, 3, 2), new Uint16Array(new Uint8Array([97, 0, 98, 0]).buffer)])
                a.expect(lx.tokenize(x).count).toBeGreaterThan(0);
            a.expect(lx.tokenize("").count).toBe(0);
            a.expect(lx.tokenize(new ArrayBuffer(0)).count).toBe(0);
            a.expect(Array.from(lx.tokenize(new Uint8Array(bytes.buffer, 3, 2)).starts)).toEqual([0]);
        });
        t.it("tokenizes a megabyte in order, with non-overlapping spans", (a) => {
            const lx = new Lexer([{ name: "id", pattern: "[a-z]+" }, { name: "n", pattern: "\\d+" }, { name: "sp", pattern: "[ \\n]+", skip: true }]);
            const chunk = "alpha 123 beta\n9 gamma ";
            const src = chunk.repeat(Math.ceil(1048576 / chunk.length));
            const r = lx.tokenize(src);
            let prev = 0, ok = true;
            for (let i = 0; i < r.count; i++) { if (r.starts[i] < prev || r.ends[i] <= r.starts[i]) ok = false; prev = r.ends[i]; }
            a.expect(ok).toBe(true);
            a.expect(r.count).toBe(5 * (src.length / chunk.length));
        });
    });

    c.fn("model", (t) => {
        t.it("matches a reference matcher on random pattern sets and inputs", (a) => {
            let checked = 0;
            for (let iter = 0; iter < 250; iter++) {
                const nr = 1 + pick(4), asts = [], rules = [], skips = [];
                for (let k = 0; k < nr; k++) {
                    let n, tries = 0;
                    do { n = genNode(3); } while (nullable(n) && ++tries < 20);
                    if (nullable(n)) n = { t: "lit", c: "a" };
                    asts.push(n);
                    skips.push(rnd() < 0.2);
                    rules.push({ name: "r" + k, pattern: show(n), skip: skips[k] });
                }
                const lx = new Lexer(rules);
                for (let q = 0; q < 6; q++) {
                    let s = "";
                    const len = pick(14);
                    for (let i = 0; i < len; i++) s += rnd() < 0.08 ? "z" : ALPHA[pick(3)];
                    const want = refTokens(asts, skips, s);
                    const got = toArr(lx.tokenize(s));
                    if (JSON.stringify(got) !== JSON.stringify(want)) a.fail("mismatch on " + JSON.stringify(rules.map((r) => r.pattern)) + " input " + JSON.stringify(s) + ": got " + JSON.stringify(got) + " want " + JSON.stringify(want));
                    checked++;
                }
            }
            a.expect(checked).toBe(1500);
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects bad rules and patterns with a RangeError or TypeError", (a) => {
            const bad = (rules, E = RangeError, opts) => a.expect(() => new Lexer(rules, opts)).toThrow(E);
            const r = (pattern, extra = {}) => [{ name: "x", pattern, ...extra }];
            bad([]);
            bad("x", TypeError);
            bad([1], TypeError);
            bad([{ name: 1, pattern: "a" }], TypeError);
            bad([{ name: "x" }], TypeError);
            bad([{ name: "", pattern: "a" }]);
            bad([{ name: "x", pattern: "" }]);
            bad([{ name: "x", pattern: "a" }, { name: "x", pattern: "b" }]);
            bad([{ name: "x", pattern: "a\u0000b" }]);
            bad(r("a*"));
            bad(r("(?:a|)"));
            bad(r("a?"));
            bad(r("(a"));
            bad(r("a)"));
            bad(r("["));
            bad(r("[]"));
            bad(r("[b-a]"));
            bad(r("\\q"));
            bad(r("\\x1"));
            bad(r("a**x"));
            bad(r("*a"));
            bad(r("^a"));
            bad(r("a$"));
            bad(r("a{2,1}"));
            bad(r("a{1001}"));
            bad(r("a{"));
            bad(r("(?=a)"));
            bad(r("(".repeat(65) + "a" + ")".repeat(65)));
            bad(r("a", { skip: 1 }), TypeError);
            bad(r("a"), TypeError, 5);
            bad(r("a"), TypeError, { bogus: 1 });
            bad(r("a"), RangeError, { maxStates: 0 });
            bad(Array.from({ length: 4097 }, (_, i) => ({ name: "n" + i, pattern: "a" })));
            bad(r("a".repeat(4097)));
            bad([{ name: "x".repeat(256), pattern: "a" }]);
        });
        t.it("caps state blowup with maxStates and the table size", (a) => {
            const hard = [{ name: "x", pattern: "(?:a|b)*a(?:a|b){12}" }];
            a.expect(() => new Lexer(hard, { maxStates: 100 })).toThrow(RangeError);
            a.expect(new Lexer(hard).stateCount).toBeGreaterThan(8000);
            a.expect(() => new Lexer([{ name: "x", pattern: "(?:a|b)*a(?:a|b){21}" }])).toThrow(RangeError);
            a.expect(() => new Lexer([{ name: "x", pattern: "(?:a{1,1000}){1,1000}b" }])).toThrow(RangeError);
        });
        t.it("accepts exactly the documented limits", (a) => {
            const rules = [{ name: "x", pattern: "(?:a|b)*a(?:a|b){5}" }];
            const n = new Lexer(rules).stateCount - 1;
            a.expect(new Lexer(rules, { maxStates: n }).stateCount).toBe(n + 1);
            a.expect(() => new Lexer(rules, { maxStates: n - 1 })).toThrow(RangeError);
            a.expect(new Lexer([{ name: "x", pattern: "a{1000}" }]).ruleCount).toBe(1);
            a.expect(new Lexer([{ name: "x", pattern: "a{1000,}" }]).ruleCount).toBe(1);
            a.expect(() => new Lexer([{ name: "x", pattern: "a{1001,}" }])).toThrow(RangeError);
            a.expect(() => new Lexer([{ name: "x", pattern: "a{1001}" }])).toThrow(RangeError);
        });
        t.it("survives hostile rule objects, getters and proxies", (a) => {
            let calls = 0;
            const evil = { get name() { calls++; throw new Error("boom"); }, pattern: "a" };
            a.expect(() => new Lexer([evil])).toThrow(Error);
            a.expect(() => new Lexer(new Proxy([{ name: "x", pattern: "a" }], { get() { throw new Error("trap"); } }))).toThrow(Error);
            const once = { get name() { return "n"; }, get pattern() { return "a"; } };
            a.expect(new Lexer([once]).ruleCount).toBe(1);
            a.expect(() => new Lexer([{ name: { toString() { return "x"; } }, pattern: "a" }])).toThrow(TypeError);
            a.expect(calls).toBe(1);
        });
        t.it("rejects bad inputs and hostile tokenize arguments", (a) => {
            const lx = new Lexer([{ name: "a", pattern: "a+" }]);
            a.expect(() => lx.tokenize()).toThrow(TypeError);
            a.expect(() => lx.tokenize(1)).toThrow(TypeError);
            a.expect(() => lx.tokenize({})).toThrow(TypeError);
            a.expect(() => lx.tokenize("a", 1)).toThrow(TypeError);
            a.expect(() => lx.tokenize("a", { strict: 1 })).toThrow(TypeError);
            a.expect(() => lx.tokenize("a", { bogus: true })).toThrow(TypeError);
            const ab = new ArrayBuffer(8), view = new Uint8Array(ab);
            structuredClone(ab, { transfer: [ab] });
            a.expect(() => lx.tokenize(view)).toThrow(TypeError);
            a.expect(() => Lexer.prototype.tokenize.call({}, "a")).toThrow(TypeError);
            const gone = new ArrayBuffer(8);
            structuredClone(gone, { transfer: [gone] });
            a.expect(() => lx.tokenize(gone)).toThrow(TypeError);
            verify.hostileArgs(a, (x) => lx.tokenize(x));
            verify.prototypeIntegrity(a, () => { lx.tokenize("aaa"); new Lexer([{ name: "q", pattern: "q" }]); });
        });
        t.it("handles NUL bytes, high bytes and lone surrogates in the input", (a) => {
            const lx = new Lexer([{ name: "z", pattern: "\\0+" }, { name: "h", pattern: "[\\x80-\\xff]+" }, { name: "a", pattern: "a" }]);
            const r = lx.tokenize(Uint8Array.of(0, 0, 97, 200, 201, 0));
            a.expect(Array.from(r.kinds)).toEqual([0, 2, 1, 0]);
            a.expect(lx.tokenize("a\u0000a").count).toBe(3);
            a.expect(() => lx.tokenize("a\ud800a")).not.toThrow();
        });
    });
});

m.run();
