// tools/cparse-selftest.js: unit, event, locale, and clang-differential fuzz tests for tools/cparse.js.
// Usage: ./dynajs tools/cparse-selftest.js [--seed N] [--iters K] [--no-fuzz]  (env CPARSE overrides parser, default tools/cparse.js)
// Exit 2 on a usage error, 1 on any failed check, 0 on pass.
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { parseFileEvents } from "./cparse.js";

const TOKRE = /(?:u8|[uUL])?"(?:[^"\\]|\\.)*"|(?:u8|[uUL])?'(?:[^'\\]|\\.)*'|[A-Za-z_$][A-Za-z0-9_$]*|\.?[0-9](?:[eEpP][+-]|'?[A-Za-z0-9_]|\.)*|<<=|>>=|\.\.\.|->|\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||[*\/%+&^|-]=|##|::|[^ \t\r\f\v\n]/g;

let CHECKS = 0;
let FAILS = 0;
let DIR = "";
let CPARSE = "";
let DYNA_BIN = "./dynajs";

function usage() {
    console.error("usage: ./dynajs tools/cparse-selftest.js [--seed N] [--iters K] [--no-fuzz]  (CPARSE=path overrides the parser under test)");
    sys.exit(2);
}

function put(path, s) {
    file.writeFile(path, s);
}

function tokens(s) {
    const m = s.match(TOKRE);
    return m ? m.join(" ") : "";
}

function execParser(args, envOverride, timeoutMs) {
    const opts = { encoding: "utf8", maxBuffer: 32 << 20 };
    if (timeoutMs) opts.timeoutMs = timeoutMs;
    if (envOverride === null) {
        // Explicit environment with LC_ALL/LC_CTYPE/LANG removed
        const env = { ...sys.env() };
        delete env.LC_ALL;
        delete env.LC_CTYPE;
        delete env.LANG;
        opts.env = env;
    } else if (envOverride) {
        opts.env = envOverride;
        opts.extendEnv = true;
    } else {
        opts.env = { LC_ALL: "C" };
        opts.extendEnv = true;
    }
    return sys.Exec(DYNA_BIN, [CPARSE, ...args], opts);
}

function run(modeArgs, src) {
    const f = DIR + "/in.c";
    put(f, src);
    return execParser([...modeArgs, f]);
}

function check(name, got, want) {
    CHECKS++;
    if (got === want) return;
    FAILS++;
    print(`FAIL ${name}\n  want: ${want}\n  got:  ${got}`);
}

function pp(name, src, want, has) {
    const args = ["-E", "--tu"];
    if (has) {
        put(DIR + "/has.tsv", "__has_attribute noreturn\t1\n");
        args.push("--has", DIR + "/has.tsv");
    }
    const r = run(args, src);
    check(name, tokens(r.stdout), want);
}

function sym(name, src, want) {
    const r = run(["--symbols"], src);
    const lines = r.stdout.split("\n");
    const keep = [];
    for (let i = 0; i < lines.length; i++) {
        if (!lines[i]) continue;
        const f = lines[i].split("\t");
        if (f[0] === "F") keep.push(`F:${f[1]}:${f[3]}-${f[4]}:${f[5]}`);
        else if (f[0] === "C") keep.push(`C:${f[1]}<${f[4]}:${f[5]}`);
        else if (f[0] === "T") keep.push(`T:${f[1]}:${f[2]}`);
        else if (f[0] === "G" || f[0] === "P") keep.push(`${f[0]}:${f[1]}`);
    }
    if (r.stderr) {
        const elines = r.stderr.split("\n");
        for (let i = 0; i < elines.length; i++) {
            if (elines[i]) keep.push(`ERR[${elines[i]}]`);
        }
    }
    check(name, keep.join(" "), want);
}

function unitfragments() {
    const r = execParser(["--symbols", DIR + "/part.inc", DIR + "/whole.c"]);
    CHECKS++;
    const matches = r.stdout.match(/F\tin_part/g);
    if (!matches || matches.length !== 1) {
        FAILS++;
        print("FAIL fragment-parsed-once: " + r.stdout);
    }
}

