// covers: integration c:src/dyna-cli.c -- the dynajs command line, stream-edit byte transparency: NUL, invalid UTF-8, lone surrogate encodings, CRLF, chunk boundaries, every record separator
// Oracle: identity through -p must reproduce the input bytes exactly (seeded random byte strings, 100 per mode); exact JS-visible code units for hand-made vectors.
import { suite, SAN } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile, readBytes } from "dyna:file";

const t = suite("cli-stream-edit-bytes");
const BIN = sys.getEnv("DYNAJS") || "./dynajs";
const root = makeTempDir("stredit_bytes_").toString();
t.after(() => removeAll(root));
const dec = new TextDecoder();
const run = (args, input) => sys.exec(BIN, args, { encoding: "bytes", timeoutMs: 60000, maxBuffer: 256 << 20, ...(input === undefined ? {} : { input }) });
const hex = (u) => Array.from(u, (b) => b.toString(16).padStart(2, "0")).join(" ");
const same = (x, y) => x.length === y.length && x.every((v, i) => v === y[i]);
const seed0 = Number(sys.getEnv("DYN_FUZZ_SEED")) || 7770001;
let s = seed0 >>> 0 || 1;
const rnd = (n) => { s ^= s << 13; s >>>= 0; s ^= s >> 17; s ^= s << 5; s >>>= 0; return s % n; };
const U = (...b) => new Uint8Array(b);

const vectors = [
    ["NUL inside", U(0x61, 0, 0x62, 0x0a)],
    ["only NULs", U(0, 0, 0)],
    ["lone continuation", U(0x80, 0x0a)],
    ["lone lead", U(0xc3, 0x0a)],
    ["truncated 3-byte at end", U(0xe2, 0x82)],
    ["truncated 4-byte at end", U(0xf0, 0x9f, 0x98)],
    ["surrogate ED B2 80 (would collapse to byte 80)", U(0xed, 0xb2, 0x80, 0x0a)],
    ["surrogate pair ED A0 BD ED B2 80", U(0xed, 0xa0, 0xbd, 0xed, 0xb2, 0x80)],
    ["high surrogate ED A0 80", U(0xed, 0xa0, 0x80)],
    ["overlong C0 80", U(0xc0, 0x80, 0x0a)],
    ["overlong E0 80 80", U(0xe0, 0x80, 0x80)],
    ["overlong F0 80 80 80", U(0xf0, 0x80, 0x80, 0x80)],
    ["above U+10FFFF F4 90 80 80", U(0xf4, 0x90, 0x80, 0x80)],
    ["F5..FF", U(0xf5, 0xf6, 0xf7, 0xf8, 0xfb, 0xfc, 0xfd, 0xfe, 0xff)],
    ["valid BMP and astral", U(...new TextEncoder().encode("é€😀\n"))],
    ["BOM", U(0xef, 0xbb, 0xbf, 0x61)],
    ["U+FFFD literal", U(0xef, 0xbf, 0xbd)],
    ["noncharacter U+FFFF", U(0xef, 0xbf, 0xbf)],
    ["CRLF", U(0x61, 0x0d, 0x0a, 0x62, 0x0d, 0x0a)],
    ["lone CR", U(0x0d, 0x0d)],
    ["empty", U()],
    ["just newline", U(0x0a)],
    ["encoded DC80..DCFF range edge ED B3 BF", U(0xed, 0xb3, 0xbf)],
    ["ED 9F BF (U+D7FF valid)", U(0xed, 0x9f, 0xbf)],
    ["EE 80 80 (U+E000 valid)", U(0xee, 0x80, 0x80)],
];

