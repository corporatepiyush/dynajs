// covers: contract dyna:bytes.isValidUtf8 -- Bytes methods, the free functions and UTF conversions against saved vectors
import "./data_bytes.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as B from "dyna:bytes";

const t = suite("bytes-vectors-parametric-isValidUtf8");
const D = load("bytes/bytes");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("isValidUtf8 agrees with a fatal TextDecoder on boundary byte soup", (a) => {
    for (const [s, ok] of part(D.validity)) {
        const u = unb64(s);
        a.eq(B.isValidUtf8(u), ok === 1, "bytes " + u.toHex());
        a.eq(new B.Bytes(u).isValidUtf8, ok === 1);
        if (!ok) a.throws(() => B.utf8ToUtf16(u), undefined, "transcode " + u.toHex());
    }
});

await t.run();