function headerfirst() {
    put(DIR + "/m.h", "#define DECL(n) int n(void) { return 0; }\n");
    put(DIR + "/u1.c", '#include "m.h"\n');
    put(DIR + "/u2.c", '#include "m.h"\nDECL(held)\n');
    const r = execParser(["--symbols", DIR + "/u1.c", DIR + "/m.h", DIR + "/u2.c"]);
    CHECKS++;
    if (!/F\theld\t/.test(r.stdout) || r.stderr !== "") {
        FAILS++;
        print("FAIL cached-header-also-primary: " + r.stdout + (r.stderr ? " stderr=" + r.stderr : ""));
    }
}

function fixtures() {
    pp("object", "#define A B\n#define B 2\nA", "2");
    pp("self", "#define A A + 1\nA", "A + 1");
    pp("mutual", "#define A B a\n#define B A b\nA B", "A b a B a b");
    pp("func-no-paren", "#define f(x) [x]\nf ; f\n(1)", "f ; [ 1 ]");
    pp("paint", "#define f(a) a f\n#define g(a) a\nf(g)(1)", "g f ( 1 )");
    pp("rescan-arg", "#define f(x) x\n#define g f\ng(g(1))", "1");
    pp("stringize", '#define s(x) #x\ns(  a  +  "q\\n"  \'c\' )', '"a + \\"q\\\\n\\" \'c\'"');
    pp("paste", "#define c(a,b) a##b\n#define AB 7\nc(A,B) c(1,) c(,2) c(,)", "7 1 2");
    pp("paste-no-expand", "#define A 1\n#define c(x) x##x\nc(A)", "AA");
    pp("xpaste", "#define A 1\n#define c(x,y) x##y\n#define xc(x,y) c(x,y)\nxc(A,A)", "11");
    pp("va", "#define f(a, ...) g(a, __VA_ARGS__)\nf(1,2,3) f(1,) ", "g ( 1 , 2 , 3 ) g ( 1 , )");
    pp("gnu-comma", "#define f(a, ...) g(a, ##__VA_ARGS__)\n#define h(r...) r\nf(1) f(1,2) h(a,b)", "g ( 1 ) g ( 1 , 2 ) a , b");
    pp("vaopt", "#define F(...) f(0 __VA_OPT__(,) __VA_ARGS__)\n#define EMP\nF() F(EMP) F(a)", "f ( 0 ) f ( 0 ) f ( 0 , a )");
    pp("vaopt-string", "#define H(X, ...) #__VA_OPT__(X##X X##X)\nH(, 0) H(a, 1) H(a)", '"" "aa aa" ""');
    pp("vaopt-paste", "#define H(X, ...) __VA_OPT__(a X ## X) ## b\nH(, 1) H(z)", "a b b");
    pp("hideset-inter", "#define f(a) a*g\n#define g(a) f(a)\nf(2)(9)", "2 * 9 * g");
    pp("multiline-args", "#define f(a,b) b a\nf(x,\n#define Y 1\nY)", "1 x");
    pp("undef", "#define A 1\n#undef A\nA", "A");
    pp("line", "#define L __LINE__\nL\n\nL __LINE__", "2 4 4");
    pp("line-multi", "#define L __LINE__\n#define F(a,b) a __LINE__ L b\n#define G(x) x\nF(1,\n2\n)\nF(__LINE__,\nL\n)\nG(\n__LINE__\n)\nG(F(__LINE__,\nG(L)\n)\n)", "1 6 6 2 7 9 9 8 11 13 15 15 14");
    pp("cond-from-macro", "#define L 1\n#define D defined(L)\n#if D\nyes\n#endif\n#define HA(x) __has_attribute(x)\n#if HA(noreturn)\nhas\n#endif", "yes has", true);
    pp("splice", "#def\\\nine A 1 + \\\n2\nA", "1 + 2");
    pp("comment", "#define A 1 /* x\n y */ + 2\nA // z\n/* A\n*/ A", "1 + 2 1 + 2");
    pp("comment-in-string", '"/*" x "*/" \'"\' y', '"/*" x "*/" \'"\' y');
    pp("digit-sep", "1'000'000 'a' 0x1'F u8\"s\" L'w'", "1'000'000 'a' 0x1'F u8\"s\" L'w'");
    pp("if-64", "#if 0xffffffffffffffffu > 0 && -1 > 0u && (1 << 62) > 0 && 18446744073709551615u / 3 == 6148914691236517205\ny\n#else\nn\n#endif", "y");
    pp("if-64-mul", "#if 4294967296 * 4294967296 == 0 && 3037000499 * 3037000499 == 9223372030926249001 && (-9223372036854775807 - 1) < 0\ny\n#else\nn\n#endif", "y");
    pp("if-signed", "#if -7 / 2 == -3 && -7 % 2 == -1 && -1 >> 1 == -1 && 'a' == 97 && '\\xff' == -1 && !(1u - 2 < 0)\ny\n#else\nn\n#endif", "y");
    pp("if-short-circuit", "#if (0 && 1/0) || (1 ? 2 : 1/0) == 2\ny\n#endif", "y");
    pp("if-defined", "#define A\n#if defined(A) && !defined B && true && !false\ny\n#endif", "y");
    pp("elif", "#define B 1\n#ifdef A\n1\n#elifdef B\n2\n#else\n3\n#endif\n#ifndef B\n4\n#elifndef A\n5\n#endif\n#if 0\n#elif 0\n#elif 1\n6\n#else\n7\n#endif", "2 5 6");
    pp("nested-skip", "#if 0\n#if 1\nx\n#endif\n#define A 1\n#else\nA\n#endif", "A");
    put(DIR + "/g.h", "#ifndef G_H\n#define G_H\nguarded\n#endif\n");
    put(DIR + "/n.h", "#ifndef X\n#define X 1\n#endif\n#if !X\nzero\n#else\nbody\n#endif\n");
    put(DIR + "/x.h", "M(a) M(b)\n");
    pp("include-guard", '#include "g.h"\n#include "g.h"\nz', "guarded z");
    pp("include-not-a-guard", '#include "n.h"\n#include "n.h"\n', "body body");
    pp("include-xmacro", '#define M(x) x,\nenum {\n#include "x.h"\n};\n#undef M\n#define M(x) #x,\n#include "x.h"', 'enum { a , b , } ; "a" , "b" ,');
    pp("include-computed", '#define H "g.h"\n#include H', "guarded");
    put(DIR + "/blob", "AB");
    pp("embed", 'int a[] = {\n#embed "blob"\n};\n#embed "blob" limit(1) prefix(0,) suffix(,9)', "int a [ ] = { 65 , 66 } ; 0 , 65 , 9");
    sym("functions", "typedef unsigned u32;\nstatic int g;\nint f(int);\nstatic inline u32 add(u32 a, u32 b)\n{\n    return a + b;\n}\nint main(void) { return add(1, 2) + f(g); }\n",
        "T:typedef:u32 G:g P:f F:add:4-7:1 C:add<main:0 C:f<main:0 F:main:8-8:0");
    sym("macro-calls", "#define CALL(x) helper(x)\nvoid helper(int);\nvoid f(void) {\n    CALL(1);\n}\n", "P:helper C:helper<f:0 F:f:3-5:0");
    sym("indirect", "void f(void (*cb)(int), struct s *p) { cb(1); p->op(2); (*cb)(3); }\n", "C:cb<f:1 F:f:1-1:0");
    sym("c23", "[[nodiscard]] static constexpr int k = 0x1'0;\nenum e : unsigned char { A, B, };\nstruct s { _Alignas(8) char b; int : 3; union { int x; float y; }; };\nvoid f(void) { auto v = nullptr; typeof(k) w = {}; label: }\nstatic_assert(true);\n",
        "G:k T:enum:e T:struct:s F:f:4-4:0");
    sym("gnu", "static void *t[] = { 0 };\nint f(int c) {\n    void *p = &&out;\n    switch (c) { case 1 ... 5: break; default: goto *p; }\n    c = ({ int y = c ?: 2; y; });\n    __asm__ volatile(\"nop\" : : \"r\"(c) : \"memory\");\n    __attribute__((unused)) __typeof__(c) z = __builtin_va_arg(ap, int);\nout:\n    return sizeof(int[3]) + _Generic(c, int: 1, default: 0);\n}\n",
        "G:t C:__builtin_va_arg<f:0 F:f:2-10:0");
    sym("casts", "typedef struct T T;\nvoid f(void *p, int a) { T *x = (T *)p; a = (a) - 1; use((unsigned long)a, (T){0}, sizeof(T), (x)->y); T y; a * 2; }\n",
        "T:typedef:T C:use<f:0 F:f:2-2:0");
    sym("unknown-typedef", "void f(void) { FILE *fp; size_t n = (size_t)3; widget_type w; Foo *q = 0; }\n", "F:f:1-1:0");
    sym("unknown-cast", "void f(void) {\n    g((sqlite3_int64)h());\n    x = (DWORD) size;\n    if (x) return (color) cm->max;\n    y = sizeof(DWORD) + (a) - 1;\n}\n", "C:g<f:0 C:h<f:0 F:f:1-6:0");
    sym("attr-statement", "void f(void) {\n    if (x) __attribute__((musttail)) return g();\n    __attribute__((unused)) int y = 0;\n}\n", "C:g<f:0 F:f:1-4:0");
    sym("unexpanded-macros", 'extern void e(const char *fmt, ...)\n    pg_attribute_printf(1, 2);\nStaticAssertDecl(sizeof(T) == 1,\n    "x");\nTEST_CASE(name) {\n    run();\n}\nint after;\n', "P:e C:run<-:0 G:after");
    sym("attr-macro", "static no_inline Arena* g(Ctx* s, int a) { return 0; }\nAPI_EXPORT Foo *h(void) { return 0; }\n", "F:g:1-1:1 F:h:2-2:0");
    sym("macro-strings", 'const char *a = "x" PG_MAJORVERSION "y";\nvoid f(void) { p("v" VERSION, PREFIX "z"); }\n', "G:a C:p<f:0 F:f:2-2:0");
    put(DIR + "/names.h", "X(a) X(b)\n");
    sym("include-in-initializer", 'static const char s[] =\n#define X(n) #n "\\0"\n#include "names.h"\n    ;\nint after;\n', "G:s G:after");
    put(DIR + "/part.inc", "static int in_part(void) { return helper(); }\n");
    put(DIR + "/whole.c", 'int helper(void);\n#include "part.inc"\n');
    unitfragments();
    headerfirst();
}