t.test("hand-made vectors survive -p byte-exact in newline, NUL and slurp mode", (a) => {
    for (const flags of [[], ["-0"], ["-0777"], ["-0200"], ["-0303"]]) {
        for (const [name, v] of vectors) {
            const r = run(["-p", ...flags, "-e", "1"], v);
            a.ok(r.code === 0 && same(r.stdout, v), flags.join("") + " " + name + ": got " + hex(r.stdout) + " want " + hex(v));
        }
    }
});
t.test("seeded random bytes: identity through every separator mode (100 each)", (a) => {
    a.note("seed " + seed0);
    const modes = [[], ["-0"], ["-0777"], ["-012"], ["-0377"], ["-0141"], ["-0200"], ["-0303"], ["-0355"]];
    for (const flags of modes) {
        for (let i = 0; i < (SAN ? 12 : 100); i++) {
            const n = rnd(5) === 0 ? rnd(70000) : rnd(80);
            const buf = new Uint8Array(n);
            const kind = rnd(4);
            for (let k = 0; k < n; k++) buf[k] = kind === 0 ? rnd(256) : kind === 1 ? [0, 10, 0xc3, 0xa9, 0x80, 0xed, 0xb2, 0xff, 0x61][rnd(9)] : kind === 2 ? 0x80 + rnd(64) : [0x61, 0x0a, 0xe2, 0x82, 0xac, 0xf0, 0x9f, 0x98, 0x80, 0xed, 0xa0][rnd(11)];
            const r = run(["-p", ...flags, "-e", ""], buf);
            if (!(r.code === 0 && same(r.stdout, buf))) { a.ok(false, flags.join("") + " case " + i + " kind " + kind + " len " + n + " mismatch"); return; }
        }
        a.ok(true);
    }
});
t.test("the same through --in-place on a file", (a) => {
    for (let i = 0; i < (SAN ? 12 : 60); i++) {
        const n = rnd(3) === 0 ? rnd(200000) : rnd(100);
        const buf = new Uint8Array(n);
        for (let k = 0; k < n; k++) buf[k] = rnd(3) === 0 ? 10 : rnd(256);
        writeFile(root + "/f", buf);
        const flags = [["-0777"], [], ["-0"]][i % 3];
        const r = run(["-p", "--in-place", ...flags, "-e", "1", root + "/f"]);
        if (!(r.code === 0 && same(readBytes(root + "/f"), buf))) { a.ok(false, "case " + i + " len " + n + " flags " + flags); return; }
    }
    a.ok(true);
});
t.test("JS sees UTF-8 decoded to code points and each invalid byte as U+DC00+byte", (a) => {
    const show = "$write(Array.from($_, (c) => c.codePointAt(0).toString(16)).join(' '))";
    const q = (bytes) => dec.decode(run(["-n", "-0777", "-e", show], bytes).stdout);
    a.eq(q(U(0x61, 0xc3, 0xa9, 0xe2, 0x82, 0xac, 0xf0, 0x9f, 0x98, 0x80)), "61 e9 20ac 1f600");
    a.eq(q(U(0xff, 0x80, 0xc3)), "dcff dc80 dcc3");
    a.eq(q(U(0xed, 0xb2, 0x80)), "dced dcb2 dc80");
    a.eq(q(U(0xe2, 0x82)), "dce2 dc82");
    a.eq(q(U(0xc0, 0x80)), "dcc0 dc80");
    a.eq(q(U(0xf4, 0x90, 0x80, 0x80)), "dcf4 dc90 dc80 dc80");
    a.eq(q(U(0, 0x61)), "0 61");
    a.eq(q(U(0xef, 0xbb, 0xbf)), "feff");
});
t.test("what the script writes: code points as UTF-8, U+DC80..DCFF as raw bytes, other lone surrogates as U+FFFD", (a) => {
    const w = (code) => run(["-n", "-0777", "-e", code], "").stdout;
    a.eq(hex(w("$write('\\u00e9\\u20ac\\u{1f600}')")), "c3 a9 e2 82 ac f0 9f 98 80");
    a.eq(hex(w("$write('\\udc80\\udcff\\udc41')")), "80 ff ef bf bd");
    a.eq(hex(w("$write('\\ud800')")), "ef bf bd");
    a.eq(hex(w("$write('\\udbff\\udc00x')")), "f4 8f b0 80 78");
    a.eq(hex(w("$write('\\ud83d', '\\ude00')")), "ef bf bd ef bf bd", "a pair split across calls is two lone surrogates");
    a.eq(hex(w("$write('a\\0b')")), "61 00 62");
    a.eq(hex(w("$write(1, 2.5, true, null, undefined, 'x')")), "31 32 2e 35 74 72 75 65 78");
    a.eq(hex(w("$write()")), "");
});
t.test("a 5 MiB single record and a record straddling every read boundary", (a) => {
    const n = 5 << 20, buf = new Uint8Array(n).fill(0x61);
    for (const at of [65535, 65536, 65537, 131071, 1 << 20]) buf[at] = 0xc3, buf[at + 1] = 0xa9;
    buf[n - 1] = 0x0a;
    const r = run(["-p", "-e", "1"], buf);
    a.ok(r.code === 0 && same(r.stdout, buf));
    const lines = new Uint8Array(1 << 20);
    for (let i = 0; i < lines.length; i++) lines[i] = i % 7 === 6 ? 10 : 0x61 + (i % 5);
    const r2 = run(["-n", "-e", "$write($_.length + ',')"], lines);
    const got = dec.decode(r2.stdout).split(",").filter(Boolean).map(Number);
    a.eq(got.reduce((x, y) => x + y, 0), lines.length, "record lengths add up to the input");
    a.eq(got.length, Math.ceil(lines.length / 7), "record count");
});
t.test("a separator byte that is a UTF-8 lead or continuation byte splits inside characters without loss", (a) => {
    const v = U(0x61, 0xc3, 0xa9, 0x62, 0xc3, 0xa9, 0x63);
    const r = run(["-p", "-0303", "-e", "1"], v);
    a.ok(same(r.stdout, v));
    a.eq(dec.decode(run(["-n", "-0303", "-e", "$write($N + ':' + $_.length + ' ')"], v).stdout), "1:2 2:3 3:2 ");
});
await t.run();
