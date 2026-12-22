// covers: dyna:netip.canonical
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:netip";

const t = suite("netip-worst-canonical");
const BAD = ["", " ", "1.2.3", "1.2.3.4.5", "256.0.0.1", "1.2.3.-1", "1.2.3.4 ", " 1.2.3.4", "1..3.4", "01.2.3.4", "0x1.2.3.4", "1.2.3.4\0", "::1::", "1:2:3:4:5:6:7:8:9",
    "1:2:3:4:5:6:7", "12345::", "g::", ":::", ":1::", "1::2::3", "::ffff:1.2.3", "::ffff:256.1.1.1", "1.2.3.4/8", "[::1]", "::1\0x", "1:2:3:4:5:6:7:1.2.3.4"];
const BAD_PREFIX = ["", "1.2.3.4", "1.2.3.4/", "/8", "1.2.3.4/33", "::/129", "1.2.3.4/-1", "1.2.3.4/+8", "1.2.3.4/08", "1.2.3.4/8 ", "1.2.3.4/8/8", "1.2.3/8", "::1/1e2", "1.2.3.4/8\0"];
const hex = (g) => g.map((x) => x.toString(16)).join(":");
const v4text = (n) => [24n, 16n, 8n, 0n].map((s) => String((n >> s) & 255n)).join(".");
// RFC 5952: the longest run of two or more zero groups, the first one on a tie; a mapped address keeps dotted form
function v6text(n) {
    if (n >> 32n === 0xffffn) return "::ffff:" + v4text(n & 0xffffffffn);
    const g = Array.from({ length: 8 }, (_, i) => Number((n >> BigInt(112 - 16 * i)) & 0xffffn));
    let at = -1, len = 1;
    for (let i = 0; i < 8; i++) {
        let j = i;
        while (j < 8 && g[j] === 0) j++;
        if (j - i > len) (at = i, len = j - i);
    }
    return at < 0 ? hex(g) : hex(g.slice(0, at)) + "::" + hex(g.slice(at + len));
}
const text = (v4, n) => (v4 ? v4text(n) : v6text(n));
function address(rng) {
    if (rng.int(2)) return { v4: true, n: BigInt([0, 10, 127, 169, 172, 192, 224, 255, rng.int(256)][rng.int(9)]) << 24n | BigInt(rng.int(16777216)) };
    let n = 0n;
    for (let i = 0; i < 8; i++) n = (n << 16n) | BigInt([0, 0, 0, 1, 0xffff, 0xfe80, 0xfc00, 0xff02, rng.int(65536)][rng.int(9)]);
    return { v4: false, n };
}
const mask = (v4, bits, n) => { const w = v4 ? 32n : 128n, all = (1n << w) - 1n; return n & (all ^ (all >> BigInt(bits))); };

t.test("short and uncompressed upper-case forms both give the RFC 5952 text", (a) => {
    const rng = makeRng(78);
    for (let i = 0; i < sanScale(6000, 600); i++) {
        const x = address(rng), s = text(x.v4, x.n);
        if (M.canonical(s) !== s) a.ok(false, s + " gave " + M.canonical(s));
        if (!x.v4 && x.n >> 32n !== 0xffffn) {
            const long = hex(Array.from({ length: 8 }, (_, k) => Number((x.n >> BigInt(112 - 16 * k)) & 0xffffn))).toUpperCase();
            if (M.canonical(long) !== s) a.ok(false, long + " gave " + M.canonical(long));
        }
    }
    a.ok(true);
});
t.test("malformed text and non-strings are a TypeError", (a) => {
    for (const s of [...BAD, undefined, null, 1, {}, [], Symbol("s")]) a.throws(() => M.canonical(s), TypeError, String(typeof s === "string" ? JSON.stringify(s) : typeof s));
});

await t.run();
