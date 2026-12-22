// covers: contract dyna:bytes.Bytes -- Bytes methods, the free functions and UTF conversions against saved vectors
import "./data_bytes.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as B from "dyna:bytes";

const t = suite("bytes-vectors-parametric-Bytes");
const D = load("bytes/bytes");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("Bytes: indexOf, lastIndexOf, includes, count, indexOfAny, startsWith, endsWith, compare", (a) => {
    for (const [i, v] of part(D.search).entries()) {
        const hay = unb64(v.h), needle = unb64(v.n), h = new B.Bytes(hay), m = "#" + i + " from " + v.from;
        a.eq(h.indexOf(needle, v.from), v.first, "indexOf " + m);
        a.eq(h.lastIndexOf(needle, v.from), v.last, "lastIndexOf " + m);
        a.eq(h.includes(needle), v.all0 === 1, "includes " + m);
        a.eq(h.count(needle, v.from), v.count, "count " + m);
        a.eq(h.indexOfAny(unb64(v.set), v.from), v.any, "indexOfAny " + m);
        if (v.from <= hay.length) a.eq(h.startsWith(needle, v.from), v.starts === 1, "startsWith " + m);
        if (v.from + needle.length <= hay.length) a.eq(h.endsWith(needle, v.from + needle.length), v.starts === 1, "endsWith " + m);
        a.eq(Math.sign(h.compare(needle)), v.cmp, "compare " + m);
        a.eq(h.equals(needle), v.cmp === 0, "equals " + m);
        if (needle.length === 1) {
            a.eq(h.indexOf(needle[0], v.from), v.first, "indexOf byte " + m);
            a.eq(h.count(needle[0], v.from), v.count, "count byte " + m);
        }
    }
});

await t.run();
