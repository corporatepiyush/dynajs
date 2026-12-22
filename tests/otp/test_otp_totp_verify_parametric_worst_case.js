// covers: dyna:otp.totpVerify
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:otp";
import { sha1, sha256, sha512 } from "../lib/digests.js";

const t = suite("otp-worst-totp-verify");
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

t.test("a code is accepted exactly within the window around floor(atSec / period)", (a) => {
    const rng = makeRng(92);
    for (let i = 0; i < sanScale(400, 40); i++) {
        const key = bytes(rng, 20), period = [1, 15, 30, 60, 3600][rng.int(5)], atSec = rng.int(2 ** 31), step = Math.floor(atSec / period);
        const o = { atSec, period };
        const window = rng.int(4);
        for (let d = -5; d <= 5; d++) {
            if (step + d < 0) continue;
            const code = hotp(key, step + d), near = Array.from({ length: 2 * window + 1 }, (_, k) => step - window + k).some((s) => s >= 0 && hotp(key, s) === code);
            if (M.totpVerify(key, code, { ...o, window }) !== near) a.ok(false, "window " + window + " offset " + d);
        }
    }
    a.ok(true);
});
t.test("window limits", (a) => {
    for (const window of [-1, 4097, 1.5]) a.throws(() => M.totpVerify("k", "000000", { atSec: 0, window }), undefined, "window " + window);
    a.eq(typeof M.totpVerify("k", "000000", { atSec: 0, window: 4096 }), "boolean");
});

await t.run();
