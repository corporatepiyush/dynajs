// covers: dyna:netip.compareAddr
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:netip";

const t = suite("netip-worst-compare_addr");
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

t.test("a total order: IPv4 first, then by value", (a) => {
    const rng = makeRng(74), list = Array.from({ length: sanScale(400, 80) }, () => address(rng));
    for (const x of list) {
        for (const y of list.slice(0, 60)) {
            const want = x.v4 !== y.v4 ? (x.v4 ? -1 : 1) : x.n < y.n ? -1 : x.n > y.n ? 1 : 0;
            if (M.compareAddr(text(x.v4, x.n), text(y.v4, y.n)) !== want) a.ok(false, text(x.v4, x.n) + " vs " + text(y.v4, y.n));
        }
    }
    a.ok(true);
    for (const s of BAD) a.throws(() => M.compareAddr(s, "::"), TypeError, JSON.stringify(s));
});

await t.run();
