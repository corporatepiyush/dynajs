// covers: dyna:otp.keyURIBuild
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:otp";
import { sha1, sha256, sha512 } from "../lib/digests.js";

const t = suite("otp-worst-key-uri-build");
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

t.test("random keys round-trip", (a) => {
    const rng = makeRng(95);
    const word = () => Array.from({ length: 1 + rng.int(12) }, () => ["a", "Z", " ", "é", "漢", "%", "&", "=", "?", "#", "/", "+", "@", ".", "~", "-", "😀"][rng.int(17)]).join("");
    for (let i = 0; i < sanScale(1500, 150); i++) {
        const type = rng.int(2) ? "totp" : "hotp", key = { type, account: word().trimStart() || "a", algo: ALGOS[rng.int(3)], digits: rng.int(2) ? 6 : 8, secret: bytes(rng, 1 + rng.int(40)) };
        if (rng.int(2)) key.issuer = word();
        if (type === "totp") key.period = 1 + rng.int(120);
        else key.counter = rng.int(2 ** 30);
        const uri = M.keyURIBuild(key), got = M.keyURIParse(uri);
        const same = got.type === type && got.account === key.account && got.issuer === key.issuer && got.algo === key.algo
            && got.digits === key.digits && got.secret.toHex() === key.secret.toHex() && got.period === key.period && got.counter === key.counter;
        if (!same) a.ok(false, uri);
    }
    a.ok(true);
});
t.test("build refuses empty secrets, seven digits and names with a colon or controls", (a) => {
    const base = { account: "a", secret: "s" };
    for (const [bad, E] of [[{ secret: "" }, RangeError], [{ account: " a" }, RangeError], [{ account: " a", issuer: "i" }, RangeError], [{ digits: 7 }, RangeError], [{ account: "" }, RangeError], [{ account: "a:b" }, RangeError], [{ issuer: "x\n" }, RangeError],
        [{ account: undefined }, TypeError], [{ secret: undefined }, TypeError], [{ bogus: 1 }, TypeError]]) a.throws(() => M.keyURIBuild({ ...base, ...bad }), E, JSON.stringify(bad));
});

await t.run();
