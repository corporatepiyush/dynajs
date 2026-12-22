// covers: dyna:parquet.readParquetMetadata
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:parquet";

const COLS = () => ({ i: new Int32Array([1, -2, 3, 4]), f: new Float64Array([1.5, NaN, -0, 1e300]), b: new BigInt64Array([1n, -1n, 0n, 9n]), s: ["a", "bb", "é漢", ""] });

await damaged(suite("parquet-read-parquet-metadata-damage-worst-case"), (u) => M.readParquetMetadata(u), await M.writeParquet(COLS()), { name: "readParquetMetadata" });
