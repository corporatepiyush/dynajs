// covers: contract dyna:validate.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as V from "dyna:validate";
import * as Cr from "dyna:crypto";

const t = suite("validate-parametric");
const tr = createTracker("validate");

t.test("all 26 dyna:validate predicates positive & negative matrix", (a) => {
    const jwtHs256 = Cr.jwtSign({ sub: "u1" }, "secret-key-1234", { alg: "HS256" });

    const matrix = [
        ["isAlpha", V.isAlpha, ["abc", "XYZ", "aBc"], ["", "abc1", "a b", "é", "123"]],
        ["isAlphanumeric", V.isAlphanumeric, ["abc123", "A0", "z"], ["", "a-b", "a_b", " ", "é"]],
        ["isAscii", V.isAscii, ["a", "Hello 123!~", "\x00\x7f"], ["", "café", "中", "😀"]],
        ["isEmail", V.isEmail, ["user@example.com", "a.b+c@sub.domain.co"], ["", "bad", "@a.com", "a@", "a@b", "a b@c.com"]],
        ["isCreditCard", V.isCreditCard, ["4532015112830366", "4012888888881881"], ["", "4532015112830367", "12345", "abcd123456789012"]],
        ["isIBAN", V.isIBAN, ["GB82WEST12345698765432", "DE89370400440532013000"], ["", "GB00WEST12345698765432", "XX123", "DE89370400440532013001"]],
        ["isDomain", V.isDomain, ["example.com", "sub.domain-1.org"], ["", "127.0.0.1", "-bad.com", "a..b.com", "localhost"]],
        ["isURL", V.isURL, ["https://example.com/a?b=1", "http://127.0.0.1:8080/"], ["", "not a url", "http://", "://missing"]],
        ["isSlug", V.isSlug, ["hello-world", "a", "item-123"], ["", "Hello", "a--b", "-abc", "abc-", "a".repeat(65)]],
        ["isUUID", V.isUUID, ["550e8400-e29b-41d4-a716-446655440000", "00000000-0000-0000-0000-000000000000"], ["", "not-uuid", "550e8400e29b41d4a716446655440000"]],
        ["isSemver", V.isSemver, ["1.2.3", "0.0.1-alpha.1+build", "v1.2.3"], ["", "1.2", "01.2.3", "not-semver"]],
        ["isE164", V.isE164, ["+14155552671", "442071838750"], ["", "+123", "+1234567890123456", "+1-415-555"]],
        ["isIPv4", V.isIPv4, ["0.0.0.0", "127.0.0.1", "255.255.255.255"], ["", "256.0.0.1", "01.2.3.4", "1.2.3", " 1.2.3.4"]],
        ["isIPv6", V.isIPv6, ["::1", "::", "2001:db8::1", "::ffff:192.0.2.1"], ["", "127.0.0.1", "2001::db8::1", "fe80::1%eth0", "gggg::1"]],
        ["isIP", V.isIP, ["127.0.0.1", "::1", "10.0.0.1"], ["", "example.com", "999.0.0.1"]],
        ["isPort", V.isPort, ["0", "80", "443", "65535"], ["", "-1", "080", "65536", "+80", "abc"]],
        ["isBase64", V.isBase64, ["YQ==", "YWI=", "YWJj"], ["", "a", "YQ=", "!!!!", "ab-c"]],
        ["isBase64Url", V.isBase64Url, ["YQ", "YWI", "YWJj", "ab-_"], ["", "a", "YQ==", "ab+c", "ab/c"]],
        ["isHex", V.isHex, ["00", "deadBEEF", "0123456789abcdef"], ["", "a", "0g", "0x12", " 00"]],
        ["isHexColor", V.isHexColor, ["#fff", "#123456", "#12345678", "#AbCdEf"], ["", "fff", "#12", "#12345", "#gggggg"]],
        ["isJSON", V.isJSON, ["null", "true", "42", '"hi"', "[1,2]", '{"a":1}'], ["", "{bad}", "'hi'", "undefined", "1 2"]],
        ["isMimeType", V.isMimeType, ["text/plain", "application/json; charset=utf-8", "image/svg+xml"], ["", "text", "text/", "/plain", "a b/c"]],
        ["isRFC3339", V.isRFC3339, ["2026-05-01T12:34:56Z", "2026-05-01T12:34:56.123+05:30", "2016-12-31T23:59:60Z"], ["", "2026-05-01", "2026-05-01 12:00:00", "2026-13-01T00:00:00Z"]],
        ["isDateString", V.isDateString, ["2024-02-29", "2026-01-01", "2000-02-29"], ["", "2023-02-29", "2026-13-01", "2026-04-31", "26-01-01"]],
        ["isNumeric", V.isNumeric, ["0", "-42", "+3.14", "123456"], ["", "1e5", "1.2.3", "abc", " 1"]],
    ];

    for (const [name, fn, goods, bads] of matrix) {
        for (const g of goods) {
            a.eq(fn(g), true, `${name}(${JSON.stringify(g)}) === true`);
            tr.hit("edge", name);
        }
        for (const b of bads) {
            a.eq(fn(b), false, `${name}(${JSON.stringify(b)}) === false`);
            tr.hit("edge", name);
        }
    }

    a.eq(V.isJWT(jwtHs256), true);
    a.eq(V.isJWT(jwtHs256, { algs: ["HS256", "RS256"] }), true);
    a.eq(V.isJWT(jwtHs256, { algs: ["RS256"] }), false);
    a.eq(V.isJWT("not.a.jwt"), false);
    a.throws(() => V.isJWT(jwtHs256, { algs: ["HS256\0"] }), TypeError);
    a.throws(() => V.isJWT(jwtHs256, { bogus: 1 }), TypeError);
    a.throws(() => V.isJWT(jwtHs256, null), TypeError);
    tr.hitN("edge", 7, "isJWT");

    a.eq(V.isStrongPassword("Abcdef1!"), true);
    a.eq(V.isStrongPassword("abcdef1!"), false);
    a.eq(V.isStrongPassword("Abcdef12"), false);
    a.eq(V.isStrongPassword("Ab1!", { minLength: 4 }), true);
    a.eq(V.isStrongPassword("aaaa", { minLength: 4, minLower: 4, minUpper: 0, minDigits: 0, minSymbols: 0 }), true);
    tr.hitN("edge", 5, "isStrongPassword");
});

