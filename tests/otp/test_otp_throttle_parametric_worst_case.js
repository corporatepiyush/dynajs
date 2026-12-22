// covers: dyna:otp.throttle
import { suite } from "../lib/kit.js";
import * as M from "dyna:otp";
import { sha1, sha256, sha512 } from "../lib/digests.js";

const t = suite("otp-worst-throttle");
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

t.test("the delay grows linearly and the lockout is final", (a) => {
    for (const failures of [0, 1, 2, 9, 10, 11, 1000]) {
        for (const stepSec of [0, 1, 5, 86400]) {
            for (const lockoutAfter of [0, 1, 10, 100]) {
                const last = 1000000, locked = lockoutAfter !== 0 && failures >= lockoutAfter, retry = locked ? Infinity : last + stepSec * failures;
                for (const atSec of [last, retry - 1, retry, retry + 1]) {
                    if (!Number.isFinite(atSec)) continue;
                    const r = M.throttle(failures, last, { atSec, stepSec, lockoutAfter });
                    const what = [failures, stepSec, lockoutAfter, atSec].join();
                    if (r.locked !== locked || r.allowed !== (!locked && (failures === 0 || atSec >= retry)) || (failures > 0 && r.retryAtSec !== retry)) a.ok(false, what + " " + JSON.stringify(r));
                }
            }
        }
    }
    a.ok(true);
    for (const bad of [[-1, 0], [1.5, 0], [NaN, 0], [1], [1, 0, { stepSec: -1 }], [1, 0, { stepSec: 86401 }], [1, 0, { bogus: 1 }]]) a.throws(() => M.throttle(...bad), undefined, JSON.stringify(bad));
});

await t.run();
