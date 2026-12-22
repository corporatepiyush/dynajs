// covers: contract dyna:serialize.structuredClone -- MessagePack and CBOR bytes against reference encodings, BSON and structuredClone round-trips
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-vectors-parametric-structuredClone");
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

t.test("structuredClone preserves random graphs, shared references and cycles", (a) => {
    for (const [i, g] of inputs("serialize/clone_graphs", sanScale(1000, 200), (rng) => ({ s: rand(rng, 1), a: rand(rng, 0), m: rand(rng, 2) })).entries()) {
        const shared = { s: g.s };
        const src = { a: g.a, m: new Map([[shared, g.m]]), set: new Set([1, "1", shared]), shared, list: [shared, shared] };
        src.self = src;
        const c = S.structuredClone(src);
        a.ok(c !== src && c.self === c, "cycle");
        a.ok(c.list[0] === c.shared && c.list[1] === c.shared && c.set.has(c.shared) && c.m.has(c.shared), "sharing");
        a.ok(deepEqual(c.a, src.a), "value " + i);
    }
});

await t.run();
