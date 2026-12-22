// covers: dyna:otp.keyURIParse
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:otp";
import { sha1, sha256, sha512 } from "../lib/digests.js";

const t = suite("otp-worst-key-uri-parse");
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

t.test("one violation each is a SyntaxError", (a) => {
    const ok = "otpauth://totp/a?secret=MFRGG";
    a.eq(M.keyURIParse(ok).account, "a");
    for (const uri of ["", "http://totp/a?secret=MFRGG", "otpauth://motp/a?secret=MFRGG", "otpauth://totp/a", "otpauth://totp/a?secret=", "otpauth://totp/a?secret=1", "otpauth://totp/?secret=MFRGG",
        ok + "&secret=MFRGG", ok + "&digits=7", ok + "&digits=06x", ok + "&period=0", ok + "&algorithm=md5", "otpauth://totp/a:b:c?secret=MFRGG", "otpauth://totp/x:a?secret=MFRGG&issuer=y",
        "otpauth://hotp/a?secret=MFRGG", "otpauth://hotp/a?secret=MFRGG&counter=-1", "otpauth://hotp/a?secret=MFRGG&counter=9007199254740992", "otpauth://totp/%00?secret=MFRGG", "otpauth://totp/%ff?secret=MFRGG", "otpauth://totp/%?secret=MFRGG"]) {
        a.throws(() => M.keyURIParse(uri), SyntaxError, uri);
    }
    for (const v of [undefined, null, 1, {}]) a.throws(() => M.keyURIParse(v), TypeError, String(v));
});

await t.run();
