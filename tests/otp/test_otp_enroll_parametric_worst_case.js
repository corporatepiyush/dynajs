// covers: dyna:otp.enroll
import { suite } from "../lib/kit.js";
import * as M from "dyna:otp";
import { sha1, sha256, sha512 } from "../lib/digests.js";

const t = suite("otp-worst-enroll");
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

t.test("a fresh secret of the asked size, and a URI that parses back to it", (a) => {
    const seen = new Set();
    for (let n = 16; n <= 64; n++) {
        const r = M.enroll({ account: "u@example.test", issuer: "I", secretBytes: n, dyna: { qr: false } });
        const k = M.keyURIParse(r.uri);
        if (r.secret.length !== n || k.secret.toHex() !== r.secret.toHex() || r.qr !== undefined) a.ok(false, "size " + n);
        seen.add(r.secret.toHex());
    }
    a.eq(seen.size, 49);
    for (const bad of [{ secretBytes: 15 }, { secretBytes: 65 }, { secretBytes: 20, secret: new Uint8Array(20) }, { secret: new Uint8Array(15) }, { bogus: 1 }]) a.throws(() => M.enroll({ account: "a", ...bad }), undefined, JSON.stringify(Object.keys(bad)));
});

await t.run();
