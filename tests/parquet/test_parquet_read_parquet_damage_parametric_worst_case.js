// covers: dyna:parquet.readParquet
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:parquet";

const COLS = () => ({ i: new Int32Array([1, -2, 3, 4]), f: new Float64Array([1.5, NaN, -0, 1e300]), b: new BigInt64Array([1n, -1n, 0n, 9n]), s: ["a", "bb", "é漢", ""] });

await damaged(suite("parquet-read-parquet-damage-worst-case"), async (u) => (await M.readParquet(u)).toRows(), await M.writeParquet(COLS()), { name: "readParquet" });
