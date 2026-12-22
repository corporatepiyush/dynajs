// covers: contract dyna:bytes.Text -- hostile arguments, index rules, limits and mid-call buffer changes
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, nonStrings, sharedView, detachedView, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import * as B from "dyna:bytes";

const t = suite("bytes-worst-case-Text");

t.test("odd-length and unpaired UTF-16, out-of-range Latin-1", (a) => {
    for (const u of [[0], [0x00, 0xd8], [0x00, 0xdc], [0x00, 0xd8, 0x41, 0x00], [0x41, 0x00, 0x00]]) {
        a.eq(B.isValidUtf16(new Uint8Array(u)), false, String(u));
        a.throws(() => B.utf16ToUtf8(new Uint8Array(u)), undefined, String(u));
    }
    for (const s of ["Ā", "中", "😀", "ok€"]) a.throws(() => B.utf8ToLatin1(s), RangeError, s);
    for (const s of ["\uD800", "a\uDC00b"]) {
        a.eq(new B.Text(s).isValidUtf8, false);
        a.eq(new B.Text(s).isValidUtf16(), false);
    }
});

await t.run();
