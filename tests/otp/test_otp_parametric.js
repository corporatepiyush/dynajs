// covers: contract dyna:otp.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as OTP from "dyna:otp";

const t = suite("otp-parametric");
const tr = createTracker("otp");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.test("RFC 4226 HOTP vectors, hotpGenerate, hotpVerify, hotpMatch (number & bigint)", (a) => {
    const rfcSecret = "12345678901234567890";
    const expected = [
        "755224", "287082", "359152", "969429", "338314",
        "254676", "287922", "162583", "399871", "520489",
    ];
    for (let c = 0; c < expected.length; c++) {
        a.eq(OTP.hotpGenerate(rfcSecret, c), expected[c]);
        a.eq(OTP.hotpGenerate(rfcSecret, BigInt(c)), expected[c]);
        a.eq(OTP.hotpVerify(rfcSecret, c, expected[c]), true);
        a.eq(OTP.hotpVerify(rfcSecret, c, "000000"), false);
        a.eq(OTP.hotpVerify(rfcSecret, c, "not-digits"), false);
        tr.hitN("vector", 2, "hotpGenerate/Verify");
    }

    const m1 = OTP.hotpMatch(rfcSecret, 0, expected[4], { lookAhead: 10 });
    a.deep(m1, { counter: 4, next: 5 });
    const mBig = OTP.hotpMatch(rfcSecret, 0n, expected[4], { lookAhead: 10 });
    a.eq(mBig.counter, 4n);
    a.eq(mBig.next, 5n);
    a.eq(OTP.hotpMatch(rfcSecret, 0, expected[9], { lookAhead: 3 }), null);
    a.eq(OTP.hotpMatch(rfcSecret, 0, "bad!"), null);
    tr.hitN("edge", 4, "hotpMatch");

    const rng = makeRng(1101);
    const algos = ["sha1", "sha256", "sha512"];
    const iters = sanScale(120, 45);
    for (let i = 0; i < iters; i++) {
        const sec = rng.bytes(rng.range(16, 40));
        const algo = rng.pick(algos);
        const digits = rng.pick([6, 7, 8]);
        const ctr = rng.range(0, 100000);
        const code = OTP.hotpGenerate(sec, ctr, { algo, digits });
        a.eq(code.length, digits);
        a.match(code, /^\d+$/);
        a.eq(OTP.hotpVerify(sec, ctr, code, { algo, digits }), true);
        const la = rng.range(0, 5);
        const start = Math.max(0, ctr - la);
        const matched = OTP.hotpMatch(sec, start, code, { algo, digits, lookAhead: ctr - start + 2 });
        a.ok(matched !== null && matched.counter <= ctr && matched.next === matched.counter + 1);
        tr.hitN("random", 2, "hotp.sweep");
    }
});

t.test("RFC 6238 TOTP vectors, totpGenerate, totpVerify, totpMatch (drift & replay)", (a) => {
    const s1 = "12345678901234567890";
    const s256 = "12345678901234567890123456789012";
    const s512 = "1234567890123456789012345678901234567890123456789012345678901234";
    const vectors = [
        [59, s1, "sha1", "94287082"],
        [59, s256, "sha256", "46119246"],
        [59, s512, "sha512", "90693936"],
        [1111111109, s1, "sha1", "07081804"],
        [1111111109, s256, "sha256", "68084774"],
        [1111111109, s512, "sha512", "25091201"],
        [1234567890, s1, "sha1", "89005924"],
        [2000000000, s1, "sha1", "69279037"],
    ];
    for (const [atSec, sec, algo, want] of vectors) {
        a.eq(OTP.totpGenerate(sec, { atSec, period: 30, digits: 8, algo }), want);
        a.eq(OTP.totpVerify(sec, want, { atSec, period: 30, digits: 8, algo, window: 0 }), true);
        tr.hitN("vector", 2, "totpGenerate/Verify");
    }

    const rng = makeRng(1102);
    const iters = sanScale(120, 45);
    for (let i = 0; i < iters; i++) {
        const sec = rng.bytes(20);
        const period = rng.pick([15, 30, 60]);
        const digits = rng.pick([6, 8]);
        const algo = rng.pick(["sha1", "sha256", "sha512"]);
        const atSec = rng.range(1000000, 1900000000);
        const step = Math.floor(atSec / period);
        const driftOffset = rng.range(-2, 2);
        const code = OTP.totpGenerate(sec, { atSec: (step + driftOffset) * period, period, digits, algo });

        a.eq(OTP.totpVerify(sec, code, { atSec, period, digits, algo, window: 2 }), true);
        const m = OTP.totpMatch(sec, code, { atSec, period, digits, algo, window: 2 });
        a.ok(m !== null && m.counter === step + driftOffset && m.drift === driftOffset);
        const replay = OTP.totpMatch(sec, code, { atSec, period, digits, algo, window: 2, lastCounter: m.counter });
        a.eq(replay, null, "replay protection must reject counter <= lastCounter");
        tr.hitN("random", 2, "totp.sweep");
    }
});

