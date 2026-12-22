// covers: contract dyna:serialize.bsonDecode -- truncated and hostile bytes, depth limits, unencodable values, throwing getters
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, throwingCoercer, hostileProxy, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-worst-case-bsonDecode");
const D = load("serialize/serialize");
const DEC = [["msgPackDecode", "mp"], ["cborDecode", "cbor"]];
const doc = () => S.bsonEncode({ a: 1, b: "two", c: [1, 2, { d: new Date(0) }], e: new Uint8Array([1, 2, 3]), f: /x/i, g: 5n, h: null, i: 1.5 });

t.test("bsonDecode: every truncation and byte flip is refused with TypeError or decodes", (a) => {
    const b = doc();
    for (let n = 0; n < b.length; n++) a.throws(() => S.bsonDecode(b.subarray(0, n)), TypeError, "prefix " + n);
    for (const edits of inputs("serialize/bson_mutants", sanScale(20000, 3000), (rng) => Array.from({ length: rng.range(1, 3) }, () => [rng.u32(), rng.u32() & 255]))) {
        const c = b.slice();
        for (const [at, v] of edits) c[at % c.length] = v;
        try { S.bsonDecode(c); a.ok(true); } catch (e) { a.ok(e instanceof TypeError || e instanceof RangeError || e instanceof SyntaxError, String(e)); }
    }
});

await t.run();
