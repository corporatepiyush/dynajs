// covers: contract dyna:parquet.readParquet -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, cat, le, rbytes } from "../lib/grammar.js";
import { readParquet } from "dyna:parquet";

const t = suite("parquet-parsers-worst-case-readParquet");

// input grammars
const parquet = (r) => { const meta = rbytes(r, r.int(80)); return cat("PAR1", rbytes(r, r.int(40)), meta, le(r.pick([meta.length, meta.length, 0, 1 << 30]), 4), "PAR1"); };

parserCase(t, "parquet.readParquet", "bytes", sanScale(10000, 1000), 100, parquet, (v) => readParquet(v));

await t.run();