// Deterministic PRNG (Mulberry32)
let rngState = 1;
function srand(seed) { rngState = seed >>> 0; }
function rnd(n) {
    rngState = (rngState + 0x6D2B79F5) >>> 0;
    let t = Math.imul(rngState ^ (rngState >>> 15), 1 | rngState);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    const u = ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    return Math.floor(u * n);
}

function atom(params, np, nobj, nfn) {
    const r = rnd(10);
    if (r < 2 && np) return params[rnd(np)];
    if (r === 2 && nobj) return "O" + rnd(nobj);
    if (r === 3 && nfn) return "F" + rnd(nfn);
    if (r === 4) return "(";
    if (r === 5) return ")";
    if (r === 6) return ",";
    if (r === 7) return rnd(3) ? "x" + rnd(3) : String(rnd(100));
    if (r === 8) return "+";
    return "y";
}

function balanced(s) {
    const T = s.split(" ");
    let d = 0;
    let out = "";
    for (let i = 0; i < T.length; i++) {
        const c = T[i];
        if (!c) continue;
        if (c === "(") d++;
        else if (c === ")") { if (!d) continue; d--; }
        out += " " + c;
    }
    while (d-- > 0) out += " )";
    return out;
}

function gencase() {
    const nobj = 1 + rnd(3);
    const nfn = 1 + rnd(4);
    let src = "";
    const arity = [];
    const VA = [];
    for (let i = 0; i < nfn; i++) { arity[i] = rnd(3); VA[i] = rnd(3) === 0 ? 1 : 0; }
    for (let i = 0; i < nobj; i++) {
        let body = "";
        const len = rnd(5);
        for (let j = 0; j < len; j++) body += " " + atom([], 0, nobj, nfn);
        src += "#define O" + i + balanced(body) + "\n";
    }
    for (let i = 0; i < nfn; i++) {
        const params = [];
        let np = arity[i];
        const va = VA[i];
        let r = "";
        for (let j = 1; j <= np; j++) { params.push("p" + j); r += (j > 1 ? "," : "") + "p" + j; }
        if (va) { r += (np ? "," : "") + "..."; params.push("__VA_ARGS__"); np++; }
        let body = "";
        const len = rnd(7);
        for (let j = 0; j < len; j++) {
            const k = rnd(12);
            if (k === 0 && np) body += " # " + params[rnd(np)];
            else if (k === 1 && j) body += " ## " + (np && rnd(2) ? params[rnd(np)] : "q" + rnd(3));
            else if (k === 2 && va) body += " __VA_OPT__ ( " + atom(params, np - 1, nobj, nfn) + " " + (np > 1 && rnd(2) ? params[rnd(np - 1)] : "z") + " )";
            else body += " " + atom(params, np, nobj, nfn);
        }
        body = body.replace(/^ ## [^ ]+/, "");
        src += "#define F" + i + "(" + r + ") " + balanced(body) + "\n";
    }
    let use = "";
    const len = 1 + rnd(6);
    for (let j = 0; j < len; j++) {
        if (rnd(3)) {
            const i = rnd(nfn);
            const na = arity[i] + (VA[i] ? rnd(3) : 0);
            let a = "";
            for (let k = 0; k < na; k++) {
                a += (k ? " , " : "") + (rnd(4) ? (rnd(2) && nfn ? "F" + rnd(nfn) : (rnd(2) ? "O" + rnd(nobj) : "w" + rnd(3))) : "");
            }
            use += " F" + i + " ( " + a + " )";
        } else {
            use += " " + atom([], 0, nobj, nfn);
        }
    }
    return src + balanced(use) + "\n";
}

function fuzz(seed, iters) {
    srand(seed);
    const f = DIR + "/f.c";
    let used = 0, skipped = 0, bad = 0;
    for (let i = 1; i <= iters; i++) {
        const src = gencase();
        put(f, src);
        const cr = sys.Exec("clang", ["-E", "-P", "-std=c23", "-nostdinc", "-w", f], { encoding: "utf8" });
        if (cr.code !== 0) { skipped++; continue; }
        const gr = execParser(["-E", "--tu", f]);
        used++;
        CHECKS++;
        const tw = tokens(cr.stdout);
        const tg = tokens(gr.stdout);
        if (gr.code !== 0 || tg !== tw) {
            FAILS++;
            if (++bad <= 3) print(`FAIL fuzz seed=${seed} case=${i}\n${src}  want: ${tw}\n  got:  ${tg}`);
        }
    }
    print(`fuzz seed=${seed} compared=${used} rejected_by_clang=${skipped} failed=${bad}`);
}

function events(src, extraArgs) {
    const f = DIR + "/in.c";
    put(f, src);
    put(DIR + "/ev.list", f + "\n");
    return execParser(["--events", "--list", DIR + "/ev.list", ...(extraArgs || [])], null, 20000);
}

function tree(s) {
    const L = s.split("\n");
    let out = "";
    for (let i = 0; i < L.length; i++) {
        if (!L[i]) continue;
        const F = L[i].split("\t");
        if (F[0] === "O") out += " (" + F[1] + (F[2] !== "" ? ":" + F[2] : "") + "@" + F[3];
        else if (F[0] === "V") out += " " + F[1] + (F[2] !== "" ? ":" + F[2] : "") + "=" + F[4] + "@" + F[3];
        else if (F[0] === "T") out += " '" + F[1];
        else if (F[0] === "C") out += ")@" + F[1];
        else if (F[0] === "E") out += " E" + F[1];
    }
    return out.slice(1);
}

function eventfixtures() {
    check("events: roles, tokens and lines of an if",
        tree(events("int f(int a)\n{\n    if (a) return 1;\n    return 0;\n}\n").stdout),
        "(translation_unit@1 (function_definition@1 primitive_type:type=int@1 (function_declarator:declarator@1 identifier:declarator=f@1 (parameter_list:parameters@1 '( (parameter_declaration@1 primitive_type:type=int@1 identifier:declarator=a@1)@1 '))@1)@1 (compound_statement:body@2 '{ (if_statement@3 'if '( identifier:condition=a@3 ') (return_statement:consequence@3 'return number_literal=1@3 ';)@3)@3 (return_statement@4 'return number_literal=0@4 ';)@4 '})@5)@5)@5 E5");
    check("events: typedef, field and label names",
        tree(events("typedef struct s { int v; } t;\nvoid g(t *p) { l: p->v++; goto l; }\n").stdout),
        "(translation_unit@1 (type_definition@1 'typedef (struct_specifier:type@1 'struct type_identifier:name=s@1 (field_declaration_list:body@1 '{ (field_declaration@1 primitive_type:type=int@1 field_identifier:declarator=v@1 ';)@1 '})@1)@1 type_identifier:declarator=t@1 ';)@1 (function_definition@2 primitive_type:type=void@2 (function_declarator:declarator@2 identifier:declarator=g@2 (parameter_list:parameters@2 '( (parameter_declaration@2 type_identifier:type=t@2 (pointer_declarator:declarator@2 '* identifier:declarator=p@2)@2)@2 '))@2)@2 (compound_statement:body@2 '{ (labeled_statement@2 statement_identifier:label=l@2 ': (expression_statement@2 (update_expression@2 (field_expression:argument@2 identifier:argument=p@2 '-> field_identifier:field=v@2)@2 '++)@2 ';)@2)@2 (goto_statement@2 'goto statement_identifier:label=l@2 ';)@2 '})@2)@2)@2 E2");
    check("events: digraphs are bracket tokens",
        tree(events("int a<:2:> = <%1, 2%>;\n").stdout),
        "(translation_unit@1 (declaration@1 primitive_type:type=int@1 (init_declarator:declarator@1 (array_declarator:declarator@1 identifier:declarator=a@1 '[ number_literal:size=2@1 '])@1 '= (initializer_list:value@1 '{ number_literal=1@1 ', number_literal=2@1 '})@1)@1 ';)@1)@1 E1");
    check("events: directives and macro expansion",
        tree(events('#include "no.h"\n#define SQ(x) ((x) * (x))\nint v = SQ(2);\n').stdout),
        "(translation_unit@1 (preproc_include@1 (string_literal:path@1 string_content=no.h@1)@1)@1 (preproc_function_def@2 identifier:name=SQ@2 preproc_arg:value=((x) * (x))@2)@2 (declaration@3 primitive_type:type=int@3 (init_declarator:declarator@3 identifier:declarator=v@3 '= (parenthesized_expression:value@3 '( (binary_expression@3 (parenthesized_expression:left@3 '( number_literal=2@3 '))@3 '* (parenthesized_expression:right@3 '( number_literal=2@3 '))@3)@3 '))@3)@3 ';)@3)@3 E3");

    for (let i = 1; i <= 12; i++) {
        let s = "";
        for (let j = 1; j <= 12; j++) if (i !== j) s += `#include "h${j}.h"\n`;
        put(DIR + `/h${i}.h`, s);
    }
    let r = events('#include "h1.h"\nint after;\n');
    check("events: unguarded include cycle ends instead of enumerating every path",
        `${r.code} ${tree(r.stdout).indexOf("=after@2") >= 0 ? 1 : 0}`, "0 1");

    put(DIR + "/frag.inc.c", "int frag;\n");
    r = events('#include "frag.inc.c"\nint own;\n');
    const tFrag = tree(r.stdout);
    check("events: an included .inc.c fragment is not repeated in its includer",
        `${tFrag.indexOf("=frag@") >= 0 ? 1 : 0} ${tFrag.indexOf("=own@") >= 0 ? 1 : 0}`, "0 1");

    put(DIR + "/pre.h", "#define ON 1\n");
    r = events("#if ON\nint on;\n#else\nint off;\n#endif\n", ["--predefine", DIR + "/pre.h"]);
    const tPre = tree(r.stdout);
    check("events: --predefine selects the branch",
        `${tPre.indexOf("=on@") >= 0 ? 1 : 0} ${tPre.indexOf("=off@") >= 0 ? 1 : 0}`, "1 0");

    // Verify in-process parseFileEvents API matches --events CLI byte-for-byte
    const apiSrc = '#include "no.h"\n#define SQ(x) ((x) * (x))\ntypedef struct s { int v; } t;\nvoid g(t *p) { l: p->v += SQ(2); goto l; }\n';
    const apiFile = DIR + "/api.c";
    put(apiFile, apiSrc);
    const cliEv = events(apiSrc).stdout;
    const cbLines = [];
    const apiRes = parseFileEvents([apiFile], {}, (tag, a, b, c, d) => {
        if (tag === "S") cbLines.push("S\t" + a);
        else if (tag === "O") cbLines.push("O\t" + a + "\t" + b + "\t" + c);
        else if (tag === "V") cbLines.push("V\t" + a + "\t" + b + "\t" + c + "\t" + d);
        else if (tag === "T") cbLines.push("T\t" + a);
        else if (tag === "C") cbLines.push("C\t" + a);
        else if (tag === "E") cbLines.push("E\t" + a);
    });
    const cbOut = cbLines.join("\n") + "\n";
    check("events: parseFileEvents matches --events CLI",
        `${apiRes.failed} ${cbOut.replace(apiFile, DIR + "/in.c")}`, `0 ${cliEv}`);
}

function localefixtures() {
    const f = DIR + "/loc.c";
    put(f, 'int caf\u00e9 = 1; /* \u00e9 */\nchar *s = "\u00e9";\n');
    const r0 = execParser(["--symbols", f], { LC_ALL: "C" });
    const want = r0.stdout + r0.stderr;
    check("locale: the C locale run succeeds", `${r0.code} ${want.indexOf("caf\u00e9") >= 0 ? 1 : 0}`, "0 1");

    const cases = [
        ["unset locale", null],
        ["LC_ALL=en_US.UTF-8", { LC_ALL: "en_US.UTF-8" }],
        ["LC_ALL=C.UTF-8", { LC_ALL: "C.UTF-8" }]
    ];
    for (let i = 0; i < cases.length; i++) {
        const [label, env] = cases[i];
        const r = execParser(["--symbols", f], env);
        check(`locale: same symbols without LC_ALL=C (${label})`, `${r.code} ${r.stdout + r.stderr}`, `0 ${want}`);
    }
}

function main() {
    let seed = 1;
    let iters = 300;
    let doFuzz = true;
    for (let i = 1; i < scriptArgs.length; i++) {
        const a = scriptArgs[i];
        if (a === "--seed") seed = parseInt(scriptArgs[++i], 10);
        else if (a === "--iters") iters = parseInt(scriptArgs[++i], 10);
        else if (a === "--no-fuzz") doFuzz = false;
        else usage();
    }

    const argv0 = sys.args()[0];
    if (argv0) DYNA_BIN = argv0;

    CPARSE = sys.getEnv("CPARSE") || "";
    if (!CPARSE) {
        const self = scriptArgs[0] || "tools/cparse-selftest.js";
        CPARSE = self.replace(/-selftest\.js$/, ".js");
    }

    const tmpRoot = file.Path.temp().toString();
    DIR = `${tmpRoot}/cparse-selftest-${sys.pid()}-${Date.now()}`;
    file.makeDir(DIR, { recursive: true });

    const t0 = performance.now();
    try {
        fixtures();
        eventfixtures();
        localefixtures();
        if (doFuzz) {
            if (sys.Which("clang")) fuzz(seed, iters);
            else print("fuzz SKIPPED: no clang");
        }
    } finally {
        file.removeAll(DIR);
    }
    const secs = ((performance.now() - t0) / 1000).toFixed(1);
    print(`cparse selftest: ${CHECKS} checks, ${FAILS} failed, ${secs} s`);
    sys.exit(FAILS > 0 ? 1 : 0);
}

main();
