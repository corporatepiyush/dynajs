// covers: integration c:src/dyna-cli.c -- the dynajs command line, stream-edit differential against perl -0pi / -ne / -lane, sed and awk on 200 seeded random inputs per mode
// Oracle: the reference tool's output bytes on the same ASCII input (JS and perl agree on the chosen regex subset); a missing tool prints SKIP.
import { suite } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile, readBytes } from "dyna:file";

const t = suite("cli-stream-edit-diff");
const BIN = sys.getEnv("DYNAJS") || "./dynajs";
const root = makeTempDir("stredit_diff_").toString();
t.after(() => removeAll(root));
const dec = new TextDecoder();
const seed0 = Number(sys.getEnv("DYN_FUZZ_SEED")) || 31415926;
let s = seed0 >>> 0 || 1;
const rnd = (n) => { s ^= s << 13; s >>>= 0; s ^= s >> 17; s ^= s << 5; s >>>= 0; return s % n; };
const pick = (xs) => xs[rnd(xs.length)];
const N = 200;
const A = (u) => dec.decode(u);
const same = (x, y) => x.length === y.length && x.every((v, i) => v === y[i]);
const gen = (alpha, maxLen, endNl) => {
    let o = ""; const n = rnd(maxLen);
    for (let i = 0; i < n; i++) o += alpha[rnd(alpha.length)];
    if (endNl && !o.endsWith("\n")) o += "\n";
    return o;
};
const ext = (name) => { const p = sys.Which(name); return p || null; };
const ours = (args, input) => sys.Exec(BIN, args, { encoding: "bytes", timeoutMs: 30000, ...(input === undefined ? {} : { input }) });
const ref = (tool, args, input) => sys.Exec(tool, args, { encoding: "bytes", timeoutMs: 30000, ...(input === undefined ? {} : { input }) });

const subs = [
    ["a+", "#", "s/a+/#/g"],
    ["[bc]x", "<>", "s/[bc]x/<>/g"],
    ["^a", "Q", "s/^a/Q/g"],
    ["a\\nb", "-", "s/a\\nb/-/g"],
    ["\\n\\n+", "\n", "s/\\n\\n+/\\n/g"],
    ["(a)(b)", "$2$1", "s/(a)(b)/$2$1/g"],
    ["[0-9]+", "N", "s/[0-9]+/N/g"],
    ["x|y", "_", "s/x|y/_/g"],
    ["\\s+", " ", "s/\\s+/ /g"],
    ["a.b", "!", "s/a.b/!/g"],
];

