// covers: contract dyna:lexparse.* -- Parser (PEG + pratt) against reference parsers: arithmetic precedence climbing and JSON, plus grammar errors, limits and hostile input
import { Lexer, Parser } from "dyna:lexparse";
import { describeModule, verify } from "dyna:test";
import * as sys from "dyna:sys";

const m = describeModule("dyna:lexparse");

let seed = 0x5be0cd19;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const pick = (n) => (rnd() * n) | 0;

// s-expression of a node: kind(children) with token leaves as kind:'text'
function dump(res, src) {
    const { tree, tokens } = res;
    const bytes = new TextEncoder().encode(src);
    const names = tree.kinds;
    const rec = (i) => {
        const kids = Array.from(tree.children(i));
        if (!kids.length && tree.span(i)[1] - tree.span(i)[0] === 1 && res.leaf.has(names[tree.kind(i)])) {
            const t = tree.span(i)[0];
            return names[tree.kind(i)] + ":'" + new TextDecoder().decode(bytes.subarray(tokens.starts[t], tokens.ends[t])) + "'";
        }
        return names[tree.kind(i)] + "(" + kids.map(rec).join(" ") + ")";
    };
    return rec(0);
}
const run = (p, src, leaf) => { const r = p.parse(src); r.leaf = new Set(leaf); return dump(r, src); };

const calcLexer = new Lexer([
    { name: "ws", pattern: "[ \\t]+", skip: true },
    { name: "num", pattern: "\\d+" },
    { name: "id", pattern: "[a-z]+" },
    { name: "op", pattern: "\\*\\*|[-+*/(),]" },
]);
const CALC = `
program <- expr
expr <- pratt primary {
    infix left 10 "+" "-"
    infix left 20 "*" "/"
    infix right 30 "**"
    prefix 40 "-"
    postfix 50 call
}
primary <- num / id / ~"(" expr ~")"
call <- ~"(" (expr (~"," expr)*)? ~")"
`;
const LEAF = ["num", "id", "op"];

// Reference: recursive descent mirroring the documented binding rules, over a random expression tree rendered with explicit parentheses.
function genExpr(d) {
    const r = d <= 0 ? pick(2) : pick(7);
    if (r === 0) return { t: "num", v: String(pick(100)) };
    if (r === 1) return { t: "id", v: "xyz"[pick(3)] };
    if (r === 2 || r === 3) return { t: "bin", op: ["+", "-", "*", "/", "**"][pick(5)], a: genExpr(d - 1), b: genExpr(d - 1) };
    if (r === 4) return { t: "neg", a: genExpr(d - 1) };
    if (r === 5) return { t: "call", f: genExpr(d - 1), args: Array.from({ length: pick(3) }, () => genExpr(d - 1)) };
    return { t: "paren", a: genExpr(d - 1) };
}
function show(n) {
    switch (n.t) {
        case "num": case "id": return n.v;
        case "bin": return show(n.a) + " " + n.op + " " + show(n.b);
        case "neg": return "-" + show(n.a);
        case "call": return show(n.f) + "(" + n.args.map(show).join(", ") + ")";
        default: return "(" + show(n.a) + ")";
    }
}
const PREC = { "+": [10, 0], "-": [10, 0], "*": [20, 0], "/": [20, 0], "**": [30, 1] };
function refParse(src) {
    const toks = src.match(/\d+|[a-z]+|\*\*|[-+*/(),]/g);
    let p = 0;
    const leaf = (t) => (/^\d/.test(t) ? "num" : /^[a-z]/.test(t) ? "id" : "op") + ":'" + t + "'";
    function primary() {
        const t = toks[p++];
        if (t === "(") { const e = expr(0); p++; return "primary(" + e + ")"; }
        return "primary(" + leaf(t) + ")";
    }
    function expr(min) {
        let lhs;
        if (toks[p] === "-") { p++; lhs = "expr(" + leaf("-") + " " + expr(40) + ")"; } else lhs = primary();
        for (;;) {
            const t = toks[p];
            if (t !== undefined && PREC[t] && PREC[t][0] >= min) {
                p++;
                const rhs = expr(PREC[t][1] ? PREC[t][0] : PREC[t][0] + 1);
                lhs = "expr(" + lhs + " " + leaf(t) + " " + rhs + ")";
            } else if (t === "(" && 50 >= min) {
                p++;
                const args = [];
                if (toks[p] !== ")") { args.push(expr(0)); while (toks[p] === ",") { p++; args.push(expr(0)); } }
                p++;
                lhs = "call(" + [lhs, ...args].join(" ") + ")";
            } else break;
        }
        return lhs;
    }
    return "program(" + expr(0) + ")";
}

