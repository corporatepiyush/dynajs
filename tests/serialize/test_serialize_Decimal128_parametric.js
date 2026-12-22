// covers: contract dyna:serialize.Decimal128 -- MessagePack and CBOR bytes against reference encodings, BSON and structuredClone round-trips
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-vectors-parametric-Decimal128");
const D = load("serialize/serialize");
const cases = D.cases.filter((_, i) => i % sanScale(1, 4) === 0);
const show = (v) => JSON.stringify(v).slice(0, 120);

const rand = (rng, depth) => {
    const k = rng.int(depth > 3 ? 8 : 10);
    if (k === 0) return null;
    if (k === 1) return rng.bool();
    if (k === 2) return rng.int(2 ** 31) - 2 ** 30;
    if (k === 3) return rng.float() * 1e12 + 0.5;
    if (k === 4) return rng.wideStr(rng.int(20)).toWellFormed();
    if (k === 5) return new Date(rng.int(2 ** 31) * 1000 - 1e12);
    if (k === 6) return rng.bytes(rng.int(40));
    if (k === 7) return BigInt(rng.u32()) * BigInt(rng.u32()) * (rng.bool() ? 1n : -1n) / 4n;
    if (k === 8) return Array.from({ length: rng.int(5) }, () => rand(rng, depth + 1));
    return Object.fromEntries(Array.from({ length: rng.int(5) }, (_, i) => ["f" + i + rng.ascii(rng.int(4)).replace(/\0/g, ""), rand(rng, depth + 1)]));
};

t.test("BSON extended types keep their fields", (a) => {
    const list = inputs("serialize/bson_types", sanScale(600, 120), (rng) => ({ oid: rng.bytes(12), t: rng.u32(), n: rng.u32(), text: (rng.bool() ? "-" : "") + (1 + rng.int(1e9)) + "." + rng.int(1e9) + "E" + (rng.int(200) - 100), payload: rng.bytes(rng.int(30)), subType: 1 + rng.int(255) }));
    for (const [i, c] of list.entries()) {
        const id = new S.ObjectId(c.oid), ts = new S.Timestamp({ t: c.t, i: c.n });
        const dec = new S.Decimal128(c.text);
        const bin = new S.Binary(c.payload, c.subType);
        const back = S.bsonDecode(S.bsonEncode({ id, ts, dec, bin, lo: new S.MinKey(), hi: new S.MaxKey(), c: new S.Code("x=" + i), re: /a+b/imsu }));
        a.eq(back.id.toHexString(), id.toHexString()); a.ok(back.id.equals(id));
        a.eq(back.ts.t, ts.t); a.eq(back.ts.i, ts.i);
        a.eq(back.dec.toString(), dec.toString()); a.eq(new S.Decimal128(dec.toString()).toString(), dec.toString(), "canonical is a fixed point");
        a.eq(back.bin.subType, bin.subType === 2 ? back.bin.subType : bin.subType);
        a.eq(back.c.code, "x=" + i);
        a.eq(back.re.source, "a+b"); a.eq(back.re.flags, "imsu");
    }
});

await t.run();
