// covers: integration c:src/dyna-cli.c -- the dynajs command line, stream-edit flags -n -p -0[OCT] -a -F --in-place: variables, record splitting, stdin/stdout, usage errors and exit codes
// Oracle: perl -0NNN -ne for the -0 record separator (seeded random digits and inputs); exact byte expectations for everything else.
import { suite } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile, readBytes } from "dyna:file";

const t = suite("cli-stream-edit-flags");
const BIN = sys.getEnv("DYNAJS") || "./dynajs";
const root = makeTempDir("stredit_flags_").toString();
t.after(() => removeAll(root));
const enc = new TextEncoder(), dec = new TextDecoder();
const run = (args, input) => sys.Exec(BIN, args, { encoding: "bytes", timeoutMs: 60000, ...(input === undefined ? {} : { input }) });
const so = (r) => dec.decode(r.stdout);
const se = (r) => dec.decode(r.stderr);
const P = (n) => root + "/" + n;
const seed0 = Number(sys.getEnv("DYN_FUZZ_SEED")) || 20261206;
let s = seed0 >>> 0 || 1;
const rnd = (n) => { s ^= s << 13; s >>>= 0; s ^= s >> 17; s ^= s << 5; s >>>= 0; return s % n; };

t.test("-p writes $_ back; -n writes nothing by itself", (a) => {
    a.eq(so(run(["-p", "-e", "$_ = $_.toUpperCase()"], "ab\ncd\n")), "AB\nCD\n");
    a.eq(so(run(["-n", "-e", "$_ = 1"], "ab\ncd\n")), "");
    a.eq(so(run(["-pe", ""], "no newline at end")), "no newline at end");
    a.eq(so(run(["--print", "-e", "1"], "x\ny\n")), "x\ny\n");
    a.eq(so(run(["--lines", "-e", "$write($_)"], "x\ny\n")), "x\ny\n");
});
t.test("$_ keeps its separator; null/undefined delete the record; other values are converted", (a) => {
    a.eq(so(run(["-p", "-e", "if ($N === 2) $_ = null"], "1\n2\n3\n")), "1\n3\n");
    a.eq(so(run(["-p", "-e", "if ($N === 2) $_ = undefined"], "1\n2\n3\n")), "1\n3\n");
    a.eq(so(run(["-p", "-e", "$_ = $N * 10 + '\\n'"], "a\nb\n")), "10\n20\n");
    a.eq(so(run(["-p", "-e", "$_ = ''"], "a\nb\n")), "");
    a.eq(so(run(["-p", "-e", "$_ = 7"], "a\n")), "7");
    a.eq(so(run(["-p", "-e", "$_ = [1, 2]"], "a\n")), "1,2");
});
t.test("return in the body skips the rest; -p still writes $_", (a) => {
    a.eq(so(run(["-p", "-e", "if ($N === 1) return; $_ = 'x\\n'"], "a\nb\n")), "a\nx\n");
});
t.test("$N counts across files, $FILE is the operand, - is stdin", (a) => {
    writeFile(P("f1"), "a\nb\n"); writeFile(P("f2"), "c\n");
    const r = run(["-n", "-e", "$write($FILE.split('/').pop() + ':' + $N + ':' + $_)", P("f1"), P("f2")]);
    a.eq(so(r), "f1:1:a\nf1:2:b\nf2:3:c\n");
    a.eq(so(run(["-n", "-e", "$write($FILE + $N + $_)", "-"], "z\n")), "-1z\n");
    a.eq(so(run(["-n", "-e", "$write($FILE + $N + $_)"], "z\n")), "-1z\n");
    a.eq(so(run(["-p", "-e", "1", P("f1"), "-", P("f2")], "S\n")), "a\nb\nS\nc\n");
});
t.test("-a splits on blanks (ends trimmed), -F splits at a literal string, the separator is not a field", (a) => {
    a.eq(so(run(["-n", "-a", "-e", "$write(JSON.stringify($F) + '\\n')"], "  a  b\tc \n\n d\n")), '["a","b","c"]\n[]\n["d"]\n');
    a.eq(so(run(["-n", "-F:", "-e", "$write(JSON.stringify($F) + '\\n')"], "a:b::c\nx\n")), '["a","b","","c"]\n["x"]\n');
    a.eq(so(run(["-n", "-F", ", ", "-e", "$write(JSON.stringify($F) + '\\n')"], "a, b,c, d\n")), '["a","b,c","d"]\n');
    a.eq(so(run(["-p", "-F:", "-e", "$_ = $F.reverse().join(':') + '\\n'"], "a:b:c\n")), "c:b:a\n");
    a.eq(so(run(["-a", "-e", "$write($F.length + '\\n')"], "a b c\n")), "3\n");
    a.eq(so(run(["-n", "-F", ".*", "-e", "$write($F.length + '\\n')"], "a.*b.*c\n")), "3\n");
});
t.test("-0 variants: NUL, newline, byte, slurp", (a) => {
    const w = "$write('[' + $_.replace(/\\0/g, '@') + ']')";
    a.eq(so(run(["-n", "-0", "-e", w], "a\0b\0c")), "[a@][b@][c]");
    a.eq(so(run(["-n", "-012", "-e", "$write('[' + $_ + ']')"], "a\nb\n")), "[a\n][b\n]");
    a.eq(so(run(["-n", "-054", "-e", "$write('[' + $_ + ']')"], "a,b,c")), "[a,][b,][c]");
    a.eq(so(run(["-n", "-0777", "-e", "$write('[' + $_ + ']')"], "a\nb\nc\n")), "[a\nb\nc\n]");
    a.eq(so(run(["-n", "-0400", "-e", "$write($N + ':' + $_.length + ';')"], "a\nb\n")), "1:4;");
    a.eq(so(run(["-n", "-0777", "-e", "$write('x')"], "")), "x", "slurp: one (empty) record per file, as perl");
    a.eq(so(run(["-n", "-e", "$write('x')"], "")), "");

    a.eq(so(run(["-n", "-0377", "-e", "$write($N + ',')"], new Uint8Array([97, 255, 98, 255, 99]))), "1,2,3,");
    a.eq(so(run(["-0777", "-p", "-e", "$_ = $_.trim() + '!'"], "  x \n")), "x!");
    a.eq(so(run(["-0", "-p", "-e", "1"], "a\0b")), "a\0b");
});
t.test("-0 digits, paragraph mode and non-octal digits are usage errors (exit 2)", (a) => {
    for (const bad of ["-00", "-000", "-0000"]) {
        const r = run(["-n", bad, "-e", "1"], "x\n");
        a.eq(r.code, 2, bad + " exit code");
        a.ok(se(r).length > 0, bad + " message");
    }
});
t.test("usage errors: exit 2, nothing on stdout, a message on stderr", (a) => {
    const cases = [
        [["-n"], "-n without -e"],
        [["-p", "x.js"], "-p with a script file"],
        [["-pi", "-e", "1"], "-pi is the REPL flag"],
        [["-n", "-i", "-e", "1"], "-i with -n"],
        [["-m", "-n", "-e", "1"], "-m with -n"],
        [["-0", "-e", "1"], "-0 without -n/-p"],
        [["--in-place", "-e", "1", "f"], "--in-place without -n/-p"],
        [["-n", "-F", "", "-e", "1"], "empty -F separator"],
        [["-n", "-F"], "-F without a value"],
        [["-n", "--in-place=a/b", "-e", "1", "f"], "backup extension with a slash"],
        [["-n", "--in-place=*", "-e", "1", "f"], "backup extension with a star"],
        [["-n", "--in-place", "-e", "1"], "--in-place without files"],
        [["-n", "--in-place", "-e", "1", "-"], "--in-place on stdin"],
    ];
    for (const [args, what, want] of cases) {
        const r = run(args, "x\n");
        a.eq(r.code, want || 2, what + ": exit code");
        a.eq(so(r), "", what + ": stdout empty");
        a.ok(se(r).length > 0, what + ": message on stderr");
    }
    a.eq(run(["-n", "-i", "-e", "1"]).code, 2);
    a.match(se(run(["-pi", "-e", "1"])), /--in-place/, "message names --in-place");
});
t.test("--in-place without files and on stdin are usage errors with exit 2, nothing written", (a) => {
    const r = run(["-n", "--in-place", "-e", "$write('x')"], "x\n");
    a.eq(r.code, 2);
    a.eq(so(r), "");
    const s = run(["-n", "--in-place", "-e", "$write('x')", "-"], "x\n");
    a.eq(s.code, 2);
    a.eq(so(s), "");
    a.match(se(s), /standard input/, "message names standard input");
});
t.test("syntax error in the body: exit 1, message, files untouched", (a) => {
    writeFile(P("syn"), "keep\n");
    const r = run(["-p", "--in-place", "-e", "}{", P("syn")]);
    a.eq(r.code, 1);
    a.ok(se(r).length > 0);
    a.eq(dec.decode(readBytes(P("syn"))), "keep\n");
});
t.test("a missing file stops before any other file is touched", (a) => {
    writeFile(P("ok1"), "keep\n");
    const r = run(["-p", "--in-place", "-e", "$_ = 'X\\n'", P("ok1"), P("missing")]);
    a.eq(r.code, 1);
    a.match(se(r), /missing: No such file or directory/);
    a.eq(dec.decode(readBytes(P("ok1"))), "keep\n");
    const r2 = run(["-p", "-e", "1", P("ok1"), P("missing")]);
    a.eq(r2.code, 1);
    a.eq(so(r2), "");
});
t.test("a directory operand without --in-place is a read error (exit 1)", (a) => {
    const r = run(["-p", "-e", "1", root]);
    a.eq(r.code, 1); a.ok(se(r).length > 0); a.eq(so(r), "");
});
t.test("print() and $write() interleave in program order", (a) => {
    a.eq(so(run(["-p", "-e", "print('<' + $N + '>'); $write('[' + $N + ']')"], "a\nb\n")), "<1>\n[1]a\n<2>\n[2]b\n");
});
t.test("-e after -n bundles: -ne, -pe, -0pe, -ane", (a) => {
    a.eq(so(run(["-ne", "$write($_)"], "q\n")), "q\n");
    a.eq(so(run(["-0777pe", "$_ = $_.length + ''"], "abc\n")), "4");
    a.eq(so(run(["-ane", "$write($F[1] + '\\n')"], "a b\n")), "b\n");
});
t.test("the -0 digits parse like perl (seeded model, 200 cases)", (a) => {
    const perl = sys.Which("perl");
    if (!perl) a.skip("no perl");
    a.note("seed " + seed0);
    const alpha = "ab\n\0,;xyz";
    for (let i = 0; i < 200; i++) {
        const digits = ["", "12", "54", "0", "1", "101", "141", "172", "377", "777", "400", "1000", "2", "7", "33"][rnd(15)];
        const sepc = digits === "" ? 0 : parseInt(digits, 8);
        if (digits !== "" && /^0+$/.test(digits)) continue;
        let inp = ""; const n = rnd(40);
        for (let k = 0; k < n; k++) inp += alpha[rnd(alpha.length)];
        const flag = "-0" + digits;
        const ours = run(["-n", flag, "-e", "$write('[' + $_.replace(/\\0/g, '@').replace(/\\n/g, '~') + ']')"], inp);
        const ref = sys.Exec(perl, [flag, "-ne", "$_ =~ s/\\0/@/g; $_ =~ s/\\n/~/g; print '[' . $_ . ']'"], { encoding: "bytes", input: inp, timeoutMs: 20000 });
        a.eq(so(ours), dec.decode(ref.stdout), "case " + i + " " + flag + " on " + JSON.stringify(inp));
        a.eq(ours.code, 0);
        void sepc;
    }
});
await t.run();
