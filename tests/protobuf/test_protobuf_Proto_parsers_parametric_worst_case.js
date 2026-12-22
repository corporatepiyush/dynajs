// covers: contract dyna:protobuf.Proto -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, cat, rbytes } from "../lib/grammar.js";
import { Proto } from "dyna:protobuf";

const t = suite("protobuf-parsers-worst-case-Proto");
const schema = { fields: [{ name: "a", number: 1, type: "int32" }, { name: "b", number: 2, type: "string" }, { name: "c", number: 3, type: "bytes" }, { name: "d", number: 15, type: "uint64" }, { name: "e", number: 16, type: "double" }] };

// input grammars
const varint = (r) => cat(new Array(r.int(12)).fill(0).map(() => 0x80 | r.int(128)), r.bool(6) ? [] : [r.int(128)], rbytes(r, r.int(3)));
const wire = (r) => cat(...r.times(r.int(6), () => { const field = r.pick([1, 2, 3, 15, 16, 0, 536870911]), type = r.int(8), key = []; for (let v = field * 8 + type; ; v = Math.floor(v / 128)) { key.push((v % 128) | (v >= 128 ? 128 : 0)); if (v < 128) break; } const n = r.int(10); return cat(key, type === 0 ? varint(r).subarray(0, 10) : type === 1 ? rbytes(r, 8) : type === 5 ? rbytes(r, 4) : type === 2 ? cat([r.pick([n, n + 1, 127])], rbytes(r, n)) : []); }));

parserCase(t, "protobuf.Proto.decode", "bytes", sanScale(30000, 3000), 1000, wire, (v) => Proto.decode(v, schema));

await t.run();
