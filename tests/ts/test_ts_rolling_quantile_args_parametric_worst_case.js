// covers: dyna:ts.rollingQuantile
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ts";

const S = () => Float64Array.from({ length: 48 }, (_, i) => Math.sin(i / 4) + (i % 3) / 10);

await hostile(suite("ts-rolling-quantile-args-worst-case"), M.rollingQuantile, () => [S(), 5, 0.5, {}]);
