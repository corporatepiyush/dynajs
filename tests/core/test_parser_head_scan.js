// covers: c:src/parser/parser.inc.c -- for heads and parameter lists compile the same however much lookahead came before them
// A for head's kind is taken from the parsed `of`/`in`, and the C-style and parameter-default scans have their own budgets: a short answer used to be silent.
// A spent parameter budget assumes defaults for lists over 256 tokens (only duplicate names there would be refused). A `/` after a property or a variable named `of` is a division.
import { suite } from "../lib/kit.js";

const t = suite("parser_head_scan");
const log = [];
const L = (x) => log.push(x);
const it = {
    [Symbol.iterator]() {
        let done = false;
        return {
            next: () => { const d = done; done = true; return { done: d, value: [] }; },
            return: () => { L("closed"); return {}; },
        };
    },
};
const burn = "x = " + "(".repeat(250) + "a,".repeat(500000) + "a" + ")".repeat(250) + ";\n";
const deep = (n, inner) => "[".repeat(n) + inner + "]".repeat(n);
const compile = (pre, body) => new Function("it", "L", "var a = 1, x;\n" + pre + body);
const run = (pre, body) => { log.length = 0; return String(compile(pre, body)(it, L)); };
const drive = (gen) => "function* g() { " + gen + " }\nconst r = g(); r.next(); r.return(5); return 'ok';";

const HEADS = [
    ["pattern", drive("for (const [b = yield 1] of it) {}"), "closed"],
    ["pattern inside try/finally", drive("try { for (const [b = yield 1] of it) {} } finally { L('fin') }"), "closed,fin"],
    ["member target", "var o = {}; " + drive("for (o[yield 1] of it) {}"), "closed"],
    ["for-in", drive("var o = {}; try { for (o[yield 1] in { p: 1 }) {} } finally { L('fin') }"), "fin"],
];
const CODE = [
    ["let loop", "var n = 0; for (let i = 0; i < 3; i++) n += i; return n;", "3"],
    ["var loop", "var n = 0; for (var i = 0; i < 3; i++) n += i; return n;", "3"],
    ["for-in", "var n = ''; for (var k in { p: 1 }) n += k; return n;", "p"],
    ["default sees the parameter, not the body var", "function f(p, q = function () { return p }) { var p = 2; return q() } return f(1);", "1"],
    ["pattern default sees the parameter", "function f(p, [q = function () { return p }]) { var p = 2; return q() } return f(1, []);", "1"],
];

for (const [where, pre] of [["a fresh source", ""], ["the lookahead budget is spent", burn]]) {
    t.test("for heads when " + where, (a) => {
        for (const [name, body, want] of HEADS) {
            a.eq(run(pre, body), "ok", name);
            a.eq(log.join(), want, name + " closes");
        }
        for (const [name, body, want] of CODE)
            a.eq(run(pre, body), want, name);
    });
}

t.test("a head nested past 256 brackets", (a) => {
    a.eq(run("", "var o = {}; " + drive("for (o[" + deep(300, "yield 1") + "] of it) {}")), "ok");
    a.eq(log.join(), "closed");
    a.eq(run("", "var n = 0; for (var z = " + deep(300, "") + ", i = 0; i < 3; i++) n += i; return n;"), "3");
    a.eq(run("", "var k = " + "(".repeat(300) + "'k'" + ")".repeat(300) + "; function f(p, { [" + "(".repeat(300) + "k" + ")".repeat(300) + "]: v }, q = function () { return p }) { var p = 2; return q() } return f(1, { k: 0 });"), "1");
    a.eq(run("", "var n = 0; for (var z = " + deep(600, "") + ", i = 0; i < 3; i++) n += i; return n;"), "3");
    for (let n = 250; n <= 256; n++) {
        a.eq(run("", "var o = {}; " + drive("for (o[" + deep(n, "`k${yield 1}`") + "] of it) {}")), "ok", "template at depth " + n);
        a.eq(log.join(), "closed", "template at depth " + n);
        a.eq(run("", "var n = 0; for (var z = " + deep(n, "`k${a}`") + ", i = 0; i < 3; i++) n++; return n;"), "3", "C-style for with a template at depth " + n);
    }
});

