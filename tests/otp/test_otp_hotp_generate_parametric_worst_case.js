// covers: dyna:otp.hotpGenerate
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:otp";
import { sha1, sha256, sha512 } from "../lib/digests.js";

const t = suite("otp-worst-hotp-generate");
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

t.test("random secrets, counters, digits and algorithms match the reference", (a) => {
    const rng = makeRng(91);
    for (let i = 0; i < sanScale(1500, 100); i++) {
        const key = bytes(rng, 1 + rng.int(i % 9 === 0 ? 200 : 64)), digits = 6 + rng.int(3), algo = ALGOS[rng.int(3)];
        const counter = i % 3 === 0 ? BigInt(rng.int(2 ** 30)) << 34n | BigInt(rng.int(2 ** 30)) : rng.int(2 ** 30) * (i % 5 === 0 ? 2 ** 20 : 1);
        const want = hotp(key, counter, digits, algo), got = M.hotpGenerate(key, counter, { digits, algo });
        if (got !== want) a.ok(false, "counter " + counter + " " + algo + ": " + got + " != " + want);
    }
    a.ok(true);
});
t.test("counter, digits, algorithm and option limits", (a) => {
    for (const c of [-1, 1.5, NaN, Infinity, 2 ** 53, -1n, 1n << 64n]) a.throws(() => M.hotpGenerate("k", c), undefined, "counter " + c);
    for (const digits of [5, 9, 0, 6.5, NaN]) a.throws(() => M.hotpGenerate("k", 0, { digits }), undefined, "digits " + digits);
    for (const opts of [null, 1, "x", { bogus: 1 }, { algo: "md5" }, { algo: "sha1\0" }]) a.throws(() => M.hotpGenerate("k", 0, opts), undefined, JSON.stringify(opts));
    a.eq(M.hotpGenerate("k", (1n << 64n) - 1n), hotp(enc.encode("k"), (1n << 64n) - 1n));
});

await t.run();
