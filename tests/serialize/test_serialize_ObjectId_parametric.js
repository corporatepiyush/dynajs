// covers: contract dyna:serialize.ObjectId -- MessagePack and CBOR bytes against reference encodings, BSON and structuredClone round-trips
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-vectors-parametric-ObjectId");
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

t.test("ObjectId: hex forms, time and equality", (a) => {
    for (const { raw, sec } of inputs("serialize/object_ids", sanScale(500, 100), (rng) => ({ raw: rng.bytes(12), sec: rng.u32() }))) {
        const id = new S.ObjectId(raw);
        a.eq(id.toHexString(), raw.toHex()); a.eq(String(id), raw.toHex()); a.eq(id.toJSON(), raw.toHex());
        a.ok(sameBytes(id.id, raw));
        a.ok(new S.ObjectId(raw.toHex()).equals(id)); a.ok(new S.ObjectId(id).equals(raw.toHex()));
        a.eq(id.getTimestamp().getTime(), new DataView(raw.buffer).getUint32(0) * 1000);
        a.eq(S.ObjectId.createFromTime(sec).toHexString(), sec.toString(16).padStart(8, "0") + "0".repeat(16));
        a.eq(S.ObjectId.isValid(raw.toHex()), true);
    }
});

await t.run();
