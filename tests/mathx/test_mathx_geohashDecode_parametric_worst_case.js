// covers: contract dyna:mathx.* -- dyna:mathx.geohashDecode: parsers on generated valid, damaged and unstructured input
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase } from "../lib/grammar.js";
import * as X from "dyna:mathx";

const t = suite("mathx-parsers-worst-case-geohashDecode");

// input grammars
const over = (alphabet, group = 1, pad = "") => (r) => { const n = r.pick([r.int(8), r.int(64), r.int(64), r.bool(500) ? 4097 + r.int(3) : r.int(200)]); let s = r.times(n - (n % group) + (r.bool(5) ? r.int(group) : 0), () => r.pick(alphabet)).join(""); if (pad && r.bool()) s += pad.repeat(r.int(7)); return s; };
const geohash = over("0123456789bcdefghjkmnpqrstuvwxyzBCDEFGHJKMNPQRSTUVWXYZailo");

parserCase(t, "mathx.geohashDecode", "text", sanScale(3000, 300), 1000, geohash, (v) => X.geo.geohashDecode(v));

await t.run();
