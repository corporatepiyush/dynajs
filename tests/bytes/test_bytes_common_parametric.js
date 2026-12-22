// covers: contract dyna:bytes.* -- Bytes methods, the free functions and UTF conversions against saved vectors
import "./data_bytes.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as B from "dyna:bytes";

const t = suite("bytes-vectors-parametric-common");
const D = load("bytes/bytes");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("free functions agree with the vectors on views with offsets", (a) => {
    for (const [i, v] of part(D.search).entries()) {
        const raw = unb64(v.h), needle = unb64(v.n);
        const off = i % 9, buf = new Uint8Array(raw.length + off + 4).fill(0x61);
        buf.set(raw, off);
        const hay = buf.subarray(off, off + raw.length), m = "#" + i;
        a.eq(B.indexOf(hay, needle, v.from), v.first, "indexOf " + m);
        a.eq(B.lastIndexOf(hay, needle, v.from), v.last, "lastIndexOf " + m);
        a.eq(B.contains(hay, needle), v.all0 === 1, "contains " + m);
        a.eq(B.count(hay, needle, v.from), v.count, "count " + m);
        a.eq(Math.sign(B.compare(hay, needle)), v.cmp);
        a.eq(B.equal(hay, needle), v.cmp === 0);
    }
});

await t.run();
