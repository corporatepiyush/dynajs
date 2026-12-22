// covers: contract dyna:bytes.Text -- Bytes methods, the free functions and UTF conversions against saved vectors
import "./data_bytes.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as B from "dyna:bytes";

const t = suite("bytes-vectors-parametric-Text");
const D = load("bytes/bytes");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("Text and the transcoders against UTF-8, UTF-16LE and Latin-1 vectors", (a) => {
    for (const v of part(D.text)) {
        const u8 = unb64(v.u8), u16 = unb64(v.u16), x = new B.Text(v.s), m = JSON.stringify(v.s).slice(0, 80);
        a.ok(sameBytes(x.toBytes().array, u8), "toBytes " + m);
        a.ok(sameBytes(x.utf8ToUtf16(), u16), "Text.utf8ToUtf16 " + m);
        a.ok(sameBytes(B.utf8ToUtf16(u8), u16), "utf8ToUtf16 " + m);
        a.ok(sameBytes(B.utf16ToUtf8(u16), u8), "utf16ToUtf8 " + m);
        a.eq(B.countUtf8(u8), v.cps, "countUtf8 " + m);
        a.eq(B.countUtf16(u16), v.cps, "countUtf16 " + m);
        a.eq(x.countUtf8(), v.cps); a.eq(x.countUtf16(), v.cps);
        a.eq(B.isValidUtf8(u8), true); a.eq(B.isValidUtf16(u16), true);
        a.eq(x.isValidUtf8, true); a.eq(x.isValidUtf16(), true);
        a.eq(x.value, v.s); a.eq(x.toString(), v.s); a.eq(x.toJSON(), v.s);
        a.eq(x.isWide, [...v.s].some((c) => c.codePointAt(0) > 255), "isWide " + m);
        const by = new B.Bytes(v.s);
        a.eq(by.isAscii, [...v.s].every((c) => c.codePointAt(0) < 128), "isAscii " + m);
        a.eq(by.isValidUtf8, true); a.eq(by.toString(), v.s);
        if (v.latin !== null) {
            const l = unb64(v.latin);
            a.ok(sameBytes(B.latin1ToUtf8(l), u8), "latin1ToUtf8 " + m);
            a.ok(sameBytes(B.utf8ToLatin1(u8), l), "utf8ToLatin1 " + m);
        }
    }
});

await t.run();
