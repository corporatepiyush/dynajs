// covers: dyna:otp.hotpMatch
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:otp";
import { sha1, sha256, sha512 } from "../lib/digests.js";

const t = suite("otp-worst-hotp-match");
const enc = new TextEncoder();
// RFC 4226 over an HMAC written here
function hmac(algo, key, msg) {
    const hash = { sha1, sha256, sha512 }[algo], block = algo === "sha512" ? 128 : 64;
    const k = new Uint8Array(block);
    k.set(key.length > block ? Uint8Array.fromHex(hash(key)) : key);
    const inner = new Uint8Array(block + msg.length);
    inner.set(k.map((b) => b ^ 0x36));
    inner.set(msg, block);
    const ih = Uint8Array.fromHex(hash(inner)), outer = new Uint8Array(block + ih.length);
    outer.set(k.map((b) => b ^ 0x5c));
    outer.set(ih, block);
    return Uint8Array.fromHex(hash(outer));
}
function hotp(key, counter, digits = 6, algo = "sha1") {
    const msg = new Uint8Array(8);
    new DataView(msg.buffer).setBigUint64(0, BigInt(counter));
    const d = hmac(algo, key, msg), o = d[d.length - 1] & 15;
    const bin = ((d[o] & 127) << 24) | (d[o + 1] << 16) | (d[o + 2] << 8) | d[o + 3];
    return String(bin % 10 ** digits).padStart(digits, "0");
}
const bytes = (rng, n) => Uint8Array.from({ length: n }, () => rng.int(256));
const ALGOS = ["sha1", "sha256", "sha512"];

t.test("hotpMatch returns the lowest counter at or after the given one, within lookAhead", (a) => {
    const rng = makeRng(94);
    for (let i = 0; i < sanScale(200, 20); i++) {
        const key = bytes(rng, 20), base = rng.int(2 ** 30), lookAhead = rng.int(12), ahead = rng.int(16), code = hotp(key, base + ahead);
        const first = Array.from({ length: lookAhead + 1 }, (_, k) => base + k).find((c) => hotp(key, c) === code);
        const m = M.hotpMatch(key, base, code, { lookAhead });
        if (first === undefined ? m !== null : !m || m.counter !== first || m.next !== first + 1) a.ok(false, "ahead " + ahead + " of " + lookAhead + ": " + JSON.stringify(m));
        const big = M.hotpMatch(key, BigInt(base), code, { lookAhead });
        if (big !== null && (typeof big.counter !== "bigint" || big.next !== big.counter + 1n)) a.ok(false, "bigint form");
    }
    a.ok(true);
    for (const lookAhead of [-1, 4097, 0.5]) a.throws(() => M.hotpMatch("k", 0, "000000", { lookAhead }), undefined, "lookAhead " + lookAhead);
    a.eq(M.hotpMatch("k", 0, "junk"), null);
});

await t.run();