t.test("keyURIBuild, keyURIParse round-trip, enroll (QR & no-QR), throttle", (a) => {
    const rng = makeRng(1103);
    const iters = sanScale(60, 25);

    for (let i = 0; i < iters; i++) {
        const type = rng.bool() ? "totp" : "hotp";
        const secret = rng.bytes(rng.range(16, 32));
        const algo = rng.pick(["sha1", "sha256", "sha512"]);
        const digits = rng.pick([6, 8]);
        const issuer = rng.bool() ? `Acme ${i}` : undefined;
        const account = `user+${i}@example.com`;
        const spec = {
            type, secret, account, algo, digits,
            ...(issuer ? { issuer } : {}),
            ...(type === "totp" ? { period: rng.pick([15, 30, 60]) } : { counter: rng.range(0, 9999) }),
        };
        const uri = OTP.keyURIBuild(spec);
        a.ok(uri.startsWith(`otpauth://${type}/`));
        const parsed = OTP.keyURIParse(uri);
        a.eq(parsed.type, type);
        a.eq(parsed.account, account);
        a.eq(parsed.issuer, issuer);
        a.eq(parsed.algo, algo);
        a.eq(parsed.digits, digits);
        a.ok(bytesEq(parsed.secret, secret));
        if (type === "totp") a.eq(parsed.period, spec.period);
        else a.eq(parsed.counter, spec.counter);
        tr.hitN("roundtrip", 2, "keyURIBuild/Parse");
    }

    const e1 = OTP.enroll({ account: "alice@example.com", issuer: "DynaApp", secretBytes: 20 });
    a.eq(e1.secret.length, 20);
    a.ok(e1.uri.startsWith("otpauth://totp/"));
    a.ok(e1.secretBase32.length > 0);
    a.ok(e1.qr && e1.qr.size > 0 && e1.qr.modules instanceof Uint8Array);
    a.ok(typeof e1.qrText === "string" && e1.qrText.length > 0);
    const e2 = OTP.enroll({ account: "bob@example.com", dyna: { qr: false } });
    a.eq(e2.secret.length, 20);
    a.eq(e2.qr, undefined);
    a.eq(e2.qrText, undefined);
    tr.hitN("edge", 4, "enroll");

    const t0 = OTP.throttle(0, undefined, { atSec: 1000 });
    a.deep(t0, { allowed: true, locked: false, retryAtSec: 0 });
    for (let f = 1; f <= 12; f++) {
        const at = 1000 + f * 3;
        const r = OTP.throttle(f, 1000, { atSec: at, stepSec: 5, lockoutAfter: 10 });
        if (f >= 10) {
            a.eq(r.allowed, false);
            a.eq(r.locked, true);
            a.eq(r.retryAtSec, Infinity);
        } else {
            a.eq(r.locked, false);
            a.eq(r.retryAtSec, 1000 + 5 * f);
            a.eq(r.allowed, at >= r.retryAtSec);
        }
        tr.hit("edge", "throttle");
    }

    a.throws(() => OTP.hotpGenerate("secret", 0, null), TypeError);
    a.throws(() => OTP.hotpGenerate("secret", 0, { unknown: 1 }), TypeError);
    a.throws(() => OTP.hotpGenerate("secret", 0, { algo: "sha1\0" }), TypeError);
    a.throws(() => OTP.keyURIParse(123), TypeError);
    a.throws(() => OTP.keyURIParse("http://wrong/x?secret=JBSWY3DPEHPK3PXP"), SyntaxError);
    a.throws(() => OTP.keyURIParse("otpauth://totp/a:b:c?secret=JBSWY3DPEHPK3PXP"), SyntaxError);
    a.throws(() => OTP.keyURIBuild({ account: "a:b", secret: "1234567890123456" }), RangeError);
    a.throws(() => OTP.keyURIBuild({ account: "a", secret: "", digits: 6 }), RangeError);
    a.throws(() => OTP.keyURIBuild({ account: "a", secret: "1234567890123456", digits: 7 }), RangeError);
    a.throws(() => OTP.enroll({ account: "a", secret: "1234567890123456", secretBytes: 20 }), TypeError);
    tr.hitN("error", 10, "otp.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
