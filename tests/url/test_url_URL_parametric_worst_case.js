// covers: contract dyna:url.URL -- documented limits, lone surrogates, hostile coercions and random input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as U from "dyna:url";

const t = suite("url-worst-case-URL");

t.test("input of 65536 bytes parses, one more is a RangeError", (a) => {
    const head = "http://h/";
    a.eq(new U.URL(head + "a".repeat(65536 - head.length)).pathname.length, 65536 - head.length + 1);
    a.throws(() => new U.URL(head + "a".repeat(65537 - head.length)), RangeError);
    a.eq(U.URL.parse(head + "a".repeat(70000)), null);
    a.eq(U.URL.canParse(head + "a".repeat(70000)), false);
});

t.test("missing input, lone surrogates and NUL", (a) => {
    a.throws(() => new U.URL(), TypeError);
    a.throws(() => U.URL.parse(), TypeError);
    a.throws(() => U.URL.canParse(), TypeError);
    a.eq(new U.URL("http://h/\uD800").pathname, "/%EF%BF%BD");
    a.eq(new U.URLSearchParams([["\uD800", "\uDC00"]]).toString(), "%EF%BF%BD=%EF%BF%BD");
    const u = new U.URL("http://h/p");
    u.hostname = "a\0b"; a.eq(u.hostname, "h", "NUL host is a no-op");
    u.pathname = "a\0b"; a.eq(u.pathname, "/a%00b");
    u.port = "8\0"; a.eq(u.port, "8");
});

t.test("href and origin are read-only", (a) => {
    for (const k of ["href", "origin"]) {
        const u = new U.URL("http://h/p"), before = u[k];
        returnsOrThrowsError(a, () => { u[k] = "http://other/"; }, k);
        a.eq(u[k], before);
    }
});

t.test("throwing coercions propagate and random input never escapes as a non-Error", (a) => {
    const marker = new Error("marker");
    for (const f of [() => new U.URL(throwingCoercer(marker)), () => new U.URLSearchParams().append(throwingCoercer(marker), "b"), () => U.formEncode({ a: throwingCoercer(marker) }),
        () => { new U.URL("http://h").pathname = throwingCoercer(marker); }]) {
        let caught;
        try { f(); } catch (e) { caught = e; }
        a.ok(caught === marker || caught instanceof TypeError, String(caught));
    }
    for (const s of inputs("url/soup", sanScale(20000, 3000), (rng) => {
        const A = ["h", "t", "p", ":", "/", "\\", "?", "#", "@", "[", "]", ".", "%", "x", "n", "-", "1", " ", "\0", "é", "\uD800", "😀"], H = ["", "http://", "file:", "x:", "http://xn--"];
        let s = H[rng.int(H.length)];
        for (let n = 0 + rng.int(30); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) {
        returnsOrThrowsError(a, () => new U.URL(s), JSON.stringify(s));
        for (const fn of ["domainToASCII", "domainToUnicode", "punycodeEncode", "punycodeDecode", "formDecode", "encodeURIComponentStrict"]) returnsOrThrowsError(a, () => U[fn](s), fn + " " + JSON.stringify(s));
    }
});

await t.run();
