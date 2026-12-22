// covers: contract dyna:serialize.cborDecode -- MessagePack and CBOR bytes against reference encodings, BSON and structuredClone round-trips
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-vectors-parametric-cborDecode");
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

t.test("BigInt over int64 and uint64 ranges, and CBOR bignums beyond them", (a) => {
    for (let b = 0n; b < 63n; b++) for (const v of [1n << b, (1n << b) - 1n, -(1n << b), -(1n << b) - 1n]) {
        const want = v <= 9007199254740991n && v >= -9007199254740991n ? Number(v) : v;
        a.eq(S.msgPackDecode(S.msgPackEncode(v), { bigint: true }), want, "msgpack " + v);
        a.eq(S.cborDecode(S.cborEncode(v), { bigint: true }), want, "cbor " + v);
    }
    for (let b = 64n; b < 1100n; b += 7n) for (const v of [(1n << b) + 3n, -(1n << b) - 5n]) {
        a.eq(S.cborDecode(S.cborEncode(v), { bigint: true }), v, "bignum " + b);
        a.eq(S.cborDecode(S.cborEncode(v)), Number(v), "bignum as Number " + b);
        a.throws(() => S.msgPackEncode(v), RangeError, "msgpack out of range " + b);
    }
});

await t.run();