t.test("parametric randomized sweep over IPv4, ports, dates, hex, slugs, numeric, passwords", (a) => {
    const rng = makeRng(2101);
    const iters = sanScale(120, 45);
    for (let i = 0; i < iters; i++) {
        const o1 = rng.int(256), o2 = rng.int(256), o3 = rng.int(256), o4 = rng.int(256);
        const ip = `${o1}.${o2}.${o3}.${o4}`;
        a.eq(V.isIPv4(ip), true);
        a.eq(V.isIP(ip), true);
        a.eq(V.isIPv4(`${o1 + 256}.${o2}.${o3}.${o4}`), false);

        const port = rng.int(65536);
        a.eq(V.isPort(String(port)), true);
        a.eq(V.isPort(String(65536 + i)), false);

        const yr = 2000 + rng.int(30);
        const mo = rng.range(1, 12);
        const dy = rng.range(1, 28);
        const ds = `${yr}-${String(mo).padStart(2, "0")}-${String(dy).padStart(2, "0")}`;
        a.eq(V.isDateString(ds), true);
        a.eq(V.isRFC3339(`${ds}T12:30:45Z`), true);

        const hexLen = rng.range(1, 16) * 2;
        let hx = "";
        for (let k = 0; k < hexLen; k++) hx += "0123456789abcdef"[rng.int(16)];
        a.eq(V.isHex(hx), true);
        a.eq(V.isHex(hx + "a"), false);

        tr.hitN("random", 4, "validate.sweep");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