t.test("-0777 --in-place s///g vs perl -0777 -pi (200 random files)", (a) => {
    const perl = ext("perl"); if (!perl) a.skip("no perl");
    a.note("seed " + seed0);
    for (let i = 0; i < N; i++) {
        const [re, rep, pre] = pick(subs);
        const inp = gen("abcxy01 \n\t", 200, rnd(2) === 0);
        writeFile(root + "/o", inp); writeFile(root + "/r", inp);
        const r1 = ours(["-0777", "-p", "--in-place", "-e", "$_ = $_.replace(/" + re + "/g, " + JSON.stringify(rep) + ")", root + "/o"]);
        const r2 = ref(perl, ["-0777", "-pi", "-e", pre, root + "/r"]);
        if (!(r1.code === 0 && r2.code === 0 && same(readBytes(root + "/o"), readBytes(root + "/r")))) {
            a.ok(false, "case " + i + " re " + re + " on " + JSON.stringify(inp) + ": ours " + JSON.stringify(A(readBytes(root + "/o"))) + " perl " + JSON.stringify(A(readBytes(root + "/r")))); return;
        }
    }
    a.ok(true);
});
t.test("-p per line s///g vs sed and vs perl -pe (200 random inputs each)", (a) => {
    const perl = ext("perl"), sed = ext("sed"); if (!perl && !sed) a.skip("no perl, no sed");
    for (let i = 0; i < N; i++) {
        const [re, rep, pre] = pick(subs.filter((x) => !x[0].includes("\\n") && !x[0].includes("\\s")));
        const inp = gen("abcxy01 \t\n", 200, true);
        const o = ours(["-p", "-e", "$_ = $_.replace(/" + re + "/g, " + JSON.stringify(rep) + ")"], inp);
        if (perl) {
            const r = ref(perl, ["-pe", pre], inp);
            if (!same(o.stdout, r.stdout)) { a.ok(false, "perl: case " + i + " " + re + " on " + JSON.stringify(inp)); return; }
        }
        if (sed && !re.includes("(") && !re.includes("|") && !re.includes("+")) {
            const r = ref(sed, [pre.replace("$2$1", "&")], inp);
            if (!same(o.stdout, r.stdout)) { a.ok(false, "sed: case " + i + " " + re + " on " + JSON.stringify(inp) + " got " + JSON.stringify(A(o.stdout)) + " sed " + JSON.stringify(A(r.stdout))); return; }
        }
    }
    a.ok(true);
});
t.test("-n filter vs perl -ne 'print if /re/' and sed -n '/re/p' (200 random inputs)", (a) => {
    const perl = ext("perl"), sed = ext("sed"); if (!perl && !sed) a.skip("no perl, no sed");
    const pats = ["a", "ab", "^x", "[0-9]", "a.b", "xx*y", "c[ab]"];
    for (let i = 0; i < N; i++) {
        const re = pick(pats);
        const inp = gen("abcxy01 \n\n", 150, rnd(3) !== 0);
        const o = ours(["-n", "-e", "if (/" + re + "/.test($_)) $write($_)"], inp);
        if (perl) {
            const r = ref(perl, ["-ne", "print if /" + re + "/"], inp);
            if (!same(o.stdout, r.stdout)) { a.ok(false, "perl: case " + i + " " + re + " on " + JSON.stringify(inp)); return; }
        }
        if (sed && inp.endsWith("\n")) {
            const r = ref(sed, ["-n", "/" + re + "/p"], inp);
            if (!same(o.stdout, r.stdout)) { a.ok(false, "sed: case " + i + " " + re + " on " + JSON.stringify(inp)); return; }
        }
    }
    a.ok(true);
});
t.test("-a and -F vs perl -lane / awk (200 random inputs)", (a) => {
    const perl = ext("perl"), awk = ext("awk"); if (!perl && !awk) a.skip("no perl, no awk");
    for (let i = 0; i < N; i++) {
        const lines = [];
        for (let k = rnd(8); k >= 0; k--) {
            const nf = 1 + rnd(5), fs = [];
            for (let j = 0; j < nf; j++) fs.push(gen("abc01", 5, false).replace(/\n/g, "") || "z");
            lines.push(fs);
        }
        const wsp = lines.map((fs) => " ".repeat(rnd(2)) + fs.join(pick([" ", "  ", "\t", " \t "])) + pick(["", " "])).join("\n") + "\n";
        const col = rnd(4);
        const o = ours(["-n", "-a", "-e", "$write(($F[" + col + "] ?? '') + '\\n')"], wsp);
        if (perl) { const r = ref(perl, ["-lane", "print $F[" + col + "] // ''"], wsp); if (!same(o.stdout, r.stdout)) { a.ok(false, "perl -a case " + i + " on " + JSON.stringify(wsp) + " got " + JSON.stringify(A(o.stdout)) + " want " + JSON.stringify(A(r.stdout))); return; } }
        if (awk) { const r = ref(awk, ["{print $" + (col + 1) + "}"], wsp); if (!same(o.stdout, r.stdout)) { a.ok(false, "awk case " + i + " on " + JSON.stringify(wsp)); return; } }
        const sep = pick([",", ":", ";"]);
        const csv = lines.map((fs) => fs.join(sep)).join("\n") + "\n";
        const o2 = ours(["-n", "-F" + sep, "-e", "$write(($F[" + col + "] ?? '') + '\\n')"], csv);
        if (perl) { const r = ref(perl, ["-F" + sep, "-lane", "print $F[" + col + "] // ''"], csv); if (!same(o2.stdout, r.stdout)) { a.ok(false, "perl -F case " + i + " on " + JSON.stringify(csv)); return; } }
        if (awk) { const r = ref(awk, ["-F" + sep, "{print $" + (col + 1) + "}"], csv); if (!same(o2.stdout, r.stdout)) { a.ok(false, "awk -F case " + i + " on " + JSON.stringify(csv)); return; } }
    }
    a.ok(true);
});
t.test("-0 --in-place (NUL records) vs perl -0 -pi (200 random files)", (a) => {
    const perl = ext("perl"); if (!perl) a.skip("no perl");
    for (let i = 0; i < N; i++) {
        const inp = gen("ab\0\nxy", 120, false);
        writeFile(root + "/o", inp); writeFile(root + "/r", inp);
        const r1 = ours(["-0", "-p", "--in-place", "-e", "$_ = $_.replace(/a/g, 'Z')", root + "/o"]);
        const r2 = ref(perl, ["-0", "-pi", "-e", "s/a/Z/g", root + "/r"]);
        if (!(r1.code === 0 && r2.code === 0 && same(readBytes(root + "/o"), readBytes(root + "/r")))) { a.ok(false, "case " + i + " on " + JSON.stringify(inp)); return; }
    }
    a.ok(true);
});
t.test("-0777 -n whole-file match counts and line deletion vs perl (200 random files)", (a) => {
    const perl = ext("perl"); if (!perl) a.skip("no perl");
    for (let i = 0; i < N; i++) {
        const inp = gen("ab\nxy ", 200, rnd(2) === 0);
        const o = ours(["-0777", "-n", "-e", "$write(String(($_.match(/a/g) || []).length))"], inp);
        const r = ref(perl, ["-0777", "-ne", "print scalar(() => /a/g)"], inp);
        void r;
        const r2 = ref(perl, ["-0777", "-ne", "my $c = () = /a/g; print $c"], inp);
        if (!same(o.stdout, r2.stdout)) { a.ok(false, "count case " + i + " on " + JSON.stringify(inp)); return; }
        const o2 = ours(["-n", "-e", "if (!/^a/.test($_)) $write($_)"], inp);
        const r3 = ref(perl, ["-ne", "print unless /^a/"], inp);
        if (!same(o2.stdout, r3.stdout)) { a.ok(false, "delete case " + i + " on " + JSON.stringify(inp)); return; }
    }
    a.ok(true);
});
await t.run();