const DIVIDE = [
    ["after .in", "var o = { in: 4 }, n = 0; for (var i = o.in / 2; i < 3; i++) n++; return n;", "1"],
    ["after .default", "var o = { default: 4 }, n = 0; for (var i = o.default / 2; i < 3; i++) n++; return n;", "1"],
    ["after ?.in", "var o = { in: 4 }, n = 0; for (var i = o?.in / 2; i < 3; i++) n++; return n;", "1"],
    ["after a private name", "class C { #x = 4; m() { var n = 0; for (var i = this.#x / 2; i < 3; i++) n++; return n; } } return new C().m();", "1"],
    ["of a variable named of", "var of = 4, n = 0; for (var i = of / 2; i < 3; i++) n++; return n;", "1"],
    ["of starting a for init", "var of = 4, n = 0; for (of / 2; n < 1;) n++; return n;", "1"],
    ["after ++of in arrow parameters", "var of = 4; return ((p = ++of / 5) => p)();", "1"],
    ["after --of in a for init", "var of = 5, n = 0; for (var i = --of / 2; i < 3; i++) n++; return n;", "1"],
    ["in arrow parameters", "var o = { if: 4 }; return ((p = o.if / 2) => p)();", "2"],
    ["in a destructuring assignment", "var o = { this: 4 }, p; [p = o.this / 2] = []; return p;", "2"],
    ["regexp after of", "var s = ''; for (const c of /ab/.source) s += c; return s;", "ab"],
    ["regexp after of inside arrow parameters", "return ((p = function () { var s = ''; for (var c of /[(]/.source) s += c; return s; }) => p())();", "[(]"],
    ["regexp after of inside arrow parameters, head named yield", "return ((p = function () { var yield, s = ''; for (yield of /[(]/.source) s += yield; return s; }) => p())();", "[(]"],
    ["regexp after of, pattern head", "var s = ''; for (const [c] of /ab/.source) s += c; return s;", "ab"],
    ["regexp after of, member head", "var o = {}, s = ''; for (o.default of /ab/.source) s += o.default; return s;", "ab"],
    ["regexp after of, computed head", "var o = [], s = ''; for (o[0] of /ab/.source) s += o[0]; return s;", "ab"],
    ["regexp after of, head named of", "var of, s = ''; for (of of /ab/.source) s += of; return s;", "ab"],
    ["regexp after of, head named yield", "var yield, s = ''; for (yield of /ab/.source) s += yield; return s;", "ab"],
];

t.test("division and regexp inside scanned regions", (a) => {
    for (const [name, body, want] of DIVIDE)
        a.eq(run("", body), want, name);
});

const MISREAD = [
    ["quote in a regexp after a block", "(function () { {} /'/.test(1) }, yield 1)"],
    ["bracket in a regexp after a statement head", "(function (v) { if (v) /[)]/.test(v) }, yield 1)"],
];

t.test("a head the scan misreads still closes its iterator", (a) => {
    for (const [name, key] of MISREAD) {
        const src = "var o = {}; function* g() { for (o[" + key + "] of it) {} return 'done' }\n";
        a.eq(run("", src + "const r = g(); r.next(); r.return(5); return 'ok';"), "ok", name);
        a.eq(log.join(), "closed", name + " closes");
        a.eq(run("", src + "const r = g(); r.next(); return r.next().value;"), "done", name + " completes");
    }
});

const nested = (levels, wrap) => {
    let src = "a;".repeat(50000);
    for (let i = 0; i < levels; i++)
        src = wrap(src);
    return src;
};

t.test("for-of heads nested around a large body compile", (a) => {
    a.eq(typeof compile("", nested(200, (b) => "for (x of function () { " + b + " }) ;")), "function");
});

t.test("a scan stops at the token that decides it", (a) => {
    const loops = nested(200, (b) => "for (; ; function () { " + b + " }) break;");
    a.eq(typeof compile("", loops + " for (var i = 0; i < 1; i++) ;"), "function");
    a.eq(typeof compile("", nested(200, (b) => "(function (p = 0, q = function () { " + b + " }) {});")), "function");
});

t.test("after the parameter scan budget is spent, valid code still compiles and scopes the same", (a) => {
    const wrap = (b) => "(function ({ [function () { " + b + " }]: v }) {});";
    const spent = nested(200, wrap);
    a.eq(typeof compile("", spent), "function", "nested lists without a default");
    a.eq(run(spent, "function d(p, p) { return p } return d(1, 2);"), "2", "a short sloppy list with a duplicate name");
    a.eq(run(spent, "function m(p) { arguments[0] = 2; return p } return m(1);"), "2", "arguments stay mapped");
    const long = Array.from({ length: 300 }, (_, i) => "p" + i).join(", ");
    a.eq(run(spent, "var x = 'outer'; function f(" + long + ", q = function () { return x }) { var x = 'inner'; return q() } return f();"),
        "outer", "a default past the uncounted tokens still gets its own scope");
});

await t.run();