m.cls("Parser", (c) => {
    c.fn("pratt", (t) => {
        t.it("builds the expected tree for precedence, associativity, prefix and postfix", (a) => {
            const p = new Parser(CALC, calcLexer);
            a.expect(p.rules).toEqual(["program", "expr", "primary", "call"]);
            a.expect(run(p, "1+2*3", LEAF)).toBe("program(expr(primary(num:'1') op:'+' expr(primary(num:'2') op:'*' primary(num:'3'))))");
            a.expect(run(p, "1-2-3", LEAF)).toBe("program(expr(expr(primary(num:'1') op:'-' primary(num:'2')) op:'-' primary(num:'3')))");
            a.expect(run(p, "2**3**4", LEAF)).toBe("program(expr(primary(num:'2') op:'**' expr(primary(num:'3') op:'**' primary(num:'4'))))");
            a.expect(run(p, "-x**2", LEAF)).toBe("program(expr(expr(op:'-' primary(id:'x')) op:'**' primary(num:'2')))");
            a.expect(run(p, "f(1, y)(2)", LEAF)).toBe("program(call(call(primary(id:'f') primary(num:'1') primary(id:'y')) primary(num:'2')))");
            a.expect(run(p, "(1+2)*3", LEAF)).toBe("program(expr(primary(expr(primary(num:'1') op:'+' primary(num:'2'))) op:'*' primary(num:'3')))");
        });
        t.it("matches a reference precedence-climbing parser on random expressions", (a) => {
            const p = new Parser(CALC, calcLexer);
            let n = 0;
            for (let i = 0; i < 400; i++) {
                const src = show(genExpr(4));
                a.expect(run(p, src, LEAF)).toBe(refParse(src));
                n++;
            }
            a.expect(n).toBe(400);
        });
        t.it("parses a long left-leaning chain in linear space", (a) => {
            const p = new Parser(CALC, calcLexer);
            const src = Array.from({ length: 20000 }, (_, i) => String(i % 10)).join(" + ");
            const r = p.parse(src);
            a.expect(r.tokens.count).toBe(39999);
            a.expect(r.tree.size).toBeLessThan(120001);
            a.expect(r.tree.kindName(0)).toBe("program");
        });
    });

    c.fn("peg", (t) => {
        const jl = new Lexer([
            { name: "ws", pattern: "[ \\t\\n]+", skip: true },
            { name: "str", pattern: "\"(?:[^\"\\\\]|\\\\.)*\"" },
            { name: "num", pattern: "-?\\d+(?:\\.\\d+)?" },
            { name: "lit", pattern: "true|false|null" },
            { name: "punct", pattern: "[{}\\[\\],:]" },
        ]);
        const JSON_G = `
value <- obj / arr / str / num / lit
obj <- ~"{" (pair (~"," pair)*)? ~"}"
pair <- str ~":" value
arr <- ~"[" (value (~"," value)*)? ~"]"
`;
        const jleaf = ["str", "num", "lit"];
        const refJson = (v) => {
            if (v === null || typeof v === "boolean") return "value(lit:'" + v + "')";
            if (typeof v === "number") return "value(num:'" + v + "')";
            if (typeof v === "string") return "value(str:'" + JSON.stringify(v) + "')";
            if (Array.isArray(v)) return "value(arr(" + v.map(refJson).join(" ") + "))";
            return "value(obj(" + Object.keys(v).map((k) => "pair(str:'" + JSON.stringify(k) + "' " + refJson(v[k]) + ")").join(" ") + "))";
        };
        const genJson = (d) => {
            const r = d <= 0 ? pick(4) : pick(7);
            if (r === 0) return null;
            if (r === 1) return rnd() < 0.5;
            if (r === 2) return pick(2000) - 1000;
            if (r === 3) return "s" + pick(50) + (rnd() < 0.3 ? "\\\"" : "");
            if (r <= 5) return Array.from({ length: pick(4) }, () => genJson(d - 1));
            const o = {};
            for (let i = pick(4); i > 0; i--) o["k" + pick(9)] = genJson(d - 1);
            return o;
        };
        t.it("parses JSON like a reference and keeps the grammar's structure", (a) => {
            const p = new Parser(JSON_G, jl);
            for (let i = 0; i < 200; i++) {
                const v = genJson(4);
                const src = JSON.stringify(v, null, rnd() < 0.5 ? 2 : 0);
                const r = p.parse(src);
                r.leaf = new Set(jleaf);
                a.expect(dump(r, src)).toBe(refJson(v));
            }
        });
        t.it("supports predicates, ordered choice, any-token, repetition, drop and inline rules", (a) => {
            const lx = new Lexer([{ name: "ws", pattern: " +", skip: true }, { name: "id", pattern: "[a-z]+" }, { name: "num", pattern: "\\d+" }, { name: "p", pattern: "[;=]" }]);
            const p = new Parser(`
prog <- stmt+
stmt <- assign / call
assign <- !kw name ~"=" num ~";"
call <- kw ~";"
kw <- "if" / "while"
name <- id
`, lx);
            a.expect(run(p, "x = 1; y = 22; if;", ["id", "num"])).toBe("prog(stmt(assign(name(id:'x') num:'1')) stmt(assign(name(id:'y') num:'22')) stmt(call(kw(id:'if'))))");
            a.expect(() => p.parse("if = 3;")).toThrow(SyntaxError);
            const q = new Parser("s <- _x+ end\n_x <- id\nend <- ';'", lx);
            a.expect(run(q, "a b c ;", ["id", "p"])).toBe("s(id:'a' id:'b' id:'c' end(p:';'))");
            const r = new Parser("s <- &(id num) id num .", lx);
            a.expect(run(r, "a 1 ;", ["id", "num", "p"])).toBe("s(id:'a' num:'1' p:';')");
            a.expect(() => r.parse("a b ;")).toThrow(SyntaxError);
            const o = new Parser("s <- id? num* ';'", lx);
            a.expect(run(o, ";", ["p"])).toBe("s(p:';')");
            a.expect(run(o, "a 1 2 ;", ["id", "num", "p"])).toBe("s(id:'a' num:'1' num:'2' p:';')");
        });
        t.it("reports the furthest failure with offset, token index and expected names", (a) => {
            const p = new Parser(JSON_G, jl);
            let err = null;
            try { p.parse("{\"a\": [1, 2,, 3]}"); } catch (e) { err = e; }
            a.expect(err instanceof SyntaxError).toBe(true);
            a.expect(err.offset).toBe(12);
            a.expect(err.token).toBe(8);
            a.expect(err.expected).toContain("str");
            a.expect(err.expected).toContain("num");
            a.expect(err.message).toContain("unexpected punct");
            try { p.parse("[1] 2"); } catch (e) { err = e; }
            a.expect(err.expected).toEqual(["end of input"]);
            a.expect(err.offset).toBe(4);
            try { p.parse("[1,"); } catch (e) { err = e; }
            a.expect(err.message).toContain("end of input");
            try { p.parse("@"); } catch (e) { err = e; }
            a.expect(err.message).toContain("unrecognized input");
            a.expect(p.parse("[]").tree.size).toBe(2);
        });
        t.it("honors the start rule and exposes lexer, rules and kinds", (a) => {
            const p = new Parser(JSON_G, jl, { start: "pair" });
            a.expect(p.lexer).toBe(jl);
            a.expect(p.rules).toEqual(["value", "obj", "pair", "arr"]);
            const r = p.parse("\"k\" : [1]");
            a.expect(r.tree.kindName(0)).toBe("pair");
            a.expect(r.tree.kinds.slice(-5)).toEqual(["ws", "str", "num", "lit", "punct"]);
            a.expect(r.tokens.count).toBe(5);
        });
    });

    c.fn("adversarial", (t) => {
        const lx = new Lexer([{ name: "ws", pattern: " +", skip: true }, { name: "id", pattern: "[a-z]+" }, { name: "num", pattern: "\\d+" }, { name: "p", pattern: "[-+*/();=]" }]);
        t.it("rejects bad grammars with a RangeError", (a) => {
            const bad = (g, o) => a.expect(() => new Parser(g, lx, o)).toThrow(RangeError);
            bad("");
            bad("a <- ");
            bad("a <- b");
            bad("a <- id\na <- num");
            bad("id <- num");
            bad("a <- a id / id");
            bad("a <- b id / id\nb <- a num / num");
            bad("a <- (id?)*");
            bad("a <- (&id)+");
            bad("a <- id <- num");
            bad("a <- \"\"");
            bad("a <- \"x");
            bad("a <- (id");
            bad("a <- id)");
            bad("a <- [x]");
            bad("a <- id @");
            bad("a <- pratt id { }");
            bad("a <- pratt _c { infix left 5 \"+\" }\n_c <- id");
            bad("a <- pratt b { infix middle 5 \"+\" }\nb <- id");
            bad("a <- pratt b { infix left 0 \"+\" }\nb <- id");
            bad("a <- pratt b { infix left 5 nosuchtoken }\nb <- id");
            bad("a <- pratt b { postfix 5 nosuchrule }\nb <- id");
            bad("a <- pratt b { prefix 5 }\nb <- id");
            bad("a <- pratt b { infix left 5 \"+\" }\nb <- b id / id");
            bad("a <- id", { start: "zzz" });
            bad("_a <- id");
            bad("a <- " + "(".repeat(300) + "id" + ")".repeat(300));
            bad("a <- id\n".repeat(10) + "b <- zzz");
            bad("x".repeat(262145));
        });
        t.it("rejects pratt rules used as atoms or postfix, nullable postfix and endless suffix chains", (a) => {
            const bad = (g) => a.expect(() => new Parser(g, lx)).toThrow(RangeError);
            bad("a <- pratt b { infix left 1 \"+\" }\nb <- pratt c { infix left 2 \"*\" }\nc <- num");
            bad("a <- pratt c { postfix 5 b }\nb <- pratt c { infix left 2 \"*\" }\nc <- num");
            bad("a <- pratt c { postfix 5 q }\nc <- num\nq <- \"x\"?");
            bad("a <- id" + "+".repeat(1000));
            bad("a <- id " + "(".repeat(150) + "id" + ")*".repeat(150) + "?".repeat(40));
        });
        t.it("keeps the rule limit and builds a long rule chain quickly", (a) => {
            const chain = (n) => Array.from({ length: n }, (_, i) => "r" + i + " <- " + (i + 1 < n ? "id r" + (i + 1) + " / " : "") + "num").join("\n");
            const t0 = Date.now();
            a.expect(new Parser(chain(2048), lx).rules.length).toBe(2048);
            a.expect(Date.now() - t0).toBeLessThan(5000);
            a.expect(() => new Parser(chain(2049), lx)).toThrow(RangeError);
        });
        t.it("never matches a literal against input the lexer did not recognise", (a) => {
            const p = new Parser("s <- \"@\"", lx);
            let err = null;
            try { p.parse("@"); } catch (e) { err = e; }
            a.expect(err instanceof SyntaxError).toBe(true);
            a.expect(err.message).toContain("unrecognized input");
            const q = new Parser("s <- e\ne <- pratt n { infix left 1 \"@\" }\nn <- num", lx);
            a.expect(() => q.parse("1 @ 2")).toThrow(SyntaxError);
        });
        t.it("rejects bad constructor arguments", (a) => {
            a.expect(() => new Parser()).toThrow(TypeError);
            a.expect(() => new Parser(1, lx)).toThrow(TypeError);
            a.expect(() => new Parser("a <- id", {})).toThrow(TypeError);
            a.expect(() => new Parser("a <- id", lx, 5)).toThrow(TypeError);
            a.expect(() => new Parser("a <- id", lx, { bogus: 1 })).toThrow(TypeError);
            a.expect(() => new Parser("a <- id", lx, { maxDepth: 0 })).toThrow(RangeError);
            a.expect(() => new Parser("a <- id", lx, { maxDepth: 5000 })).toThrow(RangeError);
            a.expect(() => new Parser("a <- id", lx, { maxSteps: -1 })).toThrow(RangeError);
            a.expect(() => new Parser("a <- id", lx, { maxNodes: 1.5 })).toThrow(RangeError);
            a.expect(() => new Parser("a <- id", lx, { start: 1 })).toThrow(TypeError);
            a.expect(() => new Parser("a <- id\u0000", lx)).toThrow(RangeError);
        });
        t.it("enforces maxDepth, maxSteps and maxNodes", (a) => {
            const nest = new Parser("e <- id / \"(\" e \")\"", lx, { maxDepth: 40 });
            a.expect(() => nest.parse("(".repeat(30) + "a" + ")".repeat(30))).not.toThrow();
            a.expect(() => nest.parse("(".repeat(60) + "a" + ")".repeat(60))).toThrow(RangeError);
            const steps = new Parser("s <- id+", lx, { maxSteps: 200 });
            a.expect(() => steps.parse("a ".repeat(30))).not.toThrow();
            a.expect(() => steps.parse("a ".repeat(400))).toThrow(RangeError);
            const nodes = new Parser("s <- id+", lx, { maxNodes: 50 });
            a.expect(() => nodes.parse("a ".repeat(40))).not.toThrow();
            a.expect(() => nodes.parse("a ".repeat(60))).toThrow(RangeError);
            const exp = new Parser("s <- (id id / id id id / id id id id)+ ';'", lx, { maxSteps: 5000 });
            a.expect(() => exp.parse("a ".repeat(2000))).toThrow(Error);
        });
        t.it("accepts exactly the documented depth and step limits", (a) => {
            const g = "e <- id / \"(\" e \")\"";
            const d = new Parser(g, lx, { maxDepth: 5 });
            a.expect(() => d.parse("((((a))))")).not.toThrow();
            a.expect(() => d.parse("(((((a)))))")).toThrow(RangeError);
            a.expect(new Parser("s <- id", lx, { maxSteps: 1 }).parse("a").tree.size).toBe(2);
            a.expect(() => new Parser("s <- id id", lx, { maxSteps: 3 }).parse("a b")).not.toThrow();
        });
        t.it("lists only the alternatives that failed at the furthest token", (a) => {
            const p = new Parser("s <- \"a\" \"b\" / \"c\"", lx);
            let err = null;
            try { p.parse("a x"); } catch (e) { err = e; }
            a.expect(err.expected).toEqual(["b"]);
            a.expect(err.token).toBe(1);
        });
        t.it("frees parsers, their lexers and trees when the runtime exits", (a) => {
            const code = "import { Lexer, Parser } from 'dyna:lexparse'; const lx = new Lexer([{ name: 'ws', pattern: ' +', skip: true }, { name: 'id', pattern: '[a-z]+' }]); const p = new Parser('s <- id*', lx); const r = p.parse('a b'); globalThis.keep = [p, r, lx]; globalThis.self = globalThis;";
            const r = sys.exec(sys.getEnv("DYNAJS") || "./dynajs", ["-m", "-e", code], { stdin: "ignore", encoding: "utf8", timeoutMs: 30000 });
            a.expect(r.code).toBe(0);
        });
        t.it("rejects bad inputs and survives hostile arguments", (a) => {
            const p = new Parser("s <- id*", lx);
            a.expect(() => p.parse()).toThrow(TypeError);
            a.expect(() => p.parse(1)).toThrow(TypeError);
            a.expect(() => Parser.prototype.parse.call({}, "a")).toThrow(TypeError);
            a.expect(p.parse("").tree.size).toBe(1);
            a.expect(p.parse(new Uint8Array([97, 32, 98])).tokens.count).toBe(2);
            verify.hostileArgs(a, (x) => p.parse(x));
            verify.prototypeIntegrity(a, () => { p.parse("a b c"); new Parser("s <- id", lx); });
            let g = 0;
            const evil = { get start() { g++; return "s"; } };
            new Parser("s <- id", lx, evil);
            a.expect(g).toBe(1);
        });
    });
});

m.run();
