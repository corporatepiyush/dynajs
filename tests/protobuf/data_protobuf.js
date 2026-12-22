// Builds this folder's reference data in memory; importing the module is what builds it.
import { put, Buffer } from "../lib/memory.js";
import { rng, b64 } from "../lib/gen_corpus.mjs";

const r = rng(0x9b0f);
const pick = (a) => a[r.int(a.length)];
const u64 = () => ((BigInt(r()) << 32n) | BigInt(r())) >> BigInt(r.int(64));
const signed = (w) => { let v = BigInt.asIntN(w, u64()); if (r.int(5) === 0) v = pick([-(1n << BigInt(w - 1)), (1n << BigInt(w - 1)) - 1n, -1n, 1n, 127n, 128n, -128n]); return v === 0n ? 1n : v; };
const unsigned = (w) => { let v = BigInt.asUintN(w, u64()); if (r.int(5) === 0) v = pick([(1n << BigInt(w)) - 1n, 1n << BigInt(w - 1), 127n, 128n, 16383n, 16384n]); return v === 0n ? 1n : v; };
const varint = (v) => { const out = []; do { const low = Number(v & 127n); v >>= 7n; out.push(v ? low | 128 : low); } while (v); return Buffer.from(out); };
const fixed = (v, n) => { const b = Buffer.alloc(8); b.writeBigUInt64LE(BigInt.asUintN(64, v)); return b.subarray(0, n); };
const flt = (v, n) => { const b = Buffer.alloc(n); if (n === 4) b.writeFloatLE(v); else b.writeDoubleLE(v); return b; };
const len = (b) => Buffer.concat([varint(BigInt(b.length)), b]);
const text = () => Array.from({ length: 1 + r.int(12) }, () => pick(["a", "Z", " ", "é", "中", "😀", "\0", "\n"])).join("");

const SCALARS = {
    int32: { gen: () => signed(32), wt: 0, enc: (v) => varint(BigInt.asUintN(64, v)) },
    int64: { gen: () => signed(53), wt: 0, enc: (v) => varint(BigInt.asUintN(64, v)) },
    uint32: { gen: () => unsigned(32), wt: 0, enc: varint },
    uint64: { gen: () => unsigned(52), wt: 0, enc: varint },
    sint32: { gen: () => signed(32), wt: 0, enc: (v) => varint(v >= 0n ? v << 1n : ((-v) << 1n) - 1n) },
    sint64: { gen: () => signed(53), wt: 0, enc: (v) => varint(v >= 0n ? v << 1n : ((-v) << 1n) - 1n) },
    fixed32: { gen: () => unsigned(32), wt: 5, enc: (v) => fixed(v, 4) },
    fixed64: { gen: () => unsigned(52), wt: 1, enc: (v) => fixed(v, 8) },
    sfixed32: { gen: () => signed(32), wt: 5, enc: (v) => fixed(v, 4) },
    sfixed64: { gen: () => signed(53), wt: 1, enc: (v) => fixed(v, 8) },
    bool: { gen: () => true, wt: 0, enc: () => varint(1n) },
    float: { gen: () => Math.fround((r.int(2000001) - 1000000) / 64) || 1.5, wt: 5, enc: (v) => flt(v, 4) },
    double: { gen: () => (r() - 2147483648) * pick([1, 1e-9, 1e12, 0.125]) || 2.5, wt: 1, enc: (v) => flt(v, 8) },
    string: { gen: text, wt: 2, enc: (v) => len(Buffer.from(v)) },
    bytes: { gen: () => Buffer.from(Array.from({ length: 1 + r.int(i % 50 === 0 ? 300 : 20) }, () => r() & 255)), wt: 2, enc: len },
};
let i = 0;
const key = (number, wt) => varint((BigInt(number) << 3n) | BigInt(wt));
const jsonValue = (type, v) => (typeof v === "bigint" ? String(v) : type === "bytes" ? b64(v) : v);
function message(depth) {
    const fields = [], value = {}, chunks = [], used = new Set();
    for (let n = 1 + r.int(6), k = 0; k < n; k++) {
        let number = pick([1 + r.int(15), 16 + r.int(2000), 536870911 - r.int(100)]);
        while (used.has(number)) number++;
        used.add(number);
        const name = "f" + k;
        const type = depth < 3 && r.int(5) === 0 ? "message" : pick(Object.keys(SCALARS));
        const repeated = r.int(4) === 0;
        const field = { name, number, type };
        if (repeated) field.repeated = true;
        fields.push(field);
        if (type === "message") {
            const count = repeated ? 1 + r.int(3) : 1;
            const kids = [];
            let sub = message(depth + 1);
            field.message = sub.schema;
            for (let c = 0; c < count; c++) {
                const enc = c ? refill(sub.schema, depth + 1) : sub;
                kids.push(enc.value);
                chunks.push({ number, b: Buffer.concat([key(number, 2), len(enc.bytes)]) });
            }
            value[name] = repeated ? kids : kids[0];
            continue;
        }
        const t = SCALARS[type];
        if (!repeated) { const v = t.gen(); value[name] = jsonValue(type, v); chunks.push({ number, b: Buffer.concat([key(number, t.wt), t.enc(v)]) }); continue; }
        const vs = Array.from({ length: 1 + r.int(6) }, t.gen);
        value[name] = vs.map((v) => jsonValue(type, v));
        const packable = t.wt !== 2;
        if (packable) field.packed = r.int(2) === 1;
        if (field.packed) chunks.push({ number, b: Buffer.concat([key(number, 2), len(Buffer.concat(vs.map(t.enc)))]) });
        else chunks.push({ number, b: Buffer.concat(vs.map((v) => Buffer.concat([key(number, t.wt), t.enc(v)]))) });
    }
    return { schema: { fields }, value, bytes: Buffer.concat(chunks.map((c) => c.b)), sorted: Buffer.concat([...chunks].sort((a, b) => a.number - b.number).map((c) => c.b)) };
}
/** Another value for an existing schema. */
function refill(schema, depth) {
    const value = {}, chunks = [];
    for (const f of schema.fields) {
        if (f.type === "message") {
            const subs = f.repeated ? [refill(f.message, depth + 1)] : [refill(f.message, depth + 1)];
            value[f.name] = f.repeated ? subs.map((s) => s.value) : subs[0].value;
            for (const s of subs) chunks.push(Buffer.concat([key(f.number, 2), len(s.bytes)]));
            continue;
        }
        const t = SCALARS[f.type], vs = Array.from({ length: f.repeated ? 2 : 1 }, t.gen);
        value[f.name] = f.repeated ? vs.map((v) => jsonValue(f.type, v)) : jsonValue(f.type, vs[0]);
        if (f.packed) chunks.push(Buffer.concat([key(f.number, 2), len(Buffer.concat(vs.map(t.enc)))]));
        else chunks.push(Buffer.concat(vs.map((v) => Buffer.concat([key(f.number, t.wt), t.enc(v)]))));
    }
    return { value, bytes: Buffer.concat(chunks) };
}
const cases = [];
for (i = 0; i < 2500; i++) { const m = message(0); cases.push({ schema: m.schema, value: m.value, wire: b64(m.bytes), sorted: b64(m.sorted) }); }
put("protobuf/protobuf", ({ cases }));
