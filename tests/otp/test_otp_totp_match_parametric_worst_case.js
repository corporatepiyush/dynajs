// covers: dyna:otp.totpMatch
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:otp";
import { sha1, sha256, sha512 } from "../lib/digests.js";

const t = suite("otp-worst-totp-match");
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

t.test("a code at any offset inside the window is found with its drift, and never twice", (a) => {
    const rng = makeRng(93);
    for (let i = 0; i < sanScale(300, 30); i++) {
        const key = bytes(rng, 20), atSec = 1000000 + rng.int(2 ** 30), step = Math.floor(atSec / 30), window = rng.int(5), drift = rng.int(7) - 3;
        const offset = rng.int(2 * window + 1) - window, counter = step + drift + offset, code = hotp(key, counter);
        const m = M.totpMatch(key, code, { atSec, window, drift });
        if (!m || hotp(key, m.counter) !== code || m.drift !== m.counter - step || Math.abs(m.counter - step - drift) > Math.abs(offset)) a.ok(false, "offset " + offset + " got " + JSON.stringify(m));
        if (M.totpMatch(key, code, { atSec, window, drift, lastCounter: step + drift + window }) !== null) a.ok(false, "replayed " + code);
    }
    a.ok(true);
});
t.test("a malformed code is null", (a) => a.eq(M.totpMatch("k", "junk", { atSec: 0 }), null));

await t.run();
