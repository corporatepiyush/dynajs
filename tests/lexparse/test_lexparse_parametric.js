// covers: contract dyna:lexparse.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { Lexer, Parser } from "dyna:lexparse";

const t = suite("lexparse-parametric");
const tr = createTracker("lexparse");

t.test("Lexer DFA compilation, tokenize (string/ArrayBuffer/Uint8Array), strict, skip, ignoreCase, errors", (a) => {
    a.eq(Lexer.ERROR, 65535);
    const lex = new Lexer([
        { name: "WS", pattern: "\\s+", skip: true },
        { name: "KW", pattern: "let|const", ignoreCase: true },
        { name: "NUM", pattern: "\\d+(?:\\.\\d+)?" },
        { name: "ID", pattern: "[A-Za-z_][A-Za-z0-9_]*" },
        { name: "OP", pattern: "\\+|-|\\*|/|\\(|\\)|=|;" },
    ]);
    a.ok(lex.stateCount > 0);
    a.ok(lex.classCount > 0);
    a.eq(lex.ruleCount, 5);
    a.deep(lex.names, ["WS", "KW", "NUM", "ID", "OP"]);

    const src = "LET x1 = 42.5 + 3;";
    const tStr = lex.tokenize(src);
    const bytes = new TextEncoder().encode(src);
    const tU8 = lex.tokenize(bytes);
    const tAb = lex.tokenize(bytes.buffer);
    a.eq(tStr.count, 7);
    a.eq(tStr.errors, 0);
    a.deep(Array.from(tStr.kinds), Array.from(tU8.kinds));
    a.deep(Array.from(tStr.starts), Array.from(tAb.starts));
    a.deep(Array.from(tStr.ends), Array.from(tAb.ends));
    a.eq(lex.names[tStr.kinds[0]], "KW");
    a.eq(lex.names[tStr.kinds[1]], "ID");
    a.eq(lex.names[tStr.kinds[3]], "NUM");

    const bad = lex.tokenize("x @ y");
    a.eq(bad.errors, 1);
    a.eq(bad.kinds[1], Lexer.ERROR);
    const err = a.throws(() => lex.tokenize("x @ y", { strict: true }), SyntaxError);
    a.eq(err.offset, 2);

    a.throws(() => new Lexer([]), Error);
    a.throws(() => new Lexer([{ name: "EMPTY", pattern: "a*" }]), RangeError);
    a.throws(() => new Lexer([{ name: "A", pattern: "a" }], { maxStates: 0 }), RangeError);
    tr.hitN("edge", 12, "Lexer");

    const rng = makeRng(2801);
    for (let i = 0; i < sanScale(180, 65); i++) {
        const parts = [];
        const expectKinds = [];
        const n = rng.range(1, 10);
        for (let k = 0; k < n; k++) {
            const pick = rng.int(3);
            if (pick === 0) { parts.push(String(rng.int(1000))); expectKinds.push(2); }
            else if (pick === 1) { parts.push("v" + rng.int(99)); expectKinds.push(3); }
            else { parts.push(rng.pick(["+", "-", "*", "/"])); expectKinds.push(4); }
        }
        const tok = lex.tokenize(parts.join(" "), { strict: true });
        a.eq(tok.count, n);
        a.eq(tok.errors, 0);
        a.deep(Array.from(tok.kinds), expectKinds);
        tr.hit("random", "Lexer.tokenize");
    }
});

t.test("Parser PEG + Pratt operator precedence, SyntaxTree output, limits, and SyntaxError diagnostics", (a) => {
    const lex = new Lexer([
        { name: "WS", pattern: "\\s+", skip: true },
        { name: "NUM", pattern: "\\d+" },
        { name: "ID", pattern: "[a-z]+" },
        { name: "OP", pattern: "\\+|-|\\*|/|\\^|\\(|\\)|!|," },
    ]);
    const grammar = `
        # Arithmetic expression grammar with Pratt precedence
        Program <- Expr !.
        Expr <- pratt Atom {
            infix left 10 "+" "-";
            infix left 20 "*" "/";
            infix right 30 "^";
            prefix 40 "-";
            postfix 50 Bang
        }
        Bang <- "!"
        Atom <- Group / NUM / ID
        Group <- ~"(" Expr ~")"
    `;
    const parser = new Parser(grammar, lex, { start: "Program", maxDepth: 256, maxSteps: 1000000, maxNodes: 65536 });
    a.eq(parser.lexer, lex);
    a.ok(parser.rules.includes("Program") && parser.rules.includes("Expr"));

    const r1 = parser.parse("1 + 2 * 3 - 4 ^ 2 ^ 3");
    a.ok(r1.tree && r1.tree.size > 0);
    a.eq(r1.tokens.count, 11);
    r1.tree.close();

    const r2 = parser.parse("-(a + 5)!");
    a.ok(r2.tree && r2.tree.size > 0);
    r2.tree.close();

    const rBytes = parser.parse(new TextEncoder().encode("10 / 2"));
    a.eq(rBytes.tokens.count, 3);
    rBytes.tree.close();

    const synErr = a.throws(() => parser.parse("1 + * 2"), SyntaxError);
    a.eq(typeof synErr.offset, "number");
    a.eq(typeof synErr.token, "number");
    a.ok(Array.isArray(synErr.expected));

    a.throws(() => new Parser('A <- A "+" NUM', lex), RangeError);
    a.throws(() => new Parser("A <- (NUM?)*", lex), RangeError);
    tr.hitN("edge", 10, "Parser");

    const rng = makeRng(2802);
    const ops = ["+", "-", "*", "/", "^"];
    for (let i = 0; i < sanScale(320, 120); i++) {
        const terms = rng.range(1, 6);
        let expr = (rng.bool() ? "-" : "") + String(rng.range(1, 99));
        for (let k = 1; k < terms; k++) {
            const op = rng.pick(ops);
            const rhs = rng.bool() ? `(${rng.range(1, 20)} + ${rng.range(1, 20)})` : String(rng.range(1, 99));
            expr += ` ${op} ${rhs}`;
        }
        const res = parser.parse(expr);
        a.ok(res.tree.size >= terms);
        a.eq(res.tokens.errors, 0);
        res.tree.close();
        tr.hit("random", "Parser.parse");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
