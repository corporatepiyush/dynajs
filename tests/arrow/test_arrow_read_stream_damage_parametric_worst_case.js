// covers: dyna:arrow.readStream
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:arrow";

const COLS = () => ({ i: new Int32Array([1, -2, 3, 4]), f: new Float64Array([1.5, NaN, -0, 1e300]), b: new BigInt64Array([1n, -1n, 0n, 9n]), s: ["a", null, "é漢", ""] });

await damaged(suite("arrow-read-stream-damage-worst-case"), async (u) => (await M.readStream(u)).toRows(), await M.writeStream(COLS()), { name: "readStream" });
