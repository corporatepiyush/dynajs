// covers: dyna:ts.stlDecompose
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ts";

const S = () => Float64Array.from({ length: 48 }, (_, i) => Math.sin(i / 4) + (i % 3) / 10);

await hostile(suite("ts-stl-decompose-args-worst-case"), M.stlDecompose, () => [S(), 8, {}]);
