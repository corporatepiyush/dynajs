// covers: contract dyna:bytes.concat -- Bytes methods, the free functions and UTF conversions against saved vectors
import "./data_bytes.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as B from "dyna:bytes";

const t = suite("bytes-vectors-parametric-concat");
const D = load("bytes/bytes");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("slice, concat, copy and alloc over every corpus haystack", (a) => {
    const all = part(D.search).map((v) => unb64(v.h));
    for (const [i, raw] of all.entries()) {
        const h = new B.Bytes(raw), x = i % (raw.length + 1), y = x + (i % (raw.length - x + 1));
        a.ok(sameBytes(h.slice(x, y).array, raw.slice(x, y)), "slice " + x + ".." + y);
        a.ok(sameBytes(h.slice(-y).array, raw.slice(-y)), "negative slice " + y);
        const next = all[(i + 1) % all.length];
        const joined = new Uint8Array([...raw, ...next]);
        a.ok(sameBytes(B.concat([raw, next]), joined), "concat");
        a.ok(sameBytes(B.Bytes.concat(raw, next).array, joined), "Bytes.concat variadic");
        a.ok(sameBytes(B.Bytes.concat([raw, next]).array, joined));
        const dst = new Uint8Array(raw.length + 7).fill(9), at = i % 7;
        a.eq(B.copy(dst, raw, at), raw.length);
        a.ok(sameBytes(dst.subarray(at, at + raw.length), raw) && dst.subarray(0, at).every((c) => c === 9), "copy at " + at);
        const over = raw.slice(), want = raw.slice();
        const k = i % (raw.length + 1);
        want.copyWithin(k, 0, raw.length - k);
        B.copy(over, over, k);
        a.ok(sameBytes(over, want), "overlapping copy by " + k);
    }
    for (let n = 0; n < 300; n++) a.ok(B.Bytes.alloc(n).length === n && B.Bytes.alloc(n).array.every((c) => c === 0), "alloc " + n);
});

await t.run();
